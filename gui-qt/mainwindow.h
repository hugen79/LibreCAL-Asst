#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QVector>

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

private slots:
    void refreshPorts();
    void readInstrumentSettings();
    void pollLibreCal();
    void onPortSelectionChanged();
    void onAllowUnstableToggled(bool);
    void rebuildSteps();
    void startCalibration();
    void stopCalibration();
    void onLog(const QString &line);
    void onStepStart(int index);
    void onStepDone(int index, bool ok);
    void onFinished(bool ok, const QString &message);
    void onError(const QString &msg);

protected:
    void closeEvent(QCloseEvent *event);

private:
    QVector<int> selectedPorts() const;
    QString portListString() const;
    void updateRunEnabled();
    void applyUiLanguage();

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
    QVector<int> measuredPorts;   // ports the instrument was actually measuring when last read
    int channelCount;         // measurement channels the instrument has (1 unless it is a multi-channel SNA)
    int activeChannel;        // channel that will be calibrated
    bool portsInitialised;    // the checkbox default was applied from the instrument
};

#endif // MAINWINDOW_H
