"""
Command line for the verified workflows.

    python -m librecal_asst.e5071c.cli calibrate --resource TCPIP0::<vna-ip>::inst0::INSTR \
        --librecal COM5 --ports 1,2,3,4 --points 201 --ifbw 300 --out cal.json

    python -m librecal_asst.e5071c.cli verify --result cal.json        # re-check a saved calibration
    python -m librecal_asst.e5071c.cli info                            # identify both instruments

`calibrate` runs the full cycle described in librecal_asst/calibration.py and reports the through error.
The VNA address comes from --resource, else $LIBRECAL_ASST_RESOURCE; there is no built-in default because the
address belongs to the installation.
"""
from __future__ import annotations

import argparse
import json
import os
import sys

from ..calibration import calibrate, load_truth, verify, SETTLE_S
from ..coeffcache import cache_coefficients as _cache_coefficients
from ..coeffcache import coefficient_source as _coefficient_source
from ..librecal import LibreCAL
from ..solvers import PortTerms
from .instrument import E5071C

DEFAULT_RESOURCE = os.environ.get('LIBRECAL_ASST_RESOURCE', '')


def cmd_info(args) -> int:
    vna = E5071C(args.resource)
    try:
        print('VNA :', vna.identify())
        print(f'      {vna.points()} points, IFBW {vna.ifbw()} Hz, sweep {vna.sweep_time():.3f} s')
        print(f'      correction {"on" if vna.correction_on() else "off"}, '
              f'type {vna.correction_type()}')
    finally:
        vna.close()
    cal = LibreCAL.open(args.librecal)
    try:
        info = cal.identify()
        print('LCAL:', info['idn'])
        print(f'      {info["ports"]} ports, {info["temperature"]:.1f} C, '
              f'{"stable" if info["stable"] else "not stable"}')
        print('      sets:', ', '.join(cal.coefficient_sets()))
    finally:
        cal.release()
        cal.close()
    return 0


def cmd_calibrate(args) -> int:
    ports = tuple(int(p) for p in args.ports.split(','))
    pairs = [(a, b) for a in ports for b in ports if a < b]
    names = [f'P{p}_{s}' for p in ports for s in ('OPEN', 'SHORT', 'LOAD')]
    names += [f'P{a}{b}_THROUGH' for a, b in pairs]

    if args.coefficients:
        source = _coefficient_source(args.coefficients)
        print(f'using cached coefficients from {args.coefficients}')
    else:
        cal = LibreCAL.open(args.librecal)
        try:
            print('reading LibreCAL FACTORY coefficients ...')
            _cache_coefficients(cal, names, args.cache)
        finally:
            cal.release()
            cal.close()
        source = _coefficient_source(args.cache)

    vna = E5071C(args.resource)
    cal = LibreCAL.open(args.librecal)
    try:
        res = calibrate(vna, cal, source, ports=ports, points=args.points, ifbw=args.ifbw)
    finally:
        vna.close()
        cal.close()

    if not res.ok:
        print('FAILED:', res.message)
        return 1
    with open(args.out, 'w') as fh:
        json.dump({'ports': list(ports), 'points': args.points, 'ifbw': args.ifbw,
                   'readback_mismatches': res.readback_mismatches,
                   'selfcheck': {k: v for k, v in res.selfcheck.items()},
                   'verify': {k: [[m, x] for m, x in v] for k, v in res.verify.items()},
                   'terms': {f'{kind}_{r}{s}': [[z.real, z.imag] for z in vals]
                             for kind, r, s, vals in res.terms.terms_for_write()}}, fh)
    print(f'saved {args.out}')
    return 0


def cmd_verify(args) -> int:
    with open(args.result) as fh:
        saved = json.load(fh)
    ports = tuple(saved['ports'])
    pairs = [(a, b) for a in ports for b in ports if a < b]
    names = [f'P{p}_{s}' for p in ports for s in ('OPEN', 'SHORT', 'LOAD')]
    names += [f'P{a}{b}_THROUGH' for a, b in pairs]

    cal = LibreCAL.open(args.librecal)
    try:
        names_cached = _coefficient_source(args.coefficients)
    except (OSError, KeyError):
        print(f'{args.coefficients} is missing; it must hold the FACTORY data for these ports')
        return 1
    cal.release()
    cal.close()

    vna = E5071C(args.resource)
    cal = LibreCAL.open(args.librecal)
    try:
        points = saved['points']
        ifbw = saved.get('ifbw') or None
        vna.set_sweep(points, ifbw)
        freqs = vna.axis()
        truth = load_truth(freqs, names_cached, ports, pairs)
        t = PortTerms(freqs, ports)
        for p in ports:
            t.ed[p] = [complex(*v) for v in saved['terms'][f'ED_{p}{p}']]
            t.es[p] = [complex(*v) for v in saved['terms'][f'ES_{p}{p}']]
            t.er[p] = [complex(*v) for v in saved['terms'][f'ER_{p}{p}']]
        for r in ports:
            for s in ports:
                if r == s:
                    continue
                t.el[(r, s)] = [complex(*v) for v in saved['terms'][f'EL_{r}{s}']]
                t.et[(r, s)] = [complex(*v) for v in saved['terms'][f'ET_{r}{s}']]
                t.ex[(r, s)] = [complex(*v) for v in saved['terms'][f'EX_{r}{s}']]
        bad = vna.apply_terms(t)
        print(f'restore readback mismatches: {bad}')
        res = verify(vna, cal, t, truth, pairs, freqs, vna.sweep_time())
    finally:
        vna.hand_back()
        vna.close()
        cal.close()
    worst = max(x for pair in res.values() for _, x in pair)
    print(f'worst through error {worst:.4f}')
    return 0 if worst < 0.05 and bad == 0 else 1


def main(argv=None) -> int:
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument('--resource', default=DEFAULT_RESOURCE)
    common.add_argument('--librecal', default='COM5')

    ap = argparse.ArgumentParser(prog='librecal-asst', description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)

    sub.add_parser('info', parents=[common],
                   help='identify the VNA and the LibreCAL').set_defaults(func=cmd_info)

    c = sub.add_parser('calibrate', parents=[common], help='run the full calibration cycle')
    c.add_argument('--ports', default='1,2,3,4', help='e.g. 1,2 / 1,2,3 / 1,2,3,4')
    c.add_argument('--points', type=int, default=201)
    c.add_argument('--ifbw', type=int, default=None, help='IF bandwidth in Hz (omit to keep the current)')
    c.add_argument('--cache', default='factory-cache.json', help='where to store the FACTORY coefficients')
    c.add_argument('--coefficients', default=None, help='use this cached file instead of reading the LibreCAL')
    c.add_argument('--out', default='calibration.json')
    c.set_defaults(func=cmd_calibrate)

    v = sub.add_parser('verify', parents=[common],
                       help='re-apply a saved calibration and verify it')
    v.add_argument('--result', required=True)
    v.add_argument('--coefficients', default='factory-cache.json')
    v.set_defaults(func=cmd_verify)

    args = ap.parse_args(argv)
    if not args.resource:
        ap.error('no VNA address: pass --resource TCPIP0::<ip>::inst0::INSTR '
                 'or set LIBRECAL_ASST_RESOURCE')
    return args.func(args)


if __name__ == '__main__':
    sys.exit(main())
