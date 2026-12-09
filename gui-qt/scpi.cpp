// SCPI transport: SICL-LAN -> VXI-11 -> raw socket (5025).
#include "scpi.h"
#include "vxi11.h"

#include <QTcpSocket>
#include <QHostAddress>

Scpi::Scpi(QObject *parent)
    : QObject(parent), sock(0), vxi(0), m_mode(ModeNone), timeoutMs(8000)
{
}

Scpi::~Scpi()
{
    close();
}

QString Scpi::modeName() const
{
    switch (m_mode) {
    case ModeSicl:   return "SICL-LAN";
    case ModeVxi11:  return "VXI-11";
    case ModeTelnet: return "telnet/5025";
    default:         return "not connected";
    }
}

bool Scpi::connectAuto(const QString &host, const QString &siclDevice,
                       const QString &vxiDevice, quint16 port, int timeout)
{
    timeoutMs = timeout;
    close();

    // 1. SICL-LAN gateway (e.g. "9,17")
    if (!siclDevice.isEmpty()) {
        vxi = new Vxi11Client(this);
        if (vxi->connectToHost(host, siclDevice, timeout)) {
            m_mode = ModeSicl;
            return true;
        }
        delete vxi; vxi = 0;
    }

    // 2. plain VXI-11 ("inst0")
    {
        Vxi11Client *v = new Vxi11Client(this);
        QString dev = vxiDevice.isEmpty() ? QString("inst0") : vxiDevice;
        if (v->connectToHost(host, dev, timeout)) {
            vxi = v;
            m_mode = ModeVxi11;
            return true;
        }
        delete v;
    }

    // 3. raw socket (needs Telnet Server on the instrument)
    sock = new QTcpSocket(this);
    sock->connectToHost(QHostAddress(host), port);
    if (sock->waitForConnected(timeout)) {
        m_mode = ModeTelnet;
        return true;
    }
    delete sock; sock = 0;
    emit error(QString("cannot connect %1 by SICL-LAN, VXI-11 or socket:%2")
               .arg(host).arg(port));
    return false;
}

void Scpi::close()
{
    if (vxi) { vxi->close(); delete vxi; vxi = 0; }
    if (sock) { sock->abort(); delete sock; sock = 0; }
    m_mode = ModeNone;
}

bool Scpi::write(const QString &cmd)
{
    if (m_mode == ModeSicl || m_mode == ModeVxi11) {
        if (!vxi) return false;
        return vxi->write(cmd);
    }
    if (!sock) return false;
    QByteArray line = cmd.toLatin1() + "\n";
    if (sock->write(line) != line.size() || !sock->waitForBytesWritten(timeoutMs)) {
        emit error(QString("write failed: %1").arg(sock->errorString()));
        return false;
    }
    return true;
}

QString Scpi::query(const QString &cmd)
{
    if (m_mode == ModeSicl || m_mode == ModeVxi11) {
        if (!vxi) return QString();
        return vxi->query(cmd);
    }
    if (!write(cmd)) return QString();
    QByteArray buf;
    while (sock->state() == QAbstractSocket::ConnectedState) {
        if (!sock->waitForReadyRead(timeoutMs)) {
            emit error(QString("query '%1' timed out").arg(cmd));
            return QString();
        }
        buf += sock->readAll();
        int idx = buf.indexOf('\n');
        if (idx >= 0)
            return QString::fromLatin1(buf.left(idx)).trimmed();
    }
    return QString();
}
