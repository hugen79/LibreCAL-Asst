import unittest

from librecal_asst.av3629a.hybrid import balanced_terms
from librecal_asst.solvers import PortTerms, correct_two_port, model_forward


class HybridTests(unittest.TestCase):
    def setUp(self):
        t = self.t = PortTerms([1e6, 2e6], (1, 2))
        for p in (1, 2):
            pair = (3-p, p)
            t.ed[p] = [.01j*p, -.012]
            t.er[p] = [.91+.1j, .88-.11j]
            t.es[p] = [.04j*p, .07]
            t.el[pair] = [.09, -.05j*p]
            t.ex[pair] = [.001j*p, -.002]
            t.et[pair] = [.84+.1j*p, .79-.12j*p]

    def test_nonreciprocal_reflective_dut(self):
        hidden = [.51-.32j, -.63j]
        upload, mem = balanced_terms(self.t, hidden, [1, 1])
        self.assertEqual(self.t.et[2, 1], [.84+.1j, .79-.12j])
        upload.et[1, 2] = hidden  # effective tracking, not SCORR12
        dut = {(1, 1): .35j, (2, 1): .65-.2j, (1, 2): -.09j, (2, 2): -.24+.08j}
        raw = {}
        for s, r in [(1, 2), (2, 1)]:
            rows = [model_forward(self.t, i, s, r, dut) for i in range(2)]
            raw[f'm{s}{s}'], raw[f'm{r}{s}'] = zip(*rows)
        out = correct_two_port(upload, raw)
        for (r, s), expected in dut.items():
            key = f'S{r}{s}'
            for i, z in enumerate(out[key.lower()]):
                self.assertAlmostEqual(z / mem.get(key, [1, 1])[i], expected, places=11)

    def test_invalid_probe(self):
        for probe in ([1], [0, 1], [float('nan'), 1], [1e4, 1]):
            with self.assertRaises(ValueError):
                balanced_terms(self.t, probe, [1, 1])
