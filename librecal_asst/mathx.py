"""
Complex 3x3 linear algebra and interpolation used by the per-point calibration solvers.

Verified on hardware: the E5071C 4-port calibration (SOLT2/SOLT3/SOLT4) reaches 0.0002-0.0009 mean
through error, and every solve reproduces its own standards to ~1e-16 with these routines.
"""
from __future__ import annotations

import bisect


def det3(m) -> complex:
    """Determinant of a 3x3 complex matrix given as a list of 3 rows of 3 values."""
    return (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
            - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
            + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]))


def solve3(rows, rhs) -> list[complex]:
    """Cramer's rule for a 3x3 system. Raises ValueError when the matrix is singular."""
    dd = det3(rows)
    if dd == 0:
        raise ValueError('singular 3x3 system')
    out = []
    for c in range(3):
        m = [r[:] for r in rows]
        for i in range(3):
            m[i][c] = rhs[i]
        out.append(det3(m) / dd)
    return out


def interp_complex(rows, freqs) -> list[complex]:
    """Linear interpolation of [(f_Hz, z)] onto freqs, holding the end values outside the data.

    `z` may be complex or a list/tuple whose first element is used. rows must be ascending in frequency.
    """
    fs = [r[0] for r in rows]
    zs = [r[1][0] if isinstance(r[1], (list, tuple)) else r[1] for r in rows]
    if not fs:
        raise ValueError('no data to interpolate')
    out = []
    for f in freqs:
        if f <= fs[0]:
            out.append(complex(zs[0]))
            continue
        if f >= fs[-1]:
            out.append(complex(zs[-1]))
            continue
        j = bisect.bisect_left(fs, f) - 1           # fs[j] < f <= fs[j+1]
        t = (f - fs[j]) / (fs[j + 1] - fs[j])
        out.append(zs[j] + (zs[j + 1] - zs[j]) * t)
    return out


def interp_params(rows, freqs) -> list[list[complex]]:
    """Interpolate every S-parameter of LibreCAL rows [(f, [S...])] onto freqs.

    Returns one list per parameter index. This is the form the calibration solvers expect.
    """
    if not rows:
        raise ValueError('no rows to interpolate')
    nparam = len(rows[0][1])
    return [interp_complex([(f, s[i]) for f, s in rows], freqs) for i in range(nparam)]
