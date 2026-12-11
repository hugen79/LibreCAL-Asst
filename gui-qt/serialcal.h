#ifndef SERIALCAL_H
#define SERIALCAL_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

class QSerialPort;

class SerialCal : public QObject
{
    Q_OBJECT
public:
    explicit SerialCal(QObject *parent = 0);
    ~SerialCal();
    static QStringList ports();
    bool open(const QString &name);
    void close();
    QString command(const QString &cmd, int timeoutMs = 4000);
    void setPort(int p, const QString &standard, int dest = 0);
    // Current standard on a port: OPEN / SHORT / LOAD / NONE, or "THROUGH <n>".
    QString getPort(int p);
    // Snapshot of all four port states, and putting them back.
    QStringList portStates();
    void restorePortStates(const QStringList &states);
    QString identify();
    void release();
    // Temperature in degrees Celsius, or -1 when the module does not answer.
    double temperature();
    // :TEMPerature:STABLE? — false while the module is still warming up.
    bool temperatureStable();
    static QString coefficientName(const QString &standard, int p1, int p2);
    // rows: [freq_Hz, re1, im1, re2, im2, ...]
    QVector<QVector<double> > coefficients(const QString &set, const QString &param);

signals:
    void error(const QString &msg);

private:
    QByteArray readLineBytes(int timeoutMs, QByteArray &carry);
    QSerialPort *port;
    QByteArray carry;      // bytes read past the current line, kept for the next read
};

#endif // SERIALCAL_H
