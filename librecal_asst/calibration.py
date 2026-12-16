"""
The verified end-to-end calibration: measure the LibreCAL standards raw, solve per point, write the
coefficient arrays, confirm them by readback, then verify every through pair.

This is the procedure that was validated on the E5071C + LibreCAL bench setup. The steps and their ordering
are not arbitrary — each one exists because the instrument behaved badly without it:

  1. force the sweep to the settings the coefficients will be defined on (they are length-locked to NOP),
  2. correction OFF before reading raw data (the data query answers with the selected trace, corrected or not),
  3. after switching a LibreCAL standard, wait ~3-4 s and check the reading is in the expected range;
     a half-switched relay shows up as a reflection that looks like the previous standard,
  4. solve each port's O/S/L and each pair's through per frequency point,
  5. declare the matching method, write every required term, SAVE, switch correction on,
  6. read the coefficients back — a mismatched readback means the instrument ignored or truncated a write,
  7. verify by re-measuring every through with correction on and comparing with the FACTORY data.
"""
from __future__ import annotations

import time
from dataclasses import dataclass, field

from .librecal import LibreCAL
from .mathx import interp_params
from .solvers import PortTerms, solve_ports

#: Expected |S| range at the low end for each reflection standard. Used to detect a relay that has not moved.
#: An entry may also be a predicate taking the complex reading, when a magnitude window cannot tell the
#: standards apart on a particular instrument.
EXPECT = {'OPEN': (0.80, 1.30), 'SHORT': (0.45, 0.90), 'LOAD': (0.0, 0.30)}
#: Seconds to wait after switching the LibreCAL. 0.5 was sometimes not enough; 3.5 s always was.
SETTLE_S = 3.0
#: Seconds to wait after a fresh through connection.
THRU_SETTLE_S = 5.0


@dataclass
class CalResult:
    ok: bool = False
    message: str = ''
    terms: PortTerms | None = None
    readback_mismatches: int = -1
    selfcheck: dict = field(default_factory=dict)      # standard -> worst reproduction error
    verify: dict = field(default_factory=dict)         # 'a-b' -> [(mean, max) x4]
    raw: dict = field(default_factory=dict)
    truth: dict = field(default_factory=dict)


def load_truth(freqs, coefficient_source, ports, pairs):
    """Build the `truth` dict from LibreCAL FACTORY data.

    coefficient_source(name) -> [(f_Hz, [S...])] (the LibreCAL's own measured standards).
    """
    truth = {}
    for p in ports:
        for k, name in (('o', 'OPEN'), ('s', 'SHORT'), ('l', 'LOAD')):
            truth[f'{k}{p}'] = interp_params(coefficient_source(f'P{p}_{name}'), freqs)[0]
    for a, b in pairs:
        s = interp_params(coefficient_source(f'P{a}{b}_THROUGH'), freqs)
        truth[f'thru_{a}{b}'] = dict(zip(('s11', 's21', 's12', 's22'), s))
    return truth


def _looks_right(value: complex, rule) -> bool:
    """Does this reflection standard reading look like the standard it should be?"""
    if callable(rule):
        return bool(rule(value))
    lo, hi = rule
    return lo <= abs(value) <= hi


def _measure_standard(vna, cal: LibreCAL, port: int, name: str, others, sweep_s, log,
                      expect=None) -> list[complex]:
    """Switch one reflection standard, settle, and return its raw reflection once it looks right."""
    rule = (expect or EXPECT)[name]
    last = None
    for attempt in range(10):
        for q in others:
            cal.set_port(q, 'NONE')
        cal.set_port(port, name)
        time.sleep(SETTLE_S if attempt < 2 else 2.0)
        last = vna.read_param(f'S{port}{port}', sweep_s)
        if _looks_right(last[0], rule):
            return last
        log(f'    P{port} {name}: {last[0]:.3f} does not look like {name}, retry {attempt + 1}')
    raise RuntimeError(f'P{port} {name}: could not get a stable reading (last {last[0]:.3f})')


def _measure_thru(vna, cal: LibreCAL, a: int, b: int, sweep_s, log) -> dict:
    """Connect the LibreCAL through between a and b and return the four raw S-parameters."""
    for attempt in range(8):
        for q in range(1, 5):
            cal.set_port(q, 'NONE')
        cal.set_port(a, 'THROUGH', b)
        time.sleep(THRU_SETTLE_S if attempt < 2 else 2.0)
        m = {sp: vna.read_param(sp, sweep_s) for sp in (f'S{a}{a}', f'S{b}{a}', f'S{a}{b}', f'S{b}{b}')}
        if abs(m[f'S{b}{a}'][0]) > 0.5 and abs(m[f'S{a}{b}'][0]) > 0.5:
            return dict(m11=m[f'S{a}{a}'], m21=m[f'S{b}{a}'], m12=m[f'S{a}{b}'], m22=m[f'S{b}{b}'])
        log(f'    THRU {a}-{b}: transmission too low, retry {attempt + 1}')
    raise RuntimeError(f'THRU {a}-{b}: could not get a stable reading')


def measure_all(vna, cal: LibreCAL, ports, pairs, sweep_s, log=print) -> dict:
    """Measure every O/S/L and every through for the given port set, raw."""
    expect = getattr(vna, 'expect', None) or EXPECT
    raw = {}
    for p in ports:
        others = [q for q in range(1, 5) if q != p]
        for k, name in (('o', 'OPEN'), ('s', 'SHORT'), ('l', 'LOAD')):
            raw[f'{k}{p}'] = _measure_standard(vna, cal, p, name, others, sweep_s, log, expect)
            log(f'    P{p} {name}: {raw[f"{k}{p}"][0]:.4f}')
    for a, b in pairs:
        raw[f'thru_{a}{b}'] = _measure_thru(vna, cal, a, b, sweep_s, log)
        log(f'    THRU {a}-{b}: S{b}{a}={raw[f"thru_{a}{b}"]["m21"][0]:.4f}')
    return raw


def solve(raw, truth, freqs, ports, isolation=None) -> tuple[PortTerms, dict]:
    """Solve the terms and report how well they reproduce each standard (should be ~1e-16)."""
    t = solve_ports(freqs, ports, raw, truth, isolation)
    check = {}
    for p in ports:
        for name, key in (('OPEN', f'o{p}'), ('SHORT', f's{p}'), ('LOAD', f'l{p}')):
            ed, es, er = t.ed[p], t.es[p], t.er[p]
            worst = 0.0
            for i, (m, g) in enumerate(zip(raw[key], truth[key])):
                g_calc = (m - ed[i]) / (er[i] + es[i] * (m - ed[i]))
                worst = max(worst, abs(g_calc - g))
            check[f'P{p} {name}'] = worst
    return t, check


def verify(vna, cal: LibreCAL, t: PortTerms, truth, pairs, freqs, sweep_s, log=print) -> dict:
    """Re-measure every through with correction on and compare with FACTORY. Returns 'a-b' -> [(mean,max)x4]."""
    out = {}
    for a, b in pairs:
        for q in range(1, 5):
            cal.set_port(q, 'NONE')
        cal.set_port(a, 'THROUGH', b)
        time.sleep(THRU_SETTLE_S)
        errs = []
        for idx, sp in enumerate((f'S{a}{a}', f'S{b}{a}', f'S{a}{b}', f'S{b}{b}')):
            got = vna.read_param(sp, sweep_s)
            want = truth[f'thru_{a}{b}'][('s11', 's21', 's12', 's22')[idx]]
            e = [abs(x - y) for x, y in zip(got, want)]
            errs.append((sum(e) / len(e), max(e)))
        out[f'{a}-{b}'] = errs
        log(f'    THRU {a}-{b}: ' + ' '.join(
            f'{sp}:{m:.4f}/{x:.4f}' for (m, x), sp in
            zip(errs, (f'S{a}{a}', f'S{b}{a}', f'S{a}{b}', f'S{b}{b}'))))
    return out


def calibrate(vna, cal: LibreCAL, coefficient_source, ports=(1, 2, 3, 4), points: int = 201,
              ifbw: int | None = None, isolation=None, log=print) -> CalResult:
    """Run the whole verified cycle for a port subset. See the module docstring for why each step exists."""
    res = CalResult()
    ports = tuple(ports)
    pairs = [(a, b) for a in ports for b in ports if a < b]
    try:
        log(f'VNA: {vna.identify()}')
        vna.set_sweep(points, ifbw)
        sweep_s = vna.sweep_time()
        freqs = vna.axis()
        log(f'sweep: {len(freqs)} points, {freqs[0] / 1e6:.3g}-{freqs[-1] / 1e9:.3g} GHz, '
            f'IFBW {vna.ifbw()} Hz, {sweep_s:.3f} s/sweep')
        if len(freqs) != points:
            raise RuntimeError(f'axis has {len(freqs)} points, asked for {points}')

        # The LibreCAL's FACTORY data has a finite range (9 kHz - 8.5 GHz on this module). A sweep
        # outside it would be "calibrated" against extrapolated references that do not exist, so the
        # run is refused instead.
        probe_rows = coefficient_source(f'P{ports[0]}_OPEN')
        lo, hi = probe_rows[0][0], probe_rows[-1][0]
        if freqs[0] < lo - 1.0 or freqs[-1] > hi + 1.0:
            raise RuntimeError(
                f'the sweep {freqs[0] / 1e9:.3f}-{freqs[-1] / 1e9:.3f} GHz is outside the LibreCAL '
                f'coefficient range {lo / 1e9:.3f}-{hi / 1e9:.3f} GHz; narrow the sweep or select a '
                f'channel that stays inside it')

        vna.setup_traces()

        truth = load_truth(freqs, coefficient_source, ports, pairs)
        res.truth = truth

        vna.prepare_for_raw()
        raw = measure_all(vna, cal, ports, pairs, sweep_s, log)
        res.raw = raw
        cal.release()

        t, check = solve(raw, truth, freqs, ports, isolation)
        res.terms, res.selfcheck = t, check
        worst = max(check.values())
        log(f'solved {len(t.terms_for_write())} term arrays over {len(freqs)} points '
            f'(worst standard reproduction {worst:.1e})')
        if worst > 1e-6:
            raise RuntimeError(f'the solved terms do not reproduce the standards ({worst:.3g})')

        bad = vna.apply_terms(t)
        res.readback_mismatches = bad
        log(f'coefficients written and saved (readback mismatches: {bad})')
        if bad:
            raise RuntimeError(f'{bad} coefficient arrays did not read back as written')

        res.verify = verify(vna, cal, t, truth, pairs, freqs, sweep_s, log)
        flat = [x for pair in res.verify.values() for _, x in pair]
        res.ok = True
        if flat:
            worst_verify = max(flat)
            res.message = (f'{len(ports)}-port calibration over {len(freqs)} points; worst through '
                           f'error {worst_verify:.4f}')
        else:
            # A single-port calibration has no through pairs; the standards were already checked by
            # the solver, so report that instead of inventing a through figure.
            res.message = (f'{len(ports)}-port calibration over {len(freqs)} points; '
                           f'standards reproduced to {worst:.1e}')
        log(res.message)
    finally:
        vna.hand_back()
    return res
