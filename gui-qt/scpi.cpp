// SCPI transport: SICL-LAN -> VXI-11 -> raw socket (5025).
#include "scpi.h"
#include "vxi11.h"

#include <QTcpSocket>
#include <QHostAddress>
#include <QStringList>
#include <QTextCodec>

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
    case ModeTelnet: return QString("TCP/%1").arg(sock->peerPort());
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

    // 3. raw socket (needs Telnet Server on the ENA)
    if (connectSocket(host, port, timeout)) return true;
    emit error(QString("cannot connect %1 by SICL-LAN, VXI-11 or socket:%2")
               .arg(host).arg(port));
    return false;
}

bool Scpi::isAv3629A(const QString &idn)
{
    const QStringList f = idn.split(',');
    return f.size() == 4 && f[0].trimmed() == "CETC41" && f[1].trimmed() == "AV3629A"
        && !f[2].trimmed().isEmpty() && f[3].trimmed() == "1.2.5";
}

bool Scpi::isAv3656B(const QString &idn)
{
    const QStringList fields = idn.split(',');
    return fields.size() == 4 && fields[0].trimmed() == "CETC41"
        && fields[1].trimmed() == "AV3656B" && !fields[2].trimmed().isEmpty()
        && fields[3].trimmed() == "1.3.0";
}

bool Scpi::connectSocket(const QString &host, quint16 port, int timeout)
{
    close();
    timeoutMs = timeout;
    sock = new QTcpSocket(this);
    sock->connectToHost(QHostAddress(host), port);
    if (sock->waitForConnected(timeout)) {
        m_mode = ModeTelnet;
        return true;
    }
    const QString reason = sock->errorString();
    close();
    emit error(QString("cannot connect to %1:%2: %3").arg(host).arg(port).arg(reason));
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
    if (sock->peerPort() == 1024 && cmd.startsWith("MMEM:CAT? \"")) {
        QTextCodec *codec = QTextCodec::codecForName("GBK");
        if (!codec || !codec->canEncode(cmd)) return false;
        line = codec->fromUnicode(cmd) + "\n";
    }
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
        if (idx >= 0) {
            // CETC41 sends GBK error text, including punctuation in English mode.
            if (sock->peerPort() == 1024) {
                if (QTextCodec *gbk = QTextCodec::codecForName("GBK"))
                    return gbk->toUnicode(buf.constData(), idx).trimmed();
            }
            return QString::fromLatin1(buf.left(idx)).trimmed();
        }
    }
    return QString();
}
