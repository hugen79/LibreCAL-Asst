#ifndef SOLVER_H
#define SOLVER_H

#include <vector>
#include <complex>
#include <map>
#include <string>
#include <QString>
#include <QVector>

typedef std::complex<double> Complex;

// A coefficient table from the LibreCAL: each row is [freq_Hz, re1, im1, (re2, im2...)].
typedef QVector<QVector<double> > CoeffTable;

// Linear interpolation onto the sweep grid. `paramIndex` picks which S-parameter in the row
// (0 = first pair after the frequency, i.e. s11 / one-port).
std::vector<Complex> interpCoeff(const CoeffTable &table, const std::vector<double> &freqs,
                                 int paramIndex = 0);

// Solve ED, ES, ER from O/S/L raw reflection and truth, per point.
bool solveOnePort(const std::vector<Complex> &mo, const std::vector<Complex> &ms, const std::vector<Complex> &ml,
                  const std::vector<Complex> &go, const std::vector<Complex> &gs, const std::vector<Complex> &gl,
                  std::vector<Complex> &ed, std::vector<Complex> &es, std::vector<Complex> &er);

// Load match at the far port from the through's measured reflection there.
bool solveLoadMatch(const std::vector<Complex> &mref,
                    const std::vector<Complex> &ed, const std::vector<Complex> &es,
                    const std::vector<Complex> &er,
                    const std::vector<Complex> &s11, const std::vector<Complex> &s21,
                    const std::vector<Complex> &s12, const std::vector<Complex> &s22,
                    std::vector<Complex> &el);

// Transmission tracking for one direction.
bool solveTransTracking(const std::vector<Complex> &m21,
                        const std::vector<Complex> &s11, const std::vector<Complex> &s21,
                        const std::vector<Complex> &s12, const std::vector<Complex> &s22,
                        const std::vector<Complex> &es, const std::vector<Complex> &el,
                        std::vector<Complex> &et);

// A complete set of error terms for an arbitrary port subset.
struct PortTerms {
    std::vector<int> ports;
    std::vector<double> freqs;
    std::vector<Complex> ed[5], es[5], er[5];             // indexed by port number 1..4
    std::vector<Complex> el[5][5], et[5][5], ex[5][5];    // [response][stimulus]
};

// Build the SCPI payload for one coefficient array.
QString coefficientCommand(const QString &kind, int rcv, int src, const std::vector<Complex> &vals,
                           int chan = 1);

#endif // SOLVER_H
