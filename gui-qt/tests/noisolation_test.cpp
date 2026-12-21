// Standalone QtCore test. Compile with ../coeffcache.cpp and the GUI include path.
#include "noisolation.h"
#include "solver.h"
#include <limits>
#include <cstdio>

int main()
{
    for (int ports=2; ports<=4; ++ports) {
        int pairs=0;
        for (int r=1;r<=ports;++r) for (int s=1;s<=ports;++s) {
            if (r==s) continue;
            ++pairs;
            auto values=NoIsolation::zeros(801);
            if (!NoIsolation::cleared(values,801)) return 1;
            const QString cmd=coefficientCommand("EX",r,s,values,3);
            const QString prefix=QString(":SENS3:CORR:COEF EX,%1,%2,").arg(r).arg(s);
            if (!cmd.startsWith(prefix) || !NoIsolation::cleared(cmd.mid(prefix.size()),801)) return 2;
            values.back()=Complex(0,1e-12);
            if (NoIsolation::cleared(values,801)) return 3;
            values.front()=Complex(std::numeric_limits<double>::quiet_NaN(),0);
            values.back()=0;
            if (NoIsolation::cleared(values,801)) return 4;
        }
        if (pairs!=ports*(ports-1)) return 5;
        std::printf("%d ports: %d directed EX arrays passed\n",ports,pairs);
    }
    if (!NoIsolation::cleared("+0.0E+00,-0,0,0,",2)) return 6;
    const QStringList invalid=QStringList()<<""<<"0,0"<<"0,0,0,1e-15"<<"0,,0,0"<<"0,0,0,NaN"<<"0,0,0,0,0";
    for (const QString &bad : invalid)
        if (NoIsolation::cleared(bad,2)) return 7;
    return 0;
}
