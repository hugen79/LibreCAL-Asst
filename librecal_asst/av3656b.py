"""Experimental single-channel-at-a-time SOLT2 for CETC41 AV3656B 1.3.0."""
from __future__ import annotations

import argparse
import json
import math
import time
from contextlib import contextmanager
from uuid import uuid4

from .av3629a.instrument import AV3629A, AvError, SCORR_ORDER, _error_is_clean
from .calibration import load_truth, solve
from .librecal import LibreCAL
from .solvers import PortTerms, correct_two_port, model_forward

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


def addressed(cmd, channel):
    for prefix in ('CALC', 'SENS'):
        if cmd.startswith(prefix + ':'):
            return prefix + str(channel) + cmd[len(prefix):]
    return f'INIT{channel}:IMM' if cmd == 'INIT:IMM' else cmd


def software_correct(terms, data):
    """Check the inverse against the measured four complex traces before exporting."""
    n = len(terms.freqs)
    raw = {'m'+sp[1:]: validate(data[sp], n, sp) for sp in PARAMS}
    result = correct_two_port(terms, raw)
    for i in range(n):
        g = {(int(sp[1]), int(sp[2])): result[sp.lower()][i] for sp in PARAMS}
        for src, rcv in ((1,2), (2,1)):
            predicted = model_forward(terms, i, src, rcv, g)
            for port, value in zip((src, rcv), predicted):
                if not abs(value - data[f'S{port}{src}'][i]) < 1e-7:
                    raise AvError(f'software inverse did not converge at point {i+1}')
    return {sp: validate(result[sp.lower()], n, sp) for sp in PARAMS}


_LAYOUT_S11 = {('CH1_WIN1_LINE1_PARAM1', 'S11')}
_LAYOUT_4 = {
    ('CH1_WIN1_LINE1_PARAM1', 'S11'),
    ('CH1_WIN1_LINE2_PARAM2', 'S21'),
    ('CH1_WIN1_LINE3_PARAM3', 'S12'),
    ('CH1_WIN1_LINE4_PARAM4', 'S22'),
}


def _missing_channel(text):
    """Whether a channel catalogue reply reports a nonexistent channel."""
    s = (text or '').strip().strip('"\'').rstrip('.。').strip().casefold()
    if s == 'channel not found':
        return True
    return '通道' in s and any(word in s for word in ('没有', '未', '找不到', '不存在'))


def _native_save_warning(text):
    """The 1.3.0 native SOLT2 save can warn while still creating the 12-term structure."""
    s = (text or '').casefold()
    return ("can't complete calibration" in s or "cannot complete calibration" in s or
            "integrant standard calibration" in s or
            ('校准' in s and ('不能完成' in s or '无法完成' in s)))


def _seed_filename(name):
    allowed = set('abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-')
    return bool(name) and name.casefold().endswith('.cst') and all(c in allowed for c in name)


def _window_max_states(v, windows):
    states = {}
    for w in sorted(windows):
        reply = v.query(f'DISP:WIND{w}:MAX?').strip().upper()
        v.check('window maximize state')
        if reply not in ('ON', 'OFF', '1', '0'):
            raise AvError(f'invalid window {w} maximize state: {reply}')
        states[w] = reply in ('ON', '1')
    return states


def _restore_window_max_states(v, states):
    for w, on in sorted(states.items()):
        reply = v.query(f'DISP:WIND{w}:MAX?').strip().upper()
        v.check('window maximize state')
        if reply not in ('ON', 'OFF', '1', '0'):
            raise AvError(f'invalid window {w} maximize state: {reply}')
        if (reply in ('ON', '1')) != on:
            v.command(f'DISP:WIND{w}:MAX ' + ('ON' if on else 'OFF'))
    v.check('window maximize restore')


class _Channel(AV3629A):
    def __init__(self, host, port, channel):
        if not 1 <= channel <= 64:
            raise ValueError('invalid channel')
        self.channel = channel
        super().__init__(host, port)

    def write(self, cmd):
        super().write(addressed(cmd, self.channel))

    def write_global(self, cmd):
        """Send a channel-global command without adding the channel prefix."""
        AV3629A.write(self, cmd)

    def _scorr(self, k, values=None):
        if values is None:
            return parse_coef(self.query(f'CALC:DATA? SCORR{k}', timeout=60), self.points())
        # The older driver's direct sendall would silently address CH1.
        self.write(f'CALC:DATA SCORR{k},' + ','.join(f'{z.real:.11e},{z.imag:.11e}' for z in values))
        time.sleep(.1)

    def command(self, cmd):
        self.write(cmd)
        time.sleep(.2)
        self.check(cmd)

    def set_correction(self, on):
        # A fresh measurement rejects even OFF when it has no calibration.
        wanted = ('1', 'ON') if on else ('0', 'OFF')
        if self.query('SENS:CORR:STAT?') not in wanted:
            super().set_correction(on)
            self.check('switch correction')
            if self.query('SENS:CORR:STAT?') not in wanted:
                raise AvError('correction switch did not change')

    def catalogue(self):
        fields = [part.strip().strip('"\'') for part in self.query('CALC:PAR:CAT?').split(',')]
        self.check('measurement catalogue')
        if len(fields) % 2 or not all(fields) or any(any(c in x for c in '\r\n;"\'') for x in fields):
            raise AvError('invalid measurement catalogue')
        pairs = list(zip(fields[::2], fields[1::2]))
        if any('_WIN33_' in name.upper() for name, _ in pairs):
            raise AvError('exit native calibration first')
        self._measurements = {s.upper(): name for name, s in pairs}
        if not set(PARAMS).intersection(self._measurements):
            raise AvError('no S-parameter measurements')
        return pairs

    def windows(self):
        raw = self.query('DISP:CAT?').strip('"')
        self.check('display catalogue')
        try:
            windows = [int(x) for x in raw.split(',')]
        except ValueError as err:
            raise AvError('invalid window catalogue') from err
        if 33 in windows:
            raise AvError('native calibration window 33 detected; check instrument panel')
        if len(windows) != len(set(windows)) or not all(1 <= i <= 32 for i in windows):
            raise AvError('invalid window catalogue')
        return set(windows)

    @contextmanager
    def temporary_traces(self):
        windows = self.windows()
        before = self.catalogue()
        missing = [s for s in PARAMS if s not in self._measurements]
        if not missing:
            yield
            return
        # A temporary second window can unmaximize the original window.
        max_states = _window_max_states(self, windows)
        win = next((i for i in range(1, 33) if i not in windows), None)
        if not win or self.query(f'DISP:WIND{win}:STAT?') not in ('OFF', '0'):
            raise AvError('no free window')
        prefix = f'DISP:WIND{win}'
        def traces():
            value = self.query(prefix+':CAT?').strip('"')
            self.check('window catalogue')
            return set(map(int, value.split(','))) if value else set()
        owned = []
        self.command(prefix+':STAT ON')
        try:
            if traces():
                raise AvError('new window is not empty')
            for i, sp in enumerate(missing, 1):
                name = 'LCA' + uuid4().hex[:8].upper() + sp
                self.command(f"CALC:PAR:DEF '{name}',{sp}")
                owned.append((name, sp, i))
                self.command(f"{prefix}:TRAC{i}:FEED '{name}'")
            if traces() != {i for _, _, i in owned} or self.catalogue() != before + [(x,y) for x,y,_ in owned]:
                raise AvError('unexpected temporary trace layout')
            yield
        finally:
            try:
                for name, sp, i in reversed(owned):
                    if (name, sp) not in self.catalogue():
                        raise AvError('measurement changed; check temporary window manually')
                    if i in traces():
                        self.command(f'{prefix}:TRAC{i}:DEL')
                    self.command(f"CALC:PAR:DEL '{name}'")
                if traces():
                    raise AvError('unexpected traces; temporary window left open')
                self.command(prefix+':STAT OFF')
            finally:
                _restore_window_max_states(self, max_states)
            if self.catalogue() != before:
                raise AvError('measurement catalogue not restored')


class AV3656B:
    def __init__(self, host, port=1024, channel=1):
        self.link = _Channel(host, port, channel)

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
        v.windows()
        v.catalogue()
        self.freq = self.grid()
        self.bw = v.ifbw()
        self.seconds = v.sweep_time()
        if not (self.bw > 0 and 0 < self.seconds < 3600):
            raise AvError('invalid sweep settings')
        v.check('read settings')
        return len(self.freq), self.freq[0], self.freq[-1], self.bw

    def _memory_files(self):
        text = self.link.query('MMEM:CAT?', timeout=30)
        self.link.check('memory catalogue')
        fields = [x.strip().strip('"\'') for x in text.split(',')]
        if len(fields) < 2 or (len(fields) - 2) % 2:
            raise AvError('invalid memory catalogue')
        return {fields[i].casefold(): fields[i + 1] for i in range(2, len(fields), 2)}

    def _only_ch1(self):
        v = self.link
        if int(v.query('SERV:CHAN:ACT?')) != 1:
            raise AvError('auto-init requires CH1 to be the active channel')
        for ch in range(2, 65):
            reply = v.query(f'CALC{ch}:PAR:CAT?', timeout=4)
            err = v.error()
            if _missing_channel(reply) and _missing_channel(err):
                continue
            raise AvError(f'auto-init requires a single-channel state; CH{ch} exists')
        v.check('channel scan')
        if v.query('DISP:CAT?').strip() != '1':
            raise AvError('auto-init requires exactly one display window')
        if v.query('DISP:WIND1:CAT?').strip() not in ('1', '1,2,3,4'):
            raise AvError('unsupported trace layout for auto-init')

    def _layout(self):
        fields = [x.strip().strip('"\'') for x in self.link.query('CALC1:PAR:CAT?').split(',')]
        self.link.check('measurement catalogue')
        if len(fields) % 2 or any(any(c in x for c in '\r\n;"\'') for x in fields):
            raise AvError('invalid measurement catalogue')
        pairs = set(zip(fields[::2], fields[1::2]))
        traces = set(self.link.query('DISP:WIND1:CAT?').strip().split(','))
        if pairs == _LAYOUT_S11 and traces == {'1'}:
            return 1
        if pairs == _LAYOUT_4 and traces == {'1', '2', '3', '4'}:
            return 4
        raise AvError('auto-init supports only S11 alone or the four standard S traces in one window')

    def _snapshot(self):
        v = self.link
        if v.channel != 1:
            raise AvError('auto-init supports CH1 only')
        method = v.query('SENS1:CORR:COLL:METH?').strip().upper()
        kind = v.query('SENS1:CORR:COLL:METH:TYPE?').strip().upper()
        if method != 'NONE' or kind != 'NONE':
            raise AvError('auto-init only handles an uninitialized NONE/NONE channel')
        v.check('initial error queue')
        self._only_ch1()
        layout = self._layout()
        meta = {
            'layout': layout,
            'points': int(v.query('SENS1:SWE:POIN?')),
            'ifbw': int(float(v.query('SENS1:BAND:RES?'))),
            'start': float(v.query('SENS1:FREQ:STAR?')),
            'stop': float(v.query('SENS1:FREQ:STOP?')),
            'kit': int(v.query('SENS1:CORR:COLL:CKIT:SEL?')),
            'selected': v.query('CALC1:PAR:SEL?').strip().strip('"'),
            'continuous': v.query('INIT:CONT?').strip(),
            'trigger': v.query('TRIG:SOUR?').strip(),
            'correction': v.query('SENS1:CORR:STAT?').strip(),
        }
        sweep_type = v.query('SENS1:SWE:TYPE?').strip().upper()
        if not sweep_type.startswith('LIN'):
            raise AvError('auto-init currently supports linear sweeps only')
        if meta['points'] < 2 or meta['ifbw'] < 1 or meta['start'] >= meta['stop']:
            raise AvError('invalid original sweep')
        if not meta['trigger'].upper().startswith('IMM'):
            raise AvError('select Immediate trigger before auto-init')
        if meta['correction'] not in ('0', 'OFF'):
            raise AvError('turn correction OFF before auto-init')
        if meta['continuous'] not in ('ON', 'OFF', '1', '0'):
            raise AvError('invalid continuous-sweep state')
        names = {name for name, _ in _LAYOUT_S11 | _LAYOUT_4}
        if meta['selected'] not in names:
            raise AvError('auto-init requires a selected S-parameter measurement')
        return meta

    def _restore_after_seed(self, meta):
        v = self.link
        layout = self._layout()
        if layout != meta['layout']:
            raise AvError('seed trace layout mismatch')
        if (v.query('SENS1:CORR:COLL:METH?').strip().upper() != 'SPARSOLT' or
                v.query('SENS1:CORR:COLL:METH:TYPE?').strip().upper() != 'SOLT2'):
            raise AvError('seed did not create a valid SOLT2 structure')
        v.write(f"SENS1:CORR:COLL:CKIT:SEL {meta['kit']}")
        v.write(f"SENS1:FREQ:STAR {meta['start']:.12g}")
        v.write(f"SENS1:FREQ:STOP {meta['stop']:.12g}")
        v.write(f"SENS1:SWE:POIN {meta['points']}")
        v.write(f"SENS1:BAND:RES {meta['ifbw']}")
        time.sleep(.5)
        v.check('restore seed settings')
        v.write('INIT:CONT ' + meta['continuous'])
        time.sleep(.2)
        v.check('restore continuous')
        if (int(v.query('SENS1:SWE:POIN?')) != meta['points'] or
                int(float(v.query('SENS1:BAND:RES?'))) != meta['ifbw'] or
                abs(float(v.query('SENS1:FREQ:STAR?')) - meta['start']) > 1 or
                abs(float(v.query('SENS1:FREQ:STOP?')) - meta['stop']) > 1 or
                int(v.query('SENS1:CORR:COLL:CKIT:SEL?')) != meta['kit'] or
                not v.query('TRIG:SOUR?').strip().upper().startswith('IMM')):
            raise AvError('seed settings could not be restored')
        if int(v.query('SERV:CHAN:ACT?')) != 1:
            raise AvError('seed changed the active channel')
        if v.correction_on():
            v.set_correction(False)
            v.check('seed correction off')
        v.write(f'CALC1:PAR:SEL "{meta["selected"]}"')
        time.sleep(.2)
        v.check('restore selection')
        if v.query('CALC1:PAR:SEL?').strip().strip('"') != meta['selected']:
            raise AvError('selected measurement was not restored')
        v.check('seed restored')

    def calibrate_auto(self, cal, log=print, *, seed1='LibreCAL-init.cst',
                       seed4='LibreCAL-init4.cst'):
        """Initialize an uncalibrated single-channel state from a verified seed, then measure."""
        v = self.link
        method = v.query(f'SENS{v.channel}:CORR:COLL:METH?').strip().upper()
        kind = v.query(f'SENS{v.channel}:CORR:COLL:METH:TYPE?').strip().upper()
        v.check('initial readiness')
        if method == 'SPARSOLT' and kind == 'SOLT2':
            return self.calibrate(cal, log=log)
        if v.channel != 1:
            raise AvError('auto-init supports CH1 only')
        meta = self._snapshot()
        seed = seed1 if meta['layout'] == 1 else seed4
        files = self._memory_files()
        if seed.casefold() not in files:
            log(f'Auto-init: {seed} missing; generating it from native SOLT2 and LibreCAL')
            return self.generate_seed(cal, log=log, seed=seed)
        # The seed is a full state and may also change the window layout.
        window_states = _window_max_states(v, v.windows())
        backup = 'LibreCAL-before-init.cst'
        v.write(f"MMEM:STOR '{backup}'")
        time.sleep(1.2)
        if v.query('*OPC?', timeout=30).strip() not in ('1', '+1'):
            raise AvError('backup save incomplete')
        v.check('backup save')
        if backup.casefold() not in self._memory_files():
            raise AvError('backup file was not created')
        log(f'Auto-init: loading {seed}; original state backed up as {backup}')
        loaded = False
        try:
            v.write(f"MMEM:LOAD '{seed}'")
            time.sleep(2.5)
            if v.query('*OPC?', timeout=30).strip() not in ('1', '+1'):
                raise AvError('seed load incomplete')
            v.check('seed load')
            loaded = True
            self._restore_after_seed(meta)
            result = self.calibrate(cal, log=log)
        except Exception as exc:
            if loaded:
                try:
                    v.write(f"MMEM:LOAD '{backup}'")
                    time.sleep(2.5)
                    if v.query('*OPC?', timeout=30).strip() not in ('1', '+1'):
                        raise AvError('restore incomplete')
                    v.check('rollback')
                    log(f'Auto-init failed; restored original state from {backup}')
                except Exception as rollback:
                    raise AvError(f'{exc}; rollback failed: {rollback}') from exc
            raise
        _restore_window_max_states(v, window_states)
        return result

    def generate_seed(self, cal, log=print, *, seed=None):
        """Create a .cst seed from a fresh single CH1 using the original AV CORR:COLL path."""
        v = self.link
        if v.channel != 1:
            raise AvError('seed generation supports CH1 only')
        info = cal.identify()
        if (not info.get('stable') or info.get('ports') != 4 or
                any(cal.get_port(p) != 'NONE' for p in range(1, 5))):
            raise AvError('requires stable idle four-port LibreCAL')
        meta = self._snapshot()
        kit_name = v.query('SENS1:CORR:COLL:CKIT:NAME?').strip()
        kit_index = int(v.query('SENS1:CORR:COLL:CKIT:SEL?'))
        if kit_name != '85033E':
            raise AvError('native seed generation currently requires calibration kit 85033E')
        target = seed or ('LibreCAL-init.cst' if meta['layout'] == 1 else 'LibreCAL-init4.cst')
        if not _seed_filename(target):
            raise AvError('invalid seed filename')
        files = self._memory_files()
        if target.casefold() in files:
            raise AvError('seed file already exists: ' + target)
        flags = {name: v.query(f'SENS1:CORR:{name}?').strip() for name in ('TST', 'ISOL', 'SFOR')}
        if any(value.upper() not in ('ON', 'OFF', '1', '0') for value in flags.values()):
            raise AvError('invalid calibration-option state')
        backup = 'LibreCAL-before-seed.cst'
        v.write(f"MMEM:STOR '{backup}'")
        time.sleep(1.2)
        if v.query('*OPC?', timeout=30).strip() not in ('1', '+1'):
            raise AvError('backup save incomplete')
        v.check('backup save')
        if backup.casefold() not in self._memory_files():
            raise AvError('backup file was not created')
        log(f'Seed generation: backup {backup}; target {target}')
        try:
            def acquire(port, label, stan):
                cal.release()
                if label == 'THROUGH':
                    cal.set_port(1, 'THROUGH', 2)
                else:
                    cal.set_port(port, label)
                time.sleep(3 if label == 'THROUGH' else 2)
                v.command('INIT:CONT OFF')
                v.command(f'SENS:CORR:COLL {stan}')
                v.write_global('INIT:IMM')
                if v.query('*OPC?', timeout=60).strip() not in ('1', '+1'):
                    raise AvError('native sweep incomplete: ' + stan)
                v.check('native ' + stan)

            v.command('INIT:CONT OFF')
            v.command('CALC:PAR:SEL "CH1_WIN1_LINE1_PARAM1"')
            for cmd in ('SENS:CORR:COLL:METH SPARSOLT', 'SENS:CORR:TST OFF',
                        'SENS:CORR:ISOL OFF', 'SENS:CORR:SFOR ON',
                        f'SENS:CORR:COLL:CKIT:SEL {kit_index}'):
                v.command(cmd)
            for stan, label in (('STAN1', 'OPEN'), ('STAN2', 'SHORT'), ('STAN3', 'LOAD')):
                acquire(1, label, stan)
            v.command('SENS:CORR:SFOR OFF')
            for stan, label in (('STAN1', 'OPEN'), ('STAN2', 'SHORT'), ('STAN3', 'LOAD')):
                acquire(2, label, stan)
            v.command('SENS:CORR:TST ON')
            acquire(1, 'THROUGH', 'STAN4')
            v.write('SENS:CORR:COLL:SAVE')
            time.sleep(.3)
            if v.query('*OPC?', timeout=60).strip() not in ('1', '+1'):
                raise AvError('native save incomplete')
            err = v.error()
            if not _error_is_clean(err):
                if not _native_save_warning(err):
                    raise AvError('native calibration SAVE: ' + err)
                v.check('native calibration SAVE')
            if (v.query('SENS:CORR:COLL:METH?').upper() != 'SPARSOLT' or
                    v.query('SENS:CORR:COLL:METH:TYPE?').upper() != 'SOLT2'):
                raise AvError('native calibration did not create a SOLT2 structure')
            log('Seed generation: native structure established; running LibreCAL calibration')
            cal.release()
            for name, value in flags.items():
                v.command(f'SENS:CORR:{name} {value}')
            v.command(f'SENS:CORR:COLL:CKIT:SEL {kit_index}')
            v.write('INIT:CONT ' + meta['continuous'])
            time.sleep(.2)
            v.check('restore seed-generation options')
            v.write(f'CALC:PAR:SEL "{meta["selected"]}"')
            time.sleep(.2)
            v.check('restore selection')
            result = self.calibrate(cal, log=log)
            if self._layout() != meta['layout']:
                raise AvError('trace layout changed during seed generation')
            if not v.correction_on():
                raise AvError('calibration did not leave correction enabled')
            v.write(f"MMEM:STOR '{target}'")
            time.sleep(1.2)
            if v.query('*OPC?', timeout=30).strip() not in ('1', '+1'):
                raise AvError('seed save incomplete')
            v.check('seed save')
            if target.casefold() not in self._memory_files():
                raise AvError('seed file was not created')
            log('Seed generation: saved ' + target)
            return result
        except Exception as exc:
            try:
                v.write(f"MMEM:LOAD '{backup}'")
                time.sleep(2.5)
                if v.query('*OPC?', timeout=30).strip() not in ('1', '+1'):
                    raise AvError('restore incomplete')
                v.check('rollback')
                log(f'Seed generation failed; restored original state from {backup}')
            except Exception as rollback:
                raise AvError(f'{exc}; rollback failed: {rollback}') from exc
            raise
        finally:
            cal.release()

    def kit_info(self):
        """Read class assignments, not acquisition commands. No serial module required."""
        self.inspect()
        def ask(suffix):
            cmd = 'SENS:CORR:COLL:CKIT:' + suffix + '?'
            value = self.link.query(cmd).strip().strip('"')
            self.link.check(cmd)
            if not value:
                raise AvError('empty response: ' + cmd)
            return value

        kit = ask('SEL'), ask('NAME')
        labels, classes = {}, {}
        for i, name in enumerate(('S11A','S11B','S11C','S21T','S22A','S22B','S22C','S12T'), 1):
            order = [int(x) for x in ask(f'OLIST{i}').split(',')]
            if not all(1 <= x <= 50 for x in order) or order[0] != int(ask(f'ORD{i}')):
                raise AvError('inconsistent standard list for ' + name)
            for x in order:
                if x not in labels:
                    labels[x] = ask(f'STAN{x}:LAB')
            classes[name] = [(x, labels[x]) for x in order]
        if kit != (ask('SEL'), ask('NAME')):
            raise AvError('kit changed during inspection')
        return kit, classes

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
        return parse_coef(self.link.query('SENS:CORR:COEF? '+key), len(self.freq))

    def _upload(self, coef, slots):
        v = self.link
        v.select('S11')
        v.write('SENS:CORR:COEF:METH:SOLT2 1,2')
        v.check('SOLT2')
        for key in KEYS:
            block = ','.join(f'{z.real:.11e},{z.imag:.11e}' for z in coef[key])
            v.write('SENS:CORR:COEF '+key+','+block)
            time.sleep(.08)
            v.check(key)
        v.write('SENS:CORR:COEF:SAVE')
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
        # Uninitialized firmware may alias several SCORR slots despite reporting
        # SPARSOLT. Check after the last write, before applying any measurement.
        for i, key in enumerate(KEYS, 1):
            compare(v._scorr(i) or [], slots[key], f'pre-apply SCORR{i} {key}', 1e-6)
        compare(self._coef('ES,2,2'), slots['ET,1,2'], 'pre-apply reverse tracking', 1e-6)
        v.check('pre-apply readback')
        v._apply()
        for i, key in enumerate(KEYS, 1):
            compare(v._scorr(i) or [], slots[key], key, 1e-6)
        compare(self._coef('ES,2,2'), slots['ET,1,2'], 'reverse tracking', 1e-6)
        v.check('readback')

    def calibrate(self, cal, log=print, *, software=False):
        log(self.inspect())
        v = self.link
        if software:
            if v.correction_on() or not all(sp in v.measurements() for sp in PARAMS):
                raise AvError('software mode requires correction OFF and four existing traces')
        elif (v.query('SENS:CORR:COLL:METH?').upper() != 'SPARSOLT' or
              v.query('SENS:CORR:COLL:METH:TYPE?').upper() != 'SOLT2'):
            raise AvError('channel not initialized for SOLT2; no coefficients written')
        v.check('SOLT2 readiness')
        info = cal.identify()
        if not info['stable'] or info['ports'] != 4 or any(cal.get_port(p) != 'NONE' for p in range(1, 5)):
            raise AvError('requires stable idle four-port LibreCAL')
        active = int(v.query('SERV:CHAN:ACT?'))
        original = v.query(f'CALC{active}:PAR:SEL?').strip('"')
        if not 1 <= active <= 64 or original not in v.query(f'CALC{active}:PAR:CAT?').split(',')[::2] or any(x in original for x in ';"\r\n'):
            raise AvError('cannot restore active measurement')
        existing = [name for name, _ in v.catalogue()]
        sel = v.query('CALC:PAR:SEL?').strip('"')
        if sel == 'no selected measurment.':
            if v.error() != sel:
                raise AvError('unknown selected measurement')
            sel = None
        elif sel not in existing:
            raise AvError('unknown selected measurement')
        try:
            with v.temporary_traces():
                return self._measure(cal, log, software, info['serial'])
        finally:
            if sel:
                v.write(f'CALC:PAR:SEL "{sel}"')
            v.command(f'CALC{active}:PAR:SEL "{original}"')

    def _measure(self, cal, log, software, serial):
        v = self.link
        cont = v.query('INIT:CONT?')
        state = v.query('SENS:CORR:STAT?')
        if cont not in ('ON','OFF','0','1') or state not in ('ON','OFF','0','1') or not v.query('TRIG:SOUR?').upper().startswith('IMM'):
            raise AvError('check selected trace and immediate trigger mode')
        def source(name):
            rows = cal.coefficient('FACTORY', name)
            if not rows or not rows[0][0] <= self.freq[0] < self.freq[-1] <= rows[-1][0]:
                raise AvError('outside reference range: '+name)
            return rows
        truth = load_truth(self.freq, source, (1,2), [(1,2)])
        writing = passed = False
        try:
            v.command('INIT:CONT OFF')
            # On uninitialized channels even redundant OFF is rejected. Never run
            # COLL:SAVE as a fallback: it can overwrite other channels.
            if not software:
                v.command('SENS:CORR:STAT OFF')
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
            if not software:
                writing = True
                self._upload(coef, slots)
            results = {}
            def repeat():
                if software:
                    return software_correct(terms, self.sample(PARAMS, False))
                return self.sample(PARAMS, True)
            for std in STANDARDS:
                cal.release()
                for p in (1,2): cal.set_port(p, std)
                time.sleep(1)
                traces = repeat()
                for sp in ('S11','S22'):
                    a = traces[sp]
                    label = sp+' '+std
                    results[label] = compare(a, truth[std[0].lower()+sp[1]], label, .05)
            cal.release(); cal.set_port(1, 'THROUGH', 2); time.sleep(2)
            for sp, a in repeat().items():
                results[sp] = compare(a, truth['thru_12'][sp.lower()], sp, .05)
            if self.grid() != self.freq or v.ifbw() != self.bw:
                raise AvError('sweep changed during verification')
            if software:
                return dict(mode='software-only', idn=v.identify(), module=serial,
                            channel=v.channel, freq=self.freq, ifbw=self.bw, verification=results,
                            terms={k: [[z.real,z.imag] for z in a] for k,a in slots.items()})
            passed = True
            return results
        finally:
            try:
                if not software:
                    v.set_correction(passed or (not writing and state in ('1','ON')))
                v.write('INIT:CONT '+cont)
                v.check('restore')
            finally:
                cal.release()


    def export(self, profile, output):
        self.inspect()
        v = self.link
        if (profile['mode'] != 'software-only' or profile['idn'] != v.identify() or
                profile['channel'] != v.channel or profile['freq'] != self.freq or
                profile['ifbw'] != self.bw or v.correction_on()):
            raise AvError('profile mismatch or instrument correction enabled')
        t = PortTerms(self.freq, (1,2))
        for key in KEYS:
            kind,r,s = key.split(',')
            idx = int(r) if r == s else (int(r),int(s))
            getattr(t, kind.lower())[idx] = [complex(*pair) for pair in profile['terms'][key]]
        banks(t)
        v.setup_traces(PARAMS)
        sel = v.query('CALC:PAR:SEL?')
        cont = v.query('INIT:CONT?')
        if (sel not in v.measurements().values() or cont not in ('ON','OFF','1','0') or
                int(v.query('SERV:CHAN:ACT?')) != v.channel or not v.query('TRIG:SOUR?').upper().startswith('IMM')):
            raise AvError('select the target measurement and use Immediate trigger')
        try:
            v.command('INIT:CONT OFF')
            corrected = software_correct(t, self.sample(PARAMS, False))
            if self.grid() != self.freq or v.ifbw() != self.bw:
                raise AvError('sweep changed')
        finally:
            v.write(f'CALC:PAR:SEL "{sel}"')
            v.command('INIT:CONT '+cont)
        with open(output, 'x', encoding='ascii') as fh:
            print('# Hz S RI R 50', file=fh)
            for i, f in enumerate(self.freq):
                print(f, *(x for sp in PARAMS for x in (corrected[sp][i].real,corrected[sp][i].imag)),file=fh)


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('action', choices=['info','kit-info','calibrate','software','export','make-seed'])
    ap.add_argument('--profile')
    ap.add_argument('--out')
    ap.add_argument('--host', required=True)
    ap.add_argument('--channel', type=int, default=1)
    ap.add_argument('--librecal')
    ap.add_argument('--seed', help='target .cst filename for make-seed')
    ap.add_argument('--auto-init', action='store_true',
                    help='load or generate a seed state when the instrument channel is uninitialized')
    args = ap.parse_args()
    if args.action in ('calibrate','software','make-seed') and not args.librecal:
        ap.error('this action requires --librecal COMx')
    if args.action in ('software','export') and not args.profile:
        ap.error('specify --profile FILE.json')
    if args.action == 'export' and not args.out:
        ap.error('specify --out FILE.s2p')
    device = AV3656B(args.host, channel=args.channel)
    try:
        if args.action == 'info':
            print('points, start Hz, stop Hz, IFBW Hz:', device.inspect())
        elif args.action == 'kit-info':
            kit, classes = device.kit_info()
            print('Kit:', *kit)
            for name, standards in classes.items():
                print(name, ', '.join(f'SST{i}: #{x} {label}' for i, (x, label) in enumerate(standards, 1)))
        elif args.action == 'export':
            with open(args.profile, encoding='utf8') as source:
                device.export(json.load(source), args.out)
        elif args.action == 'make-seed':
            module = LibreCAL.open(args.librecal)
            try:
                print('mean, max:', device.generate_seed(module, seed=args.seed))
            finally:
                module.close()
        else:
            module = LibreCAL.open(args.librecal)
            try:
                if args.action == 'software':
                    result = device.calibrate(module, software=True)
                    with open(args.profile, 'x', encoding='utf8') as output:
                        json.dump(result, output, allow_nan=False)
                    print('software only, mean / max:', result['verification'])
                else:
                    if args.auto_init:
                        print('mean, max:', device.calibrate_auto(module))
                    else:
                        print('mean, max:', device.calibrate(module))
            finally:
                module.close()
    finally:
        device.close()
