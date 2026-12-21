"""S12 display-only response normalization. Never changes SOLT coefficients."""
import cmath
import math
import time

from ..mathx import interp_params
from .instrument import AvError


def response_divisor(raw, reference):
    if len(raw) != len(reference) or not raw:
        raise AvError('S12 response length mismatch')
    if any(not cmath.isfinite(z) or abs(z) < 0.05 for a in (raw, reference) for z in a):
        raise AvError('Missing or invalid THROUGH signal')
    return [m / s for m, s in zip(raw, reference)]


def display_response(v, cal, replace=False):
    """Use selected S12 in log magnitude, P1/P2 cable order, continuous linear sweep."""
    def require(ok, message):
        if not ok:
            raise AvError(message)

    def command(text):
        v.write(text)
        time.sleep(.25)
        require(v.query('*OPC?', timeout=60) == '1', text)
        v.check(text)

    def selected():
        require(v.query('CALC:PAR:SEL?').strip('"') == name, 'Select S12 first')

    def measure():
        selected()
        v.single_sweep(sweep)
        v.check('S12 sweep')
        selected()

    def formatted():
        measure()
        values = [float(x) for x in v.query('CALC:DATA? FDATA', timeout=60).strip(',').split(',')]
        v.check('FDATA')
        require(len(values) == len(freqs) and all(map(math.isfinite, values)), 'Invalid FDATA')
        return values

    require(',AV3629A,' in v.identify(), 'Expected AV3629A')
    name = v.measurements().get('S12')
    selected()
    require(v.query('CALC:FORM?').upper().startswith('MLOG'), 'Select log magnitude')
    require(v.query('CALC:MATH:FUNC?').upper().startswith('NORM'), 'Disable trace math first')
    require(v.query('SENS:CORR:STAT?').upper() in ('OFF', '0'), 'Disable native correction first')
    require(v.query('SENS:SWE:TYPE?').upper().startswith('LIN'), 'Linear sweep required')
    require(v.query('INIT:CONT?').upper() in ('ON', '1'), 'Continuous sweep required')
    v.check_data_routing()
    old = v.query('CALC:DATA? SMEM', timeout=60)
    if old.startswith('No memory trace'):
        require(v.error().startswith('1107,'), 'Unexpected memory status')
    else:
        v.check('SMEM')
        require(replace and len(old.strip(',').split(',')) == 2 * v.points(),
                'S12 memory occupied; use --replace-memory to overwrite it')
    require(cal.identify()['stable'], 'LibreCAL temperature not stable')
    require(all(cal.get_port(i) == 'NONE' for i in (1, 2)), 'LibreCAL P1/P2 must be NONE')
    freqs = v.axis()
    sweep = v.sweep_time()
    rows = cal.coefficient('FACTORY', 'P12_THROUGH')
    require(rows[0][0] <= freqs[0] < freqs[-1] <= rows[-1][0], 'Sweep outside FACTORY range')
    ref = interp_params(rows, freqs)[2]
    enabled = passed = False
    try:
        command('INIT:CONT OFF')
        require(v.query('INIT:CONT?').upper() in ('OFF', '0'), 'Cannot hold sweep')
        cal.set_port(1, 'THROUGH', 2)
        time.sleep(2)
        measure()
        divisor = response_divisor(v.read_selected('S12'), ref)
        v.check('SDATA')
        v.check_data_routing()
        selected()
        command('CALC:MATH:MEM')
        command('CALC:DATA SMEM,' + ','.join(f'{z.real:.10e},{z.imag:.10e}' for z in divisor))
        mem = [float(x) for x in v.query('CALC:DATA? SMEM', timeout=60).strip(',').split(',')]
        v.check('SMEM readback')
        require(len(mem) == 2 * len(divisor) and all(
            abs(complex(mem[2*i], mem[2*i+1]) - z) < 1e-6 for i, z in enumerate(divisor)),
            'S12 memory readback failed')
        enabled = True
        command('CALC:MATH:FUNC DIV')
        require(v.query('CALC:MATH:FUNC?').upper().startswith('DIV'), 'DIV not active')
        cal.set_port(1, 'NONE')
        cal.set_port(1, 'LOAD')
        cal.set_port(2, 'LOAD')
        time.sleep(2)
        load = formatted()
        require(sum(load) / len(load) < -35, 'LOAD isolation check failed')
        cal.set_port(2, 'NONE')
        cal.set_port(1, 'THROUGH', 2)
        time.sleep(2)
        err = [abs(db - 20 * math.log10(abs(z))) for db, z in zip(formatted(), ref)]
        require(max(err) < .1, f'THROUGH check failed: {max(err):.4g} dB')
        passed = True
        return sum(err) / len(err), max(err)
    finally:
        try:
            if enabled and not passed:
                command('CALC:MATH:FUNC NORM')
        finally:
            try:
                cal.set_port(1, 'NONE')
                cal.set_port(2, 'NONE')
            finally:
                command('INIT:CONT ON')
