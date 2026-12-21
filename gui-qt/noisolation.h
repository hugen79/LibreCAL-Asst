#ifndef NOISOLATION_H
#define NOISOLATION_H

#include <QStringList>
#include <complex>
#include <vector>

// LibreCAL's two loads share an RF switch network. Its transmission must
// never be subtracted as VNA crosstalk. All GUI SOLT paths use this policy.
namespace NoIsolation {
inline std::vector<std::complex<double> > zeros(size_t points)
{
    return std::vector<std::complex<double> >(points, std::complex<double>(0,0));
}

inline bool cleared(const std::vector<std::complex<double> > &a, size_t points)
{
    if (!points || a.size()!=points) return false;
    for (const auto &z : a) if (z != std::complex<double>(0,0)) return false;
    return true;
}

// ENA/SNA ASCII COEF? has one real/imaginary pair per point.
inline bool cleared(QString reply, int points)
{
    reply=reply.trimmed();
    if (reply.endsWith(',')) reply.chop(1);
    const QStringList fields=reply.split(',');
    if (points<1 || fields.size()!=2*points) return false;
    for (const QString &s : fields) {
        bool ok=false;
        if (s.toDouble(&ok)!=0.0 || !ok) return false;
    }
    return true;
}
}
#endif
