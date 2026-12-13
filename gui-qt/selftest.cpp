// Self-test: exercise the VXI-11/SICL-LAN client and the LibreCAL serial driver against real hardware.
#include "vxi11.h"
#include "scpi.h"
#include "serialcal.h"
#include "calworker.h"
#include <QCoreApplication>
#include <QStringList>
#include <QTextStream>
#include <QThread>

int diagQueries(const QStringList &args, QTextStream &out);

// Runs a full calibration synchronously for command-line verification.
static int runCalibration(const QStringList &args, QTextStream &out)
{
    CalWorker::Config cfg;
    cfg.host = (args.size() > 2) ? args.at(2) : QString("192.168.8.241");
    cfg.siclDevice = (args.size() > 3) ? args.at(3) : QString("9,17");
    cfg.vxiDevice = QString("inst0");
    cfg.port = 5025;
    cfg.serialPort = SerialCal::ports().value(0);
    cfg.coefficientSet = QString("FACTORY");
    cfg.ports = QString("1,2");
    cfg.points = 201;
    cfg.ifbw = 300;
    cfg.startHz = 300000.0;
    cfg.stopHz = 8500000000.0;
    cfg.verify = !args.contains("--no-verify");   // verification is on unless explicitly disabled

    // allow overrides: --ports 1,2,3,4 --points 401 --ifbw 1000 --no-verify
    for (int i = 0; i < args.size(); i++) {
        if (args[i] == "--ports" && i + 1 < args.size()) cfg.ports = args[i + 1];
        if (args[i] == "--points" && i + 1 < args.size()) cfg.points = args[i + 1].toInt();
        if (args[i] == "--ifbw" && i + 1 < args.size()) cfg.ifbw = args[i + 1].toInt();
        if (args[i] == "--serial" && i + 1 < args.size()) cfg.serialPort = args[i + 1];
    }

    if (cfg.serialPort.isEmpty()) { out << "no LibreCAL serial port found\n"; return 1; }

    CalWorker worker(cfg);
    bool ok = false;
    QString msg;
    QObject::connect(&worker, &CalWorker::log, [&out](const QString &l) {
        out << l << "\n"; out.flush();
    });
    QObject::connect(&worker, &CalWorker::error, [&out](const QString &e) {
        out << "ERROR: " << e << "\n"; out.flush();
    });
    QObject::connect(&worker, &CalWorker::finished, [&ok, &msg](bool k, const QString &m) {
        ok = k; msg = m;
    });
    worker.run();
    out << "\nresult: " << (ok ? "OK" : "FAILED") << " — " << msg << "\n";
    return ok ? 0 : 1;
}

int vxiSelfTest(const QStringList &args, QTextStream &out)
{
    if (args.contains("--diag"))
        return diagQueries(args, out);
    if (args.contains("--calibrate"))
        return runCalibration(args, out);

    QString host = (args.size() > 2) ? args.at(2) : QString("192.168.8.241");
    QString dev  = (args.size() > 3) ? args.at(3) : QString("9,17");
    bool wantCoeff = args.contains("--coeff");

    // ---- VNA ----
    // Use the same transport fallback as the application (SICL-LAN -> VXI-11 -> socket), so this
    // works for the E5071C and for instruments that only serve raw SCPI, such as the Siglent SNA.
    Scpi c;
    QString lastError;
    QObject::connect(&c, &Scpi::error, [&lastError](const QString &m) { lastError = m; });
    out << "VNA: connecting " << host << " ... ";
    out.flush();
    if (!c.connectAuto(host, dev, "inst0", 5025, 8000)) {
        out << "FAILED: " << lastError << "\n";
        return 1;
    }
    out << "ok via " << c.modeName() << "\n";
    out << "  *IDN?            -> " << c.query("*IDN?") << "\n";
    out << "  SERV:PORT:COUN?  -> " << c.query("SERV:PORT:COUN?") << "\n";
    out << "  SENS:SWE:POIN?   -> " << c.query("SENS:SWE:POIN?") << "\n";
    out << "  SENS:BAND:RES?   -> " << c.query("SENS:BAND:RES?") << "\n";
    out << "  SENS1:CORR:STAT? -> " << c.query("SENS1:CORR:STAT?") << "\n";
    c.close();

    // ---- LibreCAL ----
    out << "\nLibreCAL ports: " << SerialCal::ports().join(", ") << "\n";
    QStringList ps = SerialCal::ports();
    if (ps.isEmpty()) { out << "NO LIBRECAL FOUND\n"; return 1; }

    SerialCal cal;
    QObject::connect(&cal, &SerialCal::error, [&lastError](const QString &m) { lastError = m; });
    lastError.clear();
    out << "opening " << ps.first() << " ... ";
    out.flush();
    if (!cal.open(ps.first())) {
        out << "FAILED: " << lastError << "\n";
        return 1;
    }
    out << "ok\n";

    lastError.clear();
    QString idn = cal.identify();
    out << "  *IDN?  -> " << idn << (lastError.isEmpty() ? "" : ("  [err: " + lastError + "]")) << "\n";

    lastError.clear();
    QString temp = cal.command(":TEMP?", 4000);
    out << "  :TEMP? -> " << temp << (lastError.isEmpty() ? "" : ("  [err: " + lastError + "]")) << "\n";

    // ---- one standard switch ----
    lastError.clear();
    cal.setPort(1, "OPEN");
    out << "  :PORT 1 OPEN -> " << (lastError.isEmpty() ? "ok" : lastError) << "\n";
    lastError.clear();
    QString p1 = cal.command(":PORT? 1", 4000);
    out << "  :PORT? 1     -> " << p1 << "\n";
    cal.release();

    // ---- coefficients (slow: 1202 rows) ----
    if (wantCoeff) {
        out << "\nreading FACTORY P1_OPEN (1202 rows, this takes a moment) ...\n";
        out.flush();
        QVector<QVector<double> > rows = cal.coefficients("FACTORY", "P1_OPEN");
        out << "  rows: " << rows.size();
        if (!rows.isEmpty()) {
            out << "  first: f=" << rows.first().at(0) << " Hz"
                << "  S=" << rows.first().at(1) << (rows.first().at(2) >= 0 ? "+" : "")
                << rows.first().at(2) << "j";
        }
        out << "\n";
    }

    cal.close();
    out << "\nSELFTEST OK\n";
    return 0;
}
