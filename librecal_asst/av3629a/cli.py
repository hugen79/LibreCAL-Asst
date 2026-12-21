"""Command line for the AV3629A.

    python -m librecal_asst.av3629a.cli info --host <ip>
    python -m librecal_asst.av3629a.cli calibrate --host <ip> --ports 1,2 --points 201 --ifbw 300 \
        --coefficients data/factory-cache.json --out data/cal-av.json
    python -m librecal_asst.av3629a.cli verify --result data/cal-av.json

The instrument's SCPI service listens on port 1024, not the usual 5025; both are configurable.
"""
from __future__ import annotations

import argparse
import json
import os
import sys

from ..calibration import calibrate, load_truth, verify
from ..coeffcache import cache_coefficients
from ..coeffcache import coefficient_source
from ..librecal import LibreCAL
from ..solvers import PortTerms
from .instrument import AV3629A, AvError

DEFAULT_HOST = os.environ.get('LIBRECAL_AV_HOST', '')
DEFAULT_PORT = int(os.environ.get('LIBRECAL_AV_PORT', '1024'))


def _open(args) -> AV3629A:
    vna = AV3629A(args.host, args.port)
    try:
        # Before set_sweep and outside any cleanup that sends hand_back().
        if args.func != cmd_info:
            vna.check_data_routing()
        return vna
    except Exception:
        vna.close()
        raise


def cmd_info(args) -> int:
    vna = _open(args)
    try:
        print('VNA :', vna.identify())
        print(f'      {vna.points()} points, IFBW {vna.ifbw()} Hz, sweep {vna.sweep_time():.3f} s')
        print(f'      correction {"on" if vna.correction_on() else "off"}, method {vna.correction_type()}')
        try:
            vna.check_data_routing()
            print(f'      error arrays: {"present" if vna.has_error_arrays() else "absent"}')
        except Exception as exc:
            print(f'      error arrays: cannot tell ({exc})')
        print('      measurements:', ', '.join(f'{k}' for k in sorted(vna.measurements())))
    finally:
        vna.close()
    cal = LibreCAL.open(args.librecal)
    try:
        info = cal.identify()
        print('LCAL:', info['idn'])
        print(f'      {info["ports"]} ports, {info["temperature"]:.1f} C, '
              f'{"stable" if info["stable"] else "not stable"}')
    finally:
        cal.release()
        cal.close()
    return 0


def _names(ports) -> list[str]:
    pairs = [(a, b) for a in ports for b in ports if a < b]
    n = [f'P{p}_{s}' for p in ports for s in ('OPEN', 'SHORT', 'LOAD')]
    return n + [f'P{a}{b}_THROUGH' for a, b in pairs]


def cmd_calibrate(args) -> int:
    ports = tuple(int(p) for p in args.ports.split(','))
    if ports != (1, 2):
        print('AV3629A is a two-port instrument; --ports must be 1,2')
        return 2

    if args.coefficients:
        source = coefficient_source(args.coefficients)
        print(f'using cached coefficients from {args.coefficients}')
    else:
        cal = LibreCAL.open(args.librecal)
        try:
            print('reading LibreCAL FACTORY coefficients ...')
            cache_coefficients(cal, _names(ports), args.cache)
        finally:
            cal.release()
            cal.close()
        source = coefficient_source(args.cache)

    vna = _open(args)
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
        json.dump({'instrument': 'AV3629A', 'ports': list(ports), 'points': args.points,
                   'ifbw': args.ifbw, 'readback_mismatches': res.readback_mismatches,
                   'selfcheck': dict(res.selfcheck),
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
    source = coefficient_source(args.coefficients)

    vna = _open(args)
    cal = LibreCAL.open(args.librecal)
    try:
        points = saved['points']
        ifbw = saved.get('ifbw') or None
        vna.set_sweep(points, ifbw)
        freqs = vna.axis()
        truth = load_truth(freqs, source, ports, pairs)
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


def cmd_response(args) -> int:
    from .response import display_response
    vna = AV3629A(args.host, args.port)
    try:
        cal = LibreCAL.open(args.librecal)
        try:
            mean, peak = display_response(vna, cal, args.replace_memory)
        finally:
            try:
                cal.release()
            finally:
                cal.close()
    finally:
        vna.close()
    print(f'S12 DIV active (display/FDATA only, SDATA raw); mean/max {mean:.5g}/{peak:.5g} dB')
    return 0


def cmd_export(args) -> int:
    from .export import capture, write_s2p
    if not args.out.lower().endswith('.s2p') or os.path.exists(args.out):
        raise AvError('Choose a new .s2p file; existing files are not overwritten')
    vna = AV3629A(args.host, args.port)
    try:
        freqs, traces, _ = capture(vna)
    finally:
        vna.close()
    write_s2p(args.out, freqs, traces)
    print(f'Saved {len(freqs)} panel-verified points to {args.out}')
    return 0


def main(argv=None) -> int:
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument('--host', default=DEFAULT_HOST)
    common.add_argument('--port', type=int, default=DEFAULT_PORT)
    common.add_argument('--librecal', default='COM5')

    ap = argparse.ArgumentParser(prog='librecal-av3629a', description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)

    sub.add_parser('info', parents=[common],
                   help='identify the VNA and the LibreCAL').set_defaults(func=cmd_info)

    e = sub.add_parser('export-hybrid', parents=[common],
                       help='export active hybrid correction to a new 50-ohm Touchstone file')
    e.add_argument('--out', required=True)
    e.set_defaults(func=cmd_export)

    r = sub.add_parser('s12-response', parents=[common],
                       help='normalize selected S12 display via memory DIV; not full SOLT')
    r.add_argument('--replace-memory', action='store_true', help='discard existing S12 trace memory')
    r.set_defaults(func=cmd_response)

    c = sub.add_parser('calibrate', parents=[common], help='run the full calibration cycle')
    c.add_argument('--ports', default='1,2')
    c.add_argument('--points', type=int, default=201)
    c.add_argument('--ifbw', type=int, default=None)
    c.add_argument('--cache', default='factory-cache.json')
    c.add_argument('--coefficients', default=None)
    c.add_argument('--out', default='calibration-av.json')
    c.set_defaults(func=cmd_calibrate)

    v = sub.add_parser('verify', parents=[common],
                       help='re-apply a saved calibration and verify it')
    v.add_argument('--result', required=True)
    v.add_argument('--coefficients', default='factory-cache.json')
    v.set_defaults(func=cmd_verify)

    args = ap.parse_args(argv)
    if not args.host:
        ap.error('no VNA address: pass --host <ip> or set LIBRECAL_AV_HOST')
    try:
        return args.func(args)
    except AvError as exc:
        print(f'FAILED: {exc}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
