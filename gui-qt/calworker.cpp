// Calibration workflow: measure O/S/L + THRU raw, read LibreCAL FACTORY truth, solve the 12-term
// model per point, write the coefficient arrays, then verify against the through.
#include "calworker.h"
#include "scpi.h"
#include "serialcal.h"
#include "solver.h"
#include "noisolation.h"

#include <QThread>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <map>
#include <string>

// Instrument settings changed by a calibration. Captured before the run and restored afterwards so
// the analyzer is left sweeping exactly as the operator had it.
struct SavedInstrumentState {
    QString startHz, stopHz, points, ifbw;
    QString correction, triggerSource, continuous;
    QString trigScope;       // :TRIG:SCOP? on an ENA (ALL or ACTive)
    QString activeChan;      // :SERV:CHAN:ACTIVE? before the run (ENA)
    QString traceCount;      // :CALC<ch>:PAR:COUN? before the run (ENA, narrowed for speed)
    bool sna = false;        // the saved command forms depend on the instrument family
    QString traceParam;      // the S-parameter PAR1 was showing before the calibration
    QString calType;         // ":SENS1:CORR:TYPE1?" before the run, e.g. "SOLT2,+1,+2,+0,+0"
    std::vector<int> calTypePorts;   // ports declared by that calibration type (empty if none)
    bool valid = false;
};

// Every sense command is issued with an explicit channel index. On the SNA an un-indexed ":SENS:"
// addresses channel 1 while ":CALC:DATA:XAXIS?" follows the *active* channel, so mixing the two
// would pair one channel's point count with another's frequency grid 闁?a silently wrong calibration.
static QString sensPath(int chan) { return QString(":SENS%1").arg(chan); }

static SavedInstrumentState saveInstrumentState(Scpi &scpi, bool isSna, int chan)
{
    const QString chp = sensPath(chan);
    SavedInstrumentState s;
    s.startHz = scpi.query(chp + ":FREQ:STAR?");
    s.stopHz = scpi.query(chp + ":FREQ:STOP?");
    s.points = scpi.query(chp + ":SWE:POIN?");
    s.ifbw = scpi.query(chp + ":BAND:RES?");
    s.correction = scpi.query(chp + ":CORR:STAT?");
    s.sna = isSna;
    s.triggerSource = scpi.query(":TRIG:SOUR?");
    // Trigger mode is per channel on an ENA; on the SNA it is one setting.
    s.continuous = scpi.query(isSna ? QString(":INIT:CONT?")
                                    : QString(":INIT%1:CONT?").arg(chan));
    if (!isSna) {
        s.trigScope = scpi.query(":TRIG:SCOP?");
        s.activeChan = scpi.query(":SERV:CHAN:ACTIVE?");
        s.traceCount = scpi.query(QString(":CALC%1:PAR:COUN?").arg(chan));
    }
    // Reading raw data re-defines PAR1 for every S-parameter, which leaves the operator's trace
    // showing something else. Remember what it was so it can be put back. An ENA trace belongs to
    // the channel, so the query must carry the channel number (an un-indexed :CALC: is channel 1).
    s.traceParam = isSna ? scpi.query(":CALC:PAR1:DEF?")
                         : scpi.query(QString(":CALC%1:PAR1:DEF?").arg(chan));
    // Which ports the instrument had declared as calibrated. Only the ENA family answers this; the
    // Siglent SNA rejects the header (-113) and would just stall a query.
    if (!isSna)
        s.calType = scpi.query(chp + ":CORR:TYPE1?");
    {
        const QStringList parts = s.calType.split(',', QString::SkipEmptyParts);
        for (int i = 1; i < parts.size(); i++) {
            const int p = parts.at(i).toInt();
            if (p > 0) s.calTypePorts.push_back(p);
        }
    }
    s.valid = true;
    return s;
}

static void restoreInstrumentState(Scpi &scpi, const SavedInstrumentState &s, bool restoreCorrection,
                                   int chan)
{
    if (!s.valid) return;
    const QString chp = sensPath(chan);
    // Write back only values that actually changed: e.g. the point count is never touched by the
    // calibration, so a blind write here would be an unnecessary change (and could invalidate the
    // just-written coefficients by forcing re-interpolation).
    // `query` and `write` need different strings: strip the trailing '?' for the command.
    auto restore = [&](const QString &query, const QString &saved) {
        if (saved.isEmpty()) return;
        const QString now = scpi.query(query).trimmed();
        if (now == saved.trimmed()) return;              // unchanged: do not touch the instrument
        QString cmd = query;
        if (cmd.endsWith('?')) cmd.chop(1);
        scpi.write(QString("%1 %2").arg(cmd).arg(saved));
    };
    restore(chp + ":FREQ:STAR?", s.startHz);
    restore(chp + ":FREQ:STOP?", s.stopHz);
    restore(chp + ":SWE:POIN?", s.points);
    restore(chp + ":BAND:RES?", s.ifbw);
    restore(s.sna ? QString(":INIT:CONT?") : QString(":INIT%1:CONT?").arg(chan), s.continuous);
    restore(":TRIG:SOUR?", s.triggerSource);
    if (!s.sna) {
        restore(":TRIG:SCOP?", s.trigScope);
        restore(QString(":CALC%1:PAR:COUN?").arg(chan), s.traceCount);
    }
    // Put the operator's trace back, last, so it is what they see when the run ends.
    if (!s.traceParam.isEmpty()) {
        const QString q = s.sna ? QString(":CALC:PAR1:DEF?")
                                : QString(":CALC%1:PAR1:DEF?").arg(chan);
        const QString now = scpi.query(q).trimmed();
        if (now.compare(s.traceParam.trimmed(), Qt::CaseInsensitive) != 0)
            scpi.write(s.sna ? QString(":CALC:PAR1:DEF %1").arg(s.traceParam.trimmed())
                             : QString(":CALC%1:PAR1:DEF %2").arg(chan).arg(s.traceParam.trimmed()));
    }
    if (restoreCorrection && !s.correction.isEmpty()) {
        const QString now = scpi.query(chp + ":CORR:STAT?").trimmed();
        if (now != s.correction.trimmed())
            scpi.write(QString("%1:CORR:STAT %2").arg(chp).arg(s.correction));
    }
    // Put the operator's active channel back last, so the front panel ends where they left it.
    if (!s.sna && !s.activeChan.isEmpty()) {
        if (scpi.query(":SERV:CHAN:ACTIVE?").trimmed() != s.activeChan.trimmed())
            scpi.write(QString(":DISP:WIND%1:ACT").arg(s.activeChan.toInt()));
    }
}

// On every exit path, restore the instrument's sweep state and close the link. `completed` is
// set only after a successful calibration: in that case the correction stays on.
struct StateGuard {
    Scpi &scpi;
    const SavedInstrumentState &saved;
    int chan;
    bool completed;
    StateGuard(Scpi &s, const SavedInstrumentState &v, int c)
        : scpi(s), saved(v), chan(c), completed(false) {}
    ~StateGuard() { restoreInstrumentState(scpi, saved, !completed, chan); scpi.close(); }
};

CalWorker::CalWorker(const Config &cfg, QObject *parent)
    : QObject(parent), cfg(cfg), stopped(false)
{
}

void CalWorker::stop() { stopped = true; }

bool CalWorker::checkStop()
{
    if (stopped) { emit log("Calibration stopped by user."); emit finished(false, "stopped"); }
    return stopped;
}

static std::vector<int> parsePorts(const QString &s)
{
    std::vector<int> out;
    foreach (const QString &p, s.split(',', QString::SkipEmptyParts)) {
        bool ok = false;
        int v = p.trimmed().toInt(&ok);
        if (ok && v >= 1 && v <= 4) out.push_back(v);
    }
    return out;
}

static std::vector<Complex> toComplex(const QString &txt)
{
    std::vector<Complex> out;
    QStringList xs = txt.split(',', QString::SkipEmptyParts);
    for (int i = 0; i + 1 < xs.size(); i += 2)
        out.push_back(Complex(xs.at(i).toDouble(), xs.at(i + 1).toDouble()));
    return out;
}

// Restores the LibreCAL port standards on any exit path, so a stopped or failed run does not leave
// the module in the last state the calibration happened to switch to.
struct PortStateGuard {
    SerialCal &cal;
    const QStringList &saved;
    bool done;
    PortStateGuard(SerialCal &c, const QStringList &s) : cal(c), saved(s), done(false) {}
    ~PortStateGuard() { if (!done) cal.restorePortStates(saved); }
};

void CalWorker::run()
{
    emit log("Starting electronic calibration ...");
    emit log(QString::fromUtf8("不使用电子校准件进行隔离校正 / No eCal isolation calibration (EX=0 for SOLT)."));
    if (checkStop()) return;
    if (cfg.av3629) {
        runAv3629();
        return;
    }
    if (cfg.av3656) {
        runAv3656();
        return;
    }

    // ---------- connect ----------
    Scpi scpi;
    if (!scpi.connectAuto(cfg.host, cfg.siclDevice, cfg.vxiDevice, cfg.port, 15000)) {
        emit error("cannot connect to VNA");
        emit finished(false, "VNA connection failed");
        return;
    }
    emit log(QString("VNA via %1").arg(scpi.modeName()));
    const QString idn = scpi.query("*IDN?");
    if (idn.trimmed().isEmpty()) {
        // A link that accepted the TCP/VXI connection but answers nothing is not usable; continuing
        // would calibrate against a zero-point sweep.
        emit error("the instrument did not answer *IDN?; check the connection and try again");
        emit finished(false, "instrument did not identify itself");
        return;
    }
    if (idn.contains("CETC", Qt::CaseInsensitive) ||
        idn.section(',', 1, 1).trimmed().startsWith("AV", Qt::CaseInsensitive)) {
        emit error("CETC instruments must not use the ENA/SNA calibration path; read settings again");
        emit finished(false, "wrong instrument protocol");
        return;
    }
    // The Siglent SNA5000X answers the same SCPI for most of what a calibration needs, but differs in
    // two places: :SENS:DATA:CORR? honours its argument (so the trace need not be re-defined) and
    // there is no :SENS:CORR:TYPE query at all.
    const bool isSna = idn.contains("Siglent", Qt::CaseInsensitive);
    emit log(QString("VNA: %1").arg(idn));
    if (isSna)
        emit log("instrument dialect: Siglent SNA (reads address the S-parameter directly)");
    if (checkStop()) return;

    // A SNA can hold several measurement channels, each with its own sweep and its own coefficient
    // arrays (verified: writing ED=0.5 to CH1 and ED=0.25 to CH2 leaves both intact, and the
    // correction switch is per channel). The GUI therefore calibrates every channel in turn, one
    // worker per channel; cfg.channel names the one this worker owns.
    // Both families carry several measurement channels, each with its own sweep and coefficients.
    // The GUI gives every worker the channel it owns; without one, fall back to the active channel.
    int chan = cfg.channel;
    if (chan <= 0) {
        const int active = scpi.query(":SERV:CHAN:ACTIVE?").toInt();
        chan = (active > 0) ? active : 1;
    }
    emit log(QString("%1 channel %2: %3 points, %4-%5 GHz")
             .arg(isSna ? "SNA" : "ENA").arg(chan)
             .arg(scpi.query(QString(":SENS%1:SWE:POIN?").arg(chan)).toInt())
             .arg(scpi.query(QString(":SENS%1:FREQ:STAR?").arg(chan)).toDouble() / 1e9, 0, 'f', 3)
             .arg(scpi.query(QString(":SENS%1:FREQ:STOP?").arg(chan)).toDouble() / 1e9, 0, 'f', 3));
    const QString chp = sensPath(chan);

    // Capture the analyzer's sweep state now, before any of it is changed.
    const SavedInstrumentState originalState = saveInstrumentState(scpi, isSna, chan);
    StateGuard stateGuard(scpi, originalState, chan);

    SerialCal cal;
    if (!cal.open(cfg.serialPort)) {
        emit error("cannot open LibreCAL on " + cfg.serialPort);
        emit finished(false, "LibreCAL open failed");
        return;
    }
    emit log(QString("LibreCAL: %1").arg(cal.identify()));
    if (checkStop()) return;

    // Remember which standards the module was switching before the run: the calibration drives all
    // four ports and would otherwise leave them all at NONE.
    const QStringList originalPorts = cal.portStates();
    emit log(QString("LibreCAL port states: %1").arg(originalPorts.join(" / ")));
    PortStateGuard portGuard(cal, originalPorts);

    // ---------- sweep: use the instrument's current settings ----------
    // The point count and frequency range are NEVER written here. Coefficient arrays are locked to
    // the sweep, and changing the point count afterwards would make the instrument interpolate them.
    // Everything below reads the current values and uses them as-is.
    const int actualPoints = scpi.query(chp + ":SWE:POIN?").toInt();
    const double sweepS = scpi.query(chp + ":SWE:TIME?").toDouble();
    const int actualIfbw = qRound(scpi.query(chp + ":BAND:RES?").toDouble());
    const QString actualStart = scpi.query(chp + ":FREQ:STAR?");
    const QString actualStop = scpi.query(chp + ":FREQ:STOP?");
    emit log(QString("using instrument sweep: %1 points, %2 MHz - %3 MHz, IFBW %4 Hz, %5 s/sweep")
             .arg(actualPoints)
             .arg(actualStart.toDouble() / 1e6, 0, 'f', 3)
             .arg(actualStop.toDouble() / 1e6, 0, 'f', 3)
             .arg(actualIfbw).arg(sweepS, 0, 'f', 3));
    // A low IFBW sweep is slow: 51 s at 1601 points / 30 Hz, against a link opened with a 15 s I/O
    // timeout. TRIG:SING and *OPC? do not return until the sweep is done, so a too-short timeout
    // loses the answer and the channel looks like it has no data. Reopen the link with a timeout
    // that covers several sweeps before any measurement.
    {
        const int wantMs = qMax(15000, (int)(sweepS * 3000.0) + 5000);
        if (wantMs > 15000) {
            emit log(QString("sweep %1 s: reopening the VNA link with a %2 s I/O timeout")
                     .arg(sweepS, 0, 'f', 3).arg(wantMs / 1000.0, 0, 'f', 0));
            scpi.close();
            if (!scpi.connectAuto(cfg.host, cfg.siclDevice, cfg.vxiDevice, cfg.port, wantMs)) {
                emit error("cannot reopen the VNA link with a longer timeout");
                emit finished(false, "reconnect failed");
                return;
            }
        }
    }
    if (actualPoints < 2) {
        emit error(QString("instrument reports %1 sweep points").arg(actualPoints));
        emit finished(false, "bad point count");
        return;
    }
    // Only the settings needed for raw measurement are changed; StateGuard restores them all.
    scpi.write(chp + ":CORR:STAT 0");
    // The SNA is sampled from a free-running sweep. On this unit TRIG:SING + *OPC? returns the sweep
    // that was already finished, so reads came back one standard late; free-running reads with a
    // settle wait were correct every time. The ENA keeps its verified manual-trigger path.
    scpi.write(isSna ? ":TRIG:SOUR INT" : ":TRIG:SOUR MAN");
    if (isSna) {
        scpi.write(":INIT:CONT 1");
    } else {
        // One trigger source serves every channel. Narrow the trigger scope to the active channel
        // and make the channel being calibrated active, so TRIG:SING sweeps only that channel;
        // otherwise every other channel in the Initiate state sweeps too (5.2 s per sweep at 1601
        // points / 300 Hz, once per stimulus port).
        scpi.write(QString(":DISP:WIND%1:ACT").arg(chan));
        scpi.write(":TRIG:SCOP ACT");
        scpi.write(QString(":INIT%1:CONT 1").arg(chan));
        // One trace is enough for the raw reads. Left at the operator's traces, every TRIG:SING
        // would sweep one stimulus port per displayed trace (CH3 has four). Restored at the end.
        scpi.write(QString(":CALC%1:PAR:COUN 1").arg(chan));
    }
    QThread::msleep(300);

    // ---------- frequency axis ----------
    // The grid comes from the instrument itself; no assumed linear spacing. On the SNA the channel
    // is named explicitly: :CALC:DATA:XAXIS? follows the active channel, which would mix grids if a
    // different channel were calibrated.
    std::vector<double> freqs;
    {
        QString txt = isSna ? scpi.query(chp + ":FREQ:DATA?")
                            : scpi.query(QString(":CALC%1:DATA:XAXIS?").arg(chan));
        QStringList xs = txt.split(',', QString::SkipEmptyParts);
        for (int i = 0; i < xs.size(); i++) freqs.push_back(xs.at(i).toDouble());
    }
    if ((int)freqs.size() != actualPoints) {
        emit error(QString("axis has %1 points, sweep has %2").arg(freqs.size()).arg(actualPoints));
        emit finished(false, "bad frequency axis");
        return;
    }
    // The effective point count for this run is what the instrument actually has.
    const int cfgPoints = actualPoints;

    const std::vector<int> ports = parsePorts(cfg.ports);
    if (ports.empty()) { emit error("no port selected"); emit finished(false, "bad ports"); return; }
    const bool singlePort = (ports.size() == 1);
    if (singlePort)
        emit log(QString("single-port calibration on port %1 (no through needed)").arg(ports[0]));

    // The LibreCAL's FACTORY data has a finite range (9 kHz - 8.5 GHz on this module). Outside it the
    // reference would have to be extrapolated, which is not a calibration at all, so refuse early --
    // before any standard is measured.
    {
        CoeffTable probe = cal.coefficients(cfg.coefficientSet,
                                            SerialCal::coefficientName("OPEN", ports[0], 0));
        if (!probe.isEmpty()) {
            const double lo = probe.first().at(0);
            const double hi = probe.last().at(0);
            if (freqs.front() < lo - 1.0 || freqs.back() > hi + 1.0) {
                emit error(QString("the sweep %1-%2 GHz is outside the LibreCAL coefficient range "
                                   "%3-%4 GHz; narrow the sweep or choose a channel that stays "
                                   "inside it")
                           .arg(freqs.front() / 1e9, 0, 'f', 3)
                           .arg(freqs.back() / 1e9, 0, 'f', 3)
                           .arg(lo / 1e9, 0, 'f', 3)
                           .arg(hi / 1e9, 0, 'f', 3));
                emit finished(false, "sweep outside the LibreCAL coefficient range");
                return;
            }
            emit log(QString("LibreCAL coefficients cover %1-%2 GHz")
                     .arg(lo / 1e9, 0, 'f', 3).arg(hi / 1e9, 0, 'f', 3));
        }
    }

    auto readParam = [&](const QString &sparam) -> std::vector<Complex> {
        // The ENA ignores the argument of :SENS:DATA:CORR? and returns the selected trace, so PAR1
        // has to be re-defined first. The SNA honours the argument, so its display is left alone.
        if (!isSna) {
            scpi.write(QString(":CALC%1:PAR1:DEF %2").arg(chan).arg(sparam));
            scpi.write("TRIG:SING");
            scpi.query("*OPC?");
            QThread::msleep(120);
        } else {
            // Free-running sweep: give it a few sweeps since the standard was switched, then read.
            QThread::msleep(250);
        }
        return toComplex(scpi.query(QString("%1:DATA:CORR? %2").arg(chp, sparam)));
    };

    int step = cfg.stepOffset;

    // ---- does this channel measure reflection at all? ----
    // A channel set up for transmission only (S21 in the analyzer's measurement menu) answers a
    // reflection query with a single invalid value. Such a channel cannot take a 2-port SOLT
    // calibration, but a response (thru) calibration needs only S21 and is what the analyzer itself
    // offers for this case.
    {
        std::vector<Complex> probeR = readParam(QString("S%1%1").arg(ports[0]));

        // A channel that is not sweeping returns the same sample forever, which makes every standard
        // look identical and the calibration meaningless. Two samples a second apart that are
        // bit-identical mean the data is frozen (measured on this unit: channels without a trace, or
        // while the analyzer holds the channel). Such a channel is reported and skipped so the other
        // channels still get calibrated.
        {
            QThread::msleep(isSna ? 1200 : 250);
            std::vector<Complex> again = readParam(QString("S%1%1").arg(ports[0]));
            if (!probeR.empty() && probeR.size() == again.size() && probeR.front() == again.front()) {
                const QString why = QString("channel %1 data is not updating (the same value %2 twice); "
                                            "show a trace for this channel or start its sweep, then "
                                            "recalibrate")
                                    .arg(chan).arg(std::abs(probeR.front()), 0, 'f', 6);
                emit error(why);
                for (int i = 0; i < (int)ports.size() * 3; i++)
                    emit stepDone(step + i, false);
                for (size_t a = 0; a < ports.size(); a++)
                    for (size_t b = a + 1; b < ports.size(); b++)
                        emit stepDone(step + (int)ports.size() * 3, false);
                emit finished(true, QString("channel %1 skipped: data not updating").arg(chan));
                return;
            }
        }

        const bool haveReflection = ((int)probeR.size() == cfgPoints);

        // The GUI decides which calibration each channel gets: level 0 means "response (thru)", used
        // when this channel should cover the transmission path instead of a duplicate reflection cal.
        const bool wantResponse = (cfg.level == 0) || !haveReflection;
        if (wantResponse && ports.size() >= 2) {
            const int pa = ports[0], pb = ports[1];
            std::vector<Complex> probeT = readParam(QString("S%1%2").arg(pb).arg(pa));
            if ((int)probeT.size() != cfgPoints) {
                emit error(QString("port %1: the channel measures neither S%2%2 nor S%3%2, so nothing "
                                   "can be calibrated here")
                           .arg(pa).arg(pa).arg(pb));
                emit finished(false, "channel measures no usable S-parameter");
                return;
            }
            emit log(QString("running a response (thru) calibration from port %1 to port %2 "
                             "(this channel covers the transmission path)")
                     .arg(pa).arg(pb));

            // The reflection steps cannot be measured on this channel; mark them so the table is
            // honest, then use the through row.
            for (int i = 0; i < (int)ports.size() * 3; i++)
                emit stepDone(step + i, false);
            const int thruStep = step + (int)ports.size() * 3;
            emit stepStart(thruStep);

            for (int q = 1; q <= 4; q++) cal.setPort(q, "NONE");
            cal.setPort(pa, "THROUGH", pb);
            QThread::msleep(isSna ? 900 : 300);
            std::vector<Complex> m21 = readParam(QString("S%1%2").arg(pb).arg(pa));

            CoeffTable tt = cal.coefficients(cfg.coefficientSet,
                                             SerialCal::coefficientName("THROUGH", pa, pb));
            std::vector<Complex> s21 = interpCoeff(tt, freqs, 1);
            if ((int)m21.size() != cfgPoints || (int)s21.size() != cfgPoints) {
                emit error(QString("response calibration: measured %1 points, reference %2")
                           .arg(m21.size()).arg(s21.size()));
                emit finished(false, "response calibration data incomplete");
                return;
            }

            // The analyzer divides by ET for a response calibration: verified on the hardware that
            // writing ET = measured/reference makes the corrected S21 equal the reference.
            std::vector<Complex> et(m21.size());
            for (size_t i = 0; i < m21.size(); i++)
                et[i] = (std::abs(s21[i]) > 1e-12) ? (m21[i] / s21[i]) : Complex(1, 0);

            scpi.write(chp + ":CORR:STAT 0");
            scpi.write(QString("%1:CORR:COEF:METH:THRU %2,%3").arg(chp).arg(pb).arg(pa));
            QThread::msleep(200);
            scpi.write(coefficientCommand("ET", pb, pa, et, chan));
            scpi.write(chp + ":CORR:COEF:SAVE");
            QThread::msleep(800);
            scpi.query("*OPC?");
            scpi.write(chp + ":CORR:STAT 1");
            emit log(QString("  ET %1->%2 = %3 (%4 points)")
                     .arg(pa).arg(pb).arg(et.front().real(), 0, 'f', 6).arg(et.size()));
            emit stepDone(thruStep, true);

            // Verify: measure the through again and compare with the reference.
            QThread::msleep(isSna ? 900 : 300);
            std::vector<Complex> check = readParam(QString("S%1%2").arg(pb).arg(pa));
            double worstR = 0.0;
            for (size_t i = 0; i < check.size() && i < s21.size(); i++)
                worstR = std::max(worstR, std::abs(check[i] - s21[i]));
            emit log(QString("  response calibration worst |dS21| = %1").arg(worstR, 0, 'f', 5));
            stateGuard.completed = true;
            emit finished(true, QString("response (thru) calibration %1->%2 over %3 points, "
                                        "worst error %4")
                                 .arg(pa).arg(pb).arg(cfgPoints).arg(worstR, 0, 'f', 5));
            return;
        }
    }

    std::map<std::string, std::vector<Complex> > raw;
    std::map<std::pair<int,int>, std::vector<Complex> > thruTruth;
    PortTerms terms;
    terms.freqs = freqs;

    const QStringList refl = QStringList() << "OPEN" << "SHORT" << "LOAD";

    // Ports that actually responded. A port the module is not connected to reads the same value for
    // every standard; it is skipped and reported, so the remaining ports and the other channels still
    // get calibrated.
    std::vector<int> okPorts;

    // ---------- reflection standards ----------
    for (size_t pi = 0; pi < ports.size(); pi++) {
        const int port = ports[pi];
        std::vector<Complex> meas[3];
        bool portUsable = true;
        int stepsTaken = 0;
        for (int si = 0; si < 3 && portUsable; si++) {
            if (checkStop()) return;
            emit stepStart(step + stepsTaken);
            emit log(QString("  P%1 %2 ...").arg(port).arg(refl[si]));
            for (int q = 1; q <= 4; q++) if (q != port) cal.setPort(q, "NONE");
            cal.setPort(port, refl[si]);
            // The relay reports its new state within ~2 ms, but the analyzer needs a few sweeps to
            // show it: 900 ms measured reliably on the SNA, 300 ms is enough on the ENA.
            QThread::msleep(isSna ? 900 : 300);
            meas[si] = readParam(QString("S%1%1").arg(port));
            // Check the length before touching the data: a channel that does not measure this
            // parameter answers with a single invalid value, and indexing an empty vector is
            // undefined behaviour (it hung the worker instead of reporting the problem).
            if ((int)meas[si].size() != cfgPoints) {
                emit error(QString("P%1 %2: got %3 points instead of %4; this channel does not "
                                   "measure S%1%1 -- skipping port %1")
                           .arg(port).arg(refl[si]).arg(meas[si].size()).arg(cfgPoints));
                portUsable = false;
                break;
            }
            for (int retry = 0; retry < 6; retry++) {
                const double mag = std::abs(meas[si].front());
                bool plausible = true;
                if (refl[si] == "OPEN")  plausible = mag > 0.85;
                else if (refl[si] == "SHORT") plausible = mag > 0.55;
                else plausible = mag < 0.35;
                if (plausible) break;
                // If the reading is identical to the previous standard it is not a settling problem:
                // the module is not switching this port at all, so retrying only wastes time.
                if (si > 0 && std::abs(meas[si].front() - meas[si - 1].front()) < 0.005) {
                    emit log(QString("    |S|=%1 is unchanged from %2, port %3 is not switching")
                             .arg(mag, 0, 'f', 4).arg(refl[si - 1]).arg(port));
                    break;
                }
                emit log(QString("    |S|=%1 does not look like %2, retry %3")
                         .arg(mag, 0, 'f', 4).arg(refl[si]).arg(retry + 1));
                QThread::msleep(1500);
                meas[si] = readParam(QString("S%1%1").arg(port));
                if ((int)meas[si].size() != cfgPoints) { portUsable = false; break; }
            }
            if (!portUsable) break;
            emit log(QString("    |S| = %1").arg(std::abs(meas[si].front()), 0, 'f', 4));
            emit stepDone(step + stepsTaken, true);
            stepsTaken++;
        }

        // A port the module is not connected to reads the same value for every standard.
        if (portUsable && stepsTaken == 3) {
            const double d01 = std::abs(meas[0].front() - meas[1].front());
            const double d12 = std::abs(meas[1].front() - meas[2].front());
            const double d02 = std::abs(meas[0].front() - meas[2].front());
            const double spread = std::max(std::max(d01, d12), d02);
            if (spread < 0.02) {
                emit error(QString("port %1: OPEN, SHORT and LOAD all read %2 -- the LibreCAL is not "
                                   "switching this port, so it is skipped. Check that the module is "
                                   "connected to it and that the port is enabled on the instrument.")
                           .arg(port).arg(std::abs(meas[0].front()), 0, 'f', 4));
                portUsable = false;
            }
        }

        if (!portUsable) {
            // The steps of this port that were not measured stay marked as failed.
            while (stepsTaken < 3) {
                emit stepDone(step + stepsTaken, false);
                stepsTaken++;
            }
            step += 3;
            emit log(QString("  port %1 skipped").arg(port));
            continue;
        }

        // truth for this port
        CoeffTable tOpen  = cal.coefficients(cfg.coefficientSet, SerialCal::coefficientName("OPEN", port, 0));
        CoeffTable tShort = cal.coefficients(cfg.coefficientSet, SerialCal::coefficientName("SHORT", port, 0));
        CoeffTable tLoad  = cal.coefficients(cfg.coefficientSet, SerialCal::coefficientName("LOAD", port, 0));
        if (tOpen.isEmpty() || tShort.isEmpty() || tLoad.isEmpty()) {
            emit error(QString("cannot read FACTORY coefficients for port %1").arg(port));
            emit finished(false, "coefficient read failed");
            return;
        }
        std::vector<Complex> ed, es, er;
        if (!solveOnePort(meas[0], meas[1], meas[2],
                          interpCoeff(tOpen, freqs), interpCoeff(tShort, freqs), interpCoeff(tLoad, freqs),
                          ed, es, er)) {
            emit error(QString("port %1: solve failed").arg(port));
            emit finished(false, "solve failed");
            return;
        }
        terms.ed[port] = ed; terms.es[port] = es; terms.er[port] = er;
        emit log(QString("  P%1 solved: ED=%2 ES=%3 ER=%4").arg(port)
                 .arg(ed.front().real(), 0, 'f', 4).arg(es.front().real(), 0, 'f', 4)
                 .arg(er.front().real(), 0, 'f', 4));
        okPorts.push_back(port);
        step += 3;
    }

    if (okPorts.empty()) {
        emit error("no port responded to the calibration standards; nothing was calibrated");
        emit finished(false, "no usable port on this channel");
        return;
    }
    if (okPorts.size() < ports.size()) {
        QStringList kept;
        foreach (int p, okPorts) kept << QString::number(p);
        emit log(QString("  only port(s) %1 responded; the others are skipped").arg(kept.join(",")));
    }
    // Everything below works on the ports that responded.
    terms.ports = okPorts;

    // ---------- through pairs ----------
    for (size_t a = 0; a < okPorts.size(); a++) {
        for (size_t b = a + 1; b < okPorts.size(); b++) {
            if (checkStop()) return;
            const int pa = okPorts[a], pb = okPorts[b];
            emit stepStart(step);
            emit log(QString("  THRU %1-%2 ...").arg(pa).arg(pb));
            for (int q = 1; q <= 4; q++) cal.setPort(q, "NONE");
            cal.setPort(pa, "THROUGH", pb);
            // The through routes two relay paths (one on each port), so keep a slightly larger
            // margin than for the reflection standards.
            QThread::msleep(isSna ? 900 : 300);

            std::vector<Complex> m11 = readParam(QString("S%1%1").arg(pa));
            std::vector<Complex> m21 = readParam(QString("S%1%2").arg(pb).arg(pa));   // S<pb><pa>
            std::vector<Complex> m12 = readParam(QString("S%1%2").arg(pa).arg(pb));   // S<pa><pb>
            std::vector<Complex> m22 = readParam(QString("S%1%1").arg(pb));

            const size_t want = (size_t)cfgPoints;
            if (m11.size() != want || m21.size() != want || m12.size() != want || m22.size() != want) {
                emit error(QString("THRU %1-%2: trace sizes %3/%4/%5/%6, expected %7")
                           .arg(pa).arg(pb).arg(m11.size()).arg(m21.size())
                           .arg(m12.size()).arg(m22.size()).arg(want));
                emit finished(false, "through trace incomplete");
                return;
            }

            CoeffTable tThru = cal.coefficients(cfg.coefficientSet,
                                                SerialCal::coefficientName("THROUGH", pa, pb));
            if (tThru.isEmpty()) {
                emit error(QString("cannot read THROUGH %1-%2").arg(pa).arg(pb));
                emit finished(false, "coefficient read failed");
                return;
            }
            std::vector<Complex> s11 = interpCoeff(tThru, freqs, 0);
            std::vector<Complex> s21 = interpCoeff(tThru, freqs, 1);
            std::vector<Complex> s12 = interpCoeff(tThru, freqs, 2);
            std::vector<Complex> s22 = interpCoeff(tThru, freqs, 3);
            if (s21.empty() || std::abs(s21.front()) < 1e-9) {
                // a one-port table only carries s11
                s21.assign(freqs.size(), Complex(1, 0));
                s12.assign(freqs.size(), Complex(1, 0));
                s22.assign(freqs.size(), Complex(0, 0));
            }
            if (s11.size() != want) s11.assign(want, Complex(0, 0));
            if (s21.size() != want) s21.assign(want, Complex(1, 0));
            if (s12.size() != want) s12.assign(want, Complex(1, 0));
            if (s22.size() != want) s22.assign(want, Complex(0, 0));
            thruTruth[std::make_pair(pa, pb)] = s21;      // keep for the verification pass

            // direction pa -> pb
            std::vector<Complex> el_ba, et_ba, el_ab, et_ab;
            if (!solveLoadMatch(m11, terms.ed[pa], terms.es[pa], terms.er[pa], s11, s21, s12, s22, el_ba) ||
                !solveLoadMatch(m22, terms.ed[pb], terms.es[pb], terms.er[pb], s22, s12, s21, s11, el_ab) ||
                !solveTransTracking(m21, s11, s21, s12, s22, terms.es[pa], el_ba, et_ba) ||
                !solveTransTracking(m12, s22, s12, s21, s11, terms.es[pb], el_ab, et_ab)) {
                emit error(QString("THRU %1-%2: solve failed").arg(pa).arg(pb));
                emit finished(false, "through solve failed");
                return;
            }
            terms.el[pb][pa] = el_ba; terms.et[pb][pa] = et_ba;
            terms.el[pa][pb] = el_ab; terms.et[pa][pb] = et_ab;

            emit log(QString("    ET %1->%2 = %3").arg(pa).arg(pb)
                     .arg(et_ba.empty() ? 0.0 : et_ba.front().real(), 0, 'f', 4));
            emit stepDone(step++, true);
        }
    }

    if (checkStop()) return;

    // ---- optional transmission on top of the 1-port calibration ----
    // An enhanced-response (ERES) calibration applies the reflection terms AND the transmission
    // tracking, verified on this unit: with ER = 1 the reflection was untouched and the corrected
    // S21 matched the reference to 0.002. That is the most a channel measuring S11 and S21 can get.
    bool eres = false;
    int etR = 0, etS = 0;
    std::vector<Complex> etVals;
    if (cfg.level == 3 && okPorts.size() == 1) {
        const int p = okPorts[0];
        const int other = (p == 1) ? 2 : 1;
        const QString tq = scpi.query(QString("%1:DATA:CORR? S%2%3").arg(chp).arg(other).arg(p));
        if (tq.count(',') + 1 == 2 * cfgPoints) {
            emit stepStart(step);
            emit log(QString("  THRU %1-%2 (for the enhanced-response term) ...").arg(p).arg(other));
            for (int q = 1; q <= 4; q++) cal.setPort(q, "NONE");
            cal.setPort(p, "THROUGH", other);
            QThread::msleep(isSna ? 900 : 300);
            std::vector<Complex> m = readParam(QString("S%1%2").arg(other).arg(p));
            CoeffTable tt = cal.coefficients(cfg.coefficientSet,
                                             SerialCal::coefficientName("THROUGH", p, other));
            std::vector<Complex> t21 = interpCoeff(tt, freqs, 1);
            if ((int)m.size() == cfgPoints && (int)t21.size() == cfgPoints) {
                etVals.resize(m.size());
                for (size_t i = 0; i < m.size(); i++)
                    etVals[i] = (std::abs(t21[i]) > 1e-12) ? (m[i] / t21[i]) : Complex(1, 0);
                eres = true;
                etR = other;
                etS = p;
                emit log(QString("  ET %1->%2 = %3").arg(p).arg(other).arg(etVals.front().real(), 0, 'f', 6));
                emit stepDone(step, true);
            } else {
                emit stepDone(step, false);
            }
        }
    }

    // ---------- write coefficients ----------
    emit log("writing coefficients ...");
    QStringList okList;
    foreach (int p, okPorts) okList << QString::number(p);
    scpi.write(chp + ":CORR:STAT 0");
    if (eres)
        scpi.write(QString("%1:CORR:COEF:METH:ERES %2,%3").arg(chp).arg(etR).arg(etS));
    else
        scpi.write(QString("%1:CORR:COEF:METH:SOLT%2 %3")
                   .arg(chp).arg(okPorts.size()).arg(okList.join(",")));
    QThread::msleep(200);

    int arrays = 0;
    for (size_t i = 0; i < okPorts.size(); i++) {
        const int p = okPorts[i];
        scpi.write(coefficientCommand("ED", p, p, terms.ed[p], chan));
        scpi.write(coefficientCommand("ES", p, p, terms.es[p], chan));
        scpi.write(coefficientCommand("ER", p, p, terms.er[p], chan));
        arrays += 3;
    }
    if (eres) {
        scpi.write(coefficientCommand("ET", etR, etS, etVals, chan));
        arrays += 1;
    }
    const auto zeroEX = NoIsolation::zeros(freqs.size());
    for (size_t i = 0; i < okPorts.size(); i++) {
        for (size_t j = 0; j < okPorts.size(); j++) {
            if (i == j) continue;
            const int r = okPorts[i], s = okPorts[j];
            scpi.write(coefficientCommand("EL", r, s, terms.el[r][s], chan));
            scpi.write(coefficientCommand("ET", r, s, terms.et[r][s], chan));
            if (!scpi.write(coefficientCommand("EX", r, s, zeroEX, chan))) {
                stateGuard.completed = true; // do not re-enable a partial calibration
                scpi.write(chp + ":CORR:STAT 0");
                emit finished(false, QString("CH%1: cannot clear EX,%2,%3").arg(chan).arg(r).arg(s));
                return;
            }
            arrays += 3;
        }
    }
    scpi.write(chp + ":CORR:COEF:SAVE");
    QThread::msleep(800);
    scpi.query("*OPC?");
    // Mandatory even if optional THROUGH verification is unchecked.
    for (int r : okPorts) for (int s : okPorts) {
        if (r==s) continue;
        const QString key=QString("EX,%1,%2").arg(r).arg(s);
        if (!NoIsolation::cleared(scpi.query(chp+":CORR:COEF? "+key), cfgPoints)) {
            stateGuard.completed = true; // preserve the requested OFF state on error
            scpi.write(chp + ":CORR:STAT 0");
            emit finished(false, QString("CH%1: %2 zero readback failed; check correction state").arg(chan).arg(key));
            return;
        }
    }
    scpi.write(chp + ":CORR:STAT 1");
    // One channel carries one calibration type: measured on this unit, a transmission term written
    // alongside SOLT1 is stored but NOT applied (corrected S21 stayed at the raw value). Say so when
    // this channel also measures a transmission path, so nobody assumes it was corrected.
    if (isSna && okPorts.size() == 1) {
        const int p = okPorts[0];
        const int other = (p == 1) ? 2 : 1;
        const QString txy = scpi.query(QString("%1:DATA:CORR? S%2%3").arg(chp).arg(other).arg(p));
        if (txy.count(',') + 1 == 2 * cfgPoints)
            emit log(QString("  note: this channel also measures S%1%2, which a 1-port calibration "
                             "cannot correct; give the transmission path its own channel to have it "
                             "calibrated (response/thru).").arg(other).arg(p));
    }
    emit log(QString("  %1 coefficient arrays written").arg(arrays));

    // ---------- verify ----------
    // The through truth was already read while measuring; reuse it instead of reading the
    // LibreCAL again for every pair. Optional: the operator can skip it to shorten the run.
    double worst = 0.0;
    const bool doVerify = cfg.verify;
    if (!doVerify) {
        emit log("skipping verification (disabled by operator)");
    } else {
        emit log("verifying ...");
    }

    if (doVerify && okPorts.size() == 1) {
        // No through exists for one port: re-measure each reflection standard with correction on
        // and compare against its FACTORY value.
        const int p = okPorts[0];
        for (int si = 0; si < 3; si++) {
            if (checkStop()) return;
            for (int q = 1; q <= 4; q++) cal.setPort(q, "NONE");
            cal.setPort(p, refl[si]);
            QThread::msleep(800);
            CoeffTable t = cal.coefficients(cfg.coefficientSet,
                                            SerialCal::coefficientName(refl[si], p, 0));
            std::vector<Complex> want = interpCoeff(t, freqs, 0);
            std::vector<Complex> got = readParam(QString("S%1%1").arg(p));
            double localWorst = 0.0;
            for (size_t i = 0; i < got.size() && i < want.size(); i++)
                localWorst = std::max(localWorst, std::abs(got[i] - want[i]));
            worst = std::max(worst, localWorst);
            emit log(QString("  P%1 %2 worst |dS11| = %3").arg(p).arg(refl[si]).arg(localWorst, 0, 'f', 5));
        }
    } else if (doVerify) {
        for (size_t a = 0; a < okPorts.size(); a++) {
            for (size_t b = a + 1; b < okPorts.size(); b++) {
                if (checkStop()) return;
                const int pa = okPorts[a], pb = okPorts[b];
                for (int q = 1; q <= 4; q++) cal.setPort(q, "NONE");
                cal.setPort(pa, "THROUGH", pb);
                QThread::msleep(800);
                std::vector<Complex> want = thruTruth[std::make_pair(pa, pb)];
                if (want.empty()) want = std::vector<Complex>(freqs.size(), Complex(1, 0));
                std::vector<Complex> got = readParam(QString("S%1%2").arg(pb).arg(pa));   // S<pb><pa>
                double localWorst = 0.0;
                for (size_t i = 0; i < got.size() && i < want.size(); i++)
                    localWorst = std::max(localWorst, std::abs(got[i] - want[i]));
                worst = std::max(worst, localWorst);
                emit log(QString("  THRU %1-%2 worst |dS21| = %3").arg(pa).arg(pb).arg(localWorst, 0, 'f', 5));
            }
        }
    }

    // Put the module back the way it was found instead of leaving every port at NONE.
    cal.restorePortStates(originalPorts);
    portGuard.done = true;
    cal.close();

    // The calibration type is deliberately left as written by this run.
    //
    // Measured on the hardware: ANY :SENS1:CORR:COEF:METH:SOLTn command re-initialises the
    // coefficient arrays, even when it repeats exactly the type and ports already in effect. The
    // run therefore ends with the instrument reporting the ports it just calibrated; re-sending the
    // earlier declaration to restore the port display silently threw the calibration away
    // (ED read back as 0 while the type still said SOLT1).
    //
    // The consequence to be aware of: when more ports are calibrated than were declared before, the
    // instrument keeps showing the calibrated set afterwards. The mismatch warning in the GUI tells
    // the operator this will happen before the run starts.

    // Leave correction on with the fresh coefficients; StateGuard keeps it that way on success.
    stateGuard.completed = true;

    if (doVerify)
        emit finished(true, QString(eres ? "reflection + transmission calibration over %2 points, "
                                        "worst error %3"
                                  : "%1-port calibration over %2 points, worst error %3")
                             .arg(okPorts.size()).arg(cfgPoints).arg(worst, 0, 'f', 5));
    else
        emit finished(true, QString(eres ? "reflection + transmission calibration over %2 points "
                                        "(verification skipped)"
                                  : "%1-port calibration over %2 points (verification skipped)")
                             .arg(okPorts.size()).arg(cfgPoints));
}
