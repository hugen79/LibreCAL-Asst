#ifndef CALWORKER_H
#define CALWORKER_H

#include <QObject>
#include <QString>
#include <vector>
#include <complex>
#include <atomic>

typedef std::complex<double> Complex;

// Runs one calibration session in its own thread.
class CalWorker : public QObject
{
    Q_OBJECT
public:
    struct Config {
        QString host;
        quint16 port;
        QString siclDevice;   // e.g. "9,17"; empty to skip SICL-LAN
        QString vxiDevice;    // e.g. "inst0"
        QString serialPort;   // LibreCAL COM port
        QString coefficientSet; // e.g. FACTORY
        QString ports;        // "1,2,3,4"
        int points;
        int ifbw;
        double startHz, stopHz;
        bool verify;          // measure the standards again to prove the calibration works
        int channel;          // measurement channel to calibrate; 0 = the instrument's active one
        int level;            // 0 = response (thru) calibration, otherwise the reflection path
        int stepOffset;       // where this channel's steps start in the GUI table
        bool av3656 = false;  // exact CETC41 AV3656B 1.3.0; separate socket protocol
        bool av3629 = false;
        QString expectedIdn;
        bool savePreferredSeed = false; // this is the final channel of the AV3656B chain
    };

    explicit CalWorker(const Config &cfg, QObject *parent = 0);

public slots:
    void run();
    void stop();

signals:
    void log(const QString &line);
    void stepStart(int index);
    void stepDone(int index, bool ok);
    void finished(bool ok, const QString &message);
    void error(const QString &msg);

private:
    Config cfg;
    std::atomic<bool> stopped;
    void runAv3656();
    void runAv3629();
    bool checkStop();
};

#endif // CALWORKER_H
