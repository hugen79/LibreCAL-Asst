"""Solver tests: build a synthetic error box, solve from synthetic standards, then recover the DUT.

These run without hardware and lock in the maths that the bench calibration depends on.
"""
import cmath
import unittest

from librecal_asst.mathx import det3, interp_complex, interp_params, solve3
from librecal_asst import solvers


class MathTests(unittest.TestCase):
    def test_det3_and_solve3(self):
        rows = [[1, 0, 0], [0, 2, 0], [0, 0, 3]]
        self.assertAlmostEqual(det3(rows).real, 6.0)
        self.assertEqual(solve3(rows, [1, 4, 9]), [1 + 0j, 2 + 0j, 3 + 0j])

    def test_det3_singular(self):
        with self.assertRaises(ValueError):
            solve3([[1, 2, 3], [2, 4, 6], [1, 1, 1]], [1, 2, 3])

    def test_interp_complex(self):
        rows = [(1.0, 1 + 1j), (3.0, 3 + 3j)]
        self.assertEqual(interp_complex(rows, [2.0]), [2 + 2j])
        self.assertEqual(interp_complex(rows, [0.0]), [1 + 1j])      # holds the low end
        self.assertEqual(interp_complex(rows, [9.0]), [3 + 3j])      # holds the high end

    def test_interp_params_keeps_parameters_apart(self):
        rows = [(1.0, [1 + 0j, 9 + 0j]), (2.0, [2 + 0j, 8 + 0j])]
        s11, s21 = interp_params(rows, [1.5])
        self.assertEqual(s11, [1.5 + 0j])
        self.assertEqual(s21, [8.5 + 0j])


class OnePortTests(unittest.TestCase):
    def test_solve_one_port_recovers_box(self):
        ed, es, er = 0.02 + 0.01j, 0.05 - 0.03j, 0.95 + 0.02j
        go, gs, gl = 0.98 + 0.05j, -0.95 + 0.03j, 0.02 + 0.01j

        def meas(g):
            return ed + er * g / (1 - es * g)

        out = solvers.solve_one_port([meas(go)], [meas(gs)], [meas(gl)], [go], [gs], [gl])[0]
        self.assertAlmostEqual(abs(out[0] - ed), 0.0, places=12)
        self.assertAlmostEqual(abs(out[1] - es), 0.0, places=12)
        self.assertAlmostEqual(abs(out[2] - er), 0.0, places=12)

    def test_singular_point_is_interpolated(self):
        # A point where the three standards coincide is singular; it must be filled from its neighbours
        # instead of aborting the whole calibration. Point 1 is singular, 0 and 2 are fine.
        ed, es, er = 0.02 + 0.01j, 0.05 - 0.03j, 0.95 + 0.02j

        def meas(g):
            return ed + er * g / (1 - es * g)

        go, gs, gl = 0.98 + 0.05j, -0.95 + 0.03j, 0.02 + 0.01j
        mo = [meas(go), meas(go), meas(go)]          # middle point: all three standards identical
        ms = [meas(gs), meas(go), meas(gs)]
        ml = [meas(gl), meas(go), meas(gl)]
        out = solvers.solve_one_port(mo, ms, ml, [go] * 3, [gs] * 3, [gl] * 3)
        self.assertEqual(len(out), 3)
        self.assertTrue(all(x is not None for x in out), 'every point must end up solved or filled')
        # The neighbours are exact, and the filled point is bracketed by them.
        self.assertAlmostEqual(abs(out[0][0] - ed), 0.0, places=9)
        self.assertAlmostEqual(abs(out[2][0] - ed), 0.0, places=9)
        self.assertAlmostEqual(abs(out[1][0] - ed), 0.0, places=6)


class TwoPortTests(unittest.TestCase):
    """Solve a known 12-term box and confirm the corrected DUT comes back unchanged."""

    def _build(self, n=5):
        freqs = [1e9 * (i + 1) for i in range(n)]
        E = dict(ed1=0.02 + 0.01j, es1=0.05 - 0.03j, er1=0.95 + 0.02j,
                 ed2=0.015 - 0.008j, es2=0.04 + 0.02j, er2=0.93 - 0.01j,
                 el21=0.06 + 0.01j, et21=0.90 + 0.03j, ex21=0.001 - 0.002j,
                 el12=0.05 - 0.02j, et12=0.88 - 0.02j, ex12=0.002 + 0.001j)
        t = solvers.PortTerms(freqs, (1, 2))
        for p in (1, 2):
            t.ed[p] = [E[f'ed{p}']] * n
            t.es[p] = [E[f'es{p}']] * n
            t.er[p] = [E[f'er{p}']] * n
        for (r, s), suffix in (((2, 1), '21'), ((1, 2), '12')):
            t.el[(r, s)] = [E[f'el{suffix}']] * n
            t.et[(r, s)] = [E[f'et{suffix}']] * n
            t.ex[(r, s)] = [E[f'ex{suffix}']] * n
        return freqs, t

    def test_roundtrip(self):
        n = 5
        freqs, t = self._build(n)

        def mk():
            return {'o1': [], 's1': [], 'l1': [], 'o2': [], 's2': [], 'l2': [],
                    'thru_12': {'m11': [], 'm21': [], 'm12': [], 'm22': [],
                                's11': [], 's21': [], 's12': [], 's22': []}}
        raw = mk()
        truth = mk()
        gos, gss, gls = 0.98 + 0.05j, -0.95 + 0.03j, 0.02 + 0.01j
        g2o, g2s, g2l = 0.97 - 0.04j, -0.96 - 0.02j, 0.03 - 0.01j
        ts11, ts22, ts21, ts12 = 0.05 + 0.02j, 0.04 - 0.01j, 0.92 - 0.03j, 0.91 + 0.02j
        # The box carries a small isolation term, so the solve must be given the matching isolation data.
        iso = {'12': {'m21': [0.001 - 0.002j] * n, 'm12': [0.002 + 0.001j] * n}}
        for _ in range(n):
            for key, g in (('o1', gos), ('s1', gss), ('l1', gls)):
                truth[key].append(g)
                raw[key].append(solvers.model_forward(t, 0, 1, 2, {(1, 1): g})[0])
            for key, g in (('o2', g2o), ('s2', g2s), ('l2', g2l)):
                truth[key].append(g)
                raw[key].append(solvers.model_forward(t, 0, 2, 1, {(2, 2): g})[0])
            thru = {(1, 1): ts11, (2, 1): ts21, (1, 2): ts12, (2, 2): ts22}
            truth['thru_12']['s11'].append(ts11); truth['thru_12']['s21'].append(ts21)
            truth['thru_12']['s12'].append(ts12); truth['thru_12']['s22'].append(ts22)
            m11, m21 = solvers.model_forward(t, 0, 1, 2, thru)
            m22, m12 = solvers.model_forward(t, 0, 2, 1, thru)
            raw['thru_12']['m11'].append(m11); raw['thru_12']['m21'].append(m21)
            raw['thru_12']['m12'].append(m12); raw['thru_12']['m22'].append(m22)

        solved = solvers.solve_ports(freqs, (1, 2), raw, truth, isolation=iso)
        self.assertAlmostEqual(abs(solved.ed[1][0] - (0.02 + 0.01j)), 0.0, places=9)
        self.assertAlmostEqual(abs(solved.et[(2, 1)][0] - (0.90 + 0.03j)), 0.0, places=9)
        self.assertAlmostEqual(abs(solved.el[(2, 1)][0] - (0.06 + 0.01j)), 0.0, places=9)

        # A DUT read through the box must come back exactly.
        dut = {(1, 1): 0.30 + 0.20j, (2, 1): 0.60 - 0.10j, (1, 2): 0.50 + 0.05j, (2, 2): 0.10 - 0.15j}
        m11, m21 = solvers.model_forward(t, 0, 1, 2, dut)
        m22, m12 = solvers.model_forward(t, 0, 2, 1, dut)
        got = solvers.correct_two_port(solved, {'m11': [m11] * n, 'm21': [m21] * n,
                                                'm12': [m12] * n, 'm22': [m22] * n})
        for name, want in (('s11', dut[(1, 1)]), ('s21', dut[(2, 1)]),
                           ('s12', dut[(1, 2)]), ('s22', dut[(2, 2)])):
            self.assertAlmostEqual(abs(got[name][0] - want), 0.0, places=9)


class SubsetTests(unittest.TestCase):
    def test_port_terms_method_names(self):
        t = solvers.PortTerms([1e9], (1, 2, 3))
        self.assertEqual(t.method(), 'SOLT3 1,2,3')
        t4 = solvers.PortTerms([1e9], (1, 2, 3, 4))
        self.assertEqual(t4.method(), 'SOLT4 1,2,3,4')
        t2 = solvers.PortTerms([1e9], (3, 4))
        self.assertEqual(t2.method(), 'SOLT2 3,4')

    def test_written_term_counts(self):
        n = 2
        f = [1e9, 2e9]
        for ports, expected in (((1, 2), 12), ((1, 2, 3), 27), ((1, 2, 3, 4), 48)):
            t = solvers.PortTerms(f, ports)
            for p in ports:
                t.ed[p] = [0j] * n; t.es[p] = [0j] * n; t.er[p] = [0j] * n
            for r in ports:
                for s in ports:
                    if r != s:
                        t.el[(r, s)] = [0j] * n
                        t.et[(r, s)] = [0j] * n
                        t.ex[(r, s)] = [0j] * n
            self.assertEqual(len(t.terms_for_write()), expected, f'ports {ports}')


if __name__ == '__main__':
    unittest.main()
