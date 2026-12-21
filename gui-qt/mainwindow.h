#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QVector>
#include <QString>
#include <QLabel>
#include <QWidget>
#include "instrumentreader.h"

namespace Ui { class MainWindow; }
class CalWorker;
class QThread;
class QCloseEvent;
class QTimer;

class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = 0);
    ~MainWindow();
    void setHost(const QString &host);   // pre-fill the instrument address (--host)
    void setTargetChannel(int channel) { targetChannel = channel; } // 0 = all, before reading
    bool hasPlan() const { return vnaReady && !plan.isEmpty(); }
    QString planText() const;            // the detected calibration plan (--dump-plan)
    void setAutoConfirm(bool on);        // skip the dialogs (--run-plan, automated runs)
    static void setHeadless(bool on);    // suppress the startup auto-read (diagnostic modes)
    bool isBusy() const;
    bool runSucceeded() const { return lastRunOk; }

private slots:
    void refreshPorts();
    void readInstrumentSettings();
    void invalidatePlan();
    void readInstrumentSettingsSync();   // blocking variant for the command-line modes
    void onInstrumentRead(const InstrumentReadResult &result);
    void pollLibreCal();
    void rebuildSteps();
    void startCalibration();
    void stopCalibration();
    void onLog(const QString &line);
    void onStepStart(int index);
    void onStepDone(int index, bool ok);
    void onFinished(bool ok, const QString &message);
    void onError(const QString &msg);
    void updateRunEnabled();

protected:
    void closeEvent(QCloseEvent *event);

private:
    void applyUiLanguage();
    void startChannel(int index);        // launch the worker for plan[index]
    QString planSummary() const;
    void showPlan();                     // one coloured row per channel
    void applyReadResult(const InstrumentReadResult &result);
    QVector<QWidget *> planRows;         // rows created by showPlan()

    Ui::MainWindow *ui;
    CalWorker *worker;
    QThread *workerThread;
    QThread *readerThread;               // instrument read running in the background
    InstrumentReader *reader;
    QTimer *tempTimer;
    bool vnaReady;
    bool av3656 = false;
    bool av3629 = false;
    QString expectedIdn;
    bool discardRead = false;
    bool lastRunOk = false;
    bool closePending = false;
    bool stopRequested = false;
    int targetChannel = 0;
    bool calReady;
    bool tempStable;
    QVector<ChannelJob> plan;
    int planIndex;            // which channel is running now
    bool chainRunning;        // a multi-channel run is in progress
    bool autoConfirm;         // suppress dialogs (automated testing)
};

#endif // MAINWINDOW_H
