// LibreCAL serial driver, following ZeenkoVNA's librecal.cpp: DTR/RTS assert, CRLF commands,
// echo skipping, multi-line coefficient streams terminated by END.
#include "serialcal.h"

#include <QSerialPort>
#include <QSerialPortInfo>
#include <QThread>
#include <QRegularExpression>

SerialCal::SerialCal(QObject *parent) : QObject(parent), port(0)
{
}

SerialCal::~SerialCal()
{
    close();
}

QStringList SerialCal::ports()
{
    QStringList out;
    foreach (const QSerialPortInfo &info, QSerialPortInfo::availablePorts()) {
        if (info.vendorIdentifier() == 0x1209 && info.productIdentifier() == 0x4122)
            out << info.portName();
    }
    out.sort();
    return out;
}

bool SerialCal::open(const QString &name)
{
    close();
    port = new QSerialPort(name, this);
    port->setBaudRate(115200);
    port->setDataBits(QSerialPort::Data8);
    port->setParity(QSerialPort::NoParity);
    port->setStopBits(QSerialPort::OneStop);
    port->setFlowControl(QSerialPort::NoFlowControl);
    if (!port->open(QIODevice::ReadWrite)) {
        emit error(QString("cannot open %1: %2").arg(name).arg(port->errorString()));
        delete port; port = 0;
        return false;
    }
    // The CDC stack only talks once the host asserts these lines.
    port->setDataTerminalReady(true);
    port->setRequestToSend(true);
    port->flush();
    QThread::msleep(200);
    return true;
}

void SerialCal::close()
{
    if (port) {
        port->close();
        delete port;
        port = 0;
    }
}

// Read one line, keeping any bytes that arrived after the newline in `carry` so a streamed
// block does not lose data when several lines land in one read.
QByteArray SerialCal::readLineBytes(int timeoutMs, QByteArray &carry)
{
    int idx = carry.indexOf('\n');
    while (idx < 0) {
        if (!port->waitForReadyRead(timeoutMs)) {
            emit error("LibreCAL serial read timeout");
            return QByteArray();               // null = failure
        }
        carry.append(port->readAll());
        idx = carry.indexOf('\n');
    }
    QByteArray line = carry.left(idx).trimmed();
    carry.remove(0, idx + 1);
    return line;
}

QString SerialCal::command(const QString &cmd, int timeoutMs)
{
    if (!port) return QString();
    port->flush();
    carry.clear();
    port->write((cmd + "\r\n").toLatin1());
    port->waitForBytesWritten(timeoutMs);
    QByteArray line = readLineBytes(timeoutMs, carry);
    if (line.isNull()) return QString();
    if (QString::fromLatin1(line).trimmed() == cmd)
        line = readLineBytes(timeoutMs, carry);      // skip echo
    if (line.isNull()) return QString();
    QString s = QString::fromLatin1(line).trimmed();
    if (s == "ERROR") { emit error("LibreCAL returned ERROR for " + cmd); return QString(); }
    return s;
}

QString SerialCal::identify()
{
    QString idn = command("*IDN?", 4000);
    if (idn.isEmpty()) {
        QThread::msleep(500);
        if (port) port->flush();
        idn = command("*IDN?", 4000);
    }
    return idn;
}

void SerialCal::setPort(int p, const QString &standard, int dest)
{
    QString c = QString(":PORT %1 %2").arg(p).arg(standard);
    if (standard == "THROUGH" && dest > 0)
        c += QString(" %1").arg(dest);
    command(c, 8000);                          // relay settling can take seconds
}

QString SerialCal::coefficientName(const QString &standard, int p1, int p2)
{
    if (standard == "THROUGH")
        return QString("P%1%2_THROUGH").arg(p1).arg(p2);
    return QString("P%1_%2").arg(p1).arg(standard);
}

// Read one coefficient set in a single streamed response:
//   :COEFF:GET? <set> <name>
// The module answers a touchstone-like block: optional START / '!' comment / '#' option lines,
// then one data row per point ("f_GHz re im [re im ...]"), terminated by END.
//
// Asking per index instead (`:COEFFicient:GET? <set> <name> <i>`) costs a round trip per row:
// 1.8 ms x 1202 rows = 2.1 s per standard, ~38 s for a 4-port set. Streaming takes ~0.4 s per
// standard, so the whole set arrives in a few seconds. This is what LibreVNA and ZeenkoVNA do.
QVector<QVector<double> > SerialCal::coefficients(const QString &set, const QString &param)
{
    QVector<QVector<double> > out;
    if (!port) return out;

    port->flush();
    carry.clear();
    port->write(QString(":COEFF:GET? %1 %2\r\n").arg(set).arg(param).toLatin1());
    if (!port->waitForBytesWritten(5000)) {
        emit error(QString("%1: write failed").arg(param));
        return out;
    }

    for (int guard = 0; guard < 200000; guard++) {
        QByteArray line = readLineBytes(30000, carry);
        if (line.isNull()) { emit error(QString("%1: stream timeout").arg(param)); return out; }
        QString s = QString::fromLatin1(line).trimmed();
        if (s == "END") { port->flush(); break; }
        if (s == "ERROR") { emit error("LibreCAL ERROR reading " + param); return out; }
        if (s.isEmpty() || s.startsWith('!') || s.startsWith('#')
            || s.startsWith("START") || s.startsWith("OPTION"))
            continue;

        QStringList parts = s.split(QRegularExpression("[\\s,]+"), QString::SkipEmptyParts);
        QVector<double> vals;
        bool allNumeric = true;
        foreach (const QString &p, parts) {
            bool cv = false;
            double v = p.toDouble(&cv);
            if (!cv) { allNumeric = false; break; }
            vals << v;
        }
        if (!allNumeric || vals.size() < 3) continue;      // not a data row, skip
        vals[0] *= 1e9;                                    // GHz -> Hz
        out << vals;
    }
    return out;
}

void SerialCal::release()
{
    for (int p = 1; p <= 4; p++)
        command(QString(":PORT %1 NONE").arg(p), 4000);
}

QString SerialCal::getPort(int p)
{
    return command(QString(":PORT? %1").arg(p), 4000).trimmed();
}

QStringList SerialCal::portStates()
{
    QStringList s;
    for (int p = 1; p <= 4; p++)
        s << getPort(p);
    return s;
}

void SerialCal::restorePortStates(const QStringList &states)
{
    // Each entry is OPEN / SHORT / LOAD / NONE, or "THROUGH <n>" for a through connection.
    for (int p = 1; p <= 4 && p <= states.size(); p++) {
        const QString s = states.at(p - 1).trimmed().toUpper();
        if (s.isEmpty()) continue;
        if (s.startsWith("THROUGH")) {
            const QStringList parts = s.split(' ', QString::SkipEmptyParts);
            const int dest = parts.size() > 1 ? parts.at(1).toInt() : 0;
            if (dest > 0) {
                command(QString(":PORT %1 THROUGH %2").arg(p).arg(dest), 8000);
                continue;
            }
        }
        command(QString(":PORT %1 %2").arg(p).arg(s), 8000);
    }
}

double SerialCal::temperature()
{
    const QString t = command(":TEMPerature?", 4000);
    if (t.isEmpty()) return -1.0;
    bool ok = false;
    const double v = t.toDouble(&ok);
    return ok ? v : -1.0;
}

bool SerialCal::temperatureStable()
{
    // The module answers TRUE once it has settled; anything else means "still heating".
    return command(":TEMPerature:STABLE?", 4000).trimmed().compare("TRUE", Qt::CaseInsensitive) == 0;
}
