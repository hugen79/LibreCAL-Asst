#include "mainwindow.h"
#include "ui_mainwindow.h"
#include "calworker.h"
#include "serialcal.h"
#include "scpi.h"

#include <QThread>
#include <QTimer>
#include <QApplication>
#include <QMessageBox>
#include <QCloseEvent>
#include <QColor>
#include <QStringList>
#include <QTableWidgetItem>
#include <QCheckBox>
#include <QSet>
#include <QSettings>
#include <QLocale>
#include <QFile>
#include <QTextStream>
#include <QTcpSocket>
#include <algorithm>

// The UI is bilingual. Choose the language from the system locale once at startup; no .qm files
// are needed, so the folder deployment stays self-contained.
static bool g_english = false;
static bool g_headless = false;
static void initLanguage()
{
    g_english = (QLocale::system().language() != QLocale::Chinese);
}
static QString T(const char *zh, const char *en)
{
    return QString::fromUtf8(g_english ? en : zh);
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent), ui(new Ui::MainWindow), worker(0), workerThread(0),
      readerThread(0), reader(0),
      tempTimer(0), vnaReady(false), calReady(false), tempStable(false),
      instrumentPorts(0), instrumentPoints(0), instrumentIfbw(0),
      planIndex(0), chainRunning(false), autoConfirm(false)
{
    initLanguage();                  // system locale -> Chinese or English UI
    ui->setupUi(this);
    applyUiLanguage();               // replace the Chinese strings baked into the .ui file
    qRegisterMetaType<InstrumentReadResult>("InstrumentReadResult");

    // Remember the instrument address between runs; the .ui default (127.0.0.1) is only the
    // first-run fallback.
    {
        QSettings s;
        const QString saved = s.value("vna/host").toString();
        if (!saved.isEmpty())
            ui->edHost->setText(saved);
    }

    refreshPorts();

    ui->twSteps->setColumnCount(4);
    ui->twSteps->setHorizontalHeaderLabels(
        QStringList() << "#" << T("校准项目", "Item") << T("连接", "Connection")
                      << T("状态", "Status"));
    ui->twSteps->setColumnWidth(0, 50);
    ui->twSteps->setColumnWidth(1, 190);
    ui->twSteps->setColumnWidth(2, 250);
    ui->twSteps->setColumnWidth(3, 90);
    ui->twSteps->verticalHeader()->setVisible(false);
    ui->twSteps->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ui->twSteps->setSelectionBehavior(QAbstractItemView::SelectRows);

    connect(ui->btnRefresh, SIGNAL(clicked()), this, SLOT(refreshPorts()));
    connect(ui->btnReadVna, SIGNAL(clicked()), this, SLOT(readInstrumentSettings()));
    connect(ui->btnRun, SIGNAL(clicked()), this, SLOT(startCalibration()));
    connect(ui->btnStop, SIGNAL(clicked()), this, SLOT(stopCalibration()));
    connect(ui->chkAllowUnstable, SIGNAL(toggled(bool)), this, SLOT(updateRunEnabled()));

    // LibreCAL temperature is polled so the indicator reflects the module's real state.
    tempTimer = new QTimer(this);
    tempTimer->setInterval(3000);
    connect(tempTimer, SIGNAL(timeout()), this, SLOT(pollLibreCal()));
    tempTimer->start();

    updateRunEnabled();

    // Read the instrument's own settings as soon as the window is up. In headless mode the caller
    // drives the read itself; a timer firing on top of that would open a second SCPI session in the
    // middle of the run and corrupt the plan.
    if (!g_headless) {
        QTimer::singleShot(200, this, SLOT(readInstrumentSettings()));
        QTimer::singleShot(400, this, SLOT(pollLibreCal()));
    }
}

MainWindow::~MainWindow()
{
    stopCalibration();
    delete ui;
}

void MainWindow::setHost(const QString &host)
{
    if (host.isEmpty()) return;
    // Only pre-fill the address: the startup timer performs the read, so an unreachable instrument
    // cannot delay the window from appearing.
    ui->edHost->setText(host);
}

void MainWindow::setHeadless(bool on)
{
    g_headless = on;
}

void MainWindow::setAutoConfirm(bool on)
{
    autoConfirm = on;
}

bool MainWindow::isBusy() const
{
    return chainRunning || workerThread != 0;
}

QString MainWindow::planText() const
{
    QStringList out;
    out << ui->lblPlan->text();
    out << QString("items=%1 channels=%2").arg(ui->twSteps->rowCount()).arg(plan.size());
    for (int i = 0; i < plan.size(); i++) {
        QStringList ps;
        foreach (int p, plan[i].ports) ps << QString::number(p);
        out << QString("  CH%1 ports=%2 stepBase=%3 level=%4 pts=%5 ifbw=%6")
               .arg(plan[i].channel).arg(ps.join(",")).arg(plan[i].stepBase)
               .arg(plan[i].level).arg(plan[i].points).arg(plan[i].ifbw);
    }
    return out.join("\n");
}

void MainWindow::applyUiLanguage()
{
    if (!g_english) return;           // the .ui file is already Chinese
    setWindowTitle("LibreCAL Electronic Calibration");
    ui->gbVna->setTitle("Instrument (VNA)");
    ui->lHost->setText("IP address");
    ui->lSicl->setText("SICL-LAN");
    ui->lVxi->setText("VXI-11 name");
    ui->lPort->setText("Socket port");
    ui->btnReadVna->setText("Read instrument settings");
    ui->lblVnaInfo->setToolTip("Point count and IFBW are the instrument's current settings; "
                               "calibration does not modify them");

    ui->gbCal->setTitle("LibreCAL");
    ui->lSerial->setText("Serial port");
    ui->lCoef->setText("Coefficient set");
    ui->btnRefresh->setText("Refresh ports");

    ui->gbPorts->setTitle("Calibration items (detected automatically: every channel and port, "
                          "all calibrated in one run)");
    ui->lblPlan->setText("Read the instrument settings to list them");

    ui->chkAllowUnstable->setText("Allow calibration before temperature stabilizes");
    ui->chkVerify->setText("Verify calibration");
    ui->btnRun->setText("Start calibration");
    ui->btnStop->setText("Stop");

    ui->gbSteps->setTitle("Calibration steps");
    ui->gbLog->setTitle("Run log");
}

void MainWindow::refreshPorts()
{
    const QString current = ui->cbSerial->currentText();
    ui->cbSerial->clear();
    foreach (const QString &p, SerialCal::ports())
        ui->cbSerial->addItem(p);
    int idx = ui->cbSerial->findText(current);
    if (idx >= 0) ui->cbSerial->setCurrentIndex(idx);
    calReady = !ui->cbSerial->currentText().isEmpty();
    updateRunEnabled();
}

void MainWindow::updateRunEnabled()
{
    const bool running = (workerThread != 0);
    // LibreVNA blocks the start while the module is warming up, unless the operator opts in.
    const bool tempOk = tempStable || ui->chkAllowUnstable->isChecked();
    ui->btnRun->setEnabled(!running && !plan.isEmpty() && calReady && tempOk);
    ui->btnStop->setEnabled(running || chainRunning);

    if (!calReady) ui->lblTemp->setText(T("LibreCAL 未检测到", "LibreCAL not detected"));
    else if (tempStable) ui->lblTemp->setText(T("LibreCAL 温度稳定", "LibreCAL temperature stable"));
    else ui->lblTemp->setText(T("LibreCAL 升温中，建议等待", "LibreCAL warming up, please wait"));
    ui->lblTemp->setStyleSheet(tempStable ? "color:#3fb950; font-weight:bold;"
                                          : (calReady ? "color:#d29922; font-weight:bold;"
                                                      : "color:#f85149;"));
}

void MainWindow::pollLibreCal()
{
    if (workerThread) return;                 // the worker owns the port while calibrating
    const QString name = ui->cbSerial->currentText();
    if (name.isEmpty()) { calReady = false; updateRunEnabled(); return; }

    SerialCal cal;
    if (!cal.open(name)) { calReady = false; updateRunEnabled(); return; }
    calReady = true;
    const double t = cal.temperature();
    const bool stable = cal.temperatureStable();
    cal.release();
    cal.close();

    tempStable = stable;
    QString text;
    if (t >= 0) text = QString("%1 °C · %2").arg(t, 0, 'f', 1)
                          .arg(stable ? T("温度稳定", "stable")
                                      : T("升温中，建议等待", "warming up, please wait"));
    else text = stable ? T("温度稳定", "stable") : T("升温中，建议等待", "warming up, please wait");
    ui->lblTemp->setText(text);
    ui->lblTemp->setStyleSheet(stable ? "color:#3fb950; font-weight:bold;"
                                      : "color:#d29922; font-weight:bold;");
    updateRunEnabled();
}

QString MainWindow::planSummary() const
{
    QStringList lines;
    foreach (const ChannelJob &j, plan) {
        QStringList ps;
        foreach (int p, j.ports) ps << QString::number(p);
        lines << QString("CH%1 · %2 %3").arg(j.channel).arg(T("端口", "ports")).arg(ps.join(","));
    }
    return lines.join("\n");
}

void MainWindow::readInstrumentSettings()
{
    if (readerThread) {              // one read at a time; the button is disabled while it runs
        onLog(T("正在读取仪器设置…", "Reading the instrument settings..."));
        return;
    }
    InstrumentReadConfig cfg;
    cfg.host = ui->edHost->text().trimmed();
    cfg.siclDevice = ui->edSicl->text().trimmed();
    cfg.vxiDevice = ui->edVxi->text().trimmed();
    cfg.port = (quint16)ui->spPort->value();

    ui->lblVnaInfo->setText(T("正在读取…", "Reading..."));
    ui->btnReadVna->setEnabled(false);

    // Reading tries three transports with a timeout each, so a wrong address used to hold the GUI
    // thread for seconds. Run it in the background and apply the result when it arrives.
    readerThread = new QThread(this);
    reader = new InstrumentReader(cfg);
    reader->moveToThread(readerThread);
    connect(readerThread, SIGNAL(finished()), reader, SLOT(deleteLater()));
    connect(readerThread, SIGNAL(finished()), readerThread, SLOT(deleteLater()));
    connect(reader, SIGNAL(done(InstrumentReadResult)), this,
            SLOT(onInstrumentRead(InstrumentReadResult)));
    connect(readerThread, SIGNAL(started()), reader, SLOT(run()));
    readerThread->start();
}

void MainWindow::readInstrumentSettingsSync()
{
    InstrumentReadConfig cfg;
    cfg.host = ui->edHost->text().trimmed();
    cfg.siclDevice = ui->edSicl->text().trimmed();
    cfg.vxiDevice = ui->edVxi->text().trimmed();
    cfg.port = (quint16)ui->spPort->value();
    applyReadResult(InstrumentReader::read(cfg));
}

void MainWindow::onInstrumentRead(const InstrumentReadResult &result)
{
    if (readerThread) {
        QThread *t = readerThread;
        readerThread = 0;
        reader = 0;
        t->quit();
        t->wait();
    }
    ui->btnReadVna->setEnabled(true);
    applyReadResult(result);
}

void MainWindow::applyReadResult(const InstrumentReadResult &result)
{
    if (!result.ok) {
        ui->lblVnaInfo->setText(T("连接失败", "Connection failed"));
        if (!result.error.isEmpty())
            onLog("ERROR: " + result.error);
        vnaReady = false;
        plan.clear();
        showPlan();
        rebuildSteps();
        updateRunEnabled();
        return;
    }

    plan = result.plan;
    instrumentPorts = result.portCount > 0 ? result.portCount : 4;
    vnaReady = true;
    {
        // Remember an address that actually answered, so the next launch reconnects to it.
        QSettings s;
        s.setValue("vna/host", result.host);
    }

    QStringList desc;
    int items = 0;
    foreach (const ChannelJob &job, plan) {
        QStringList ps;
        foreach (int p, job.ports) ps << QString::number(p);
        const QString level =
            (job.level == 3) ? T("反射 + 传输（增强响应）", "reflection + transmission (enhanced response)")
          : (job.level == 2) ? T("完整校准", "full calibration")
          : (job.level == 1) ? T("仅单端口校准", "single-port calibration only")
                             : T("仅归一化直通", "normalization (thru) only");
        desc << QString("CH%1 · %2\n    %3 %4 · %5 %6 · IFBW %7 Hz · %8-%9 GHz")
                .arg(job.channel).arg(level)
                .arg(T("端口", "ports")).arg(ps.join(","))
                .arg(job.points).arg(T("点", "pts"))
                .arg(job.ifbw)
                .arg(job.startHz / 1e9, 0, 'f', 3)
                .arg(job.stopHz / 1e9, 0, 'f', 3);
        items += job.ports.size() * 3;
        for (int a = 0; a < job.ports.size(); a++)
            for (int b = a + 1; b < job.ports.size(); b++)
                items += 1;
        if (job.level == 3) items += 1;
    }

    showPlan();

    QString model = result.model;
    if (model.isEmpty()) model = T("未知", "unknown");
    setWindowTitle(T("LibreCAL 电子校准 · %1", "LibreCAL Electronic Calibration · %1").arg(model));
    // The sweep is per channel, so it is shown next to each channel instead of here.
    ui->lblVnaInfo->setText(QString("%1 · %2 %3 · %4 · %5")
                            .arg(model)
                            .arg(result.portCount > 0 ? QString::number(result.portCount) : QString("?"))
                            .arg(T("端口", "ports"))
                            .arg(result.transport)
                            .arg(T("%1 个通道", "%1 channel(s)").arg(plan.size())));
    ui->lblVnaInfo->setToolTip(T("点数与 IFBW 属于每个通道，显示在下方「校准项目」里",
                                 "Point count and IFBW belong to each channel; they are shown "
                                 "under \"Calibration items\""));

    onLog(T("已读取仪器设置：%1 个通道，%2 个校准项目",
            "Instrument settings read: %1 channel(s), %2 calibration item(s)")
          .arg(plan.size()).arg(items));
    foreach (const QString &d, desc)
        onLog("  " + d);

    rebuildSteps();
    updateRunEnabled();
}

void MainWindow::showPlan()
{
    // One row per channel, bordered by what can be calibrated there:
    //   blue   = reflection + transmission (enhanced response)
    //   green  = full calibration of the channel's ports
    //   yellow = a single port
    //   orange = transmission only, normalization (thru)
    foreach (QWidget *row, planRows) {
        ui->vlPlan->removeWidget(row);
        row->deleteLater();
    }
    planRows.clear();

    if (plan.isEmpty()) {
        ui->lblPlan->setVisible(true);
        ui->lblPlan->setText(T("读取仪器设置后显示", "Read the instrument settings to list them"));
        return;
    }
    ui->lblPlan->setVisible(false);

    for (int i = 0; i < plan.size(); i++) {
        const ChannelJob &job = plan[i];
        QStringList ps;
        foreach (int p, job.ports) ps << QString::number(p);
        const QString level =
            (job.level == 3) ? T("反射 + 传输（增强响应）", "reflection + transmission (enhanced response)")
          : (job.level == 2) ? T("完整校准", "full calibration")
          : (job.level == 1) ? T("仅单端口校准", "single-port calibration only")
                             : T("仅归一化直通", "normalization (thru) only");
        const QString colour =
            (job.level == 3) ? "#4c9aff"
          : (job.level == 2) ? "#3fb950"
          : (job.level == 1) ? "#d29922" : "#f0883e";

        QWidget *box = new QWidget(ui->gbPorts);
        box->setStyleSheet(QString("QWidget{border:2px solid %1; border-radius:4px;}"
                                   "QLabel{border:none;}").arg(colour));
        QVBoxLayout *outer = new QVBoxLayout(box);
        outer->setContentsMargins(6, 4, 6, 4);
        outer->setSpacing(2);

        QLabel *text = new QLabel(box);
        text->setTextFormat(Qt::PlainText);
        text->setWordWrap(true);
        text->setText(QString("CH%1 · %2\n    %3 %4 · %5 %6 · IFBW %7 Hz · %8-%9 GHz")
                      .arg(job.channel).arg(level)
                      .arg(T("端口", "ports")).arg(ps.join(","))
                      .arg(job.points).arg(T("点", "pts"))
                      .arg(job.ifbw)
                      .arg(job.startHz / 1e9, 0, 'f', 3)
                      .arg(job.stopHz / 1e9, 0, 'f', 3));
        outer->addWidget(text);

        ui->vlPlan->addWidget(box);
        planRows << box;
    }
}


void MainWindow::rebuildSteps()
{
    QVector<QStringList> rows;
    foreach (const ChannelJob &job, plan) {
        const QString chTag = QString("CH%1 · ").arg(job.channel);
        for (int i = 0; i < job.ports.size(); i++) {
            const int p = job.ports[i];
            foreach (const QString &name, QStringList() << "OPEN" << "SHORT" << "LOAD")
                rows << (QStringList() << chTag + QString("P%1 %2").arg(p).arg(name)
                                       << T("通道 %1 端口 %2 接 %3", "CH%1 port %2: %3")
                                          .arg(job.channel).arg(p).arg(name));
        }
        for (int a = 0; a < job.ports.size(); a++)
            for (int b = a + 1; b < job.ports.size(); b++)
                rows << (QStringList()
                         << chTag + QString("THRU %1-%2").arg(job.ports[a]).arg(job.ports[b])
                         << T("通道 %1 端口 %2↔%3 直通", "CH%1: port %2 to %3 (through)")
                            .arg(job.channel).arg(job.ports[a]).arg(job.ports[b]));
        if (job.level == 3) {
            const int p = job.ports.value(0, 1);
            const int other = (p == 1) ? 2 : 1;
            rows << (QStringList()
                     << chTag + QString("THRU %1-%2 (传输)").arg(p).arg(other)
                     << T("通道 %1 端口 %2↔%3 直通（校正传输）",
                          "CH%1: port %2 to %3 through (transmission term)")
                        .arg(job.channel).arg(p).arg(other));
        }
    }

    ui->twSteps->setRowCount(rows.size());
    for (int i = 0; i < rows.size(); i++) {
        ui->twSteps->setItem(i, 0, new QTableWidgetItem(QString::number(i + 1)));
        ui->twSteps->setItem(i, 1, new QTableWidgetItem(rows[i][0]));
        ui->twSteps->setItem(i, 2, new QTableWidgetItem(rows[i][1]));
        QTableWidgetItem *st = new QTableWidgetItem(T("待测量", "Pending"));
        st->setForeground(QColor(154, 167, 180));
        ui->twSteps->setItem(i, 3, st);
    }
}

void MainWindow::startCalibration()
{
    if (workerThread || chainRunning) return;
    if (plan.isEmpty()) {
        const QString m = T("没有检测到需要校准的项目，请先点「读取仪器设置」。",
                            "No calibration items detected. Press \"Read instrument settings\" first.");
        if (autoConfirm) { onLog("ERROR: " + m); return; }
        QMessageBox::warning(this, T("校准项目", "Calibration items"), m);
        return;
    }
    if (!ui->chkAllowUnstable->isChecked() && !tempStable) {
        const QString m = T("LibreCAL 温度尚未稳定，建议等待稳定后再校准。",
                            "LibreCAL temperature is not stable yet.");
        if (autoConfirm) { onLog("WARNING: " + m); }
        else {
            QMessageBox::warning(this, "LibreCAL",
                                 T("LibreCAL 温度尚未稳定，建议等待稳定后再校准。\n"
                                   "若要强制校准，请勾选「温度未稳定也允许校准」。",
                                   "LibreCAL temperature is not stable yet; please wait before "
                                   "calibrating.\nTo calibrate anyway, check \"Allow calibration "
                                   "before temperature stabilizes\"."));
            return;
        }
    }
    if (ui->cbSerial->currentText().isEmpty()) {
        const QString m = T("没有可用的串口，请检查 LibreCAL 是否已插入。",
                            "No serial port available. Check that LibreCAL is connected.");
        if (autoConfirm) { onLog("ERROR: " + m); return; }
        QMessageBox::warning(this, "LibreCAL", m);
        return;
    }
    // Several channels are calibrated one after another; make sure that is what the operator wants.
    if (plan.size() > 1 && !autoConfirm) {
        const QMessageBox::StandardButton answer = QMessageBox::question(
            this, T("多通道仪器", "Multi-channel instrument"),
            T("检测到 %1 个测量通道，软件会依次校准：\n\n%2\n\n"
              "每个通道的扫描与校准数据互相独立。整个过程中不要改动仪器。是否开始？",
              "This instrument has %1 measurement channels; they will be calibrated in turn:\n\n"
              "%2\n\nEach channel's sweep and calibration data are independent.\n"
              "Do not touch the instrument during the run. Start?")
            .arg(plan.size()).arg(planSummary()),
            QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Ok);
        if (answer != QMessageBox::Ok) {
            onLog(T("已取消。", "Cancelled."));
            return;
        }
    }

    rebuildSteps();
    ui->teLog->clear();
    ui->lblResult->setText("");
    ui->lblResult->setStyleSheet("");
    planIndex = 0;
    chainRunning = true;
    onLog(T("开始校准 %1 个通道", "Starting calibration of %1 channel(s)").arg(plan.size()));
    startChannel(0);
}

void MainWindow::startChannel(int index)
{
    if (index < 0 || index >= plan.size()) return;
    const ChannelJob &job = plan[index];

    CalWorker::Config cfg;
    cfg.host = ui->edHost->text().trimmed();
    cfg.port = (quint16)ui->spPort->value();
    cfg.siclDevice = ui->edSicl->text().trimmed();
    cfg.vxiDevice = ui->edVxi->text().trimmed();
    cfg.serialPort = ui->cbSerial->currentText();
    cfg.coefficientSet = ui->cbCoefSet->currentText();
    QStringList ps;
    foreach (int p, job.ports) ps << QString::number(p);
    cfg.ports = ps.join(",");
    cfg.points = instrumentPoints;
    cfg.ifbw = instrumentIfbw;
    cfg.startHz = 300000.0;
    cfg.stopHz = 8500000000.0;
    cfg.verify = ui->chkVerify->isChecked();
    cfg.channel = job.channel;
    cfg.level = job.level;
    cfg.stepOffset = job.stepBase;

    onLog(T("---- 开始校准 CH%1（端口 %2）----",
                        "---- calibrating CH%1 (ports %2) ----")
                      .arg(job.channel).arg(cfg.ports));

    workerThread = new QThread(this);
    worker = new CalWorker(cfg);
    worker->moveToThread(workerThread);
    connect(workerThread, SIGNAL(finished()), worker, SLOT(deleteLater()));
    connect(workerThread, SIGNAL(finished()), workerThread, SLOT(deleteLater()));
    connect(worker, SIGNAL(log(QString)), this, SLOT(onLog(QString)));
    connect(worker, SIGNAL(stepStart(int)), this, SLOT(onStepStart(int)));
    connect(worker, SIGNAL(stepDone(int,bool)), this, SLOT(onStepDone(int,bool)));
    connect(worker, SIGNAL(finished(bool,QString)), this, SLOT(onFinished(bool,QString)));
    connect(worker, SIGNAL(error(QString)), this, SLOT(onError(QString)));
    connect(workerThread, SIGNAL(started()), worker, SLOT(run()));

    planIndex = index;
    updateRunEnabled();
    workerThread->start();
}

void MainWindow::stopCalibration()
{
    if (worker) worker->stop();
    if (workerThread && workerThread->isRunning())
        workerThread->quit();
}

void MainWindow::onLog(const QString &line)
{
    ui->teLog->append(line);
    // Automated runs need the log on disk: set LIBRECAL_LOG to a path.
    const QByteArray path = qgetenv("LIBRECAL_LOG");
    if (!path.isEmpty()) {
        QFile f(QString::fromLocal8Bit(path));
        if (f.open(QIODevice::Append | QIODevice::Text)) {
            QTextStream ts(&f);
            ts << line << "\n";
        }
    }
}

void MainWindow::onStepStart(int index)
{
    if (index >= 0 && index < ui->twSteps->rowCount()) {
        QTableWidgetItem *it = ui->twSteps->item(index, 3);
        if (it) {
            it->setText(T("测量中…", "Measuring..."));
            it->setForeground(QColor(76, 154, 255));
        }
        ui->twSteps->selectRow(index);
    }
}

void MainWindow::onStepDone(int index, bool ok)
{
    if (index >= 0 && index < ui->twSteps->rowCount()) {
        QTableWidgetItem *it = ui->twSteps->item(index, 3);
        if (it) {
            it->setText(ok ? T("已测量", "Done") : T("失败", "Failed"));
            it->setForeground(ok ? QColor(63, 185, 80) : QColor(248, 81, 73));
        }
    }
}

void MainWindow::onFinished(bool ok, const QString &message)
{
    if (workerThread) {
        QThread *t = workerThread;
        workerThread = 0;
        worker = 0;
        t->quit();
        // `finished` is emitted before run() returns, and the instrument state (trace, trace count,
        // trigger scope, active channel) is restored by the worker's state guard while it unwinds.
        // Wait for that to finish: otherwise the last channel's restore is cut off by the process
        // exiting right after the chain reports completion.
        t->wait();
    }

    // Move on to the next channel only if this one succeeded; otherwise stop the whole run so the
    // operator sees exactly where it failed.
    if (ok && planIndex + 1 < plan.size()) {
        onLog(T("CH%1 完成：%2", "CH%1 done: %2")
                          .arg(plan[planIndex].channel).arg(message));
        // Give the instrument a moment to release the previous link before opening the next one.
        const int next = planIndex + 1;
        QTimer::singleShot(800, this, [this, next]() { startChannel(next); });
        return;
    }

    chainRunning = false;
    ui->lblResult->setText(ok ? T("校准完成", "Calibration complete")
                              : T("校准失败", "Calibration failed"));
    ui->lblResult->setStyleSheet(ok ? "color:#3fb950; font-weight:bold; font-size:15px;"
                                    : "color:#f85149; font-weight:bold; font-size:15px;");
    onLog((ok ? T("校准完成：", "Calibration complete: ")
                          : T("校准失败：", "Calibration failed: ")) + message);
    updateRunEnabled();

    if (!autoConfirm) {
        if (ok)
            QMessageBox::information(this, T("校准完成", "Calibration complete"), message);
        else
            QMessageBox::critical(this, T("校准失败", "Calibration failed"), message);
    }
}

void MainWindow::onError(const QString &msg)
{
    onLog("ERROR: " + msg);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (readerThread) {
        QThread *t = readerThread;
        readerThread = 0;
        reader = 0;
        t->quit();
        t->wait();
    }
    {
        QSettings s;
        s.setValue("vna/host", ui->edHost->text().trimmed());
    }
    stopCalibration();
    event->accept();
}
