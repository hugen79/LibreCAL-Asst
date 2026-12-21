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
      planIndex(0), chainRunning(false), autoConfirm(false)
{
    initLanguage();                  // system locale -> Chinese or English UI
    ui->setupUi(this);
    applyUiLanguage();               // replace the Chinese strings baked into the .ui file
    ui->lblVnaInfo->setWordWrap(true);
    qRegisterMetaType<InstrumentReadResult>("InstrumentReadResult");

    // Remember the instrument address between runs; the .ui default (127.0.0.1) is only the
    // first-run fallback.
    {
        QSettings s;
        const QString saved = s.value("vna/host").toString();
        if (!saved.isEmpty())
            ui->edHost->setText(saved);
        if (!g_headless && s.value("vna/socketPort").toInt() == 1024)
            ui->spPort->setValue(1024);
    }

    refreshPorts();
    showPlan();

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
    ui->spPort->setToolTip(T("AV3629A（仅 CH1）和 AV3656B：选择 TCP 1024。",
                            "AV3629A (single CH1 only) and AV3656B: TCP 1024."));
    ui->lPort->setToolTip(ui->spPort->toolTip());
    connect(ui->edHost, SIGNAL(textChanged(QString)), this, SLOT(invalidatePlan()));
    connect(ui->edSicl, SIGNAL(textChanged(QString)), this, SLOT(invalidatePlan()));
    connect(ui->edVxi, SIGNAL(textChanged(QString)), this, SLOT(invalidatePlan()));
    connect(ui->spPort, SIGNAL(valueChanged(int)), this, SLOT(invalidatePlan()));
    connect(ui->btnReadVna, SIGNAL(clicked()), this, SLOT(readInstrumentSettings()));
    connect(ui->btnRun, SIGNAL(clicked()), this, SLOT(startCalibration()));
    connect(ui->btnStop, SIGNAL(clicked()), this, SLOT(stopCalibration()));
    connect(ui->chkAllowUnstable, SIGNAL(toggled(bool)), this, SLOT(updateRunEnabled()));

    // LibreCAL temperature is polled so the indicator reflects the module's real state.
    tempTimer = new QTimer(this);
    tempTimer->setInterval(3000);
    connect(tempTimer, SIGNAL(timeout()), this, SLOT(pollLibreCal()));
    if (!g_headless) tempTimer->start();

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
    out << ui->lblVnaInfo->text();
    if (plan.isEmpty() && !ui->lblVnaInfo->toolTip().isEmpty()) out << ui->lblVnaInfo->toolTip();
    out << QString("items=%1 channels=%2").arg(ui->twSteps->rowCount()).arg(plan.size());
    for (int i = 0; i < plan.size(); i++) {
        QStringList ps;
        foreach (int p, plan[i].ports) ps << QString::number(p);
        out << QString("  CH%1 ports=%2 stepBase=%3 level=%4 pts=%5 ifbw=%6")
               .arg(plan[i].channel).arg(ps.join(",")).arg(plan[i].stepBase)
               .arg(plan[i].level).arg(plan[i].points).arg(plan[i].ifbw);
        if (av3656) out.last() += QString(" temporary=%1").arg(
            plan[i].missing.isEmpty() ? QString("none") : plan[i].missing.join(","));
        if (av3656 && plan[i].needsInit) out.last() += " init=seed";
    }
    return out.join("\n");
}

void MainWindow::applyUiLanguage()
{
    if (!g_english) return;           // the .ui file is already Chinese
    setWindowTitle("LibreCAL-Asst");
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
    const bool running = isBusy();
    // LibreVNA blocks the start while the module is warming up, unless the operator opts in.
    ui->chkAllowUnstable->setEnabled(!running && !av3629);
    const bool tempOk = tempStable || (!av3629 && ui->chkAllowUnstable->isChecked());
    ui->btnRun->setEnabled(!running && !readerThread && vnaReady && !plan.isEmpty() && calReady && tempOk);
    ui->btnStop->setEnabled(running && !stopRequested);
    ui->gbVna->setEnabled(!running);
    ui->gbCal->setEnabled(!running);
    ui->btnReadVna->setEnabled(!running && !readerThread);
    ui->chkVerify->setEnabled(!running && !av3656 && !av3629);

    if (!calReady) ui->lblTemp->setText(T("LibreCAL 未检测到", "LibreCAL not detected"));
    else if (tempStable) ui->lblTemp->setText(T("LibreCAL 温度稳定", "LibreCAL temperature stable"));
    else ui->lblTemp->setText(T("LibreCAL 升温中，建议等待", "LibreCAL warming up, please wait"));
    ui->lblTemp->setStyleSheet(tempStable ? "color:#3fb950; font-weight:bold;"
                                          : (calReady ? "color:#d29922; font-weight:bold;"
                                                      : "color:#f85149;"));
}

void MainWindow::pollLibreCal()
{
    if (isBusy()) return;                 // the worker owns the port while calibrating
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

static QString temporaryMeasurements(const ChannelJob &job)
{
    QString note;
    if (job.needsInit) note += T(" · 自动初始化", " · auto-init");
    if (!job.missing.isEmpty())
        note += T(" · 临时补齐 %1", " · temporary traces: %1").arg(job.missing.join(", "));
    return note;
}

QString MainWindow::planSummary() const
{
    QStringList lines;
    foreach (const ChannelJob &j, plan) {
        QStringList ps;
        foreach (int p, j.ports) ps << QString::number(p);
        lines << QString("CH%1 · %2 %3").arg(j.channel).arg(T("端口", "ports")).arg(ps.join(","))
                 + temporaryMeasurements(j);
    }
    return lines.join("\n");
}

void MainWindow::invalidatePlan()
{
    if (readerThread) discardRead = true;
    vnaReady = false;
    av3656 = false;
    av3629 = false;
    expectedIdn.clear();
    plan.clear();
    showPlan();
    rebuildSteps();
    setWindowTitle("LibreCAL-Asst");
    ui->lblResult->clear();
    ui->lblVnaInfo->setText(ui->spPort->value() == 1024
        ? T("AV3629A / AV3656B · TCP/1024", "AV3629A / AV3656B · TCP/1024")
        : T("请重新读取仪器设置", "Read instrument settings again"));
    updateRunEnabled();
}

void MainWindow::readInstrumentSettings()
{
    if (isBusy()) return;
    if (readerThread) {              // one read at a time; the button is disabled while it runs
        onLog(T("正在读取仪器设置…", "Reading the instrument settings..."));
        return;
    }
    InstrumentReadConfig cfg;
    cfg.host = ui->edHost->text().trimmed();
    cfg.siclDevice = ui->edSicl->text().trimmed();
    cfg.vxiDevice = ui->edVxi->text().trimmed();
    cfg.port = (quint16)ui->spPort->value();

    invalidatePlan();
    discardRead = false;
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
    if (discardRead) return; // the endpoint was edited while the worker was reading
    applyReadResult(result);
}

void MainWindow::applyReadResult(const InstrumentReadResult &result)
{
    plan.clear();
    if (!result.restoredSeed.isEmpty())
        onLog(T("AV3656B: 已自动恢复完整状态种子 %1（恢复多通道/多窗口布局和校准结构；"
                "校准已关闭，请重新校准）",
                "AV3656B: restored complete-state seed %1 (multi-channel/multi-window layout and "
                "calibration structure; correction is OFF, recalibrate before use)")
              .arg(result.restoredSeed));
    if (result.ok) {
        foreach (const ChannelJob &job, result.plan) {
            if (targetChannel && job.channel != targetChannel) continue;
            plan << job;
            if (targetChannel) plan.last().stepBase = 0;
        }
    }
    av3656 = result.ok && result.av3656;
    av3629 = result.av3629;
    expectedIdn = result.idn;
    if (av3656) {
        QStringList blocked;
        for (const ChannelJob &job : plan)
            if (!job.blockedReason.isEmpty()) blocked << job.blockedReason;
        if (!blocked.isEmpty()) {
            vnaReady = false;
            plan.clear();
            showPlan();
            rebuildSteps();
            const QString msg = T("AV3656B 未就绪：%1。需已有双端口 SOLT2，未写入任何通道。",
                                  "AV3656B not ready: %1. Existing SOLT2 required; no channels written.")
                                  .arg(blocked.join("; "));
            ui->lblVnaInfo->setText(msg);
            ui->lblVnaInfo->setToolTip(QString());
            onLog(msg);
            updateRunEnabled();
            return;
        }
    }
    if (!result.ok || plan.isEmpty()) {
        const QString error = !result.ok ? result.error : targetChannel
            ? T("未检测到可校准的 CH%1。", "CH%1 not found in the calibration plan.").arg(targetChannel)
            : T("未检测到可校准通道。", "No eligible channels found.");
        ui->lblVnaInfo->setText(av3629 ? (error.contains("CH1 only")
            ? T("AV3629A 受限：仅支持单通道 CH1，请查看日志", "AV3629A restricted: single CH1 only. See log.")
            : error.contains("8.5 GHz") ? T("AV3629A：请设置 300 kHz–8.5 GHz 范围内的线性扫描", "AV3629A: use linear sweep within 300 kHz–8.5 GHz")
            : T("AV3629A 未就绪，请查看日志", "AV3629A not ready. See log."))
            : T("读取失败，请查看日志（AV 系列使用端口 1024）", "Read failed. See log (AV: port 1024)."));
        ui->lblVnaInfo->setToolTip(error);
        if (!error.isEmpty()) onLog("ERROR: " + error);
        vnaReady = false;
        showPlan();
        rebuildSteps();
        updateRunEnabled();
        return;
    }

    if (av3656 || av3629) ui->chkVerify->setChecked(true);
    vnaReady = true;
    {
        // Remember an address that actually answered, so the next launch reconnects to it.
        QSettings s;
        s.setValue("vna/host", result.host);
        s.setValue("vna/socketPort", ui->spPort->value());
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
                .arg(job.channel).arg(level + temporaryMeasurements(job))
                .arg(T("端口", "ports")).arg(ps.join(","))
                .arg(job.points).arg(T("点", "pts"))
                .arg(job.ifbw)
                .arg(job.startHz / 1e9, 0, 'f', 4)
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
    setWindowTitle(QString("LibreCAL-Asst v1.1.0 · %1 · EX=0").arg(model));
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
    if (av3629) {
        ui->lblVnaInfo->setText(T("AV3629A 1.2.5 · 单 CH1 · 多通道受限", "AV3629A 1.2.5 · CH1 only · multi-channel blocked"));
        onLog(T("AV3629A：仅支持单通道。请连接 P1→1、P2→2；四条迹线使用对数幅度。将备份 CST、重做 SOLT、写入双向 DIV 并强制校验。",
                "AV3629A: CH1 only. Connect P1 to 1 and P2 to 2. Use log magnitude on all four traces. CST backup, SOLT, reciprocal DIV and verification required."));
    }
    if (av3656) {
        ui->lblVnaInfo->setText(T("实验性：AV3656B 1.3.0 · TCP/1024 · %1 个通道",
                                  "Experimental: AV3656B 1.3.0 · TCP/1024 · %1 channel(s)").arg(plan.size()));
        onLog(T("AV3656B：将覆盖所列通道的校准系数，临时补齐缺失的 S 参数迹线，强制校验。",
                "AV3656B: overwrites calibration on listed channels, temporarily adds missing S-parameters and always verifies."));
        bool anyInit = false;
        foreach (const ChannelJob &job, plan) anyInit = anyInit || job.needsInit;
        if (anyInit)
            onLog(T("AV3656B：未初始化通道会先备份原状态；单 CH1 可用原生命令 + LibreCAL 建立结构或载入种子，"
                    "多通道状态不会自动执行原生 COLL:SAVE。",
                    "AV3656B: an uninitialized channel backs up the state first; a single CH1 can establish the "
                    "structure with the native CORR:COLL/LibreCAL path or load a seed, but multi-channel states "
                    "never run native COLL:SAVE automatically."));
    }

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
    ui->gbPorts->setTitle(av3629 ? T("AV3629A · 单通道混合校准（多通道受限）", "AV3629A · Single-channel hybrid only") : av3656
        ? T("校准项目（实验性：按通道执行 SOLT2，端口 1、2）", "Calibration items (experimental: per-channel SOLT2, ports 1,2)")
        : T("校准项目（自动检测：所有通道与端口，运行时全部校准）",
            "Calibration items (detected automatically: every channel and port, all calibrated in one run)"));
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
                      .arg(job.channel).arg(level + temporaryMeasurements(job))
                      .arg(T("端口", "ports")).arg(ps.join(","))
                      .arg(job.points).arg(T("点", "pts"))
                      .arg(job.ifbw)
                      .arg(job.startHz / 1e9, 0, 'f', 4)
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
        if (av3629) {
            const QStringList standards = QStringList() << "OPEN" << "SHORT" << "LOAD";
            for (const QString &s : standards)
                rows << (QStringList() << chTag+s << T("端口 1、2 同时采集", "Acquire both ports"));
            rows << (QStringList() << chTag+"THRU" << T("求解十二项误差", "Solve twelve terms"))
                 << (QStringList() << chTag+"SOLT" << T("双端口校准（不做隔离校正）", "SOLT without isolation correction"))
                 << (QStringList() << chTag+"DIV" << T("反向跟踪与双向补偿", "Reverse tracking and reciprocal DIV"))
                 << (QStringList() << chTag+T("校验", "Verify") << T("开短负载、直通及显示幅相", "OSL, through and display magnitude/phase"));
            continue;
        }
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
    if (isBusy() || readerThread) return;
    if (!vnaReady || plan.isEmpty()) {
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
    if (av3629 && !autoConfirm) {
        const QString msg = T("仅支持单通道 CH1。确认 LibreCAL 端口 1、2 按序连接。\n将备份 CST，覆盖原校准及 S21/S12 存储迹线，并启用 DIV。校准中请勿操作仪器。\n原始 SDATA 不包含 DIV 补偿。继续？",
            "Single CH1 only. Connect LibreCAL ports 1 and 2 in order.\nBack up CST, replace calibration and S21/S12 trace memory, then enable DIV. Do not operate the VNA during calibration.\nSDATA excludes DIV. Continue?");
        if (QMessageBox::warning(this, "AV3629A", msg, QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Ok) return;
    }
    if (av3656 && !autoConfirm) {
        const QString msg = T("AV3656B 1.3.0（实验性）：将依次覆盖以下通道的校准系数：\n\n%1\n\n"
                              "已初始化通道不自动回滚；自动初始化失败时会尝试恢复初始化前备份。\n"
                              "请先备份，使用立即触发。程序将临时补齐缺失迹线并强制校验。是否继续？",
                              "AV3656B 1.3.0 (experimental): calibration will be overwritten in this order:\n\n%1\n\n"
                              "An already initialized channel is not rolled back automatically; a failed auto-init attempts to restore its pre-init backup.\n"
                              "Back up first and use immediate triggering. Missing traces are added temporarily; verification is mandatory. Continue?").arg(planSummary());
        if (QMessageBox::warning(this, "AV3656B", msg, QMessageBox::Ok | QMessageBox::Cancel,
                                 QMessageBox::Cancel) != QMessageBox::Ok) return;
    }
    // Several channels are calibrated one after another; make sure that is what the operator wants.
    if (!av3656 && plan.size() > 1 && !autoConfirm) {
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
    if (av3656)
        onLog(T("实验性：AV3656B · TCP/1024 · SOLT2，覆盖以下通道的系数并强制校验：\n%1",
                "Experimental AV3656B · TCP/1024 · SOLT2: overwrites and verifies the following channels:\n%1").arg(planSummary()));
    ui->lblResult->setText("");
    ui->lblResult->setStyleSheet("");
    planIndex = 0;
    lastRunOk = false;
    stopRequested = false;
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
    cfg.av3656 = av3656;
    cfg.av3629 = av3629;
    cfg.expectedIdn = expectedIdn;
    cfg.points = job.points;
    cfg.ifbw = job.ifbw;
    cfg.startHz = job.startHz;
    cfg.stopHz = job.stopHz;
    cfg.verify = av3656 || av3629 || ui->chkVerify->isChecked();
    cfg.channel = job.channel;
    cfg.level = job.level;
    cfg.stepOffset = job.stepBase;
    cfg.savePreferredSeed = av3656 && index + 1 == plan.size();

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
    if (!isBusy()) return;
    stopRequested = true;
    ui->btnStop->setEnabled(false);
    if (worker) worker->stop();
    // onFinished owns thread shutdown after the worker restores hardware.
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
            ts.setCodec("UTF-8");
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
    if (ok && !stopRequested && !closePending && planIndex + 1 < plan.size()) {
        onLog(T("CH%1 完成：%2", "CH%1 done: %2")
                          .arg(plan[planIndex].channel).arg(message));
        // Give the instrument a moment to release the previous link before opening the next one.
        const int next = planIndex + 1;
        QTimer::singleShot(800, this, [this, next]() {
            // Keep the UI locked until this pending callback has been consumed.
            if (stopRequested || closePending) onFinished(false, T("已取消后续通道。", "Remaining channels cancelled."));
            else startChannel(next);
        });
        return;
    }

    chainRunning = false;
    const QString localHint = T("若仪器仍处于远程模式，请按屏幕提示，按前面板的本地（Local）或 ESC 键恢复面板操作。",
                                "If the analyzer remains in remote mode, follow its prompt and press Local or ESC on the front panel.");
    onLog(localHint);
    if (stopRequested && !closePending && (!ok || planIndex + 1 < plan.size())) {
        lastRunOk = false;
        ui->lblResult->setText(T("校准已停止", "Calibration stopped"));
        onLog(message);
        onLog(T("已停止，不再启动后续通道。", "Stopped; no further channels will start."));
        updateRunEnabled();
        return;
    }
    lastRunOk = ok;
    if (closePending) { close(); return; }
    ui->lblResult->setText(ok ? T("校准完成", "Calibration complete")
                              : T("校准失败", "Calibration failed"));
    ui->lblResult->setStyleSheet(ok ? "color:#3fb950; font-weight:bold; font-size:15px;"
                                    : "color:#f85149; font-weight:bold; font-size:15px;");
    onLog((ok ? T("校准完成：", "Calibration complete: ")
                          : T("校准失败：", "Calibration failed: ")) + message);
    updateRunEnabled();

    if (!autoConfirm) {
        if (ok)
            QMessageBox::information(this, T("校准完成", "Calibration complete"), message + "\n\n" + localHint);
        else
            QMessageBox::critical(this, T("校准失败", "Calibration failed"), message + "\n\n" + localHint);
    }
}

void MainWindow::onError(const QString &msg)
{
    onLog("ERROR: " + msg);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (isBusy()) {
        event->ignore();
        closePending = true;
        ui->lblResult->setText(T("正在停止并恢复仪器…", "Stopping and restoring the instrument..."));
        stopCalibration();
        return;
    }
    if (readerThread) {
        QThread *t = readerThread;
        readerThread = 0;
        reader = 0;
        t->quit();
        t->wait();
    }
    event->accept();
}
