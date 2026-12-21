#ifndef INSTRUMENTREADER_H
#define INSTRUMENTREADER_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QMetaType>

// One entry per channel that will be calibrated, in the order they run.
struct ChannelJob {
    int channel;
    QVector<int> ports;
    int stepBase;        // first row of this channel in the steps table
    int points;          // this channel's own sweep
    int ifbw;
    double startHz;
    double stopHz;
    int level;           // 3 = reflection+transmission, 2 = full SOLT, 1 = single port, 0 = thru
    QStringList missing; // AV3656B measurements to supply temporarily for this job
    QString blockedReason; // non-empty prevents starting a batch before any channel is changed
    bool needsInit = false; // AV3656B NONE/NONE: worker may load a seed before calibrating
};

struct InstrumentReadConfig {
    QString host, siclDevice, vxiDevice;
    quint16 port;
};

struct InstrumentReadResult {
    bool ok = false;
    bool av3656 = false;  // only set for a verified AV3656B on the dedicated socket
    bool av3629 = false;
    QString host;
    QString error;       // transport failure text when !ok
    QString idn;
    QString model;
    QString transport;
    QString restoredSeed;   // AV3656B complete-state seed loaded before building the plan
    int portCount = 0;
    QVector<ChannelJob> plan;
};

// Reads an instrument's channels, sweeps and calibration plan. This can block for the connection
// timeout (a wrong address is tried over three transports), so the GUI runs it on a worker thread
// instead of freezing the window while it waits.
class InstrumentReader : public QObject
{
    Q_OBJECT
public:
    explicit InstrumentReader(const InstrumentReadConfig &cfg, QObject *parent = 0);
    static InstrumentReadResult read(const InstrumentReadConfig &cfg);
    static ChannelJob inspect3629(class Scpi &scpi);
    InstrumentReadConfig cfg;
public slots:
    void run();
signals:
    void done(const InstrumentReadResult &result);
};

Q_DECLARE_METATYPE(InstrumentReadResult)

#endif // INSTRUMENTREADER_H
