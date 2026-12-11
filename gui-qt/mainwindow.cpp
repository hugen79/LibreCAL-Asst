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
#include <algorithm>

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent), ui(new Ui::MainWindow), worker(0), workerThread(0),
      tempTimer(0), vnaReady(false), calReady(false), tempStable(false),
      instrumentPorts(0), instrumentPoints(0), instrumentIfbw(0), portsInitialised(false)
{
    ui->setupUi(this);
    refreshPorts();

    ui->twSteps->setColumnCount(4);
    ui->twSteps->setHorizontalHeaderLabels(QStringList() << "#" << "标准件" << "连接" << "状态");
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
    if (p.isEmpty()) mode = "未选择端口";
    else if (p.size() == 1) mode = QString("单端口校准（仅端口 %1）").arg(p.first());
    else mode = QString("%1 端口校准").arg(p.size());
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
        ui->teLog->append(QString("端口检查：仪器=%1 选中=%2 %3")
                          .arg(a.join(","), b.isEmpty() ? QString("无") : b.join(","))
                          .arg(differs ? QString("→ 将改变仪器端口状态") : QString("→ 一致")));
    }
    if (differs) {
        QStringList a, b;
        foreach (int x, measuredPorts) a << QString::number(x);
        foreach (int x, p) b << QString::number(x);
        ui->lblPortWarn->setText(QString("⚠ 与仪器当前端口 %1 不一致：校准后会改变仪器端口状态")
                                 .arg(a.join(",")));
        ui->lblPortWarn->setToolTip(
            QString("仪器正在测量端口 %1，本次勾选的是 %2。\n"
                    "校准完成后仪器会显示本次校准的端口，无法自动还原为 %1"
                    "（收窄校准类型会清除多余的系数数组）。")
            .arg(a.join(","), b.isEmpty() ? QString("无") : b.join(",")));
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

    if (!calReady) ui->lblTemp->setText("LibreCAL 未检测到");
    else if (tempStable) ui->lblTemp->setText("LibreCAL 温度稳定");
    else ui->lblTemp->setText("LibreCAL 升温中，建议等待");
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
                          .arg(stable ? QString("温度稳定") : QString("升温中，建议等待"));
    else text = stable ? QString("温度稳定") : QString("升温中，建议等待");
    ui->lblTemp->setText(text);
    ui->lblTemp->setStyleSheet(stable ? "color:#3fb950; font-weight:bold;"
                                      : "color:#d29922; font-weight:bold;");
    updateRunEnabled();
}

void MainWindow::readInstrumentSettings()
{
    ui->lblVnaInfo->setText("正在读取…");
    QApplication::processEvents();

    Scpi scpi;
    if (!scpi.connectAuto(ui->edHost->text().trimmed(), ui->edSicl->text().trimmed(),
                          ui->edVxi->text().trimmed(), (quint16)ui->spPort->value(), 8000)) {
        ui->lblVnaInfo->setText("连接失败");
        vnaReady = false;
        // Drop the stale port information so the mismatch warning cannot be based on old data.
        measuredPorts.clear();
        updateRunEnabled();
        return;
    }
    const QString idn = scpi.query("*IDN?");
    const int points = scpi.query(":SENS:SWE:POIN?").toInt();
    const int ifbw = (int)scpi.query(":SENS:BAND:RES?").toDouble();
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
    // Ports the instrument currently declares as calibrated are also in use.
    {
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
    ui->lblVnaInfo->setText(QString("%1 · %2 端口 · %3 点 · IFBW %4 Hz · %5")
                            .arg(model.isEmpty() ? QString("未知") : model)
                            .arg(nports > 0 ? QString::number(nports) : QString("?"))
                            .arg(points > 0 ? QString::number(points) : QString("?"))
                            .arg(ifbw > 0 ? QString::number(ifbw) : QString("?"))
                            .arg(transport));
    ui->lblVnaInfo->setToolTip("点数与 IFBW 是仪器当前设置；校准不会修改它们");
    ui->teLog->append(QString("已读取仪器设置：%1 点，IFBW %2 Hz，%3 端口（%4）")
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
        ui->teLog->append(QString("仪器当前测量端口：%1，已设为校准端口")
                          .arg(names.isEmpty() ? QString("未知") : names.join(",")));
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
                                    << QString("端口 %1 接 %2").arg(ports[i]).arg(name));
    }
    for (int a = 0; a < ports.size(); a++)
        for (int b = a + 1; b < ports.size(); b++)
            steps << (QStringList() << QString("THRU %1-%2").arg(ports[a]).arg(ports[b])
                                    << QString("端口 %1↔%2 直通").arg(ports[a]).arg(ports[b]));

    ui->twSteps->setRowCount(steps.size());
    for (int i = 0; i < steps.size(); i++) {
        ui->twSteps->setItem(i, 0, new QTableWidgetItem(QString::number(i + 1)));
        ui->twSteps->setItem(i, 1, new QTableWidgetItem(steps[i][0]));
        ui->twSteps->setItem(i, 2, new QTableWidgetItem(steps[i][1]));
        QTableWidgetItem *st = new QTableWidgetItem("待测量");
        st->setForeground(QColor(154, 167, 180));
        ui->twSteps->setItem(i, 3, st);
    }
}

void MainWindow::startCalibration()
{
    if (workerThread) return;
    const QVector<int> ports = selectedPorts();
    if (ports.isEmpty()) {
        QMessageBox::warning(this, "端口", "请至少选择一个校准端口。");
        return;
    }
    if (!ui->chkAllowUnstable->isChecked() && !tempStable) {
        QMessageBox::warning(this, "LibreCAL",
                             "LibreCAL 温度尚未稳定，建议等待稳定后再校准。\n"
                             "若要强制校准，请勾选「温度未稳定也允许校准」。");
        return;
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

    if (cfg.serialPort.isEmpty()) {
        QMessageBox::warning(this, "LibreCAL", "没有可用的串口，请检查 LibreCAL 是否已插入。");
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
            it->setText("测量中…");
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
            it->setText(ok ? "已测量" : "失败");
            it->setForeground(ok ? QColor(63, 185, 80) : QColor(248, 81, 73));
        }
    }
}

void MainWindow::onFinished(bool ok, const QString &message)
{
    ui->btnStop->setEnabled(false);
    ui->lblResult->setText(ok ? "校准完成" : "校准失败");
    ui->lblResult->setStyleSheet(ok ? "color:#3fb950; font-weight:bold; font-size:15px;"
                                    : "color:#f85149; font-weight:bold; font-size:15px;");
    ui->teLog->append(ok ? "校准完成：" + message : "校准失败：" + message);
    if (workerThread) { workerThread->quit(); workerThread = 0; worker = 0; }
    updateRunEnabled();

    if (ok)
        QMessageBox::information(this, "校准完成", message);
    else
        QMessageBox::critical(this, "校准失败", message);
}

void MainWindow::onError(const QString &msg)
{
    ui->teLog->append("ERROR: " + msg);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    stopCalibration();
    event->accept();
}
