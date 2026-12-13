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
#include <algorithm>

// The UI is bilingual. Choose the language from the system locale once at startup; no .qm files
// are needed, so the folder deployment stays self-contained.
static bool g_english = false;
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
      tempTimer(0), vnaReady(false), calReady(false), tempStable(false),
      instrumentPorts(0), instrumentPoints(0), instrumentIfbw(0),
      planIndex(0), chainRunning(false), autoConfirm(false)
{
    initLanguage();                  // system locale -> Chinese or English UI
    ui->setupUi(this);
    applyUiLanguage();               // replace the Chinese strings baked into the .ui file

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

    // Read the instrument's own settings as soon as the window is up.
    QTimer::singleShot(200, this, SLOT(readInstrumentSettings()));
    QTimer::singleShot(400, this, SLOT(pollLibreCal()));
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
        out << QString("  CH%1 ports=%2 stepBase=%3")
               .arg(plan[i].channel).arg(ps.join(",")).arg(plan[i].stepBase);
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
    ui->lblVnaInfo->setText(T("正在读取…", "Reading..."));
    QApplication::processEvents();

    Scpi scpi;
    // A short timeout keeps the window responsive when the address is wrong: three transports are
    // tried, so the worst case is a few seconds rather than half a minute.
    if (!scpi.connectAuto(ui->edHost->text().trimmed(), ui->edSicl->text().trimmed(),
                          ui->edVxi->text().trimmed(), (quint16)ui->spPort->value(), 3000)) {
        ui->lblVnaInfo->setText(T("连接失败", "Connection failed"));
        vnaReady = false;
        plan.clear();
        rebuildSteps();
        updateRunEnabled();
        return;
    }
    const QString idn = scpi.query("*IDN?");
    const bool isSna = idn.contains("Siglent", Qt::CaseInsensitive);
    // Remember an address that actually answered, so the next launch reconnects to it.
    {
        QSettings s;
        s.setValue("vna/host", ui->edHost->text().trimmed());
    }

    // ---- which channels exist and which ports each one measures ----
    QMap<int, QVector<int> > chanPorts;
    int activeChan = 1;
    if (isSna) {
        // The trace catalogue is a flat list of "CHnTRm" followed by the S-parameter, so the pairs
        // give both the channel and the ports it measures.
        QMap<int, QVector<int> > portsOf;
        QString cat = scpi.query(":CALC:PAR:CAT?");
        cat.remove('"');
        const QStringList flat = cat.split(',', QString::SkipEmptyParts);
        for (int k = 0; k + 1 < flat.size(); k += 2) {
            const QString tr = flat.at(k).trimmed().toUpper();
            const QString sp = flat.at(k + 1).trimmed().toUpper();
            if (!tr.startsWith("CH")) continue;
            QString digits;
            int i = 2;
            while (i < tr.size() && tr.at(i).isDigit()) { digits += tr.at(i); i++; }
            if (digits.isEmpty()) continue;
            const int ch = digits.toInt();
            portsOf[ch];                       // record that the channel exists
            if (sp.size() == 3 && sp.at(0) == 'S') {
                const int a = sp.at(1).digitValue();
                const int b = sp.at(2).digitValue();
                if (a > 0 && !portsOf[ch].contains(a)) portsOf[ch] << a;
                if (b > 0 && !portsOf[ch].contains(b)) portsOf[ch] << b;
            }
        }
        activeChan = scpi.query(":SERV:CHAN:ACTIVE?").toInt();
        if (activeChan < 1) activeChan = 1;
        portsOf[activeChan];                   // a channel without traces still measures S11
        for (QMap<int, QVector<int> >::iterator it = portsOf.begin(); it != portsOf.end(); ++it) {
            QVector<int> p = it.value();
            if (p.isEmpty()) p << 1;
            std::sort(p.begin(), p.end());
            chanPorts[it.key()] = p;
        }
    } else {
        // The ENA exposes one channel through the plain sense tree; the ports come from the traces
        // of that channel (plus whatever the declared calibration type names).
        QVector<int> p;
        const int ntraces = qMax(1, scpi.query(":CALC:PAR:COUN?").toInt());
        for (int i = 1; i <= ntraces && i <= 4; i++) {
            const QString def = scpi.query(QString(":CALC:PAR%1:DEF?").arg(i)).trimmed().toUpper();
            if (def.size() == 3 && def.at(0) == 'S') {
                const int a = def.at(1).digitValue();
                const int b = def.at(2).digitValue();
                if (a > 0 && !p.contains(a)) p << a;
                if (b > 0 && !p.contains(b)) p << b;
            }
        }
        const QStringList parts = scpi.query(":SENS1:CORR:TYPE1?").split(',', QString::SkipEmptyParts);
        for (int i = 1; i < parts.size(); i++) {
            const int q = parts.at(i).toInt();
            if (q > 0 && !p.contains(q)) p << q;
        }
        if (p.isEmpty()) p << 1;
        std::sort(p.begin(), p.end());
        chanPorts[1] = p;
    }

    const int nports = scpi.query("SERV:PORT:COUN?").toInt();
    instrumentPorts = nports > 0 ? nports : 4;

    // ---- build the plan and describe it ----
    plan.clear();
    QStringList desc;
    int base = 0;
    for (QMap<int, QVector<int> >::iterator it = chanPorts.begin(); it != chanPorts.end(); ++it) {
        ChannelJob job;
        job.channel = it.key();
        foreach (int p, it.value())
            if (p >= 1 && p <= instrumentPorts) job.ports << p;
        if (job.ports.isEmpty()) job.ports << 1;
        job.stepBase = base;
        base += job.ports.size() * 3;                 // OPEN / SHORT / LOAD per port
        for (int a = 0; a < job.ports.size(); a++)
            for (int b = a + 1; b < job.ports.size(); b++)
                base += 1;                            // one through per pair
        plan << job;

        QStringList ps;
        foreach (int p, job.ports) ps << QString::number(p);
        desc << QString("CH%1: %2 %3").arg(job.channel)
                .arg(T("端口", "ports")).arg(ps.join(","));
    }

    // Each channel's own sweep is what will be calibrated; report it and use it as-is.
    QStringList sweepDesc;
    for (int i = 0; i < plan.size(); i++) {
        const QString chp = QString(":SENS%1").arg(plan[i].channel);
        const int pts = scpi.query(chp + ":SWE:POIN?").toInt();
        const double lo = scpi.query(chp + ":FREQ:STAR?").toDouble();
        const double hi = scpi.query(chp + ":FREQ:STOP?").toDouble();
        sweepDesc << QString("CH%1: %2 %3, %4-%5 GHz")
                     .arg(plan[i].channel).arg(pts).arg(T("点", "pts"))
                     .arg(lo / 1e9, 0, 'f', 3).arg(hi / 1e9, 0, 'f', 3);
        if (i == 0) instrumentPoints = pts;
    }
    const int probeChan = plan.isEmpty() ? 1 : plan[0].channel;
    const int ifbw0 = (int)scpi.query(QString(":SENS%1").arg(probeChan) + ":BAND:RES?").toDouble();
    instrumentIfbw = ifbw0;

    ui->lblPlan->setText(desc.join("    ")
                         + (sweepDesc.isEmpty() ? QString() : "\n" + sweepDesc.join("    ")));
    ui->lblPlan->setToolTip(T("这些项目由仪器当前状态自动决定，运行时全部校准",
                              "These items follow the instrument's current state and are all "
                              "calibrated in one run"));

    const QString transport = scpi.modeName();
    scpi.close();

    vnaReady = true;
    QString model = idn.split(',').value(1);
    if (model.isEmpty()) model = T("未知", "unknown");
    setWindowTitle(T("LibreCAL 电子校准 · %1", "LibreCAL Electronic Calibration · %1").arg(model));
    ui->lblVnaInfo->setText(QString("%1 · %2 %3 · %4 %5 · IFBW %6 Hz · %7 · %8")
                            .arg(model)
                            .arg(nports > 0 ? QString::number(nports) : QString("?"))
                            .arg(T("端口", "ports"))
                            .arg(instrumentPoints > 0 ? QString::number(instrumentPoints) : QString("?"))
                            .arg(T("点", "points"))
                            .arg(ifbw0 > 0 ? QString::number(ifbw0) : QString("?"))
                            .arg(transport)
                            .arg(T("%1 个通道", "%1 channel(s)").arg(plan.size())));
    ui->lblVnaInfo->setToolTip(T("点数与 IFBW 是仪器当前设置；校准不会修改它们",
                                 "Point count and IFBW are the instrument's current settings; "
                                 "calibration does not modify them"));

    onLog(T("已读取仪器设置：%1 个通道，%2 个校准项目",
                        "Instrument settings read: %1 channel(s), %2 calibration item(s)")
                      .arg(plan.size()).arg(base));
    foreach (const QString &d, desc)
        onLog("  " + d);

    rebuildSteps();
    updateRunEnabled();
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
        QMessageBox::warning(this, T("校准项目", "Calibration items"),
                             T("没有检测到需要校准的项目，请先点「读取仪器设置」。",
                               "No calibration items detected. Press \"Read instrument settings\" first."));
        return;
    }
    if (!ui->chkAllowUnstable->isChecked() && !tempStable) {
        QMessageBox::warning(this, "LibreCAL",
                             T("LibreCAL 温度尚未稳定，建议等待稳定后再校准。\n"
                               "若要强制校准，请勾选「温度未稳定也允许校准」。",
                               "LibreCAL temperature is not stable yet; please wait before "
                               "calibrating.\nTo calibrate anyway, check \"Allow calibration "
                               "before temperature stabilizes\"."));
        return;
    }
    if (ui->cbSerial->currentText().isEmpty()) {
        QMessageBox::warning(this, "LibreCAL",
                             T("没有可用的串口，请检查 LibreCAL 是否已插入。",
                               "No serial port available. Check that LibreCAL is connected."));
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
    if (workerThread) { workerThread->quit(); workerThread = 0; worker = 0; }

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
    {
        QSettings s;
        s.setValue("vna/host", ui->edHost->text().trimmed());
    }
    stopCalibration();
    event->accept();
}
