// CETC41 AV3656B 1.3.0, one configured channel per worker.
// See docs/av3656b.md. Never use the ENA read, trigger or coefficient paths here.
#include "calworker.h"
#include "scpi.h"
#include "serialcal.h"
#include "solver.h"
#include "thrucheck.h"
#include "noisolation.h"
#include <QMap>
#include <QSet>
#include <QUuid>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <exception>

namespace {
typedef std::vector<Complex> Trace;
const char *const params[] = {"S11", "S21", "S12", "S22"}; // FACTORY through order
const char *const standards[] = {"OPEN", "SHORT", "LOAD"};
// SCORR1..12, forward then reverse. Keys use response,stimulus order.
const char *const keys[] = {"ED,1,1", "ES,1,1", "ER,1,1", "EX,2,1", "EL,2,1", "ET,2,1",
                            "ED,2,2", "ES,2,2", "ER,2,2", "EX,1,2", "EL,1,2", "ET,1,2"};
const int es22 = 7, et12 = 11;
const double verificationLimit = 0.05; // acceptance guard, not an uncertainty specification
const char *const preferredSeed = "LibreCAL-preferred.cst";

void require(bool ok, const QString &why)
{
    if (!ok) throw why;
}

double number(const QString &field)
{
    bool ok = false;
    const double n = field.toDouble(&ok);
    require(ok && std::isfinite(n) && std::abs(n) < 1e30,
            "invalid numeric reply: " + field.left(100));
    return n;
}

bool flag(const QString &reply)
{
    const QString s = reply.trimmed().toUpper();
    require(s == "ON" || s == "OFF" || s == "1" || s == "0", "invalid switch state: " + s);
    return s == "ON" || s == "1";
}

QString payload(const Trace &trace)
{
    QStringList parts;
    for (const Complex &z : trace)
        parts << QString::number(z.real(), 'e', 11) << QString::number(z.imag(), 'e', 11);
    return parts.join(',');
}

class AvSession {
    CalWorker &worker;
    const CalWorker::Config &cfg;
    const std::atomic<bool> &stop;
    Scpi vna;
    SerialCal cal;
    QString selected, serialError, activeName, originalName;
    int active = 0, window = 0;
    QSet<int> originalWindows;
    QMap<int, bool> initialWindowMax;
    QMap<QString, QString> original, added;
    QMap<int, QString> traces;
    QStringList portStates;
    QMap<QString, QStringList> names;
    bool continuous = false, correction = false, restoreVna = false, restoreCal = false;
    bool writing = false, touchedTarget = false;
    bool seedLoaded = false;
    bool seedGenerationAttempt = false;
    QString generatedSeed;
    QString initBackup = "LibreCAL-before-init.cst";
    int step = -1;
    std::vector<double> axis;
    Trace osl[2][3], thru[4], terms[12];
    double worst = 0;

    void checkpoint() const { require(!stop.load(), "Calibration stopped by user"); }

    void waitMs(int ms) const
    {
        while (ms > 0) {
            checkpoint();
            QThread::msleep(std::min(100, ms));
            ms -= 100;
        }
    }

    QString query(const QString &cmd)
    {
        const QString answer = vna.query(cmd).trimmed();
        require(!answer.isEmpty(), "AV3656B did not answer " + cmd);
        return answer;
    }

    bool clean(const QString &e) const
    {
        const QString lower = e.toLower();
        return lower == "no errors" || lower == "no error" || e == QString::fromUtf8("没有错误") ||
               e == QString::fromUtf8("无错误") || e == "0" || e.startsWith("0,") || e.startsWith("+0,");
    }

    void check(const QString &where)
    {
        const QString e = query("SYST:ERR?");
        require(clean(e), where + ": " + e);
    }

    void write(const QString &cmd, int pause = 0)
    {
        require(vna.write(cmd), "AV3656B write failed: " + cmd.left(48));
        if (pause) QThread::msleep(pause);
        check(cmd.left(48));
    }

    QString calc(int channel = 0) const { return QString("CALC%1:").arg(channel ? channel : cfg.channel); }
    QString sens() const { return QString("SENS%1:").arg(cfg.channel); }

    static bool safeName(const QString &name)
    {
        if (name.isEmpty()) return false;
        for (QChar c : name)
            if (c.unicode() < 32 || c.unicode() > 126 || c == '"' || c == ';') return false;
        return true;
    }

    static bool noSelection(QString s)
    {
        s = s.trimmed().toLower();
        if (s.endsWith('.') || s.endsWith(QChar(0x3002))) s.chop(1);
        return s == "no selected measurment" || s == "no selected measurement" ||
            (s.contains(QString::fromUtf8("测量")) && s.contains(QString::fromUtf8("选")) &&
             (s.contains(QString::fromUtf8("没有")) || s.contains(QString::fromUtf8("未选"))));
    }

    QString selection(int ch)
    {
        const QString name = query(calc(ch) + "PAR:SEL?");
        const QString err = query("SYST:ERR?");
        if (ch != active && noSelection(name) && noSelection(err)) return QString();
        require(clean(err) && safeName(name) && !noSelection(name), "cannot save measurement selection: " + err);
        return name;
    }

    void select(const QString &name, int channel = 0)
    {
        require(safeName(name), "invalid measurement name");
        write(calc(channel) + "PAR:SEL \"" + name + "\"", 50);
        require(query(calc(channel) + "PAR:SEL?") == name, "cannot select measurement " + name);
    }

    void correct(bool on)
    {
        // Firmware 1.3.0 can reject a redundant OFF on a fresh channel.
        if (flag(query(sens() + "CORR:STAT?")) == on) return;
        write(sens() + (on ? "CORR:STAT ON" : "CORR:STAT OFF"), 200);
        require(flag(query(sens() + "CORR:STAT?")) == on, "correction switch did not change");
    }

    Trace parse(const QString &cmd, bool countPrefix = false)
    {
        QStringList fields = query(cmd).split(',');
        check(cmd);
        if (countPrefix && fields.size() == 2 * cfg.points + 1 && number(fields.first()) == cfg.points)
            fields.removeFirst();
        require(fields.size() == 2 * cfg.points, cmd + ": incomplete array or missing displayed trace");
        Trace out;
        for (int i = 0; i < fields.size(); i += 2)
            out.push_back(Complex(number(fields[i]), number(fields[i+1])));
        return out;
    }

    void refresh()
    {
        // One completed sweep can still contain stale reverse data after switching a standard.
        for (int i = 0; i < 3; ++i) {
            checkpoint();
            require(vna.write(QString("INIT%1:IMM").arg(cfg.channel)) && query("*OPC?").toInt() == 1, "sweep did not complete");
            waitMs(400);
            check("INIT:IMM");
        }
    }

    Trace trace(const QString &name, bool corrected)
    {
        checkpoint();
        select(name);
        require(flag(query(sens() + "CORR:STAT?")) == corrected, "wrong correction state on " + name);
        return parse(calc() + "DATA? SDATA");
    }

    void sweep()
    {
        require(number(query(sens() + "SWE:POIN?")) == cfg.points && cfg.points >= 2 &&
                number(query(sens() + "BAND:RES?")) == cfg.ifbw && cfg.ifbw > 0,
                "sweep changed; read settings again");
        const QStringList fields = query(sens() + "FREQ:DATA?").split(',');
        require(fields.size() == cfg.points, "invalid frequency axis");
        std::vector<double> grid;
        for (const QString &s : fields) {
            const double f = number(s);
            require(f >= 1e5 && f <= 8.5e9 && (grid.empty() || f > grid.back()), "unsupported frequency grid");
            grid.push_back(f);
        }
        require(std::abs(grid.front() - cfg.startHz) <= 1 && std::abs(grid.back() - cfg.stopHz) <= 1 &&
                (axis.empty() || grid == axis), "frequency grid changed; read settings again");
        axis.swap(grid);
        check("sweep settings");
    }

    QMap<QString, QString> catalogue()
    {
        const QStringList cat = query(calc() + "PAR:CAT?").split(',');
        check("measurement catalogue");
        require(cat.size() % 2 == 0, "invalid measurement catalogue");
        QMap<QString, QString> result;
        for (int i = 0; i < cat.size(); i += 2) {
            const QString name = cat[i].trimmed();
            const QString sp = cat[i+1].trimmed().toUpper();
            require(safeName(name) && !result.contains(name) && !sp.isEmpty(), "invalid measurement entry");
            result.insert(name, sp);
        }
        return result;
    }

    QString win(int w) const { return QString("DISP:WIND%1:").arg(w); }

    QSet<int> ids(int w = 0)
    {
        const QString cmd = w ? win(w) + "CAT?" : QString("DISP:CAT?");
        // A valid empty window replies with just LF. The GBK decoder may return
        // a null QString for zero bytes, so distinguish timeouts via Scpi::error.
        bool transportError = false;
        const auto connection = QObject::connect(&vna, &Scpi::error, [&transportError](const QString &) {
            transportError = true;
        });
        const QString text = vna.query(cmd);
        QObject::disconnect(connection);
        require(!transportError, "cannot read " + cmd);
        check(cmd);
        QSet<int> result;
        if (w && text.isEmpty()) return result;
        for (const QString &s : text.split(',')) {
            const int id = s.trimmed().toInt();
            require(w || id != 33, "Native calibration window 33 detected. Check the instrument panel.");
            require(id >= 1 && id <= (w ? 8 : 32) && !result.contains(id), "invalid " + cmd + " reply: " + text);
            result.insert(id);
        }
        return result;
    }

    void completeTraces()
    {
        QStringList missing;
        for (const char *sp : params) if (!names.contains(sp)) missing << sp;
        // Selecting a temporary trace and deleting it restores an initially unselected channel.
        if (missing.isEmpty() && selected.isEmpty()) missing << "S11";
        if (missing.isEmpty()) return;
        originalWindows = ids();
        int freeId = 1;
        while (freeId <= 32 && originalWindows.contains(freeId)) ++freeId;
        require(freeId <= 32 && !flag(query(win(freeId) + "STAT?")), "no free display window");
        check("free display window");
        checkpoint();
        write(win(freeId) + "STAT ON", 250);
        window = freeId;
        QSet<int> expected = originalWindows;
        expected.insert(window);
        require(ids() == expected && ids(window).isEmpty(),
                "new display window was not empty");
        const QString prefix = "ASST" + QUuid::createUuid().toString().mid(1, 8).toUpper();
        emit worker.log(QString("CH%1: temporary window %2 for %3").arg(cfg.channel).arg(window).arg(missing.join(",")));
        for (const QString &sp : missing) {
            checkpoint();
            const QString name = prefix + sp;
            const int index = traces.size()+1;
            require(!original.contains(name) && !ids(window).contains(index), "temporary trace collision");
            write(calc() + "PAR:DEF '" + name + "'," + sp, 250);
            added.insert(name, sp);
            require(catalogue().value(name) == sp, "cannot verify temporary measurement " + name);
            write(win(window) + QString("TRAC%1:FEED '").arg(index) + name + "'", 250);
            traces.insert(index, name);
            require(ids(window).contains(index), "cannot verify temporary trace " + name);
            names[sp] << name;
        }
    }

    // Only delete slots we created in a previously absent window. Never use DEL:ALL.
    void removeTemporary(QString &failure)
    {
        if (!window) return;
        const QList<QString> owned = added.keys();
        QStringList order;
        for (const QString &name : owned) if (!traces.values().contains(name)) order << name;
        for (int i = traces.size(); i > 0; --i) order << traces.value(i);
        for (const QString &name : order) {
            try {
                const int idx = traces.key(name, 0);
                const QMap<QString, QString> current = catalogue();
                require(current.value(name) == added.value(name), "measurement ownership changed: " + name);
                if (idx) {
                    require(ids().contains(window) && ids(window).contains(idx), "trace ownership changed: " + name);
                    if (selected.isEmpty() && name == order.last()) select(name);
                    write(win(window) + QString("TRAC%1:DEL").arg(idx), 250);
                    require(!ids(window).contains(idx), "trace still present: " + name);
                }
                if (catalogue().value(name) == added.value(name)) write(calc() + "PAR:DEL '" + name + "'", 250);
            } catch (const QString &e) { failure += " Temporary trace cleanup: " + e; }
        }
        try {
            if (ids().contains(window)) {
                require(ids(window).isEmpty(), "refusing to close non-empty window");
                write(win(window) + "STAT OFF", 250);
            }
            require(ids() == originalWindows && catalogue() == original, "catalogues differ after cleanup");
        } catch (const QString &e) { failure += " Window cleanup: " + e; }
    }

    static bool missingChannelReply(const QString &text)
    {
        QString s = text.trimmed();
        while (s.endsWith('.') || s.endsWith(QChar(0x3002))) s.chop(1);
        s.remove('"');
        s.remove('\'');
        s = s.trimmed().toLower();
        if (s == "channel not found") return true;
        return s.contains(QString::fromUtf8("通道")) &&
               (s.contains(QString::fromUtf8("没有")) || s.contains(QString::fromUtf8("未")) ||
                s.contains(QString::fromUtf8("找不到")) || s.contains(QString::fromUtf8("不存在")));
    }

    bool onlyCh1()
    {
        for (int ch = 2; ch <= 64; ++ch) {
            const QString cmd = QString("CALC%1:PAR:CAT?").arg(ch);
            const QString reply = vna.query(cmd).trimmed();
            const QString err = vna.query("SYST:ERR?").trimmed();
            require(!reply.isEmpty() || !err.isEmpty(), "AV3656B channel scan failed: " + cmd);
            if (missingChannelReply(reply) && missingChannelReply(err)) continue;
            return false;
        }
        return true;
    }

    bool memoryHas(const QString &name)
    {
        const QString text = query("MMEM:CAT?");
        check("memory catalogue");
        const QStringList parts = text.split(',');
        require(parts.size() >= 2 && (parts.size() - 2) % 2 == 0, "invalid AV3656B memory catalogue");
        for (int i = 2; i + 1 < parts.size(); i += 2) {
            QString field = parts[i].trimmed();
            field.remove('"');
            field.remove('\'');
            if (field.compare(name, Qt::CaseInsensitive) == 0) return true;
        }
        return false;
    }

    void savePreferredSeed()
    {
        if (memoryHas(preferredSeed)) {
            require(vna.write(QString("MMEM:DEL '%1'").arg(preferredSeed)),
                    "cannot replace AV3656B preferred seed");
            QThread::msleep(300);
            check("preferred seed delete");
        }
        require(vna.write(QString("MMEM:STOR '%1'").arg(preferredSeed)),
                "cannot save AV3656B preferred seed");
        QThread::msleep(1200);
        require(query("*OPC?").toInt() == 1, "preferred seed save did not complete");
        check("preferred seed save");
        require(memoryHas(preferredSeed), "preferred seed file was not created");
    }

    bool canonicalSeedLayout(int *layout = 0)
    {
        if (ids() != (QSet<int>() << 1) || !onlyCh1()) return false;
        const QSet<int> traceSet = ids(1);
        const QMap<QString, QString> cat = catalogue();
        QMap<QString, QString> one;
        one.insert("CH1_WIN1_LINE1_PARAM1", "S11");
        QMap<QString, QString> four = one;
        four.insert("CH1_WIN1_LINE2_PARAM2", "S21");
        four.insert("CH1_WIN1_LINE3_PARAM3", "S12");
        four.insert("CH1_WIN1_LINE4_PARAM4", "S22");
        if (cat == one && traceSet == (QSet<int>() << 1)) {
            if (layout) *layout = 1;
            return true;
        }
        if (cat == four && traceSet == (QSet<int>() << 1 << 2 << 3 << 4)) {
            if (layout) *layout = 4;
            return true;
        }
        return false;
    }

    static bool nativeSaveWarning(const QString &text)
    {
        const QString s = text.toLower();
        return s.contains("can't complete calibration") || s.contains("cannot complete calibration") ||
               s.contains("integrant standard calibration") ||
               (text.contains(QString::fromUtf8("校准")) &&
                (text.contains(QString::fromUtf8("不能完成")) || text.contains(QString::fromUtf8("无法完成"))));
    }

    void switchNativeStandard(int port, const QString &standard)
    {
        checkpoint();
        restoreCal = true;
        cal.release();
        const bool through = standard == "THROUGH";
        cal.setPort(port, standard, through ? 2 : 0);
        const QStringList states = cal.portStates();
        require(serialError.isEmpty(), serialError);
        for (int i = 1; i <= 4; ++i) {
            QString expected = i == port ? standard : QString("NONE");
            if (through && i <= 2) expected = i == 1 ? "THROUGH 2" : "THROUGH 1";
            require(states.value(i - 1) == expected, "LibreCAL did not switch to " + standard);
        }
        waitMs(through ? 3000 : 2000);
    }

    void acquireNative(const QString &stan)
    {
        checkpoint();
        write("INIT:CONT OFF");
        write(sens() + "CORR:COLL " + stan);
        require(vna.write(QString("INIT%1:IMM").arg(cfg.channel)),
                "cannot trigger native calibration sweep");
        require(query("*OPC?").toInt() == 1, "native calibration sweep did not complete");
        check("native " + stan);
    }

    void generateSeed(const QString &selectedName, int kit, bool cont)
    {
        const bool tst = flag(query(sens() + "CORR:TST?"));
        const bool sfor = flag(query(sens() + "CORR:SFOR?"));
        select(selectedName);
        write("INIT:CONT OFF");
        write(sens() + "CORR:COLL:METH SPARSOLT");
        write(sens() + "CORR:TST OFF");
        disableIsolation();
        write(sens() + "CORR:SFOR ON");
        write(sens() + QString("CORR:COLL:CKIT:SEL %1").arg(kit));
        struct NativeStandard { const char *stan; const char *name; };
        const NativeStandard standards[] = {{"STAN1", "OPEN"}, {"STAN2", "SHORT"}, {"STAN3", "LOAD"}};
        for (const NativeStandard &s : standards) {
            switchNativeStandard(1, s.name);
            acquireNative(s.stan);
        }
        write(sens() + "CORR:SFOR OFF");
        for (const NativeStandard &s : standards) {
            switchNativeStandard(2, s.name);
            acquireNative(s.stan);
        }
        write(sens() + "CORR:TST ON");
        switchNativeStandard(1, "THROUGH");
        acquireNative("STAN4");
        require(vna.write(sens() + "CORR:COLL:SAVE"), "cannot save native calibration");
        waitMs(300);
        require(query("*OPC?").toInt() == 1, "native calibration save did not complete");
        const QString savedError = query("SYST:ERR?");
        if (!clean(savedError)) {
            require(nativeSaveWarning(savedError), "native calibration SAVE: " + savedError);
            check("native calibration SAVE");
        }
        require(query(sens() + "CORR:COLL:METH?").toUpper() == "SPARSOLT" &&
                query(sens() + "CORR:COLL:METH:TYPE?").toUpper() == "SOLT2",
                "native calibration did not create a SOLT2 structure");
        emit worker.log("AV3656B: native SOLT2 structure established");
        cal.release();
        require(serialError.isEmpty(), serialError);
        write(sens() + "CORR:TST " + (tst ? "ON" : "OFF"));
        disableIsolation();
        write(sens() + "CORR:SFOR " + (sfor ? "ON" : "OFF"));
        write(sens() + QString("CORR:COLL:CKIT:SEL %1").arg(kit));
        write(cont ? "INIT:CONT ON" : "INIT:CONT OFF");
        select(selectedName);
        check("native seed restore");
        require(query(sens() + "CORR:COLL:METH?").toUpper() == "SPARSOLT" &&
                query(sens() + "CORR:COLL:METH:TYPE?").toUpper() == "SOLT2",
                "native seed paths were not restored");
    }

    void disableIsolation()
    {
        write(sens() + "CORR:ISOL OFF", 150);
        require(!flag(query(sens() + "CORR:ISOL?")), "AV3656B: isolation still enabled");
        check("isolation OFF");
    }

    void initializeFromSeed()
    {
        const int ch = cfg.channel;
        require(ch >= 1 && ch <= 64, "auto-init requires a valid channel");
        int layout = 0;
        const bool canonical = canonicalSeedLayout(&layout);
        QString selectedName = selection(ch);
        if (canonical) {
            require(selectedName == "CH1_WIN1_LINE1_PARAM1" ||
                    (layout == 4 && (selectedName == "CH1_WIN1_LINE1_PARAM1" ||
                                     selectedName == "CH1_WIN1_LINE2_PARAM2" ||
                                     selectedName == "CH1_WIN1_LINE3_PARAM3" ||
                                     selectedName == "CH1_WIN1_LINE4_PARAM4")),
                    "auto-init: unsupported selected measurement");
        } else if (selectedName.isEmpty()) {
            const QMap<QString, QString> cat = catalogue();
            for (auto it = cat.constBegin(); it != cat.constEnd(); ++it) {
                if (it.value().compare("S11", Qt::CaseInsensitive) == 0) {
                    selectedName = it.key();
                    break;
                }
            }
            if (selectedName.isEmpty() && !cat.isEmpty()) selectedName = cat.firstKey();
        }
        require(!selectedName.isEmpty(), "auto-init requires a selected measurement");
        if (!canonical)
            require(onlyCh1(), "auto-init: native COLL:SAVE is disabled for multi-channel states; "
                               "use a saved complete-state seed instead");
        const int kit = query(sens() + "CORR:COLL:CKIT:SEL?").toInt();
        const int points = query(sens() + "SWE:POIN?").toInt();
        const int bw = qRound(query(sens() + "BAND:RES?").toDouble());
        const double start = query(sens() + "FREQ:STAR?").toDouble();
        const double stop = query(sens() + "FREQ:STOP?").toDouble();
        const bool cont = flag(query("INIT:CONT?"));
        const bool corr = flag(query(sens() + "CORR:STAT?"));
        require(points >= 2 && bw >= 1 && std::isfinite(start) && std::isfinite(stop) && start < stop,
                "invalid original AV3656B sweep");
        require(query(sens() + "SWE:TYPE?").toUpper().startsWith("LIN"),
                "auto-init requires a linear sweep");
        require(query("TRIG:SOUR?").toUpper().startsWith("IMM"), "auto-init requires Immediate trigger");
        require(!corr, "turn correction OFF before auto-init");
        const QString seed = layout == 1 ? "LibreCAL-init.cst" : "LibreCAL-init4.cst";
        const bool haveSeed = canonical && memoryHas(seed);
        if (!haveSeed) {
            require(query(sens() + "CORR:COLL:CKIT:NAME?").trimmed() == "85033E",
                    "native seed generation requires calibration kit 85033E");
        }
        require(vna.write(QString("MMEM:STOR '%1'").arg(initBackup)),
                "cannot write AV3656B initialization backup");
        waitMs(1200);
        require(query("*OPC?").toInt() == 1, "initialization backup did not complete");
        check("initialization backup");
        require(memoryHas(initBackup), "initialization backup was not created");
        if (!haveSeed) {
            seedGenerationAttempt = true;
            if (canonical) {
                generatedSeed = seed;
                emit worker.log(QString("AV3656B: seed %1 missing; generating it from native SOLT2 and LibreCAL")
                                .arg(seed));
            } else {
                emit worker.log(QString("AV3656B CH%1: non-standard layout; initializing in place from "
                                        "native SOLT2 and LibreCAL").arg(ch));
            }
            generateSeed(selectedName, kit, cont);
            return;
        }
        emit worker.log(QString("AV3656B: uninitialized CH1; loading %1; backup %2")
                        .arg(seed, initBackup));
        seedLoaded = true;
        require(vna.write(QString("MMEM:LOAD '%1'").arg(seed)), "cannot load AV3656B initialization seed");
        waitMs(2500);
        require(query("*OPC?").toInt() == 1, "initialization seed did not complete");
        check("seed load");
        int afterLayout = 0;
        require(canonicalSeedLayout(&afterLayout) && afterLayout == layout,
                "initialization seed trace layout changed");
        require(query(sens() + "CORR:COLL:METH?").toUpper() == "SPARSOLT" &&
                query(sens() + "CORR:COLL:METH:TYPE?").toUpper() == "SOLT2",
                "initialization seed did not create SOLT2 structure");
        require(query("SERV:CHAN:ACT?").toInt() == ch, "initialization seed changed active channel");
        write(QString("%1CORR:COLL:CKIT:SEL %2").arg(sens()).arg(kit));
        write(QString("%1FREQ:STAR %2").arg(sens()).arg(start, 0, 'g', 12));
        write(QString("%1FREQ:STOP %2").arg(sens()).arg(stop, 0, 'g', 12));
        write(QString("%1SWE:POIN %2").arg(sens()).arg(points));
        write(QString("%1BAND:RES %2").arg(sens()).arg(bw));
        waitMs(500);
        check("restore initialization sweep");
        require(query(sens() + "SWE:POIN?").toInt() == points, "seed point-count restore failed");
        require(std::abs(query(sens() + "FREQ:STAR?").toDouble() - start) <= 1.0 &&
                std::abs(query(sens() + "FREQ:STOP?").toDouble() - stop) <= 1.0,
                "seed frequency restore failed");
        require(std::abs(query(sens() + "BAND:RES?").toDouble() - bw) < 0.5,
                "seed IFBW restore failed");
        require(query(sens() + "CORR:COLL:CKIT:SEL?").toInt() == kit, "seed kit restore failed");
        write(cont ? "INIT:CONT ON" : "INIT:CONT OFF");
        correct(false);
        write(QString("%1PAR:SEL \"%2\"").arg(calc()).arg(selectedName));
        waitMs(200);
        require(query(calc() + "PAR:SEL?").trimmed().remove('"') == selectedName,
                "seed selection restore failed");
        check("seed initialization restore");
    }

    void captureInitialWindowMax()
    {
        initialWindowMax.clear();
        for (int w : ids()) initialWindowMax.insert(w, flag(query(win(w) + "MAX?")));
        check("display window state");
    }

    void restoreInitialWindowMax(QString &failure)
    {
        for (auto it = initialWindowMax.constBegin(); it != initialWindowMax.constEnd(); ++it) {
            try {
                const int w = it.key();
                const bool current = flag(query(win(w) + "MAX?"));
                if (current != it.value())
                    write(win(w) + (it.value() ? "MAX ON" : "MAX OFF"), 100);
            } catch (const QString &e) {
                failure += " Window maximize restore failed: " + e;
            }
        }
    }

    void prepare()
    {
        require(cfg.port == 1024 && cfg.channel >= 1 && cfg.channel <= 64 && cfg.ports == "1,2" && cfg.coefficientSet == "FACTORY",
                "AV3656B requires socket 1024, CH1..64, ports 1,2 and FACTORY");
        require(vna.connectSocket(cfg.host, cfg.port, 60000), "cannot open AV3656B socket");
        const QString idn = query("*IDN?");
        require(Scpi::isAv3656B(idn), "expected CETC41 AV3656B firmware 1.3.0, got " + idn);
        emit worker.log(QString("AV3656B CH%1 via TCP 1024: ").arg(cfg.channel) + idn);
        check("pre-existing instrument error");
        require(!ids().isEmpty(), "No display window available");
        checkpoint();
        require(cal.open(cfg.serialPort) && cal.identify().startsWith("LibreCAL,"), "cannot identify LibreCAL");
        QObject::connect(&cal, &SerialCal::error, [this](const QString &s) { serialError = s; });
        portStates = cal.portStates();
        for (const QString &state : portStates)
            require(state == "NONE" || state == "OPEN" || state == "SHORT" || state == "LOAD" ||
                    (state.startsWith("THROUGH ") && state.mid(8).toInt() >= 1 && state.mid(8).toInt() <= 4),
                    "cannot save LibreCAL port states");
        restoreCal = true;
        // A seed load or a temporary second window can change the original layout.
        captureInitialWindowMax();
        const QString initialMethod = query(sens() + "CORR:COLL:METH?").toUpper();
        const QString initialType = query(sens() + "CORR:COLL:METH:TYPE?").toUpper();
        if (initialMethod == "NONE" && initialType == "NONE") initializeFromSeed();
        else if (initialMethod != "SPARSOLT" || initialType != "SOLT2")
            throw QString("CH not initialized for SOLT2. No coefficients written. Back up all channels first.");
        sweep();
        active = query("SERV:CHAN:ACT?").toInt();
        require(active >= 1 && active <= 64, "invalid active channel");
        activeName = selection(active);
        original = catalogue();
        for (const QString &name : original.keys())
            require(!name.contains("_WIN33_", Qt::CaseInsensitive), "Exit native calibration first");
        require(query(sens() + "CORR:COLL:METH?").toUpper() == "SPARSOLT" &&
                query(sens() + "CORR:COLL:METH:TYPE?").toUpper() == "SOLT2",
                "CH not initialized for SOLT2. No coefficients written. Back up all channels first.");
        selected = active == cfg.channel ? activeName : selection(cfg.channel);
        require(selected.isEmpty() || original.contains(selected), "original trace not found");
        for (auto it = original.constBegin(); it != original.constEnd(); ++it)
            names[it.value()] << it.key();
        originalName = selected.isEmpty() ? original.constBegin().key() : selected;
        continuous = flag(query("INIT:CONT?"));
        correction = flag(query(sens() + "CORR:STAT?"));
        require(query("TRIG:SOUR?").toUpper().startsWith("IMM"), "set trigger source to Immediate");
        check("measurement catalogue");
        checkpoint();
        restoreVna = true;
        write("INIT:CONT OFF");
        completeTraces();
        touchedTarget = true;
        select(originalName);
        // Deliberately probe OFF even when already off, before any upload. Fresh channels
        // can accept both coefficient banks but reject OFF and silently ignore ON.
        require(vna.write(sens() + "CORR:STAT OFF"), "cannot check correction readiness");
        waitMs(200);
        check("CH not ready for external SOLT2; no coefficients written. Back up all channels before native calibration");
        require(!flag(query(sens() + "CORR:STAT?")), "cannot disable correction");
        refresh();
        // DEF alone can leave a named measurement without a trace. SDATA must work before any upload.
        for (const char *sp : params)
            for (const QString &name : names[sp]) trace(name, false);
    }

    CoeffTable reference(const QString &name, int width)
    {
        checkpoint();
        const CoeffTable table = cal.coefficients(cfg.coefficientSet, name);
        require(serialError.isEmpty(), serialError);
        require(table.size() >= 2, "missing FACTORY data: " + name);
        double prev = -1;
        for (const QVector<double> &row : table) {
            require(row.size() == width && row[0] > prev, "invalid FACTORY row: " + name);
            for (double x : row) require(std::isfinite(x), "invalid FACTORY value: " + name);
            prev = row[0];
        }
        require(table.first()[0] <= axis.front() && table.last()[0] >= axis.back(),
                "sweep outside FACTORY range: " + name);
        return table;
    }

    void connectStandard(int port, const QString &standard)
    {
        checkpoint();
        restoreCal = true;
        cal.release();
        const bool through = standard == "THROUGH";
        cal.setPort(port, standard, through ? 2 : 0);
        const QStringList states = cal.portStates();
        require(serialError.isEmpty(), serialError);
        for (int i = 1; i <= 4; ++i) {
            QString expected = i == port ? standard : QString("NONE");
            if (through && i <= 2) expected = i == 1 ? "THROUGH 2" : "THROUGH 1";
            require(states.value(i-1) == expected, "LibreCAL did not switch to " + standard);
        }
        waitMs(through ? 3000 : 2000);
        refresh();
    }

    void acquire()
    {
        for (int p = 0; p < 2; ++p) {
            Trace measured[3];
            const int k = p * 6;
            for (int i = 0; i < 3; ++i) {
                step = cfg.stepOffset + p * 3 + i;
                emit worker.stepStart(step);
                const QString key = SerialCal::coefficientName(standards[i], p+1, 0);
                emit worker.log(key);
                osl[p][i] = interpCoeff(reference(key, 3), axis);
                connectStandard(p+1, standards[i]);
                measured[i] = trace(names[params[p*3]].last(), false);
                emit worker.stepDone(step, true);
                step = -1;
            }
            require(solveOnePort(measured[0], measured[1], measured[2], osl[p][0], osl[p][1], osl[p][2],
                                 terms[k], terms[k+1], terms[k+2]), "reflection solve failed");
            for (size_t j = 0; j < axis.size(); ++j) {
                require(std::abs(terms[k+2][j]) > 1e-6, "no reflection tracking; check port cabling");
                for (int i = 0; i < 3; ++i) {
                    const Complex d = measured[i][j] - terms[k][j];
                    require(std::abs(d / (terms[k+2][j] + terms[k+1][j]*d) - osl[p][i][j]) < 1e-6,
                            "reflection self-check failed");
                }
            }
        }
        step = cfg.stepOffset + 6;
        emit worker.stepStart(step);
        emit worker.log("THRU 1-2 (both directions)");
        const CoeffTable table = reference("P12_THROUGH", 9);
        connectStandard(1, "THROUGH");
        Trace m[4];
        for (int i = 0; i < 4; ++i) thru[i] = interpCoeff(table, axis, i);
        for (int attempt=1; attempt<=3; ++attempt) {
            for (int i=0; i<4; ++i) m[i] = trace(names[params[i]].last(), false);
            const QString weak=weakThru(axis,m[1],m[2]);
            if (weak.isEmpty()) break;
            const QString msg=QString("AV3656B %1 CH%2 THRU: %3").arg(cfg.host).arg(cfg.channel).arg(weak);
            require(attempt<3,msg+". Check IP and LibreCAL P1/P2 / 请核对仪器地址与射频接线");
            emit worker.log(msg+". Holding THRU, rescan / 保持直通并重新扫描");
            waitMs(500);
            refresh();
        }
        for (int p = 0; p < 2; ++p) {
            const int k = p*6;
            const Trace &a = thru[p*3], &b = thru[1+p], &c = thru[2-p], &d = thru[3-p*3];
            terms[k+3] = NoIsolation::zeros(axis.size());
            require(solveLoadMatch(m[p*3], terms[k], terms[k+1], terms[k+2], a,b,c,d, terms[k+4]) &&
                    solveTransTracking(m[1+p], a,b,c,d, terms[k+1], terms[k+4], terms[k+5]),
                    "through solve failed");
            for (size_t j=0;j<axis.size();++j)
                require(std::abs(terms[k+5][j]) > 0.01,
                        QString("AV3656B %1 CH%2 %3 tracking invalid @ %4 Hz; check OSL/THRU")
                        .arg(cfg.host).arg(cfg.channel).arg(params[1+p]).arg(axis[j],0,'g',12));
        }
        for (const Trace &term : terms)
            for (const Complex &z : term) require(std::abs(z) < 1e6, "invalid solved coefficient");
        emit worker.stepDone(step, true);
        step = -1;
    }

    void readback(bool modern, int i, const Trace &expected)
    {
        checkpoint();
        const QString cmd = modern ? sens() + "CORR:COEF? " + keys[i] : calc() + QString("DATA? SCORR%1").arg(i+1);
        const Trace actual = parse(cmd, modern);
        if (i==3 || i==9)
            require(NoIsolation::cleared(actual,axis.size()),cmd+": nonzero isolation term");
        for (size_t j = 0; j < axis.size(); ++j)
            require(std::abs(actual[j] - expected[j]) <= 1e-6,
                    QString("%1 mismatch at point %2").arg(cmd).arg(int(j+1)));
    }

    void upload()
    {
        sweep();
        checkpoint();
        emit worker.log("AV3656B 1.3.0: hybrid SOLT2 upload; existing calibration will be overwritten");
        correct(false);
        select(names["S11"].last());
        disableIsolation(); // also covers existing SOLT2 and loaded seeds
        writing = true;
        write(sens() + "CORR:COEF:METH:SOLT2 1,2");
        // This location controls reverse tracking. Do not mutate the actual ES22 in SCORR8.
        for (int i = 0; i < 12; ++i) {
            checkpoint();
            write(sens() + "CORR:COEF " + keys[i] + ',' + payload(terms[i == es22 ? et12 : i]), 90);
        }
        write(sens() + "CORR:COEF:SAVE", 600);
        require(query("*OPC?").toInt() == 1, "COEF:SAVE incomplete");
        check("COEF:SAVE");
        for (int i = 0; i < 12; ++i) readback(true, i, terms[i == es22 ? et12 : i]);
        correct(false);
        select(names["S11"].last());
        for (int i = 0; i < 12; ++i) {
            checkpoint();
            write(calc() + QString("DATA SCORR%1,").arg(i+1) + payload(terms[i]), 100);
        }
        for (int i = 0; i < 12; ++i) readback(false, i, terms[i]);
        readback(true, es22, terms[et12]);
        for (const char *sp : params) {
            checkpoint();
            select(names[sp].last());
            write(sens() + "CORR:COLL:APPLy", 100);
        }
        correct(true);
        // The two views partially alias each other. Only this additional modern slot must survive.
        for (int i = 0; i < 12; ++i) readback(false, i, terms[i]);
        readback(true, es22, terms[et12]);
        emit worker.log("All SCORR points and the reverse tracking slot verified");
    }

    void verify(const QString &sp, const QString &standard, const Trace &truth)
    {
        for (const QString &name : names[sp]) {
            const Trace got = trace(name, true);
            double peak = 0, sum = 0;
            for (size_t j = 0; j < axis.size(); ++j) {
                const double delta = std::abs(got[j] - truth[j]);
                require(std::isfinite(delta), "invalid verification data");
                peak = std::max(peak, delta);
                sum += delta;
            }
            emit worker.log(QString("%1 %2 (%3) mean |dS|=%4 max=%5").arg(standard, sp, name)
                            .arg(sum/axis.size(), 0, 'g', 6).arg(peak, 0, 'g', 6));
            worst = std::max(worst, peak);
        }
    }

    QString execute()
    {
        prepare();
        acquire();
        upload();
        emit worker.log("AV3656B: mandatory OSL and bidirectional through verification");
        for (int p = 0; p < 2; ++p)
            for (int i = 0; i < 3; ++i) {
                connectStandard(p+1, standards[i]);
                verify(params[3*p], standards[i], osl[p][i]);
            }
        connectStandard(1, "THROUGH");
        for (int i = 0; i < 4; ++i) verify(params[i], "THRU", thru[i]);
        sweep();
        checkpoint();
        require(worst <= verificationLimit,
                QString("AV3656B verification failed: worst |dS| %1 exceeds %2").arg(worst).arg(verificationLimit));
        return QString("AV3656B SOLT2 verified over %1 points, worst |dS| %2").arg(cfg.points).arg(worst);
    }

public:
    AvSession(CalWorker &w, const CalWorker::Config &config, const std::atomic<bool> &cancel)
        : worker(w), cfg(config), stop(cancel) {}

    void run()
    {
        QString result, failure;
        bool completed = false;
        try { result = execute(); completed = true; }
        catch (const QString &e) { failure = e; }
        catch (const std::exception &e) { failure = QString::fromLocal8Bit(e.what()); }
        if (step >= 0) emit worker.stepDone(step, false);
        if (restoreCal) {
            serialError.clear();
            cal.release();
            cal.restorePortStates(portStates);
            if (cal.portStates() != portStates || !serialError.isEmpty()) failure += " LibreCAL restore failed.";
        }
        cal.close();
        if (restoreVna) {
            // Attempt each restoration even after a preceding operation failed. A partial upload
            // cannot be rolled back by re-enabling correction; never enable it on failure.
            if (touchedTarget) {
                try { select(originalName); }
                catch (const QString &e) { failure += " Selection restore failed: " + e; }
                try { correct(writing ? failure.isEmpty() : correction); }
                catch (const QString &e) { failure += " Correction restore failed: " + e; }
            }
            removeTemporary(failure);
            restoreInitialWindowMax(failure);
            try {
                if (!selected.isEmpty()) select(selected);
                select(activeName, active);
                require(query("SERV:CHAN:ACT?").toInt() == active, "active channel changed");
                require(selection(cfg.channel) == selected, "target selection changed");
                require(flag(query(sens() + "CORR:STAT?")) == (writing ? failure.isEmpty() : correction),
                        "correction switch changed after trace cleanup");
                check("channel restore");
            } catch (const QString &e) { failure += " Channel restore failed: " + e; }
            try {
                write(continuous ? "INIT:CONT ON" : "INIT:CONT OFF");
                require(flag(query("INIT:CONT?")) == continuous, "INIT:CONT mismatch");
            } catch (const QString &e) { failure += " Sweep restore failed: " + e; }
            if (writing && !failure.isEmpty()) {
                try { correct(false); failure += " Calibration overwritten; correction OFF."; }
                catch (const QString &) { failure += " Check instrument manually: correction state unknown!"; }
            }
        }
        if (!completed && (seedLoaded || seedGenerationAttempt)) {
            try {
                require(vna.write(QString("MMEM:LOAD '%1'").arg(initBackup)),
                        "cannot restore original AV3656B state");
                QThread::msleep(2500);
                require(query("*OPC?").toInt() == 1, "original-state restore did not complete");
                check("original-state restore");
                failure += " Original pre-init state restored from " + initBackup + ".";
            } catch (const QString &e) {
                failure += " Original-state rollback failed: " + e;
            }
        }
        if (completed && failure.isEmpty() && !generatedSeed.isEmpty()) {
            try {
                require(!memoryHas(generatedSeed), "seed appeared before save: " + generatedSeed);
                require(vna.write(QString("MMEM:STOR '%1'").arg(generatedSeed)),
                        "cannot save AV3656B seed");
                QThread::msleep(1200);
                require(query("*OPC?").toInt() == 1, "seed save did not complete");
                check("seed save");
                require(memoryHas(generatedSeed), "seed file was not created");
                emit worker.log("AV3656B: seed saved as " + generatedSeed);
                result += "; seed saved: " + generatedSeed;
            } catch (const QString &e) {
                failure += " Seed save failed: " + e;
            }
        }
        if (completed && failure.isEmpty() && cfg.savePreferredSeed) {
            try {
                if (!canonicalSeedLayout()) {
                    savePreferredSeed();
                    emit worker.log(QString("AV3656B: complete-state seed saved as %1").arg(preferredSeed));
                    result += "; preferred seed saved: " + QString(preferredSeed);
                }
            } catch (const QString &e) {
                failure += " Preferred seed save failed: " + e;
            }
        }
        vna.close();
        if (!failure.isEmpty()) emit worker.error(failure);
        emit worker.finished(failure.isEmpty(), failure.isEmpty() ? result : failure);
    }
};
} // namespace

void CalWorker::runAv3656()
{
    AvSession(*this, cfg, stopped).run();
}
