// Reads the instrument state: which channels exist, what each measures, and the plan that can be
// calibrated. Kept apart from the window so it can run on a worker thread.
#include "instrumentreader.h"
#include "scpi.h"

#include <QMap>
#include <QSet>
#include <QStringList>
#include <QTcpSocket>
#include <algorithm>
#include <cmath>
#include <climits>

// The AV3656B accepts a subset of ENA commands but has different measurement
// names and data access. Never probe it with ENA/SNA trace queries.
static void readAv3656B(Scpi &scpi, InstrumentReadResult &result)
{
    QString catalog = scpi.query("CALC:PAR:CAT?"); // unindexed commands address CH1
    catalog.remove('"');
    catalog.remove('\'');
    const QStringList fields = catalog.split(',');
    QStringList missing = QStringList() << "S11" << "S21" << "S12" << "S22";
    for (int i = 0; i + 1 < fields.size(); i += 2) {
        if (!fields[i].trimmed().isEmpty())
            missing.removeAll(fields[i + 1].trimmed().toUpper());
    }
    if (!missing.isEmpty()) {
        result.error = QString("AV3656B CH1: create and display the missing traces: %1. "
                               "All four S-parameters are required for SOLT2.").arg(missing.join(", "));
        return;
    }

    ChannelJob job;
    job.channel = 1;
    job.ports << 1 << 2;
    job.level = 2;
    job.stepBase = 0;
    job.points = scpi.query("SENS:SWE:POIN?").toInt();
    const double bw = scpi.query("SENS:BAND:RES?").toDouble();
    job.startHz = scpi.query("SENS:FREQ:STAR?").toDouble();
    job.stopHz = scpi.query("SENS:FREQ:STOP?").toDouble();
    if (job.points < 2 || !std::isfinite(bw) || bw < 1 || bw > INT_MAX
            || !std::isfinite(job.startHz) || !std::isfinite(job.stopHz)
            || job.startHz < 100000.0 || job.startHz >= job.stopHz || job.stopHz > 8.5e9) {
        result.error = "AV3656B CH1: check point count, IFBW and frequency range (100 kHz to 8.5 GHz).";
        return;
    }
    job.ifbw = qRound(bw);
    result.portCount = 2;
    result.plan << job;
    result.av3656 = true;
    result.ok = true;
}

// A SNA answers :SENS<n>:SWE:POIN? only for channels that exist, which is the reliable way to find
// them (PAR:CAT lists only channels that have traces). The probe deliberately uses its own short
// socket connection: a query to a missing channel gets no reply, and letting that time out on the
// VXI-11 session used by the calibration leaves later queries empty.
static QList<int> probeSnaChannels(const QString &host, quint16 port)
{
    QList<int> found;
    QTcpSocket sock;
    sock.connectToHost(host, port);
    if (!sock.waitForConnected(1500))
        return found;
    for (int ch = 1; ch <= 8; ch++) {
        const QByteArray req = QString(":SENS%1:SWE:POIN?\n").arg(ch).toLatin1();
        if (sock.write(req) != req.size() || !sock.waitForBytesWritten(1000))
            break;
        QByteArray line;
        while (!line.contains('\n')) {
            if (!sock.waitForReadyRead(800))
                break;
            line += sock.readAll();
        }
        if (!line.contains('\n')) {
            if (found.isEmpty()) continue;   // channel 1 missing: keep looking, otherwise stop
            break;                           // channels are contiguous
        }
        if (line.trimmed().toInt() > 0)
            found << ch;
        else if (!found.isEmpty())
            break;
    }
    sock.abort();
    return found;
}

InstrumentReader::InstrumentReader(const InstrumentReadConfig &c, QObject *parent)
    : QObject(parent), cfg(c)
{
}

void InstrumentReader::run()
{
    emit done(read(cfg));
}

InstrumentReadResult InstrumentReader::read(const InstrumentReadConfig &cfg)
{
    InstrumentReadResult result;
    result.host = cfg.host;

    Scpi scpi;
    QString lastError;
    QObject::connect(&scpi, &Scpi::error, [&lastError](const QString &m) { lastError = m; });
    // A short timeout keeps the wait bounded: three transports are tried, so the worst case is a few
    // seconds rather than half a minute. The window stays responsive because this runs in a thread.
    const bool avSocket = cfg.port == 1024;
    const bool connected = avSocket ? scpi.connectSocket(cfg.host, cfg.port, 3000)
        : scpi.connectAuto(cfg.host, cfg.siclDevice, cfg.vxiDevice, cfg.port, 3000);
    if (!connected) {
        result.ok = false;
        result.error = lastError;
        if (result.error.isEmpty())
            result.error = QString("cannot connect %1").arg(cfg.host);
        return result;
    }
    const QString idn = scpi.query("*IDN?");
    result.idn = idn;
    const QStringList fields = idn.split(',');
    result.model = fields.value(1).trimmed();
    result.transport = scpi.modeName();
    if (avSocket || fields.value(0).trimmed().startsWith("CETC", Qt::CaseInsensitive)
            || result.model.startsWith("AV", Qt::CaseInsensitive)) {
        if (!avSocket || !Scpi::isAv3656B(idn)) {
            result.error = "Experimental support requires CETC41 AV3656B firmware 1.3.0, "
                           "socket port 1024, CH1 only. Check the address and port.";
        } else {
            readAv3656B(scpi, result);
        }
        return result;
    }
    if (result.model.isEmpty()) {
        result.error = "Missing or invalid *IDN? reply. Check the instrument and socket port.";
        return result;
    }
    const bool isSna = idn.contains("Siglent", Qt::CaseInsensitive);

    // ---- which channels exist and which ports each one measures ----
    QMap<int, QVector<int> > chanPorts;
    int activeChan = 1;
    if (isSna) {
        // PAR:CAT only lists channels that have traces, so a second channel without traces would be
        // missed (measured: with CH1 active and no CH2 traces, only CH1 appears). Probe the sense
        // tree on a separate connection instead: an existing channel answers, a missing one stays
        // silent.
        QSet<int> chans;
        foreach (int ch, probeSnaChannels(cfg.host, cfg.port))
            chans.insert(ch);
        activeChan = scpi.query(":SERV:CHAN:ACTIVE?").toInt();
        if (activeChan < 1) activeChan = 1;
        chans.insert(activeChan);
        if (chans.isEmpty()) chans.insert(1);

        // Ports per channel come from that channel's traces ("CH1TR1,S11"); a channel without traces
        // still measures S11.
        QMap<int, QVector<int> > portsOf;
        QString cat = scpi.query(":CALC:PAR:CAT?");
        cat.remove('"');
        const QStringList flat = cat.split(',', QString::SkipEmptyParts);
        for (int k = 0; k + 1 < flat.size(); k += 2) {
            const QString tr = flat.at(k).trimmed().toUpper();
            const QString sp = flat.at(k + 1).trimmed().toUpper();
            if (!tr.startsWith("CH")) continue;
            QString digits;
            int i = 2;
            while (i < tr.size() && tr.at(i).isDigit()) { digits += tr.at(i); i++; }
            if (digits.isEmpty()) continue;
            const int ch = digits.toInt();
            portsOf[ch];
            if (sp.size() == 3 && sp.at(0) == 'S') {
                const int a = sp.at(1).digitValue();
                const int b = sp.at(2).digitValue();
                if (a > 0 && !portsOf[ch].contains(a)) portsOf[ch] << a;
                if (b > 0 && !portsOf[ch].contains(b)) portsOf[ch] << b;
            }
        }
        foreach (int ch, chans) {
            QVector<int> p = portsOf.value(ch);
            if (p.isEmpty()) p << 1;
            std::sort(p.begin(), p.end());
            chanPorts[ch] = p;
        }
    } else {
        // E5071C family: each channel has its own traces, sweep and calibration. The channels on
        // screen are named by the window layout (:DISP:SPL? -> e.g. "D12_33" means channels 1,2,3);
        // :SERV:CHAN:COUN? is only the capability limit (9 here). Unused channels still answer with
        // a default S11 trace, so the layout is the reliable signal, and per-channel queries must
        // carry the channel number: an un-indexed :CALC: addresses channel 1, not the active one.
        QSet<int> chans;
        const QString spl = scpi.query(":DISP:SPL?").trimmed().toUpper();
        for (int i = 0; i < spl.size(); i++)
            if (spl.at(i).isDigit() && spl.at(i).digitValue() > 0)
                chans.insert(spl.at(i).digitValue());
        const int activeCh = scpi.query(":SERV:CHAN:ACTIVE?").toInt();
        if (activeCh > 0) chans.insert(activeCh);      // never leave the visible one out
        if (chans.isEmpty()) chans.insert(1);

        foreach (int ch, chans) {
            QVector<int> p;
            const int ntraces = qMax(1, scpi.query(QString(":CALC%1:PAR:COUN?").arg(ch)).toInt());
            for (int i = 1; i <= ntraces && i <= 16; i++) {
                const QString def = scpi.query(QString(":CALC%1:PAR%2:DEF?").arg(ch).arg(i))
                                    .trimmed().toUpper();
                if (def.size() == 3 && def.at(0) == 'S') {
                    const int a = def.at(1).digitValue();
                    const int b = def.at(2).digitValue();
                    if (a > 0 && !p.contains(a)) p << a;
                    if (b > 0 && !p.contains(b)) p << b;
                }
            }
            // A port the instrument already declares calibrated is in use too.
            const QStringList parts = scpi.query(QString(":SENS%1:CORR:TYPE1?").arg(ch))
                                      .split(',', QString::SkipEmptyParts);
            for (int i = 1; i < parts.size(); i++) {
                const int q = parts.at(i).toInt();
                if (q > 0 && !p.contains(q)) p << q;
            }
            if (p.isEmpty()) p << 1;
            std::sort(p.begin(), p.end());
            chanPorts[ch] = p;
        }
    }

    const int nports = scpi.query("SERV:PORT:COUN?").toInt();
    result.portCount = nports;
    const int instrumentPorts = nports > 0 ? nports : 4;

    // ---- build the plan; each channel keeps its own sweep ----
    int base = 0;
    for (QMap<int, QVector<int> >::iterator it = chanPorts.begin(); it != chanPorts.end(); ++it) {
        ChannelJob job;
        job.channel = it.key();
        foreach (int p, it.value())
            if (p >= 1 && p <= instrumentPorts) job.ports << p;
        if (job.ports.isEmpty()) job.ports << 1;
        // Each channel has its own sweep, so the points and bandwidth belong to the channel rather
        // than to the instrument as a whole.
        const QString chp = QString(":SENS%1").arg(job.channel);
        job.points = scpi.query(chp + ":SWE:POIN?").toInt();
        job.ifbw = (int)scpi.query(chp + ":BAND:RES?").toDouble();
        job.startHz = scpi.query(chp + ":FREQ:STAR?").toDouble();
        job.stopHz = scpi.query(chp + ":FREQ:STOP?").toDouble();

        // What can be calibrated on this channel?
        //   reflection readable, and this channel covers every instrument port -> full   (green)
        //   reflection readable, only some ports                               -> 1-port (yellow)
        //   transmission only, or reflection already covered by another channel
        //                                                                      -> thru   (orange)
        const int want = 2 * job.points;
        const int n11 = scpi.query(chp + ":DATA:CORR? S11").count(',') + 1;
        const int n21 = scpi.query(chp + ":DATA:CORR? S21").count(',') + 1;
        const bool haveReflection = (job.points > 0 && n11 == want);
        const bool haveTransmission = (job.points > 0 && n21 == want);
        const bool canThru = haveTransmission && instrumentPorts >= 2;

        // Each channel is judged on its own measurements only -- never on what another channel
        // happens to cover.
        if (!isSna) {
            // An ENA channel sweeps every S-parameter of the ports its traces name, so the most it
            // can be calibrated for is a full SOLT over exactly those ports (single-port if only
            // one port is involved).
            job.level = (job.ports.size() >= 2) ? 2 : 1;
        } else if (haveReflection && canThru && job.ports.size() == 1) {
            job.level = 3;                    // reflection + transmission, the most available here
        } else if (haveReflection) {
            job.level = (job.ports.size() >= instrumentPorts) ? 2 : 1;
        } else if (canThru) {
            job.ports = QVector<int>() << 1 << 2;
            job.level = 0;
        } else {
            job.level = 1;                    // nothing usable; the run reports the details
        }

        job.stepBase = base;
        base += job.ports.size() * 3;                 // OPEN / SHORT / LOAD per port
        for (int a = 0; a < job.ports.size(); a++)
            for (int b = a + 1; b < job.ports.size(); b++)
                base += 1;                            // one through per pair
        if (job.level == 3)
            base += 1;                                // the enhanced-response through

        result.plan << job;
    }

    scpi.close();
    result.ok = true;
    return result;
}
