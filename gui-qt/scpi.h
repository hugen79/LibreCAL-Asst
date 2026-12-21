#ifndef SCPI_H
#define SCPI_H

#include <QObject>
#include <QString>

class QTcpSocket;
class Vxi11Client;

// SCPI transport with three modes, tried in order by connectAuto():
//   1. SICL-LAN gateway   (VXI-11, device name like "9,17")
//   2. plain VXI-11       (device name "inst0")
//   3. raw TCP socket     (port 5025, needs Telnet Server on the instrument)
class Scpi : public QObject
{
    Q_OBJECT
public:
    enum Mode { ModeNone = 0, ModeSicl = 1, ModeVxi11 = 2, ModeTelnet = 3 };

    explicit Scpi(QObject *parent = 0);
    ~Scpi();

    // Tries SICL-LAN, then VXI-11, then the raw socket; returns on the first that opens.
    bool connectAuto(const QString &host, const QString &siclDevice,
                     const QString &vxiDevice, quint16 port, int timeout = 8000);
    bool connectSocket(const QString &host, quint16 port, int timeout);
    static bool isAv3656B(const QString &idn);
    static bool isAv3629A(const QString &idn);
    void close();
    bool write(const QString &cmd);
    QString query(const QString &cmd);

    Mode mode() const { return m_mode; }
    QString modeName() const;

signals:
    void error(const QString &msg);

private:
    QTcpSocket *sock;
    Vxi11Client *vxi;
    Mode m_mode;
    int timeoutMs;
};

#endif // SCPI_H
