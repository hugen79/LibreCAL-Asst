// Sun RPC over TCP (RFC 1057, record-marking RFC 5531) + VXI-11 core client.
// Implements just the four calls the E5071C needs through a SICL-LAN gateway:
//   portmapper GETPORT -> CREATE_LINK -> DEVICE_WRITE -> DEVICE_READ
// No external dependencies; works with Qt 5.5 and XP.
#include "vxi11.h"

#include <QTcpSocket>
#include <QUdpSocket>
#include <QHostAddress>
#include <QDataStream>
#include <QtEndian>

// ---------- XDR helpers ----------
static void putU32(QByteArray &b, quint32 v)
{
    quint32 x = qToBigEndian(v);
    b.append(reinterpret_cast<const char*>(&x), 4);
}

static void putInt(QByteArray &b, qint32 v) { putU32(b, (quint32)v); }

static void putOpaque(QByteArray &b, const QByteArray &data)
{
    putU32(b, (quint32)data.size());
    b.append(data);
    int pad = (4 - data.size() % 4) % 4;
    b.append(QByteArray(pad, '\0'));
}

static void putString(QByteArray &b, const QByteArray &s) { putOpaque(b, s); }

struct Reader {
    // Held by value: callers reassign the source QByteArray after reading the header, and a
    // reference would dangle (Qt's implicit sharing makes this silent and hard to spot).
    QByteArray b;
    int p;
    Reader(const QByteArray &data) : b(data), p(0) {}
    quint32 u32() {
        if (p + 4 > b.size()) return 0;
        quint32 v = qFromBigEndian<quint32>((const uchar*)b.constData() + p);
        p += 4; return v;
    }
    qint32 i32() { return (qint32)u32(); }
    QByteArray opaque() {
        quint32 n = u32();
        if (p + (int)n > b.size()) return QByteArray();
        QByteArray v = b.mid(p, n); p += n + ((4 - n % 4) % 4); return v;
    }
};

// ---------- RPC call ----------
static bool rpcCall(QTcpSocket *sock, quint32 xid, quint32 prog, quint32 vers, quint32 proc,
                    const QByteArray &args, QByteArray &reply, int timeoutMs)
{
    // RPC call header: xid, CALL(0), RPCVERS(2), prog, vers, proc, AUTH_NULL cred, AUTH_NULL verf
    QByteArray req;
    putU32(req, xid);
    putU32(req, 0);
    putU32(req, 2);
    putU32(req, prog);
    putU32(req, vers);
    putU32(req, proc);
    putU32(req, 0); putU32(req, 0);   // credential flavor=0, length=0
    putU32(req, 0); putU32(req, 0);   // verifier flavor=0, length=0
    req.append(args);

    // record marking: last fragment flag (0x80000000) | length
    QByteArray frame;
    putU32(frame, 0x80000000u | (quint32)req.size());
    frame.append(req);
    if (sock->write(frame) != frame.size() || !sock->waitForBytesWritten(timeoutMs))
        return false;

    // Read the record. Fragments are length-prefixed; the top bit of the marker means "last".
    // A single readAll() often returns more than one fragment, so everything that arrives is
    // buffered and consumed fragment by fragment.
    QByteArray rx;
    QByteArray body;
    for (int guard = 0; guard < 4096; guard++) {
        while (rx.size() < 4) {
            if (!sock->waitForReadyRead(timeoutMs)) return false;
            rx.append(sock->readAll());
        }
        const quint32 marker = qFromBigEndian<quint32>((const uchar*)rx.constData());
        const int frag = (int)(marker & 0x7fffffffu);
        while (rx.size() < 4 + frag) {
            if (!sock->waitForReadyRead(timeoutMs)) return false;
            rx.append(sock->readAll());
        }
        body += rx.mid(4, frag);
        rx.remove(0, 4 + frag);
        if (marker & 0x80000000u)
            break;
    }
    reply = body;
    if (qEnvironmentVariableIsSet("VXI11_DEBUG"))
        qWarning("rpcCall proc=%u body=%d leftover=%d", proc, body.size(), rx.size());

    // reply header (24 bytes): xid, REPLY(1), ACCEPTED(0),
    // verifier AUTH_NULL (flavor=0, length=0), ACCEPT_SUCCESS(0)
    Reader r(reply);
    if (r.u32() != xid) return false;
    if (r.u32() != 1) return false;   // not REPLY
    if (r.u32() != 0) return false;   // not ACCEPTED
    r.u32(); r.u32();                 // verifier flavor + length (AUTH_NULL = 0,0)
    if (r.u32() != 0) return false;   // not SUCCESS
    // procedure-specific payload begins at byte 24
    reply = reply.mid(r.p);
    return true;
}

// ---------- Vxi11Client ----------
Vxi11Client::Vxi11Client(QObject *parent)
    : QObject(parent), sock(new QTcpSocket(this)), link(0), xid(1), timeoutMs(8000)
{
}

bool Vxi11Client::connectToHost(const QString &host, const QString &device, int timeout)
{
    timeoutMs = timeout;
    sock->abort();

    // Query the portmapper over UDP. This instrument answers TCP GETPORT with port 0 but
    // returns the real VXI-11 core port over UDP, so UDP must be used here.
    QByteArray args;
    putU32(args, 0x0607AF); putU32(args, 1); putU32(args, 6); putU32(args, 0);
    QByteArray call;
    putU32(call, nextXid()); putU32(call, 0); putU32(call, 2);
    putU32(call, 100000); putU32(call, 2); putU32(call, 3);
    putU32(call, 0); putU32(call, 0); putU32(call, 0); putU32(call, 0);
    call.append(args);

    QUdpSocket udp;
    udp.writeDatagram(call, QHostAddress(host), 111);
    if (!udp.waitForReadyRead(timeoutMs)) {
        emit error("GETPORT (UDP) timed out");
        return false;
    }
    QByteArray dgram(65535, Qt::Uninitialized);
    qint64 n = udp.readDatagram(dgram.data(), dgram.size());
    dgram.resize(n > 0 ? (int)n : 0);
    // RPC reply header: xid, REPLY(1), ACCEPTED(0), verifier(flavor,len), ACCEPT_SUCCESS(0), then port
    Reader rr(dgram);
    rr.u32(); rr.u32(); rr.u32();   // xid, mtype, reply_stat
    rr.u32(); rr.u32();             // verifier flavor + length (AUTH_NULL)
    rr.u32();                       // accept_stat
    quint32 port = rr.u32();
    if (!port) { emit error("VXI-11 core program not registered (port 0)"); return false; }

    sock->connectToHost(QHostAddress(host), port);
    if (!sock->waitForConnected(timeoutMs)) {
        emit error(QString("connect VXI-11 core port %1: %2").arg(port).arg(sock->errorString()));
        return false;
    }

    // CREATE_LINK(client id, lock_device=0, lock_timeout, device name)
    QByteArray rep;
    QByteArray cl;
    putU32(cl, 0x12345678); putU32(cl, 0); putU32(cl, timeoutMs);
    putString(cl, device.toLatin1());
    if (!rpcCall(sock, nextXid(), 0x0607AF, 1, 10, cl, rep, timeoutMs)) {
        emit error("CREATE_LINK RPC failed");
        return false;
    }
    Reader cr(rep);
    qint32 err = cr.i32();
    if (err != 0) { emit error(QString("CREATE_LINK error %1").arg(err)); return false; }
    link = cr.i32();
    return true;
}

void Vxi11Client::close()
{
    if (link && sock->state() == QAbstractSocket::ConnectedState) {
        QByteArray a; putU32(a, link);
        QByteArray rep; rpcCall(sock, nextXid(), 0x0607AF, 1, 23, a, rep, 2000);
    }
    link = 0;
    sock->abort();
}

quint32 Vxi11Client::nextXid()
{
    return xid++;
}

bool Vxi11Client::write(const QString &cmd)
{
    if (!link) return false;
    QByteArray data = cmd.toLatin1() + "\n";
    QByteArray a;
    putU32(a, link);
    putU32(a, (quint32)timeoutMs);  // io_timeout
    putU32(a, (quint32)timeoutMs);  // lock_timeout
    putU32(a, 8);                    // OP_FLAG_END
    putOpaque(a, data);
    QByteArray rep;
    if (!rpcCall(sock, nextXid(), 0x0607AF, 1, 11, a, rep, timeoutMs)) {
        emit error("DEVICE_WRITE RPC failed"); return false;
    }
    Reader r(rep);
    qint32 err = r.i32();
    if (err != 0) { emit error(QString("DEVICE_WRITE error %1").arg(err)); return false; }
    return true;
}

QString Vxi11Client::query(const QString &cmd)
{
    if (!write(cmd)) return QString();

    // A single DEVICE_READ may return only part of the answer (the instrument caps each transfer),
    // so keep reading until the RX_END / RX_CHR reason bit says the terminator was reached.
    QByteArray all;
    for (int guard = 0; guard < 64; guard++) {
        QByteArray a;
        putU32(a, link);
        putU32(a, 65536);                // request_size
        putU32(a, (quint32)timeoutMs);   // io_timeout
        putU32(a, (quint32)timeoutMs);   // lock_timeout
        putU32(a, 128 | 8);              // TERMCHAR_SET | END
        putU32(a, 0x0A);                 // term_char = LF
        QByteArray rep;
        if (!rpcCall(sock, nextXid(), 0x0607AF, 1, 12, a, rep, timeoutMs)) {
            emit error("DEVICE_READ RPC failed");
            return QString();
        }
        Reader r(rep);
        qint32 err = r.i32();
        if (err != 0) { emit error(QString("DEVICE_READ error %1").arg(err)); return QString(); }
        const quint32 reason = (quint32)r.i32();
        QByteArray chunk = r.opaque();
        if (qEnvironmentVariableIsSet("VXI11_DEBUG"))
            qWarning("read: err=%d reason=%u payload=%d reply=%d p=%d head=%s",
                     err, reason, chunk.size(), rep.size(), r.p,
                     rep.mid(0, 24).toHex().constData());
        all += chunk;
        if (reason & (2 | 4))            // RX_CHR (term char seen) or RX_END
            break;
    }
    return QString::fromLatin1(all).trimmed();
}
