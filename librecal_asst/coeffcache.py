"""Reading the LibreCAL FACTORY coefficients once and caching them.

A full four-port set is 6202 points per standard and there are eighteen standards, so re-reading it for
every run costs minutes. The cache is a plain JSON file: {name: [[f_Hz, [[re, im], ...]], ...]}.
"""
from __future__ import annotations

import json


def cache_coefficients(cal, names, path: str, log=print) -> None:
    """Read FACTORY coefficients for `names` and write them to `path`."""
    out = {}
    for n in names:
        rows = cal.coefficient('FACTORY', n)
        out[n] = [[f, [[z.real, z.imag] for z in s]] for f, s in rows]
        log(f'  {n}: {len(rows)} points')
    with open(path, 'w') as fh:
        json.dump(out, fh)


def coefficient_source(path: str):
    """A coefficient_source(name) callable backed by a cached JSON file."""
    with open(path) as fh:
        cache = json.load(fh)

    def source(name):
        return [(f, [complex(z[0], z[1]) for z in s]) for f, s in cache[name]]

    return source
