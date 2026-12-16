// Complex arithmetic and the per-point 3-term / 12-term solvers.
// Translated from librecal_asst/solvers.py and mathx.py; no external math library.
#include "solver.h"

#include <cmath>
#include <complex>
#include <vector>

typedef std::complex<double> Cx;

// determinant of a 3x3 complex matrix
static Cx det3(const Cx m[3][3])
{
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
         - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
         + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

// Solve ED, ES, ER from O/S/L raw reflection and truth, per point.
// Model: m = ED + ER*g/(1 - ES*g), linearised as [1, g, g*m] . [ED, K, ES] = m
bool solveOnePort(const std::vector<Cx> &mo, const std::vector<Cx> &ms, const std::vector<Cx> &ml,
                  const std::vector<Cx> &go, const std::vector<Cx> &gs, const std::vector<Cx> &gl,
                  std::vector<Cx> &ed, std::vector<Cx> &es, std::vector<Cx> &er)
{
    size_t n = mo.size();
    ed.resize(n); es.resize(n); er.resize(n);
    std::vector<int> good;
    for (size_t i = 0; i < n; i++) {
        Cx rows[3][3] = {
            {Cx(1,0), go[i], go[i] * mo[i]},
            {Cx(1,0), gs[i], gs[i] * ms[i]},
            {Cx(1,0), gl[i], gl[i] * ml[i]}
        };
        Cx rhs[3] = {mo[i], ms[i], ml[i]};
        Cx d = det3(rows);
        double scale = 0.0;
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++)
            scale = std::max(scale, std::abs(rows[r][c]));
        if (std::abs(d) < 1e-9 * scale * scale * scale) {
            ed[i] = es[i] = er[i] = Cx(0,0);
            continue;
        }
        Cx sol[3];
        for (int col = 0; col < 3; col++) {
            Cx m[3][3];
            for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) m[r][c] = rows[r][c];
            for (int r = 0; r < 3; r++) m[r][col] = rhs[r];
            sol[col] = det3(m) / d;
        }
        Cx k = sol[1];
        es[i] = sol[2];
        ed[i] = sol[0];
        er[i] = k + ed[i] * es[i];
        good.push_back((int)i);
    }
    // fill singular points by linear interpolation between neighbouring good points
    if (good.size() >= 2) {
        for (size_t i = 0; i < n; i++) {
            if (ed[i] != Cx(0,0) || es[i] != Cx(0,0) || er[i] != Cx(0,0)) continue;
            int lo = good.front(), hi = good.back();
            for (size_t j = 0; j < good.size(); j++) {
                if (good[j] < (int)i) lo = good[j];
                if (good[j] > (int)i) { hi = good[j]; break; }
            }
            double t = (hi == lo) ? 0.0 : double((int)i - lo) / double(hi - lo);
            ed[i] = ed[lo] * (1 - t) + ed[hi] * t;
            es[i] = es[lo] * (1 - t) + es[hi] * t;
            er[i] = er[lo] * (1 - t) + er[hi] * t;
        }
    }
    return !good.empty();
}

bool solveLoadMatch(const std::vector<Complex> &mref,
                    const std::vector<Complex> &ed, const std::vector<Complex> &es,
                    const std::vector<Complex> &er,
                    const std::vector<Complex> &s11, const std::vector<Complex> &s21,
                    const std::vector<Complex> &s12, const std::vector<Complex> &s22,
                    std::vector<Complex> &el)
{
    size_t n = mref.size();
    el.resize(n);
    for (size_t i = 0; i < n; i++) {
        Complex A = (mref[i] - ed[i]) / er[i];
        Complex det = s11[i] * s22[i] - s21[i] * s12[i];
        if (std::abs(det) < 1e-18) return false;
        Complex num = A * (Cx(1,0) - s11[i] * es[i]) - s11[i];
        Complex den = -det + A * (s22[i] - es[i] * det);
        if (std::abs(den) < 1e-18) return false;
        el[i] = num / den;
    }
    return true;
}

bool solveTransTracking(const std::vector<Complex> &m21,
                        const std::vector<Complex> &s11, const std::vector<Complex> &s21,
                        const std::vector<Complex> &s12, const std::vector<Complex> &s22,
                        const std::vector<Complex> &es, const std::vector<Complex> &el,
                        std::vector<Complex> &et)
{
    size_t n = m21.size();
    et.resize(n);
    for (size_t i = 0; i < n; i++) {
        if (std::abs(s21[i]) < 1e-18) return false;
        Complex df = (Cx(1,0) - s11[i] * es[i]) * (Cx(1,0) - s22[i] * el[i])
                   - s21[i] * s12[i] * es[i] * el[i];
        et[i] = m21[i] * df / s21[i];
    }
    return true;
}
