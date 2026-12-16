"""
Command line for the verified workflows on a Siglent SNA5000X series analyzer.

    python -m librecal_asst.sna.cli info --resource socket://192.168.8.133

    python -m librecal_asst.sna.cli calibrate --resource socket://192.168.8.133 \
        --librecal COM5 --ports 1,2 --points 201 --ifbw 10000 --out sna-cal.json

The SNA has no ``:SENS:CORR:TYPE?`` query, so ``info`` reports the coefficient arrays instead of the
calibration type.
"""
from __future__ import annotations

import argparse
import json
import os
import sys

from ..calibration import calibrate, load_truth, verify
from ..coeffcache import cache_coefficients as _cache_coefficients
from ..coeffcache import coefficient_source as _coefficient_source
from ..librecal import LibreCAL
from ..solvers import PortTerms
from .instrument import SNA

DEFAULT_RESOURCE = os.environ.get('LIBRECAL_SNA_RESOURCE', '')


def cmd_info(args) -> int:
    vna = SNA(args.resource)
    try:
        print('VNA :', vna.identify())
        print(f'      {vna.port_count()} ports, {vna.points()} points, '
              f'IFBW {vna.ifbw()} Hz, sweep {vna.sweep_time():.3f} s')
        print(f'      {vna.start_hz() / 1e6:.3f} MHz - {vna.stop_hz() / 1e9:.3f} GHz')
        print(f'      correction {"on" if vna.correction_on() else "off"}')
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


def _names(ports):
    pairs = [(a, b) for a in ports for b in ports if a < b]
    names = [f'P{p}_{s}' for p in ports for s in ('OPEN', 'SHORT', 'LOAD')]
    names += [f'P{a}{b}_THROUGH' for a, b in pairs]
    return names, pairs


def cmd_calibrate(args) -> int:
    ports = tuple(int(p) for p in args.ports.split(','))
    names, pairs = _names(ports)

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

    vna = SNA(args.resource)
    cal = LibreCAL.open(args.librecal)
    try:
        # Only the active channel can be calibrated; say which one, so the operator can check it.
        print(vna.channel_report())
        chans = vna.channels()
        if len(chans) > 1 and not args.yes:
            print('This instrument has %d channels; only the active channel %d will be calibrated.'
                  % (len(chans), vna.channel()))
            print('Re-run with --yes once you have confirmed the instrument shows that channel.')
            return 1
        res = calibrate(vna, cal, source, ports=ports, points=args.points, ifbw=args.ifbw)
    finally:
        vna.close()
        cal.close()

    if not res.ok:
        print('FAILED:', res.message)
        return 1
    with open(args.out, 'w') as fh:
        json.dump({'instrument': 'SNA5000X', 'ports': list(ports),
                   'points': args.points, 'ifbw': args.ifbw,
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
    names, pairs = _names(ports)

    try:
        names_cached = _coefficient_source(args.coefficients)
    except (OSError, KeyError):
        print(f'{args.coefficients} is missing; it must hold the FACTORY data for these ports')
        return 1

    vna = SNA(args.resource)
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
    common.add_argument('--resource', default=DEFAULT_RESOURCE,
                        help='socket://<host>[:5025] or a VISA address')
    common.add_argument('--librecal', default='COM5')

    ap = argparse.ArgumentParser(prog='librecal-sna', description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)

    sub.add_parser('info', parents=[common],
                   help='identify the SNA and the LibreCAL').set_defaults(func=cmd_info)

    c = sub.add_parser('calibrate', parents=[common], help='run the full calibration cycle')
    c.add_argument('--ports', default='1,2', help='e.g. 1 / 1,2')
    c.add_argument('--points', type=int, default=201)
    c.add_argument('--ifbw', type=int, default=None,
                   help='IF bandwidth in Hz (omit to keep the current)')
    c.add_argument('--cache', default='factory-cache.json',
                   help='where to store the FACTORY coefficients')
    c.add_argument('--coefficients', default=None,
                   help='use this cached file instead of reading the LibreCAL')
    c.add_argument('--out', default='sna-calibration.json')
    c.add_argument('--yes', action='store_true',
                   help='proceed without asking when the analyzer has several channels '
                        '(only the active one is calibrated)')
    c.set_defaults(func=cmd_calibrate)

    v = sub.add_parser('verify', parents=[common],
                       help='re-apply a saved calibration and verify it')
    v.add_argument('--result', required=True)
    v.add_argument('--coefficients', default='factory-cache.json')
    v.set_defaults(func=cmd_verify)

    args = ap.parse_args(argv)
    if not args.resource:
        ap.error('no VNA address: pass --resource socket://<ip> '
                 'or set LIBRECAL_SNA_RESOURCE')
    return args.func(args)


if __name__ == '__main__':
    sys.exit(main())
