#ifndef VXI11_H
#define VXI11_H

#include <QObject>
#include <QString>

class QTcpSocket;

// Minimal VXI-11 core client with an on-TCP portmapper lookup.
class Vxi11Client : public QObject
{
    Q_OBJECT
public:
    explicit Vxi11Client(QObject *parent = 0);
    // `device` is the SICL-LAN gateway name, e.g. "9,17" (server,instrument).
    bool connectToHost(const QString &host, const QString &device, int timeout = 8000);
    void close();
    bool write(const QString &cmd);
    QString query(const QString &cmd);

signals:
    void error(const QString &msg);

private:
    quint32 nextXid();
    QTcpSocket *sock;
    quint32 link;
    quint32 xid;
    int timeoutMs;
};

#endif // VXI11_H
