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
#include <QLocale>
#include <QSettings>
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
      instrumentPorts(0), instrumentPoints(0), instrumentIfbw(0), channelCount(1),
      activeChannel(1), portsInitialised(false)
{
    initLanguage();                  // system locale -> Chinese or English UI
    ui->setupUi(this);
    applyUiLanguage();               // replace the Chinese strings baked into the .ui file

    // Remember the instrument address between runs; the .ui default (127.0.0.1) is only the first-run
    // fallback.
    {
        QSettings s;
        const QString saved = s.value("vna/host").toString();
        if (!saved.isEmpty())
            ui->edHost->setText(saved);
    }

    refreshPorts();

    ui->twSteps->setColumnCount(4);
    ui->twSteps->setHorizontalHeaderLabels(
        QStringList() << "#" << T("标准件", "Standard") << T("连接", "Connection")
                      << T("状态", "Status"));
    ui->twSteps->setColumnWidth(0, 50);
    ui->twSteps->setColumnWidth(1, 170);
    ui->twSteps->setColumnWidth(2, 260);
    ui->twSteps->setColumnWidth(3, 90);
    ui->twSteps->verticalHeader()->setVisible(false);
    ui->twSteps->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ui->twSteps->setSelectionBehavior(QAbstractItemView::SelectRows);

    connect(ui->btnRefresh, SIGNAL(clicked()), this, SLOT(refreshPorts()));
    connect(ui->btnReadVna, SIGNAL(clicked()), this, SLOT(readInstrumentSettings()));
    connect(ui->btnRun, SIGNAL(clicked()), this, SLOT(startCalibration()));
    connect(ui->btnStop, SIGNAL(clicked()), this, SLOT(stopCalibration()));
    connect(ui->chkPort1, SIGNAL(toggled(bool)), this, SLOT(onPortSelectionChanged()));
    connect(ui->chkPort2, SIGNAL(toggled(bool)), this, SLOT(onPortSelectionChanged()));
    connect(ui->chkPort3, SIGNAL(toggled(bool)), this, SLOT(onPortSelectionChanged()));
    connect(ui->chkPort4, SIGNAL(toggled(bool)), this, SLOT(onPortSelectionChanged()));
    connect(ui->chkAllowUnstable, SIGNAL(toggled(bool)), this, SLOT(onAllowUnstableToggled(bool)));

    // LibreCAL temperature is polled so the indicator reflects the module's real state.
    tempTimer = new QTimer(this);
    tempTimer->setInterval(3000);
    connect(tempTimer, SIGNAL(timeout()), this, SLOT(pollLibreCal()));
    tempTimer->start();

    onPortSelectionChanged();
    rebuildSteps();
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

    ui->gbPorts->setTitle("Calibration ports (multiple allowed; one port runs a 1-port calibration)");
    ui->chkPort1->setText("Port 1");
    ui->chkPort2->setText("Port 2");
    ui->chkPort3->setText("Port 3");
    ui->chkPort4->setText("Port 4");

    ui->chkAllowUnstable->setText("Allow calibration before temperature stabilizes");
    ui->chkVerify->setText("Verify calibration");
    ui->btnRun->setText("Start calibration");
    ui->btnStop->setText("Stop");

    ui->gbSteps->setTitle("Measurement steps");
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

QVector<int> MainWindow::selectedPorts() const
{
    QVector<int> out;
    if (ui->chkPort1->isChecked()) out << 1;
    if (ui->chkPort2->isChecked()) out << 2;
    if (ui->chkPort3->isChecked()) out << 3;
    if (ui->chkPort4->isChecked()) out << 4;
    return out;
}

QString MainWindow::portListString() const
{
    QStringList s;
    foreach (int p, selectedPorts()) s << QString::number(p);
    return s.join(",");
}

void MainWindow::onPortSelectionChanged()
{
    const QVector<int> p = selectedPorts();
    QString mode;
    if (p.isEmpty()) mode = T("未选择端口", "No port selected");
    else if (p.size() == 1) mode = T("单端口校准（仅端口 %1）", "1-port calibration (port %1 only)").arg(p.first());
    else mode = T("%1 端口校准", "%1-port calibration").arg(p.size());
    ui->lblPortMode->setText(mode);

    // Warn when the selected set differs from the ports the instrument is measuring: the calibration
    // declares its own port set, and a narrower re-declaration afterwards clears the extra arrays, so
    // the instrument's displayed state will not be put back.
    QVector<int> sortedA = measuredPorts, sortedB = p;
    std::sort(sortedA.begin(), sortedA.end());
    std::sort(sortedB.begin(), sortedB.end());
    const bool differs = !measuredPorts.isEmpty() && (sortedA != sortedB);
    if (!measuredPorts.isEmpty()) {
        QStringList a, b;
        foreach (int x, sortedA) a << QString::number(x);
        foreach (int x, sortedB) b << QString::number(x);
        ui->teLog->append(T("端口检查：仪器=%1 选中=%2 %3", "Port check: instrument=%1 selected=%2 %3")
                          .arg(a.join(","), b.isEmpty() ? T("无", "none") : b.join(","))
                          .arg(differs ? T("→ 将改变仪器端口状态", "-> will change instrument ports")
                                       : T("→ 一致", "-> match")));
    }
    if (differs) {
        QStringList a, b;
        foreach (int x, measuredPorts) a << QString::number(x);
        foreach (int x, p) b << QString::number(x);
        ui->lblPortWarn->setText(T("⚠ 与仪器当前端口 %1 不一致：校准后会改变仪器端口状态",
                                   "! Ports differ from the instrument's %1: calibration will change its port state")
                                 .arg(a.join(",")));
        ui->lblPortWarn->setToolTip(
            T("仪器正在测量端口 %1，本次勾选的是 %2。\n"
              "校准完成后仪器会显示本次校准的端口，无法自动还原为 %1"
              "（收窄校准类型会清除多余的系数数组）。",
              "The instrument is measuring ports %1; selected: %2.\n"
              "After calibration it will show the calibrated ports and cannot automatically return "
              "to %1 (narrowing the calibration type clears extra coefficient arrays).")
            .arg(a.join(","), b.isEmpty() ? T("无", "none") : b.join(",")));
        ui->lblPortWarn->setStyleSheet("color:#d29922; font-weight:bold;");
    } else {
        ui->lblPortWarn->setText("");
        ui->lblPortWarn->setToolTip("");
    }

    rebuildSteps();
    updateRunEnabled();
}

void MainWindow::onAllowUnstableToggled(bool)
{
    updateRunEnabled();
}

void MainWindow::updateRunEnabled()
{
    const QVector<int> p = selectedPorts();
    const bool running = (workerThread != 0);
    // LibreVNA blocks the start while the module is warming up, unless the operator opts in.
    const bool tempOk = tempStable || ui->chkAllowUnstable->isChecked();
    ui->btnRun->setEnabled(!running && !p.isEmpty() && calReady && tempOk);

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
                          .arg(stable ? T("温度稳定", "stable") : T("升温中，建议等待", "warming up, please wait"));
    else text = stable ? T("温度稳定", "stable") : T("升温中，建议等待", "warming up, please wait");
    ui->lblTemp->setText(text);
    ui->lblTemp->setStyleSheet(stable ? "color:#3fb950; font-weight:bold;"
                                      : "color:#d29922; font-weight:bold;");
    updateRunEnabled();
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
        // Drop the stale port information so the mismatch warning cannot be based on old data.
        measuredPorts.clear();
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
    // Which measurement channels exist, and which one is active. A SNA can hold several, each with
    // its own sweep; only the active channel can be calibrated, so it is what the fields describe.
    int nchan = 1;
    int chan = 1;
    if (isSna) {
        QSet<int> chans;
        QString cat = scpi.query(":CALC:PAR:CAT?");
        cat.remove('"');
        foreach (const QString &tokRaw, cat.split(',', QString::SkipEmptyParts)) {
            const QString tok = tokRaw.trimmed().toUpper();
            if (!tok.startsWith("CH")) continue;
            QString digits;
            for (int i = 2; i < tok.size() && tok.at(i).isDigit(); i++)
                digits += tok.at(i);
            if (!digits.isEmpty()) chans.insert(digits.toInt());
        }
        const int act = scpi.query(":SERV:CHAN:ACTIVE?").toInt();
        if (act > 0) { chans.insert(act); chan = act; }
        nchan = qMax(1, chans.size());
    }
    channelCount = nchan;
    activeChannel = chan;
    const QString chp = QString(":SENS%1").arg(chan);

    const int points = scpi.query(chp + ":SWE:POIN?").toInt();
    const int ifbw = (int)scpi.query(chp + ":BAND:RES?").toDouble();
    const int nports = scpi.query("SERV:PORT:COUN?").toInt();

    // Which ports is the instrument actually measuring? Derive it from the trace parameters: an
    // S21 trace means ports 1 and 2 are in use, so defaulting the calibration to that set keeps the
    // run as short as the measurement itself. Read before anything changes PAR1.
    QSet<int> measured;
    {
        const int ntraces = qMax(1, scpi.query(":CALC:PAR:COUN?").toInt());
        for (int i = 1; i <= ntraces && i <= 4; i++) {
            const QString def = scpi.query(QString(":CALC:PAR%1:DEF?").arg(i)).trimmed().toUpper();
            if (def.size() == 3 && def.at(0) == 'S') {
                const int a = def.at(1).digitValue();
                const int b = def.at(2).digitValue();
                if (a > 0) measured.insert(a);
                if (b > 0) measured.insert(b);
            }
        }
    }
    // Ports the instrument currently declares as calibrated are also in use. The Siglent SNA has no
    // such query (the header is rejected), so it is skipped there rather than stalling on a timeout.
    if (!isSna) {
        const QStringList parts = scpi.query(":SENS1:CORR:TYPE1?")
                                  .split(',', QString::SkipEmptyParts);
        for (int i = 1; i < parts.size(); i++) {
            const int p = parts.at(i).toInt();
            if (p > 0) measured.insert(p);
        }
    }

    // Take the transport name before closing: close() resets the mode to "not connected".
    const QString transport = scpi.modeName();
    scpi.close();

    vnaReady = true;
    // The sweep belongs to the instrument: the calibration reads and reuses it as-is, so the point
    // count and IFBW are only reported, never edited here.
    instrumentPoints = points;
    instrumentIfbw = ifbw;
    measuredPorts.clear();
    for (int p = 1; p <= 4; p++)
        if (measured.contains(p)) measuredPorts << p;

    QString model = idn.split(',').value(1);
    if (model.isEmpty()) model = T("未知", "unknown");
    // Show which analyzer is actually connected, rather than a fixed model name.
    setWindowTitle(T("LibreCAL 电子校准 · %1", "LibreCAL Electronic Calibration · %1").arg(model));
    ui->lblVnaInfo->setText(QString("%1%8 · %2 %3 · %4 %5 · IFBW %6 Hz · %7")
                            .arg(model)
                            .arg(nports > 0 ? QString::number(nports) : QString("?"))
                            .arg(T("端口", "ports"))
                            .arg(points > 0 ? QString::number(points) : QString("?"))
                            .arg(T("点", "points"))
                            .arg(ifbw > 0 ? QString::number(ifbw) : QString("?"))
                            .arg(transport)
                            .arg(nchan > 1 ? T(" CH%1/%2", " CH%1 of %2")
                                             .arg(chan).arg(nchan) : QString()));
    ui->lblVnaInfo->setToolTip(T("点数与 IFBW 是仪器当前设置；校准不会修改它们",
                                 "Point count and IFBW are the instrument's current settings; "
                                 "calibration does not modify them"));
    ui->teLog->append(T("已读取仪器设置：%1 点，IFBW %2 Hz，%3 端口（%4）",
                        "Instrument settings read: %1 points, IFBW %2 Hz, %3 ports (%4)")
                      .arg(points).arg(ifbw).arg(nports).arg(transport));

    // Default the port selection to the ports the instrument is already measuring: calibrating only
    // those keeps the run as short as the measurement. Falls back to every port it has.
    //
    // This is applied once automatically, but the "read instrument settings" button re-applies it:
    // when the operator has changed the port setup on the instrument, pressing that button is an
    // explicit request to follow the new state.
    const bool manual = sender() == ui->btnReadVna;
    if ((manual || !portsInitialised) && (nports > 0 || !measured.isEmpty())) {
        instrumentPorts = nports > 0 ? nports : 4;
        portsInitialised = true;

        QVector<int> defaults;
        if (!measured.isEmpty()) {
            for (int p = 1; p <= 4; p++)
                if (measured.contains(p)) defaults << p;
        } else {
            for (int p = 1; p <= instrumentPorts; p++) defaults << p;
        }

        ui->chkPort1->setChecked(defaults.contains(1));
        ui->chkPort2->setChecked(defaults.contains(2));
        ui->chkPort3->setChecked(defaults.contains(3));
        ui->chkPort4->setChecked(defaults.contains(4));
        // Ports the instrument does not have cannot be selected.
        ui->chkPort3->setEnabled(instrumentPorts >= 3);
        ui->chkPort4->setEnabled(instrumentPorts >= 4);

        QStringList names;
        foreach (int p, defaults) names << QString::number(p);
        ui->teLog->append(T("仪器当前测量端口：%1，已设为校准端口",
                            "Instrument is measuring ports: %1; set as calibration ports")
                          .arg(names.isEmpty() ? T("未知", "unknown") : names.join(",")));
    }
    updateRunEnabled();
}

void MainWindow::rebuildSteps()
{
    const QVector<int> ports = selectedPorts();
    QVector<QStringList> steps;
    for (int i = 0; i < ports.size(); i++) {
        foreach (const QString &name, QStringList() << "OPEN" << "SHORT" << "LOAD")
            steps << (QStringList() << QString("P%1 %2").arg(ports[i]).arg(name)
                                    << T("端口 %1 接 %2", "Connect %2 to port %1").arg(ports[i]).arg(name));
    }
    for (int a = 0; a < ports.size(); a++)
        for (int b = a + 1; b < ports.size(); b++)
            steps << (QStringList() << QString("THRU %1-%2").arg(ports[a]).arg(ports[b])
                                    << T("端口 %1↔%2 直通", "Connect port %1 to %2 (through)")
                                       .arg(ports[a]).arg(ports[b]));

    ui->twSteps->setRowCount(steps.size());
    for (int i = 0; i < steps.size(); i++) {
        ui->twSteps->setItem(i, 0, new QTableWidgetItem(QString::number(i + 1)));
        ui->twSteps->setItem(i, 1, new QTableWidgetItem(steps[i][0]));
        ui->twSteps->setItem(i, 2, new QTableWidgetItem(steps[i][1]));
        QTableWidgetItem *st = new QTableWidgetItem(T("待测量", "Pending"));
        st->setForeground(QColor(154, 167, 180));
        ui->twSteps->setItem(i, 3, st);
    }
}

void MainWindow::startCalibration()
{
    if (workerThread) return;
    const QVector<int> ports = selectedPorts();
    if (ports.isEmpty()) {
        QMessageBox::warning(this, T("端口", "Ports"), T("请至少选择一个校准端口。", "Select at least one calibration port."));
        return;
    }
    if (!ui->chkAllowUnstable->isChecked() && !tempStable) {
        QMessageBox::warning(this, "LibreCAL",
                             T("LibreCAL 温度尚未稳定，建议等待稳定后再校准。\n"
                               "若要强制校准，请勾选「温度未稳定也允许校准」。",
                               "LibreCAL temperature is not stable yet; please wait before calibrating.\n"
                               "To calibrate anyway, check \"Allow calibration before temperature stabilizes\"."));
        return;
    }
    // A multi-channel analyzer can only carry one calibration at a time — the one for its active
    // channel. Ask before touching anything, so the operator can switch channels if this is wrong.
    if (channelCount > 1) {
        const QMessageBox::StandardButton answer = QMessageBox::question(
            this, T("多通道仪器", "Multi-channel instrument"),
            T("该仪器有 %1 个测量通道，软件只能校准**当前激活的通道 %2**"
              "（%3 点，IFBW %4 Hz）。\n\n"
              "请确认仪器正显示你要校准的通道，再继续。若不对，请先在仪器上切换通道。",
              "This instrument has %1 measurement channels. Only the **active channel %2** "
              "(requested: %3 points, IFBW %4 Hz) can be calibrated.\n\n"
              "Make sure the instrument is showing the channel you want to calibrate. "
              "Switch it on the instrument first if it is not.")
            .arg(channelCount).arg(activeChannel)
            .arg(instrumentPoints).arg(instrumentIfbw),
            QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Ok) {
            ui->teLog->append(T("已取消：请先在仪器上切换到要校准的通道。",
                                "Cancelled: switch the instrument to the channel you want to calibrate."));
            return;
        }
    }
    rebuildSteps();
    ui->teLog->clear();
    ui->lblResult->setText("");
    ui->lblResult->setStyleSheet("");

    CalWorker::Config cfg;
    cfg.host = ui->edHost->text().trimmed();
    cfg.port = (quint16)ui->spPort->value();
    cfg.siclDevice = ui->edSicl->text().trimmed();
    cfg.vxiDevice = ui->edVxi->text().trimmed();
    cfg.serialPort = ui->cbSerial->currentText();
    cfg.coefficientSet = ui->cbCoefSet->currentText();
    cfg.ports = portListString();
    // Point count and IFBW are not sent: CalWorker reads and reuses the instrument's own sweep.
    cfg.points = instrumentPoints;
    cfg.ifbw = instrumentIfbw;
    cfg.startHz = 300000.0;
    cfg.stopHz = 8500000000.0;
    cfg.verify = ui->chkVerify->isChecked();

    if (cfg.serialPort.isEmpty()) {
        QMessageBox::warning(this, "LibreCAL",
                             T("没有可用的串口，请检查 LibreCAL 是否已插入。",
                               "No serial port available. Check that LibreCAL is connected."));
        return;
    }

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

    ui->btnStop->setEnabled(true);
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
    ui->btnStop->setEnabled(false);
    ui->lblResult->setText(ok ? T("校准完成", "Calibration complete") : T("校准失败", "Calibration failed"));
    ui->lblResult->setStyleSheet(ok ? "color:#3fb950; font-weight:bold; font-size:15px;"
                                    : "color:#f85149; font-weight:bold; font-size:15px;");
    ui->teLog->append((ok ? T("校准完成：", "Calibration complete: ") : T("校准失败：", "Calibration failed: ")) + message);
    if (workerThread) { workerThread->quit(); workerThread = 0; worker = 0; }
    updateRunEnabled();

    if (ok)
        QMessageBox::information(this, T("校准完成", "Calibration complete"), message);
    else
        QMessageBox::critical(this, T("校准失败", "Calibration failed"), message);
}

void MainWindow::onError(const QString &msg)
{
    ui->teLog->append("ERROR: " + msg);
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
