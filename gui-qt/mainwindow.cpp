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
#include <QAbstractSpinBox>

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent), ui(new Ui::MainWindow), worker(0), workerThread(0),
      tempTimer(0), vnaReady(false), calReady(false), tempStable(false),
      instrumentPorts(0), portsInitialised(false)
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
        ui->lblVnaInfo->setText("");
        vnaReady = false;
        updateRunEnabled();
        return;
    }
    const QString idn = scpi.query("*IDN?");
    const int points = scpi.query(":SENS:SWE:POIN?").toInt();
    const int ifbw = (int)scpi.query(":SENS:BAND:RES?").toDouble();
    const int nports = scpi.query("SERV:PORT:COUN?").toInt();
    // Take the transport name before closing: close() resets the mode to "not connected".
    const QString transport = scpi.modeName();
    scpi.close();

    vnaReady = true;
    if (points > 0) ui->spPoints->setValue(points);
    if (ifbw > 0) ui->spIfbw->setValue(ifbw);
    // The sweep belongs to the instrument: point count and IFBW are display-only. The calibration
    // uses them as-is so the coefficient arrays stay point-for-point and are never interpolated.
    ui->spPoints->setReadOnly(true);
    ui->spIfbw->setReadOnly(true);
    ui->spPoints->setButtonSymbols(QAbstractSpinBox::NoButtons);
    ui->spIfbw->setButtonSymbols(QAbstractSpinBox::NoButtons);
    ui->spPoints->setToolTip("仪器当前点数（只读）；校准不会修改仪器扫描设置");
    ui->spIfbw->setToolTip("仪器当前 IFBW（只读）；校准不会修改仪器扫描设置");

    QString model = idn.split(',').value(1);
    ui->lblVnaInfo->setText(QString("%1 · %2 端口 · %3")
                            .arg(model.isEmpty() ? QString("未知") : model)
                            .arg(nports > 0 ? QString::number(nports) : QString("?"))
                            .arg(transport));
    ui->teLog->append(QString("已读取仪器设置：%1 点，IFBW %2 Hz，%3 端口（%4）")
                      .arg(points).arg(ifbw).arg(nports).arg(transport));

    // Default the port selection to every port the instrument actually has.
    if (nports > 0 && !portsInitialised) {
        instrumentPorts = nports;
        portsInitialised = true;
        ui->chkPort1->setChecked(nports >= 1);
        ui->chkPort2->setChecked(nports >= 2);
        ui->chkPort3->setChecked(nports >= 3);
        ui->chkPort4->setChecked(nports >= 4);
        // ports beyond the instrument's count are not usable
        ui->chkPort3->setEnabled(nports >= 3);
        ui->chkPort4->setEnabled(nports >= 4);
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
    cfg.points = ui->spPoints->value();
    cfg.ifbw = ui->spIfbw->value();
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
