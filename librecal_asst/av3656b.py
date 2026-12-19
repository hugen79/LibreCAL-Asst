"""Experimental CH1 SOLT2 for CETC41 AV3656B 1.3.0. No preset or sweep changes."""
from __future__ import annotations

import argparse
import math
import time

from .av3629a.instrument import AV3629A, AvError, SCORR_ORDER
from .calibration import load_truth, solve
from .librecal import LibreCAL

PARAMS = ('S11', 'S21', 'S12', 'S22')
STANDARDS = ('OPEN', 'SHORT', 'LOAD')
KEYS = tuple(f'{kind},{r},{s}' for _, kind, r, s in SCORR_ORDER)


def validate(values, n, label):
    if len(values) != n or not all(abs(x) < 1e30 for x in values):
        raise AvError(f'{label}: incomplete or invalid trace')
    return values


def parse_coef(reply, n):
    fields = [float(x) for x in reply.split(',')]
    if len(fields) == 2*n + 1 and fields[0] == n:
        fields = fields[1:]
    if len(fields) != 2*n:
        raise AvError('wrong COEF length or count prefix')
    return validate(list(map(complex, fields[::2], fields[1::2])), n, 'COEF')


def compare(actual, expected, label, limit):
    validate(actual, len(expected), label)
    validate(expected, len(expected), label)
    errors = [abs(x-y) for x, y in zip(actual, expected)]
    peak = max(errors)
    if peak > limit:
        raise AvError(f'{label}: peak error {peak:.6g} at point {errors.index(peak)+1} exceeds {limit}')
    return sum(errors)/len(errors), peak


def banks(terms):
    slots = {f'{kind},{r},{s}': values for kind, r, s, values in terms.terms_for_write()}
    if set(slots) != set(KEYS):
        raise AvError('expected 12 terms for ports 1 and 2')
    for key, values in slots.items():
        validate(values, len(terms.freqs), key)
        if key.startswith(('ER,', 'ET,')) and min(map(abs, values)) < 1e-9:
            raise AvError('invalid tracking: ' + key)
    # On firmware 1.3.0, this extra location controls reverse tracking.
    coef = slots.copy()
    coef['ES,2,2'] = slots['ET,1,2']
    return coef, slots


class AV3656B:
    def __init__(self, host, port=1024):
        self.link = AV3629A(host, port)  # reuse only the socket and shared SCPI primitives

    def close(self):
        self.link.close()

    def grid(self):
        v = self.link
        freq = list(map(float, v.query('SENS:FREQ:DATA?').split(',')))
        if len(freq) != v.points() or len(freq) < 2 or not all(math.isfinite(x) for x in freq) or any(
                a >= b for a, b in zip(freq, freq[1:])):
            raise AvError('invalid sweep grid')
        return freq

    def inspect(self):
        v = self.link
        fields = v.identify().strip().split(',')
        if len(fields) != 4 or fields[:2] != ['CETC41', 'AV3656B'] or fields[3] != '1.3.0':
            raise AvError('requires CETC41 AV3656B firmware 1.3.0')
        v.check('initial error queue')
        v.setup_traces(PARAMS)
        self.freq = self.grid()
        self.bw = v.ifbw()
        self.seconds = v.sweep_time()
        if not (self.bw > 0 and 0 < self.seconds < 3600):
            raise AvError('invalid sweep settings')
        v.check('read settings')
        return len(self.freq), self.freq[0], self.freq[-1], self.bw

    def sample(self, names, corrected):
        v = self.link
        # The first completed scan can still carry S12 from the previous standard.
        for _ in range(3):
            v.write('INIT:IMM')
            if v.query('*OPC?', timeout=max(60, 8*self.seconds+30)).strip() not in ('1', '+1'):
                raise AvError('sweep incomplete')
            time.sleep(.4)
        data = {}
        for name in names:
            v.select(name)
            if v.query('CALC:PAR:SEL?').strip('"') != v.measurements()[name] or v.correction_on() != corrected:
                raise AvError('wrong selection/correction: ' + name)
            data[name] = validate(v.read_selected(name), len(self.freq), name)
        v.check('sample')
        return data

    def _coef(self, key):
        return parse_coef(self.link.query('SENS1:CORR:COEF? '+key), len(self.freq))

    def _upload(self, coef, slots):
        v = self.link
        v.select('S11')
        v.write('SENS1:CORR:COEF:METH:SOLT2 1,2')
        v.check('SOLT2')
        for key in KEYS:
            block = ','.join(f'{z.real:.11e},{z.imag:.11e}' for z in coef[key])
            v.write('SENS1:CORR:COEF '+key+','+block)
            time.sleep(.08)
            v.check(key)
        v.write('SENS1:CORR:COEF:SAVE')
        time.sleep(.6)
        if v.query('*OPC?') not in ('1', '+1'):
            raise AvError('COEF save incomplete')
        v.check('COEF save')
        for key in KEYS:
            compare(self._coef(key), coef[key], key, 1e-6)
        v.set_correction(False)
        v.select('S11')
        for i, key in enumerate(KEYS, 1):
            v._scorr(i, slots[key])
            v.check(f'SCORR{i}')
        v._apply()
        for i, key in enumerate(KEYS, 1):
            compare(v._scorr(i) or [], slots[key], key, 1e-6)
        compare(self._coef('ES,2,2'), slots['ET,1,2'], 'reverse tracking', 1e-6)
        v.check('readback')

    def calibrate(self, cal, log=print):
        log(self.inspect())
        v = self.link
        info = cal.identify()
        if not info['stable'] or info['ports'] != 4 or any(cal.get_port(p) != 'NONE' for p in range(1, 5)):
            raise AvError('requires stable idle four-port LibreCAL')
        sel = v.query('CALC:PAR:SEL?').strip('"')
        cont = v.query('INIT:CONT?')
        state = v.query('SENS:CORR:STAT?')
        if not sel or cont not in ('ON','OFF','0','1') or state not in ('ON','OFF','0','1') or not v.query('TRIG:SOUR?').upper().startswith('IMM'):
            raise AvError('check selected trace and immediate trigger mode')
        def source(name):
            rows = cal.coefficient('FACTORY', name)
            if not rows or not rows[0][0] <= self.freq[0] < self.freq[-1] <= rows[-1][0]:
                raise AvError('outside reference range: '+name)
            return rows
        truth = load_truth(self.freq, source, (1,2), [(1,2)])
        writing = passed = False
        try:
            v.prepare_for_raw()
            raw = {}
            for p in (1,2):
                sp = f'S{p}{p}'
                for std in STANDARDS:
                    cal.release(); cal.set_port(p, std); time.sleep(1)
                    raw[std[0].lower()+str(p)] = self.sample([sp], False)[sp]
                    log(f'P{p} {std}')
            cal.release(); cal.set_port(1, 'THROUGH', 2); time.sleep(2)
            data = self.sample(PARAMS, False)
            raw['thru_12'] = {'m'+s[1:]: a for s,a in data.items()}
            terms, fit = solve(raw, truth, self.freq, (1,2))
            if not all(e < 1e-6 for e in fit.values()) or self.grid() != self.freq or v.ifbw() != self.bw:
                raise AvError('solve failed or sweep changed')
            coef, slots = banks(terms)
            writing = True
            self._upload(coef, slots)
            results = {}
            for std in STANDARDS:
                cal.release()
                for p in (1,2): cal.set_port(p, std)
                time.sleep(1)
                for sp, a in self.sample(('S11','S22'), True).items():
                    label = sp+' '+std
                    results[label] = compare(a, truth[std[0].lower()+sp[1]], label, .05)
            cal.release(); cal.set_port(1, 'THROUGH', 2); time.sleep(2)
            for sp, a in self.sample(PARAMS, True).items():
                results[sp] = compare(a, truth['thru_12'][sp.lower()], sp, .05)
            if self.grid() != self.freq or v.ifbw() != self.bw:
                raise AvError('sweep changed during verification')
            passed = True
            return results
        finally:
            try:
                v.set_correction(passed or (not writing and state in ('1','ON')))
                v.write(f'CALC:PAR:SEL "{sel}"'); v.write('INIT:CONT '+cont)
                v.check('restore')
            finally:
                cal.release()


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('action', choices=['info','calibrate'])
    ap.add_argument('--host', required=True)
    ap.add_argument('--librecal')
    args = ap.parse_args()
    if args.action == 'calibrate' and not args.librecal:
        ap.error('calibrate requires --librecal COMx')
    device = AV3656B(args.host)
    try:
        if args.action == 'info':
            print('points, start Hz, stop Hz, IFBW Hz:', device.inspect())
        else:
            module = LibreCAL.open(args.librecal)
            try:
                print('mean, max:', device.calibrate(module))
            finally:
                module.close()
    finally:
        device.close()
