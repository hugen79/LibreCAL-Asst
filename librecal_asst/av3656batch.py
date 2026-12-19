"""AV3656B 1.3.0: shared-standard software calibration. Never upload to the VNA."""
from __future__ import annotations

import argparse
import json
import time
from pathlib import Path

from .av3656b import AV3656B, PARAMS, STANDARDS, AvError, banks, compare, software_correct
from .calibration import load_truth, solve
from .librecal import LibreCAL


def batch(host, channels, cal, log=print):
    channels = tuple(channels)
    if not channels or len(set(channels)) != len(channels) or not all(1 <= ch <= 64 for ch in channels):
        raise AvError('choose distinct channels in 1..64')
    info = cal.identify()
    if not info['stable'] or info['ports'] != 4 or any(cal.get_port(p) != 'NONE' for p in range(1, 5)):
        raise AvError('requires stable idle four-port LibreCAL')
    dev = AV3656B(host, channel=channels[0])
    v = dev.link
    saved, grid, raw, refs, terms, results = {}, {}, {}, {}, {}, {}
    cache = {}

    def source(name):
        if name not in cache:
            cache[name] = cal.coefficient('FACTORY', name)
        rows = cache[name]
        if not rows or rows[0][0] > dev.freq[0] or rows[-1][0] < dev.freq[-1]:
            raise AvError('outside FACTORY range: ' + name)
        return rows

    def use(ch):
        v.channel = ch
        dev.freq, dev.bw, dev.seconds, v._measurements = grid[ch]
        v.select('S11')
        if v.correction_on() or dev.grid() != dev.freq or v.ifbw() != dev.bw:
            raise AvError(f'CH{ch}: sweep or correction changed')
        v.check('channel selection')

    def connect(p, std):
        cal.release()
        if std == 'THROUGH':
            cal.set_port(1, std, 2)
        else:
            for port in ([p] if p else [1, 2]):
                cal.set_port(port, std)
        time.sleep(2 if std == 'THROUGH' else 1)

    try:
        for ch in channels:
            v.channel = ch
            log((ch, dev.inspect()))
            selected = v.query('CALC:PAR:SEL?').strip('"')
            v.check('selection')
            if selected not in [name for name, _ in v.catalogue()] or v.correction_on():
                raise AvError(f'CH{ch}: select an existing measurement and disable correction')
            v.setup_traces(PARAMS)
            saved[ch] = selected
            grid[ch] = dev.freq, dev.bw, dev.seconds, v.measurements()
            raw[ch], results[ch] = {}, {}
        active = int(v.query('SERV:CHAN:ACT?'))
        cont = v.query('INIT:CONT?')
        if active not in saved or cont not in ('ON','OFF','1','0') or not v.query('TRIG:SOUR?').upper().startswith('IMM'):
            raise AvError('include the active channel and use Immediate trigger')
        idn = v.identify()
        v.check('preflight')
        for ch in channels:
            dev.freq = grid[ch][0]
            refs[ch] = load_truth(dev.freq, source, (1, 2), [(1, 2)])
        try:
            v.command('INIT:CONT OFF')
            for p in (1, 2):
                sp = f'S{p}{p}'
                for std in STANDARDS:
                    connect(p, std)
                    for ch in channels:
                        use(ch)
                        raw[ch][std[0].lower()+str(p)] = dev.sample([sp], False)[sp]
                    log(f'P{p} {std}')
            connect(1, 'THROUGH')
            for ch in channels:
                use(ch)
                traces = dev.sample(PARAMS, False)
                raw[ch]['thru_12'] = {'m'+s[1:]: a for s,a in traces.items()}
                terms[ch], fit = solve(raw[ch], refs[ch], dev.freq, (1,2))
                if not all(e < 1e-6 for e in fit.values()):
                    raise AvError(f'CH{ch}: reflection solve failed')
                banks(terms[ch])
            for std in (*STANDARDS, 'THROUGH'):
                connect(None, std)
                for ch in channels:
                    use(ch)
                    corrected = software_correct(terms[ch], dev.sample(PARAMS, False))
                    for sp in (PARAMS if std == 'THROUGH' else ('S11','S22')):
                        if std == 'THROUGH':
                            want, label = refs[ch]['thru_12'][sp.lower()], sp
                        else:
                            want, label = refs[ch][std[0].lower()+sp[1]], sp+' '+std
                        results[ch][label] = compare(corrected[sp], want, f'CH{ch} {label}', .05)
            profiles = {}
            for ch in channels:
                use(ch)
                slots = banks(terms[ch])[1]
                profiles[ch] = dict(mode='software-only', idn=idn, module=info['serial'], channel=ch,
                                    freq=dev.freq, ifbw=dev.bw, verification=results[ch],
                                    terms={k:[[z.real,z.imag] for z in arr] for k,arr in slots.items()})
            return profiles
        finally:
            try:
                cal.release()
            finally:
                for ch in sorted(channels, key=lambda k: k == active):
                    v.write(f'CALC{ch}:PAR:SEL "{saved[ch]}"')
                v.command('INIT:CONT '+cont)
                if int(v.query('SERV:CHAN:ACT?')) != active or v.query('INIT:CONT?') != cont:
                    raise AvError('check trigger and active channel after restore')
    finally:
        dev.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--channels', required=True)
    parser.add_argument('--host', required=True)
    parser.add_argument('--librecal', required=True)
    parser.add_argument('--out', required=True, type=Path)
    args = parser.parse_args()
    if args.out.exists():
        parser.error('choose a new output directory')
    cal = LibreCAL.open(args.librecal)
    try:
        profiles = batch(args.host, map(int, args.channels.split(',')), cal)
    finally:
        cal.close()
    args.out.mkdir()
    for channel, profile in profiles.items():
        (args.out/f'CH{channel}.json').write_text(json.dumps(profile, allow_nan=False), encoding='utf8')
        print(channel, profile['verification'])
