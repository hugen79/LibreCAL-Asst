// Coefficient interpolation and SCPI payload construction.
#include "solver.h"

#include <cmath>

std::vector<Complex> interpCoeff(const CoeffTable &table, const std::vector<double> &freqs,
                                 int paramIndex)
{
    std::vector<Complex> out;
    const int n = table.size();
    if (n == 0) return out;

    const int col = 1 + 2 * paramIndex;           // freq at 0, then (re,im) pairs
    auto valueAt = [&](int row) -> Complex {
        const QVector<double> &r = table.at(row);
        if (col + 1 >= r.size()) return Complex(0, 0);
        return Complex(r.at(col), r.at(col + 1));
    };
    auto freqAt = [&](int row) -> double { return table.at(row).at(0); };

    out.reserve(freqs.size());
    for (size_t i = 0; i < freqs.size(); i++) {
        const double f = freqs[i];
        if (n == 1 || f <= freqAt(0)) { out.push_back(valueAt(0)); continue; }
        if (f >= freqAt(n - 1)) { out.push_back(valueAt(n - 1)); continue; }
        // binary search for the bracketing rows
        int lo = 0, hi = n - 1;
        while (hi - lo > 1) {
            const int mid = (lo + hi) / 2;
            if (freqAt(mid) <= f) lo = mid; else hi = mid;
        }
        const double df = freqAt(hi) - freqAt(lo);
        const double t = (df != 0.0) ? (f - freqAt(lo)) / df : 0.0;
        out.push_back(valueAt(lo) + (valueAt(hi) - valueAt(lo)) * t);
    }
    return out;
}

QString coefficientCommand(const QString &kind, int rcv, int src, const std::vector<Complex> &vals,
                           int chan)
{
    QString s = QString(":SENS%1:CORR:COEF %2,%3,%4").arg(chan).arg(kind).arg(rcv).arg(src);
    s.reserve(s.size() + vals.size() * 24);
    char buf[64];
    for (size_t i = 0; i < vals.size(); i++) {
        qsnprintf(buf, sizeof(buf), ",%.9e,%.9e", vals[i].real(), vals[i].imag());
        s += QString::fromLatin1(buf);
    }
    return s;
}
