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

// A SNA answers :SENS<n>:SWE:POIN? only for channels that exist, which is the reliable way to find
// them (PAR:CAT lists only channels that have traces). The probe deliberately uses its own short
// socket connection: a query to a missing channel gets no reply, and letting that time out on the
// VXI-11 session used by the calibration leaves later queries empty.
static QList<int> probeSnaChannels(const QString &host, quint16 port)
{
    QList<int> found;
    QTcpSocket sock;
    sock.connectToHost(host, port);
    if (!sock.waitForConnected(1500))
        return found;
    for (int ch = 1; ch <= 8; ch++) {
        const QByteArray req = QString(":SENS%1:SWE:POIN?\n").arg(ch).toLatin1();
        if (sock.write(req) != req.size() || !sock.waitForBytesWritten(1000))
            break;
        QByteArray line;
        while (!line.contains('\n')) {
            if (!sock.waitForReadyRead(800))
                break;
            line += sock.readAll();
        }
        if (!line.contains('\n')) {
            if (found.isEmpty()) continue;   // channel 1 missing: keep looking, otherwise stop
            break;                           // channels are contiguous
        }
        if (line.trimmed().toInt() > 0)
            found << ch;
        else if (!found.isEmpty())
            break;
    }
    sock.abort();
    return found;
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
        // PAR:CAT only lists channels that have traces, so a second channel without traces would be
        // missed (measured: with CH1 active and no CH2 traces, only CH1 appears). Probe the sense
        // tree on a separate connection instead: an existing channel answers, a missing one stays
        // silent.
        QSet<int> chans;
        foreach (int ch, probeSnaChannels(ui->edHost->text().trimmed(), (quint16)ui->spPort->value()))
            chans.insert(ch);
        activeChan = scpi.query(":SERV:CHAN:ACTIVE?").toInt();
        if (activeChan < 1) activeChan = 1;
        chans.insert(activeChan);
        if (chans.isEmpty()) chans.insert(1);

        // Ports per channel come from that channel's traces ("CH1TR1,S11"); a channel without traces
        // still measures S11.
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
            portsOf[ch];
            if (sp.size() == 3 && sp.at(0) == 'S') {
                const int a = sp.at(1).digitValue();
                const int b = sp.at(2).digitValue();
                if (a > 0 && !portsOf[ch].contains(a)) portsOf[ch] << a;
                if (b > 0 && !portsOf[ch].contains(b)) portsOf[ch] << b;
            }
        }
        foreach (int ch, chans) {
            QVector<int> p = portsOf.value(ch);
            if (p.isEmpty()) p << 1;
            std::sort(p.begin(), p.end());
            chanPorts[ch] = p;
        }
    } else {
        // E5071C family: each channel has its own traces, sweep and calibration. The channels on
        // screen are named by the window layout (:DISP:SPL? -> e.g. "D12_33" means channels 1,2,3);
        // :SERV:CHAN:COUN? is only the capability limit (9 here). Unused channels still answer with
        // a default S11 trace, so the layout is the reliable signal, and per-channel queries must
        // carry the channel number: an un-indexed :CALC: addresses channel 1, not the active one.
        QSet<int> chans;
        const QString spl = scpi.query(":DISP:SPL?").trimmed().toUpper();
        for (int i = 0; i < spl.size(); i++)
            if (spl.at(i).isDigit() && spl.at(i).digitValue() > 0)
                chans.insert(spl.at(i).digitValue());
        const int activeCh = scpi.query(":SERV:CHAN:ACTIVE?").toInt();
        if (activeCh > 0) chans.insert(activeCh);      // never leave the visible one out
        if (chans.isEmpty()) chans.insert(1);

        foreach (int ch, chans) {
            QVector<int> p;
            const int ntraces = qMax(1, scpi.query(QString(":CALC%1:PAR:COUN?").arg(ch)).toInt());
            for (int i = 1; i <= ntraces && i <= 16; i++) {
                const QString def = scpi.query(QString(":CALC%1:PAR%2:DEF?").arg(ch).arg(i))
                                    .trimmed().toUpper();
                if (def.size() == 3 && def.at(0) == 'S') {
                    const int a = def.at(1).digitValue();
                    const int b = def.at(2).digitValue();
                    if (a > 0 && !p.contains(a)) p << a;
                    if (b > 0 && !p.contains(b)) p << b;
                }
            }
            // A port the instrument already declares calibrated is in use too.
            const QStringList parts = scpi.query(QString(":SENS%1:CORR:TYPE1?").arg(ch))
                                      .split(',', QString::SkipEmptyParts);
            for (int i = 1; i < parts.size(); i++) {
                const int q = parts.at(i).toInt();
                if (q > 0 && !p.contains(q)) p << q;
            }
            if (p.isEmpty()) p << 1;
            std::sort(p.begin(), p.end());
            chanPorts[ch] = p;
        }
    }

    const int nports = scpi.query("SERV:PORT:COUN?").toInt();
    instrumentPorts = nports > 0 ? nports : 4;

    // ---- build the plan; each channel keeps its own sweep ----
    plan.clear();
    QStringList desc;
    int base = 0;
    for (QMap<int, QVector<int> >::iterator it = chanPorts.begin(); it != chanPorts.end(); ++it) {
        ChannelJob job;
        job.channel = it.key();
        foreach (int p, it.value())
            if (p >= 1 && p <= instrumentPorts) job.ports << p;
        if (job.ports.isEmpty()) job.ports << 1;
        // Each channel has its own sweep, so the points and bandwidth belong to the channel rather
        // than to the instrument as a whole.
        const QString chp = QString(":SENS%1").arg(job.channel);
        job.points = scpi.query(chp + ":SWE:POIN?").toInt();
        job.ifbw = (int)scpi.query(chp + ":BAND:RES?").toDouble();
        job.startHz = scpi.query(chp + ":FREQ:STAR?").toDouble();
        job.stopHz = scpi.query(chp + ":FREQ:STOP?").toDouble();

        // What can be calibrated on this channel?
        //   reflection readable, and this channel covers every instrument port -> full   (green)
        //   reflection readable, only some ports                               -> 1-port (yellow)
        //   transmission only, or reflection already covered by another channel
        //                                                                      -> thru   (orange)
        const int want = 2 * job.points;
        const int n11 = scpi.query(chp + ":DATA:CORR? S11").count(',') + 1;
        const int n21 = scpi.query(chp + ":DATA:CORR? S21").count(',') + 1;
        const bool haveReflection = (job.points > 0 && n11 == want);
        const bool haveTransmission = (job.points > 0 && n21 == want);
        const bool canThru = haveTransmission && instrumentPorts >= 2;

        // Each channel is judged on its own measurements only -- never on what another channel
        // happens to cover.
        if (!isSna) {
            // An ENA channel sweeps every S-parameter of the ports its traces name, so the most it
            // can be calibrated for is a full SOLT over exactly those ports (single-port if only
            // one port is involved).
            job.level = (job.ports.size() >= 2) ? 2 : 1;
        } else if (haveReflection && canThru && job.ports.size() == 1) {
            job.level = 3;                    // reflection + transmission, the most available here
        } else if (haveReflection) {
            job.level = (job.ports.size() >= instrumentPorts) ? 2 : 1;
        } else if (canThru) {
            job.ports = QVector<int>() << 1 << 2;
            job.level = 0;
        } else {
            job.level = 1;                    // nothing usable; the run reports the details
        }

        job.stepBase = base;
        base += job.ports.size() * 3;                 // OPEN / SHORT / LOAD per port
        for (int a = 0; a < job.ports.size(); a++)
            for (int b = a + 1; b < job.ports.size(); b++)
                base += 1;                            // one through per pair
        if (job.level == 3)
            base += 1;                                // the enhanced-response through

        plan << job;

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
    }

    showPlan();

    const QString transport = scpi.modeName();
    scpi.close();

    vnaReady = true;
    QString model = idn.split(',').value(1);
    if (model.isEmpty()) model = T("未知", "unknown");
    setWindowTitle(T("LibreCAL 电子校准 · %1", "LibreCAL Electronic Calibration · %1").arg(model));
    // The sweep is per channel, so it is shown next to each channel instead of here.
    ui->lblVnaInfo->setText(QString("%1 · %2 %3 · %4 · %5")
                            .arg(model)
                            .arg(nports > 0 ? QString::number(nports) : QString("?"))
                            .arg(T("端口", "ports"))
                            .arg(transport)
                            .arg(T("%1 个通道", "%1 channel(s)").arg(plan.size())));
    ui->lblVnaInfo->setToolTip(T("点数与 IFBW 属于每个通道，显示在下方「校准项目」里",
                                 "Point count and IFBW belong to each channel; they are shown "
                                 "under \"Calibration items\""));

    onLog(T("已读取仪器设置：%1 个通道，%2 个校准项目",
            "Instrument settings read: %1 channel(s), %2 calibration item(s)")
          .arg(plan.size()).arg(base));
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
    {
        QSettings s;
        s.setValue("vna/host", ui->edHost->text().trimmed());
    }
    stopCalibration();
    event->accept();
}
