#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QVector>
#include <QString>
#include <QLabel>
#include <QWidget>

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
    QString planText() const;            // the detected calibration plan (--dump-plan)
    void setAutoConfirm(bool on);        // skip the dialogs (--run-plan, automated runs)
    static void setHeadless(bool on);    // suppress the startup auto-read (diagnostic modes)
    bool isBusy() const;

private slots:
    void refreshPorts();
    void readInstrumentSettings();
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
    // One entry per channel that will be calibrated, in the order they run.
    struct ChannelJob {
        int channel;
        QVector<int> ports;
        int stepBase;        // first row of this channel in the steps table
        int points;          // this channel's own sweep
        int ifbw;
        double startHz;
        double stopHz;
        int level;           // 2 = full, 1 = single port, 0 = response (thru) only
        bool both;           // this channel can measure reflection and transmission
        int reflectionLevel; // level to use when reflection is chosen
        int thruLevel;       // level to use when transmission is chosen
    };

    void applyUiLanguage();
    void startChannel(int index);        // launch the worker for plan[index]
    QString planSummary() const;
    void showPlan();                     // one coloured row per channel
    void onPlanChoiceChanged(int row);   // the operator switched this channel's calibration type
    QVector<QWidget *> planRows;         // rows created by showPlan()

    Ui::MainWindow *ui;
    CalWorker *worker;
    QThread *workerThread;
    QTimer *tempTimer;
    bool vnaReady;
    bool calReady;
    bool tempStable;
    int instrumentPorts;      // how many ports the instrument reports
    int instrumentPoints;     // point count reported by the instrument (read-only)
    int instrumentIfbw;       // IFBW reported by the instrument (read-only)
    QVector<ChannelJob> plan;
    int planIndex;            // which channel is running now
    bool chainRunning;        // a multi-channel run is in progress
    bool autoConfirm;         // suppress dialogs (automated testing)
};

#endif // MAINWINDOW_H
