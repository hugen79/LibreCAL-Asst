"""
Per-point error-model solvers: one-port (3-term), two-port (12-term) and arbitrary N-port.

The reference is the LibreCAL's own measured standards (its FACTORY coefficients, interpolated onto the
VNA sweep), not a parametric cal-kit model. Each point is solved independently, so there is no fit residual.

Verified on an Agilent E5071C (firmware B.12.04) with a LibreCAL 0.3.0:
  - all six 2-port subsets (SOLT2)              mean 0.0004  worst 0.0012
  - all four 3-port subsets (SOLT3)             mean 0.0004-0.0005  worst 0.0015
  - the full 4-port set (SOLT4)                 mean 0.0002-0.0003  worst 0.0013
measured as |corrected - FACTORY| over every thru pair's S-parameters after writing the coefficients.

Isolation (EX) is optionally measured; on the LibreCAL setups used so far the leakage is 0.0002-0.005, so
EX = 0 is a good default and is what the hardware runs used.
"""
from __future__ import annotations

import math
from dataclasses import dataclass, field

from .mathx import det3


# ── one-port 3-term ─────────────────────────────────────────────────────────
def solve_one_port(mo, ms, ml, go, gs, gl):
    """(ED, ES, ER) per point from raw O/S/L reflections and their true values.

    Model: m = ED + ER*g/(1 - ES*g), linear in (ED, K, ES) with K = ER - ED*ES:
        [1, g, g*m] . [ED, K, ES]^T = m
    Points where the three standards are too close to invert are filled by interpolating the neighbours,
    because each point is independent and losing one must not lose the calibration.
    """
    out = []
    for a, b, c, ga, gb, gc in zip(mo, ms, ml, go, gs, gl):
        rows = [[1, ga, ga * a], [1, gb, gb * b], [1, gc, gc * c]]
        rhs = [a, b, c]
        det = det3(rows)
        # Compare the determinant against the scale of the matrix, not an absolute floor: standards that are
        # nearly identical give a tiny-but-nonzero determinant and an explosive solution (seen on hardware as
        # an absurd ED when the LibreCAL reported the previous standard). Treat those as singular.
        scale = max(abs(x) for row in rows for x in row) or 1.0
        if abs(det) < 1e-9 * scale ** 3:
            out.append(None)
            continue
        sol = []
        for col in range(3):
            m = [r[:] for r in rows]
            for i in range(3):
                m[i][col] = rhs[i]
            sol.append(det3(m) / det)
        ed, k, es = sol
        out.append((ed, es, k + ed * es))

    if any(x is None for x in out):
        good = [i for i, x in enumerate(out) if x is not None]
        if len(good) < 2:
            raise ValueError('not enough non-singular standards to interpolate across')
        for i in range(len(out)):
            if out[i] is None:
                lo = max((g for g in good if g < i), default=good[0])
                hi = min((g for g in good if g > i), default=good[-1])
                t = (i - lo) / (hi - lo) if hi != lo else 0.0
                out[i] = tuple(out[lo][j] * (1 - t) + out[hi][j] * t for j in range(3))
        # A linear blend of two near-opposite tracking values can cross zero; keep later divisions finite.
        for i, x in enumerate(out):
            if abs(x[2]) < 1e-9:
                j = i - 1 if i > 0 else i + 1
                out[i] = (x[0], x[1], out[j][2] * 1e-6 if abs(out[j][2]) > 0 else 1e-9)
    return out


def solve_reflections(ports, raw, truth):
    """{port: (ed, es, er) lists} from the O/S/L measurements of each port."""
    out = {}
    for p in ports:
        sol = solve_one_port(raw[f'o{p}'], raw[f's{p}'], raw[f'l{p}'],
                             truth[f'o{p}'], truth[f's{p}'], truth[f'l{p}'])
        out[p] = ([x[0] for x in sol], [x[1] for x in sol], [x[2] for x in sol])
    return out


# ── transmission terms for one ordered port pair ────────────────────────────
def _load_match(m_ref, ed, es, er, t11, t21, t12, t22):
    """Load match at the far port from the through's measured reflection there.

    With A = (m - ED)/ER and the through S = [[t11,t12],[t21,t22]]:
        A = [t11*(1 - t22*EL) + t21*t12*EL] / [(1 - t11*ES)*(1 - t22*EL) - t21*t12*ES*EL]
    so
        EL = [A*(1 - t11*ES) - t11] / [ -det(T) + A*(t22 - ES*det(T)) ]
    """
    out = []
    for m, e0, e1, e2, a, b, c, d in zip(m_ref, ed, es, er, t11, t21, t12, t22):
        A = (m - e0) / e2
        det = a * d - b * c
        if abs(det) < 1e-18:
            raise ValueError('through FACTORY data is singular (det(S)=0)')
        num = A * (1 - a * e1) - a
        den = -det + A * (d - e1 * det)
        if abs(den) < 1e-18:
            raise ValueError('cannot solve load match: degenerate through reflection')
        out.append(num / den)
    return out


def solve_pair(freqs, a, b, refl, raw_pair, truth_pair, isolation=None):
    """Solve EL/ET/EX for the two directions of the pair (a < b).

    raw_pair / truth_pair hold m11,m21,m12,m22 / s11,s21,s12,s22 for the through.
    Returns {(b,a): (el, et, ex), (a,b): (el, et, ex)} in response/stimulus order.
    """
    n = len(freqs)
    eda, esa, era = refl[a]
    edb, esb, erb = refl[b]
    rt, tt = raw_pair, truth_pair
    # stimulus a (response b): the through seen with a as port 1
    el_ba = _load_match(rt['m11'], eda, esa, era, tt['s11'], tt['s21'], tt['s12'], tt['s22'])
    # stimulus b (response a): transposed through
    el_ab = _load_match(rt['m22'], edb, esb, erb, tt['s22'], tt['s12'], tt['s21'], tt['s11'])

    ex_ba = list(isolation['m21']) if isolation else [0j] * n
    ex_ab = list(isolation['m12']) if isolation else [0j] * n

    et_ba, et_ab = [], []
    for i in range(n):
        s11, s21, s12, s22 = tt['s11'][i], tt['s21'][i], tt['s12'][i], tt['s22'][i]
        df = (1 - s11 * esa[i]) * (1 - s22 * el_ba[i]) - s21 * s12 * esa[i] * el_ba[i]
        dr = (1 - s22 * esb[i]) * (1 - s11 * el_ab[i]) - s21 * s12 * esb[i] * el_ab[i]
        if abs(s21) < 1e-18 or abs(s12) < 1e-18:
            raise ValueError(f'through {a}-{b}: zero transmission at point {i}')
        et_ba.append((rt['m21'][i] - ex_ba[i]) * df / s21)
        et_ab.append((rt['m12'][i] - ex_ab[i]) * dr / s12)
    return {(b, a): (el_ba, et_ba, ex_ba), (a, b): (el_ab, et_ab, ex_ab)}


# ── the full term set for an arbitrary port subset ──────────────────────────
@dataclass
class PortTerms:
    """Solved error terms for a port subset. Reflection keys are ports, transmission keys (response, stimulus)."""
    freqs: list[float]
    ports: tuple
    ed: dict = field(default_factory=dict)
    es: dict = field(default_factory=dict)
    er: dict = field(default_factory=dict)
    el: dict = field(default_factory=dict)
    et: dict = field(default_factory=dict)
    ex: dict = field(default_factory=dict)

    def terms_for_write(self):
        """(kind, response, stimulus, values) in the order the instrument should receive them."""
        rows = []
        for p in self.ports:
            rows.extend((('ED', p, p, self.ed[p]), ('ES', p, p, self.es[p]), ('ER', p, p, self.er[p])))
        for r in self.ports:
            for s in self.ports:
                if r == s:
                    continue
                rows.extend((('EL', r, s, self.el[(r, s)]),
                             ('ET', r, s, self.et[(r, s)]),
                             ('EX', r, s, self.ex[(r, s)])))
        return rows

    def method(self) -> str:
        """The :CORR:COEF:METH command that matches this subset size."""
        return f'SOLT{len(self.ports)} ' + ','.join(str(p) for p in self.ports)


def solve_ports(freqs, ports, raw, truth, isolation=None):
    """Solve every term for an arbitrary subset of ports (2, 3 or 4 of them).

    raw/truth keys: 'o<p>','s<p>','l<p>' per port, and 'thru_<a><b>' (a<b) with m* / s* sub-keys.
    """
    ports = tuple(ports)
    pairs = [(a, b) for a in ports for b in ports if a < b]
    refl = solve_reflections(ports, raw, truth)
    t = PortTerms(freqs, ports)
    for p in ports:
        t.ed[p], t.es[p], t.er[p] = refl[p]
    for a, b in pairs:
        iso = isolation.get(f'{a}{b}') if isolation else None
        dirs = solve_pair(freqs, a, b, refl, raw[f'thru_{a}{b}'], truth[f'thru_{a}{b}'], iso)
        for key, (el, et, ex) in dirs.items():
            t.el[key] = el
            t.et[key] = et
            t.ex[key] = ex
    return t


def solve_two_port(freqs, raw, truth, isolation=None):
    """Convenience wrapper: the 12 terms of ports 1-2.

    raw/truth keys are the canonical 'o1','s1','l1','o2','s2','l2' plus 'thru' {'m11','m21','m12','m22'} /
    {'s11','s21','s12','s22'}, which is the shape the CLI scripts collect.
    """
    r2 = {'o1': raw['o1'], 's1': raw['s1'], 'l1': raw['l1'],
          'o2': raw['o2'], 's2': raw['s2'], 'l2': raw['l2'],
          'thru_12': raw['thru']}
    t2 = {'o1': truth['o1'], 's1': truth['s1'], 'l1': truth['l1'],
          'o2': truth['o2'], 's2': truth['s2'], 'l2': truth['l2'],
          'thru_12': truth['thru']}
    return solve_ports(freqs, (1, 2), r2, t2, isolation)


# ── prediction and inversion (for self-checks and software correction) ──────
def model_forward(t: PortTerms, i: int, s: int, r: int, gvs):
    """Predict raw readings for a DUT at point i.

    gvs is a dict {(x,y): complex} of true S-parameters. Returns (m_ss, m_rs): the raw reflection at the
    stimulus port and the raw transmission from stimulus s to response r.
    """
    es = t.es[s][i]
    el = t.el[(r, s)][i]
    gss = gvs.get((s, s), 0j)
    grr = gvs.get((r, r), 0j)
    grs = gvs.get((r, s), 0j)
    gsr = gvs.get((s, r), 0j)
    d = (1 - gss * es) * (1 - grr * el) - grs * gsr * es * el
    m_ss = t.ed[s][i] + t.er[s][i] * (gss * (1 - grr * el) + grs * gsr * el) / d
    m_rs = t.ex[(r, s)][i] + t.et[(r, s)][i] * grs / d
    return m_ss, m_rs


def correct_two_port(t: PortTerms, raw):
    """Invert the 12-term model for ports 1-2 by fixed-point iteration.

    raw: {'m11','m21','m12','m22'}. Returns {'s11','s21','s12','s22'}.
    """
    out = {k: [] for k in ('s11', 's21', 's12', 's22')}
    for i in range(len(t.freqs)):
        target = (raw['m11'][i], raw['m21'][i], raw['m12'][i], raw['m22'][i])
        g11 = (target[0] - t.ed[1][i]) / t.er[1][i]
        g21 = (target[1] - t.ex[(2, 1)][i]) / t.et[(2, 1)][i]
        g12 = (target[2] - t.ex[(1, 2)][i]) / t.et[(1, 2)][i]
        g22 = (target[3] - t.ed[2][i]) / t.er[2][i]
        for _ in range(60):
            m11, m21 = model_forward(t, i, 1, 2, {(1, 1): g11, (2, 1): g21, (1, 2): g12, (2, 2): g22})
            m22, m12 = model_forward(t, i, 2, 1, {(1, 1): g11, (2, 1): g21, (1, 2): g12, (2, 2): g22})
            e = max(abs(m11 - target[0]), abs(m21 - target[1]),
                    abs(m12 - target[2]), abs(m22 - target[3]))
            if e < 1e-14:
                break
            g11 += (target[0] - m11) / t.er[1][i]
            g21 += (target[1] - m21) / t.et[(2, 1)][i]
            g12 += (target[2] - m12) / t.et[(1, 2)][i]
            g22 += (target[3] - m22) / t.er[2][i]
        out['s11'].append(g11); out['s21'].append(g21)
        out['s12'].append(g12); out['s22'].append(g22)
    return out
