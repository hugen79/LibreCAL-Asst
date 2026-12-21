#ifndef THRUCHECK_H
#define THRUCHECK_H
#include <QStringList>
#include <complex>
#include <vector>

// Inspect both directions of the same completed sweep. Do not change relays
// between retries: a slow scan may still contain part of the previous LOAD.
inline QString weakThru(const std::vector<double> &hz,
                        const std::vector<std::complex<double> > &s21,
                        const std::vector<std::complex<double> > &s12)
{
    QStringList bad;
    for (int i=0; i<2; ++i) {
        const auto &a = i ? s12 : s21;
        const QString key = i ? "S12" : "S21";
        if (a.size()!=hz.size() || a.empty()) throw QString("Invalid THRU size: ")+key;
        size_t count=0, low=0;
        for (size_t j=0; j<a.size(); ++j) {
            if (!std::isfinite(std::abs(a[j]))) throw QString("Invalid THRU data: ")+key;
            if (std::abs(a[j])<.01) ++count;
            if (std::abs(a[j])<std::abs(a[low])) low=j;
        }
        if (count) bad << QString("%1: %2/%3 < 0.01, min=%4 @ %5 Hz")
            .arg(key).arg(int(count)).arg(int(a.size())).arg(std::abs(a[low]),0,'g',5).arg(hz[low],0,'g',12);
    }
    return bad.join("; ");
}
#endif
