"""Export one AV3629A hybrid sweep, checking the displayed complex values."""
import cmath
import math
import time
from pathlib import Path

from .instrument import AvError

ORDER = ('S11', 'S21', 'S12', 'S22')  # Touchstone two-port order


def require(condition, message):
    if not condition:
        raise AvError(message)


def numbers(text, count):
    try:
        a = [float(x) for x in text.strip().rstrip(',').split(',')]
    except ValueError as exc:
        raise AvError('Non-numeric trace reply') from exc
    require(len(a) == count and all(map(math.isfinite, a)), 'Invalid trace length or values')
    return a


def capture(v):
    def command(cmd):
        v.write(cmd)
        time.sleep(.25)
        require(v.query('*OPC?', timeout=30) == '1', 'Synchronization failed')
        v.check(cmd)

    def grid():
        require(v.query('SENS:SWE:TYPE?').upper().startswith('LIN'), 'Linear sweep required')
        return (v.points(), float(v.query('SENS:FREQ:STAR?')), float(v.query('SENS:FREQ:STOP?')), v.ifbw())

    def select(s):
        v.select(s)
        require(v.query('CALC:PAR:SEL?').strip('"') == names[s], 'Selection mismatch: ' + s)
        v.check(s)

    def check_mode(s):
        require(v.correction_on() and v.correction_type() == 'SPARSOLT', 'Expected active SPARSOLT')
        mode = 'DIV' if s in ('S21', 'S12') else 'NORM'
        require(v.query('CALC:MATH:FUNC?').upper().startswith(mode), 'Unexpected math on ' + s)
        require(v.query('CALC:FORM?').upper().startswith('MLOG'), 'Use log magnitude on ' + s)

    require(',AV3629A,' in v.identify(), 'Expected AV3629A')
    names = v.measurements()
    selected = v.query('CALC:PAR:SEL?').strip('"')
    require(set(names) == set(ORDER) and selected in names.values(), 'Select one of the four S traces')
    original = next(k for k in names if names[k] == selected)
    cont = v.query('INIT:CONT?').upper()
    require(cont in ('ON', 'OFF', '1', '0') and v.query('TRIG:SOUR?').upper().startswith('IMM'),
            'Immediate trigger required')
    initial = grid()
    n, lo, hi, _ = initial
    require(n > 1 and 0 < lo < hi and math.isfinite(hi), 'Invalid frequency range')
    v.check_data_routing()
    traces, panel, memory = {}, {}, {}
    try:
        for s in ORDER:
            select(s)
            check_mode(s)
        command('INIT:CONT OFF')
        require(v.query('INIT:CONT?') in ('OFF', '0'), 'Sweep did not hold')
        v.single_sweep(v.sweep_time())
        v.check('single sweep')
        for s in ORDER:
            select(s)
            check_mode(s)
            raw = v.read_selected(s)
            require(len(raw) == n and all(map(cmath.isfinite, raw)), 'Invalid SDATA')
            if s in ('S21', 'S12'):
                m = numbers(v.query('CALC:DATA? SMEM', timeout=60), 2*n)
                d = [complex(r, i) for r, i in zip(m[::2], m[1::2])]
                require(all(abs(z) > 1e-8 for z in d), 'Invalid DIV memory')
                memory[s] = d
                raw = [z / divisor for z, divisor in zip(raw, d)]
            traces[s] = raw
            db = numbers(v.query('CALC:DATA? FDATA', timeout=60), n)
            try:
                command('CALC:FORM PHAS')
                require(v.query('CALC:FORM?').upper().startswith('PHAS'), 'Phase unavailable')
                phase = numbers(v.query('CALC:DATA? FDATA', timeout=60), n)
            finally:
                command('CALC:FORM MLOG')
            check_mode(s)
            panel[s] = (db, phase)
            require(all(abs(z) > 0 and abs(20*math.log10(abs(z))-a) < .001 and
                        abs((math.degrees(cmath.phase(z))-p+180) % 360-180) < .01
                        for z, a, p in zip(raw, db, phase)), 'Panel mismatch: ' + s)
        require(all(abs(a*b-1) < 1e-5 for a, b in zip(memory['S21'], memory['S12'])),
                'S21/S12 memories are not reciprocal')
        require(grid() == initial and v.query('INIT:CONT?') in ('OFF', '0'), 'Sweep changed')
        v.check('export')
    finally:
        try:
            select(original)
        finally:
            command('INIT:CONT ' + cont)
    return [lo + (hi-lo)*i/(n-1) for i in range(n)], traces, panel


def write_s2p(path, freqs, traces):
    path = Path(path)
    require(path.suffix.lower() == '.s2p', 'Expected an .s2p filename')
    with path.open('x', encoding='ascii') as f:
        print('! AV3629A SPARSOLT + reciprocal DIV; Hz S11 S21 S12 S22 (real imaginary)', file=f)
        print('# Hz S RI R 50', file=f)
        for i, hz in enumerate(freqs):
            print(hz, *(x for s in ORDER for x in (traces[s][i].real, traces[s][i].imag)), file=f)
