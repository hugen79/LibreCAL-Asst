// Diagnostic: check what the axis and IFBW queries actually return.
#include "vxi11.h"
#include <QStringList>
#include <QTextStream>

int diagQueries(const QStringList &args, QTextStream &out)
{
    QString host = (args.size() > 2) ? args.at(2) : QString("192.168.8.241");
    QString dev  = (args.size() > 3) ? args.at(3) : QString("9,17");
    Vxi11Client c;
    QString err;
    QObject::connect(&c, &Vxi11Client::error, [&err](const QString &m) { err = m; });
    if (!c.connectToHost(host, dev, 8000)) { out << "connect failed: " << err << "\n"; return 1; }

    QStringList qs;
    qs << "SENS:SWE:POIN?" << "SENS:BAND:RES?" << "CALC:DATA:XAXIS?" << "SENS:FREQ:STAR?" << "SENS:FREQ:STOP?";
    foreach (const QString &q, qs) {
        err.clear();
        QString r = c.query(q);
        out << q << "\n   len=" << r.size() << "  head=" << r.left(90) << "\n   err=" << err << "\n";
    }
    c.close();
    return 0;
}
