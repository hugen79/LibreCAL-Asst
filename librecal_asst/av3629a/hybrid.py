"""Offline coefficient planning for AV3629A SPARSOLT + two trace divisors.

The reverse tracking actually in use must be measured for the current native
seed, not read from SCORR12. No instrument I/O or state changes here.
"""
import cmath
from copy import deepcopy

from ..solvers import PortTerms


def balanced_terms(terms: PortTerms, raw12, unit12):
    """Return proposed upload and S21/S12 SMEM arrays for complex DIV.

    raw12 and unit12 are readings of the same stable through with correction
    off and with all accessible terms set to identity, respectively. The
    upload retains the requested SCORR12; the firmware ignores that slot.
    """
    n = len(terms.freqs)
    if tuple(terms.ports) != (1, 2) or not n:
        raise ValueError('Expected a nonempty 1-2 calibration')
    forward, reverse = terms.et[2, 1], terms.et[1, 2]
    for values in (raw12, unit12, forward, reverse):
        if len(values) != n or any(not cmath.isfinite(z) or abs(z) < 1e-8 for z in values):
            raise ValueError('Invalid through or tracking array')
    gain = [et / (raw / unit) for et, raw, unit in zip(reverse, raw12, unit12)]
    if any(not 0.1 <= abs(g) <= 5 for g in gain):
        raise ValueError('Unverified reverse scale; check native seed and through')
    upload = deepcopy(terms)
    upload.et[2, 1] = [et * g for et, g in zip(forward, gain)]
    return upload, {'S21': [1 / g for g in gain], 'S12': gain}
