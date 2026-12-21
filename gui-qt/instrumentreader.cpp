// Reads the instrument state: which channels exist, what each measures, and the plan that can be
// calibrated. Kept apart from the window so it can run on a worker thread.
#include "instrumentreader.h"
#include "scpi.h"

#include <QMap>
#include <QSet>
#include <QStringList>
#include <QTcpSocket>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <climits>

static const char *const avPreferredSeed = "LibreCAL-preferred.cst";

static bool avMissingChannel(QString text)
{
    text = text.trimmed();
    text.remove('"');
    text.remove('\'');
    while (text.endsWith('.') || text.endsWith(QChar(0x3002))) text.chop(1);
    text = text.trimmed().toLower();
    if (text == "channel not found") return true;
    return text.contains(QString::fromUtf8("通道")) &&
           (text.contains(QString::fromUtf8("没有")) || text.contains(QString::fromUtf8("未")) ||
            text.contains(QString::fromUtf8("找不到")) || text.contains(QString::fromUtf8("不存在")));
}

static bool avCleanError(QString text)
{
    text = text.trimmed();
    const QString lower = text.toLower();
    return lower == "no errors" || lower == "no error" ||
           text == QString::fromUtf8("没有错误") || text == QString::fromUtf8("无错误") ||
           text == "0" || text.startsWith("0,") || text.startsWith("+0,");
}

static bool avOff(QString text)
{
    text = text.trimmed().toLower();
    return text == "0" || text == "off" || text == "+0";
}

static bool avMemoryHas(const QString &catalogue, const QString &name)
{
    const QStringList parts = catalogue.split(',');
    if (parts.size() < 2 || (parts.size() - 2) % 2) return false;
    for (int i = 2; i + 1 < parts.size(); i += 2) {
        QString field = parts[i].trimmed();
        field.remove('"');
        field.remove('\'');
        if (field.compare(name, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

static QList<int> avIds(QString text, int upper)
{
    QList<int> ids;
    text.remove('"');
    text.remove('\'');
    if (text.trimmed().isEmpty()) return ids; // an empty window is legal
    for (const QString &field : text.split(',')) {
        const int id = field.trimmed().toInt();
        if (upper == 32 && id == 33)
            throw QString("AV3656B: native calibration window 33 detected. Check the front panel; no calibration started.");
        if (id < 1 || id > upper || ids.contains(id))
            throw QString("Invalid AV3656B display catalogue: %1").arg(text.left(120));
        ids << id;
    }
    return ids;
}

// SERV:CHAN:COUN? reports capacity, not occupancy. Window numbers are NOT channel numbers.
// Probe sparse channel IDs until the catalogues account for the displayed traces.
static void readAv3656B(Scpi &scpi, InstrumentReadResult &result, const QString &transportError)
{
    auto checkedQuery = [&](const QString &cmd, bool probe) -> QString {
        const QString reply = scpi.query(cmd).trimmed();
        if (!transportError.isEmpty()) throw transportError;
        // A nonexistent channel returns an error as data AND queues it. Only consume that
        // specific pair as an expected miss. Never clear unrelated instrument errors.
        const QString error = scpi.query("SYST:ERR?").trimmed();
        if (!transportError.isEmpty()) throw transportError;
        if (probe && avMissingChannel(reply) && avMissingChannel(error)) return QString();
        if (error.compare("No Errors", Qt::CaseInsensitive) && error.compare("No error", Qt::CaseInsensitive)
                && error != QString::fromUtf8("没有错误") && error != QString::fromUtf8("无错误")
                && error != "0" && !error.startsWith("0,") && !error.startsWith("+0,"))
            throw cmd + ": " + (error.isEmpty() ? QString("empty SYST:ERR? reply") : error);
        // An initialized channel can retain calibration but no measurements.
        // Its catalogue is a bare LF with a clean queue (unlike a missing channel).
        if (probe && reply.isEmpty()) return QString();
        return reply;
    };
    auto query = [&](const QString &cmd) { return checkedQuery(cmd, false); };
    auto channelExists = [&](int ch) -> bool {
        const QString reply = scpi.query(QString("CALC%1:PAR:CAT?").arg(ch)).trimmed();
        if (!transportError.isEmpty()) throw transportError;
        const QString error = scpi.query("SYST:ERR?").trimmed();
        if (!transportError.isEmpty()) throw transportError;
        if (avMissingChannel(reply) && avMissingChannel(error)) return false;
        if (!avCleanError(error))
            throw QString("AV3656B CH%1 probe: %2")
                    .arg(ch).arg(error.isEmpty() ? QString("empty SYST:ERR? reply") : error);
        return true;
    };
    try {
        const QString memory = query("MMEM:CAT?");
        if (avMemoryHas(memory, avPreferredSeed)) {
            bool freshDefault = false;
            const QList<int> windows = avIds(query("DISP:CAT?"), 32);
            if (windows == (QList<int>() << 1)) {
                const QList<int> traces = avIds(query("DISP:WIND1:CAT?"), 8);
                QString cat = query("CALC1:PAR:CAT?");
                cat.remove('"');
                cat.remove('\'');
                cat = cat.trimmed();
                const QString method = query("SENS1:CORR:COLL:METH?").trimmed().toUpper();
                const QString type = query("SENS1:CORR:COLL:METH:TYPE?").trimmed().toUpper();
                if (traces == (QList<int>() << 1) &&
                        cat == "CH1_WIN1_LINE1_PARAM1,S11" &&
                        method == "NONE" && type == "NONE") {
                    freshDefault = true;
                    const int capacity = query("SERV:CHAN:COUN?").toInt();
                    if (capacity < 1 || capacity > 64)
                        throw QString("AV3656B: invalid channel capacity");
                    for (int ch = 2; ch <= capacity && freshDefault; ++ch)
                        if (channelExists(ch)) freshDefault = false;
                }
            }
            if (freshDefault) {
                if (!scpi.write(QString("MMEM:LOAD '%1'").arg(avPreferredSeed)))
                    throw QString("AV3656B: cannot load preferred state seed");
                QThread::msleep(2500);
                const QString opc = scpi.query("*OPC?");
                if (!transportError.isEmpty()) throw transportError;
                if (opc.trimmed().toInt() != 1)
                    throw QString("AV3656B: preferred state seed load did not complete");
                const QString error = scpi.query("SYST:ERR?").trimmed();
                if (!transportError.isEmpty()) throw transportError;
                if (!avCleanError(error))
                    throw QString("AV3656B preferred state seed load: %1").arg(error);
                result.restoredSeed = QString(avPreferredSeed);
            }
        }
        int traces = 0;
        for (int w : avIds(query("DISP:CAT?"), 32))
            traces += avIds(query(QString("DISP:WIND%1:CAT?").arg(w)), 8).size();
        if (!traces) throw QString("AV3656B: display at least one S-parameter trace");
        const int capacity = query("SERV:CHAN:COUN?").toInt();
        if (capacity < 1 || capacity > 64) throw QString("AV3656B: invalid channel capacity");
        int seen = 0;
        for (int ch = 1; ch <= capacity && seen < traces; ++ch) {
            QString catalog = checkedQuery(QString("CALC%1:PAR:CAT?").arg(ch), true);
            if (catalog.isNull()) continue;
            catalog.remove('"');
            catalog.remove('\'');
            const QStringList fields = catalog.split(',');
            if (fields.size() % 2) throw QString("AV3656B CH%1: malformed measurement catalogue").arg(ch);
            ChannelJob job;
            job.missing << "S11" << "S21" << "S12" << "S22";
            QSet<QString> names;
            for (int i = 0; i < fields.size(); i += 2) {
                const QString name = fields[i].trimmed(), param = fields[i+1].trimmed().toUpper();
                if (name.contains("_WIN33_", Qt::CaseInsensitive))
                    throw QString("Exit the instrument's native calibration before reading settings.");
                if (name.isEmpty() || names.contains(name) || param.isEmpty())
                    throw QString("AV3656B CH%1: invalid measurement name or parameter").arg(ch);
                names.insert(name);
                job.missing.removeAll(param);
            }
            seen += names.size(); // duplicate S-parameters are distinct traces
            if (job.missing.size() == 4) continue; // no S-parameter on this channel
            job.channel = ch;
            job.ports << 1 << 2;
            job.level = 2;
            job.stepBase = 7 * result.plan.size();
            const QString prefix = QString("SENS%1:").arg(ch);
            const QString method = query(prefix + "CORR:COLL:METH?").toUpper();
            const QString type = query(prefix + "CORR:COLL:METH:TYPE?").toUpper();
            if (method != "SPARSOLT" || type != "SOLT2") {
                if (method == "NONE" && type == "NONE") job.needsInit = true;
                else job.blockedReason = QString("CH%1: %2 / %3").arg(ch).arg(method, type);
            }
            job.points = query(prefix + "SWE:POIN?").toInt();
            const double bw = query(prefix + "BAND:RES?").toDouble();
            job.startHz = query(prefix + "FREQ:STAR?").toDouble();
            job.stopHz = query(prefix + "FREQ:STOP?").toDouble();
            if (job.points < 2 || job.points > (INT_MAX-1)/2 || !std::isfinite(bw) || bw < 1 || bw > INT_MAX
                    || !std::isfinite(job.startHz) || !std::isfinite(job.stopHz)
                    || job.startHz < 100000.0 || job.startHz >= job.stopHz || job.stopHz > 8.5e9)
                throw QString("AV3656B CH%1: check point count, IFBW and frequency range (100 kHz to 8.5 GHz).").arg(ch);
            job.ifbw = qRound(bw);
            result.plan << job;
        }
        if (seen != traces) throw QString("AV3656B: display and measurement counts disagree (%1 vs %2). "
                                         "Check hidden measurements and read again.").arg(traces).arg(seen);
        if (result.plan.isEmpty()) throw QString("AV3656B: no S-parameter channels found");
        if (!result.restoredSeed.isEmpty()) {
            for (const ChannelJob &job : result.plan) {
                if (job.needsInit) continue;
                const QString prefix = QString("SENS%1:").arg(job.channel);
                const QString state = query(prefix + "CORR:STAT?");
                if (avOff(state)) continue;
                if (!scpi.write(prefix + "CORR:STAT OFF"))
                    throw QString("AV3656B CH%1: cannot turn correction off after seed restore").arg(job.channel);
                QThread::msleep(200);
                const QString error = scpi.query("SYST:ERR?").trimmed();
                if (!transportError.isEmpty()) throw transportError;
                if (!avCleanError(error))
                    throw QString("AV3656B CH%1 correction-off after seed restore: %2")
                            .arg(job.channel).arg(error);
            }
        }
        result.portCount = 2;
        result.av3656 = true;
        result.ok = true;
    } catch (const QString &error) {
        result.plan.clear();
        result.error = error;
    }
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

ChannelJob InstrumentReader::inspect3629(Scpi &scpi)
{
    // Do not infer channel count from windows or stop at a gap. Even STAN1
    // can hang the instrument with two channels. Unknown replies fail closed.
    for (int ch = 2; ch <= 64; ++ch) {
        const QString cat = scpi.query(QString("CALC%1:PAR:CAT?").arg(ch));
        const QString err = scpi.query("SYST:ERR?");
        if (avMissingChannel(cat) && err.startsWith("1872,")) continue;
        if (avCleanError(err)) throw QString("AV3629A: CH%1 detected. Single CH1 only / 多通道受限，未启动校准").arg(ch);
        throw QString("AV3629A: cannot exclude CH%1: %2").arg(ch).arg(err);
    }
    auto q = [&](const QString &cmd) {
        const QString reply = scpi.query(cmd);
        const QString err = scpi.query("SYST:ERR?");
        if (reply.isEmpty() || !avCleanError(err)) throw cmd + ": " + err;
        return reply;
    };
    const QStringList cat = q("CALC1:PAR:CAT?").split(',');
    QSet<QString> names, params;
    for (int i = 0; i+1 < cat.size(); i += 2) {
        names.insert(cat[i]); params.insert(cat[i+1]);
        if (cat[i].contains("_WIN33_")) throw QString("Exit native calibration first");
    }
    if (cat.size()!=8 || names.size()!=4 || !params.contains("S11") || !params.contains("S21") ||
        !params.contains("S12") || !params.contains("S22"))
        throw QString("AV3629A: CH1 must have exactly S11, S21, S12, S22 / 请在 CH1 各显示一条四参数迹线");
    ChannelJob j = {};
    j.channel=1; j.ports << 1 << 2; j.stepBase=0; j.level=2;
    j.points=q("SENS1:SWE:POIN?").toInt(); j.ifbw=q("SENS1:BAND:RES?").toDouble();
    j.startHz=q("SENS1:FREQ:STAR?").toDouble(); j.stopHz=q("SENS1:FREQ:STOP?").toDouble();
    if (!(j.points>=2 && j.points<=2001 && j.ifbw>0 && j.startHz>=300000 && j.stopHz>j.startHz
          && j.stopHz<=8.5e9 && q("SENS1:SWE:TYPE?").toUpper().startsWith("LIN")))
        throw QString("AV3629A: set a linear sweep within 300 kHz - 8.5 GHz / 请先设置线性扫描，终止频率不超过 8.5 GHz");
    return j;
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
        if (avSocket && Scpi::isAv3629A(idn)) {
            result.av3629 = true;
            try {
                result.plan << inspect3629(scpi);
                result.portCount = 2;
                result.ok = true;
            } catch (const QString &e) { result.error = e; }
        } else if (!avSocket || !Scpi::isAv3656B(idn)) {
            result.error = "Experimental support requires CETC41 AV3656B 1.3.0 or AV3629A 1.2.5, "
                           "socket port 1024. Check the address and port.";
        } else {
            readAv3656B(scpi, result, lastError);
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
