// CETC41 AV3656B 1.3.0, CH1. This firmware needs both coefficient interfaces.
// See docs/av3656b.md. Never use the ENA read, trigger or coefficient paths here.
#include "calworker.h"
#include "scpi.h"
#include "serialcal.h"
#include "solver.h"
#include <QMap>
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
    QString selected, serialError;
    QStringList portStates;
    QMap<QString, QStringList> names;
    bool continuous = false, correction = false, restoreVna = false, restoreCal = false;
    bool writing = false;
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

    void check(const QString &where)
    {
        const QString e = query("SYST:ERR?");
        const QString lower = e.toLower();
        require(lower == "no errors" || lower == "no error" || e == QString::fromUtf8("没有错误") ||
                e == QString::fromUtf8("无错误") || e == "0" || e.startsWith("0,") || e.startsWith("+0,"),
                where + ": " + e);
    }

    void write(const QString &cmd, int pause = 0)
    {
        require(vna.write(cmd), "AV3656B write failed: " + cmd.left(48));
        if (pause) QThread::msleep(pause);
        check(cmd.left(48));
    }

    void select(const QString &name)
    {
        write("CALC:PAR:SEL \"" + name + "\"", 50);
        require(query("CALC:PAR:SEL?") == name, "cannot select measurement " + name);
    }

    void correct(bool on)
    {
        write(on ? "SENS:CORR:STAT ON" : "SENS:CORR:STAT OFF", 200);
        require(flag(query("SENS:CORR:STAT?")) == on, "correction switch did not change");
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
            require(vna.write("INIT:IMM") && query("*OPC?").toInt() == 1, "sweep did not complete");
            waitMs(400);
            check("INIT:IMM");
        }
    }

    Trace trace(const QString &name, bool corrected)
    {
        checkpoint();
        select(name);
        require(flag(query("SENS:CORR:STAT?")) == corrected, "wrong correction state on " + name);
        return parse("CALC:DATA? SDATA");
    }

    void sweep()
    {
        require(number(query("SENS:SWE:POIN?")) == cfg.points && cfg.points >= 2 &&
                number(query("SENS:BAND:RES?")) == cfg.ifbw && cfg.ifbw > 0,
                "sweep changed; read settings again");
        const QStringList fields = query("SENS:FREQ:DATA?").split(',');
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

    void prepare()
    {
        require(cfg.port == 1024 && cfg.channel == 1 && cfg.ports == "1,2" && cfg.coefficientSet == "FACTORY",
                "AV3656B requires socket 1024, CH1, ports 1,2 and FACTORY");
        require(vna.connectSocket(cfg.host, cfg.port, 60000), "cannot open AV3656B socket");
        const QString idn = query("*IDN?");
        require(Scpi::isAv3656B(idn), "expected CETC41 AV3656B firmware 1.3.0, got " + idn);
        emit worker.log("AV3656B CH1 via TCP 1024: " + idn);
        check("pre-existing instrument error");
        sweep();
        selected = query("CALC:PAR:SEL?");
        continuous = flag(query("INIT:CONT?"));
        correction = flag(query("SENS:CORR:STAT?"));
        require(query("TRIG:SOUR?").toUpper().startsWith("IMM"), "set trigger source to Immediate");
        const QStringList cat = query("CALC:PAR:CAT?").split(',');
        require(cat.size() % 2 == 0, "invalid measurement catalogue");
        bool found = false;
        for (int i = 0; i < cat.size(); i += 2) {
            const QString name = cat[i].trimmed();
            require(!name.isEmpty() && !name.contains('"') && !name.contains(';') && !name.contains('\r'),
                    "invalid measurement name");
            names[cat[i+1].trimmed().toUpper()] << name;
            if (name == selected) found = true;
        }
        require(found, "cannot identify the original measurement");
        for (const char *sp : params)
            require(names.contains(sp), QString("display %1 on CH1 before calibration").arg(sp));
        check("measurement catalogue");
        checkpoint();
        require(cal.open(cfg.serialPort) && cal.identify().startsWith("LibreCAL,"), "cannot identify LibreCAL");
        QObject::connect(&cal, &SerialCal::error, [this](const QString &s) { serialError = s; });
        portStates = cal.portStates();
        for (const QString &state : portStates)
            require(state == "NONE" || state == "OPEN" || state == "SHORT" || state == "LOAD" ||
                    (state.startsWith("THROUGH ") && state.mid(8).toInt() >= 1 && state.mid(8).toInt() <= 4),
                    "cannot save LibreCAL port states");
        restoreVna = true;
        write("INIT:CONT OFF");
        correct(false);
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
        for (int i = 0; i < 4; ++i) {
            thru[i] = interpCoeff(table, axis, i);
            m[i] = trace(names[params[i]].last(), false);
        }
        for (int p = 0; p < 2; ++p) {
            const int k = p*6;
            const Trace &a = thru[p*3], &b = thru[1+p], &c = thru[2-p], &d = thru[3-p*3];
            terms[k+3].assign(axis.size(), Complex(0,0));
            require(solveLoadMatch(m[p*3], terms[k], terms[k+1], terms[k+2], a,b,c,d, terms[k+4]) &&
                    solveTransTracking(m[1+p], a,b,c,d, terms[k+1], terms[k+4], terms[k+5]),
                    "through solve failed");
            for (const Complex &z : terms[k+5]) require(std::abs(z) > 0.01, "weak transmission; check THRU");
        }
        for (const Trace &term : terms)
            for (const Complex &z : term) require(std::abs(z) < 1e6, "invalid solved coefficient");
        emit worker.stepDone(step, true);
        step = -1;
    }

    void readback(bool modern, int i, const Trace &expected)
    {
        checkpoint();
        const QString cmd = modern ? QString("SENS1:CORR:COEF? ") + keys[i] : QString("CALC:DATA? SCORR%1").arg(i+1);
        const Trace actual = parse(cmd, modern);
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
        writing = true;
        write("SENS1:CORR:COEF:METH:SOLT2 1,2");
        // This location controls reverse tracking. Do not mutate the actual ES22 in SCORR8.
        for (int i = 0; i < 12; ++i) {
            checkpoint();
            write(QString("SENS1:CORR:COEF ") + keys[i] + ',' + payload(terms[i == es22 ? et12 : i]), 90);
        }
        write("SENS1:CORR:COEF:SAVE", 600);
        require(query("*OPC?").toInt() == 1, "COEF:SAVE incomplete");
        check("COEF:SAVE");
        for (int i = 0; i < 12; ++i) readback(true, i, terms[i == es22 ? et12 : i]);
        correct(false);
        select(names["S11"].last());
        for (int i = 0; i < 12; ++i) {
            checkpoint();
            write(QString("CALC:DATA SCORR%1,").arg(i+1) + payload(terms[i]), 100);
        }
        for (int i = 0; i < 12; ++i) readback(false, i, terms[i]);
        for (const char *sp : params) {
            checkpoint();
            select(names[sp].last());
            write("SENS:CORR:COLL:APPLy", 100);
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
        try { result = execute(); }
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
            try { select(selected); }
            catch (const QString &e) { failure += " Selection restore failed: " + e; }
            try { correct(writing ? failure.isEmpty() : correction); }
            catch (const QString &e) { failure += " Correction restore failed: " + e; }
            try {
                write(continuous ? "INIT:CONT ON" : "INIT:CONT OFF");
                require(flag(query("INIT:CONT?")) == continuous, "INIT:CONT mismatch");
            } catch (const QString &e) { failure += " Sweep restore failed: " + e; }
            if (writing && !failure.isEmpty()) {
                try { correct(false); failure += " Calibration overwritten; correction OFF."; }
                catch (const QString &) { failure += " Check instrument manually: correction state unknown!"; }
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
