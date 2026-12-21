"""CETC41 AV3629A over its SCPI socket.

Verified on an AV3629A, firmware 1.2.5, driving a LibreCAL 0.3.0 on all four standards.

Connection: this instrument does **not** listen on the usual 5025. Its SCPI service is a raw socket on
**port 1024**, newline-terminated. A command without the trailing newline is not answered, and a query the
firmware does not implement produces *no answer at all* rather than an error reply — so every command used
here has been checked against the hardware and against the supplied manual (G:\\Help.chm).

The parts that differ from the E5071C, all established on the instrument:

* **No frequency-axis query.** `SENS:FREQ:DATA?` is not implemented. The sweep is `LINear` (confirmed with
  `SENS:SWE:TYPE?`, and independently by fitting the phase of a through against a linear axis: 13 deg rms
  against 6924 deg for a log axis), so `axis()` computes `start + (stop-start)*i/(n-1)`.
* **Error terms are SCORR1..SCORR12**, the old PNA spelling: `CALC:DATA SCORR<n>,<re,im,...>`. SCORR1-6 are
  forward directivity / source match / reflection tracking / isolation / load match / transmission tracking,
  SCORR7-12 the same six in reverse. `SENS:CORR:CSET:*` is documented but marked "not provided" in the
  manual, and `SENS:CORR:COEF:*` does not exist on this model.
* **The twelve arrays exist only under SPARSOLT.** With the method set to `REFL3`, writing one slot
  overwrites ten others. A full two-port calibration must therefore be in place before any upload, which is
  what `seed_error_arrays()` does.
* **A calibration must already exist.** A write to SCORR before any calibration is rejected with a "please
  calibrate first" message, because the instrument's own solver is what creates the arrays.
* Calibration is applied per measurement: `SENS:CORR:COLL:APPLy` acts on the measurement chosen by
  `CALC:PAR:SEL`, so it is sent once per S-parameter.
* IF bandwidth tops out at 40 kHz (higher requests clamp), and the span is 300 kHz-9 GHz. The LibreCAL FACTORY
  data covers 9 kHz-8.5 GHz, so sweeps should stop at 8.5 GHz to stay inside it.

**Terms solved against the LibreCAL FACTORY data cannot be loaded into this instrument.** The upload itself
is lossless and the readback is clean, but the instrument's correction assumes ideal standards while the
LibreCAL's are measured and far from ideal; see `TERMS_MATCH_INSTRUMENT_CONVENTION`. Use
`correct_software()` for those terms, which reproduces a through to 0.0002-0.0007.

Reading data: select the measurement with `CALC:PAR:SEL`, trigger, then `CALC:DATA? SDATA`. With correction
off that is the raw trace; with it on, the corrected trace. One `INIT:IMM` sweeps every measurement in the
channel, so the four S-parameters of a two-port come from one sweep.
"""
from __future__ import annotations

import socket
import time

#: SCORR index -> (kind, response port, stimulus port) in this project's PortTerms spelling.
SCORR_ORDER = [
    (1, 'ED', 1, 1), (2, 'ES', 1, 1), (3, 'ER', 1, 1),
    (4, 'EX', 2, 1), (5, 'EL', 2, 1), (6, 'ET', 2, 1),
    (7, 'ED', 2, 2), (8, 'ES', 2, 2), (9, 'ER', 2, 2),
    (10, 'EX', 1, 2), (11, 'EL', 1, 2), (12, 'ET', 1, 2),
]

MAX_IFBW = 40000
MIN_FREQ, MAX_FREQ = 300000.0, 9000000000.0


def _error_is_clean(text: str) -> bool:
    """SYST:ERR? clean reply.

    AV3656B firmware 1.3.0 reports ``没有错误`` or ``No Errors`` depending on
    the front-panel language. Match the entire unnumbered message.
    """
    s = (text or '').strip()
    if s.startswith('0,') or s.startswith('+0,'):
        return True
    return s.casefold() in ('没有错误', '无错误', 'no error', 'no errors', '0')

#: The correction engine on firmware 1.2.5 does **not** use the reverse transmission terms.
#:
#: Scaling ET_21 by 0.25/0.5/1/2/4 moves the corrected S21 to 4.24/2.06/1.00/0.49/0.24 — exactly 1/ET.
#: Scaling ET_12 and EL_12 by 0, 0.001 and 100 leaves S12 at 0.998/0.999/1.005: no effect at all. ET_12 is
#: stored, shared across measurements and reads back exactly, but nothing consumes it, and the instrument's own
#: solver leaves it at whatever was last written rather than computing it.
#:
#: EL_12 does have an effect, but only on S22 (its load-match role), not on S12.
#:
#: A full two-port calibration therefore cannot be loaded: S12 is corrected by a term that cannot be set.
#: `correct_software()` applies the complete 12-term model, including the reverse direction.
REVERSE_TRACKING_WORKS = False

#: The instrument's calibration assumes **ideal** standards: its stored ED equals the raw LOAD reading to
#: 0.0001, and inverting its terms gives OPEN = 0.9990, SHORT = -0.9994, LOAD = 0.0000. The LibreCAL's measured
#: standards are not ideal — its SHORT reflects only -0.715 and its LOAD 0.068 — and its THROUGH is a lossy
#: cable (S11 = 0.139, S21 falling from 0.85 to 0.53 across the sweep), not a flush thru.
#:
#: Both term sets are correct solutions of the same 12-term model for the same hardware, but they are
#: referenced to different definitions of the standards, so they are not interchangeable. Solving with ideal
#: standards reproduces the instrument's own terms to a few thousandths (ED 0.09268 against 0.09271, ER 1.0847
#: against 1.0847), which confirms the model form and the slot mapping.
#:
#: The solver's output is valid, and `correct_software()` applies it to raw readings with a mean through error
#: of 0.0002-0.0007.
TERMS_MATCH_INSTRUMENT_CONVENTION = False

#: What a raw reflection reading of each standard looks like on this instrument, used to catch a LibreCAL
#: relay that has not moved. The magnitudes are too close to separate OPEN from SHORT here (this VNA's
#: uncorrected OPEN reads 1.3-1.7 and its SHORT 0.9-1.1), but the sign of the real part separates them
#: unambiguously, which is what these predicates test.
EXPECT = {
    'OPEN': lambda z: z.real > 0.5,
    'SHORT': lambda z: z.real < -0.4,
    'LOAD': lambda z: abs(z) < 0.35,
}


class AvError(RuntimeError):
    pass


class AV3629A:
    #: Tells calibration.measure_all() how to recognise each reflection standard on this instrument.
    expect = EXPECT

    def __init__(self, host: str, port: int = 1024, timeout: float = 10.0):
        self.host, self.port, self.timeout = host, port, timeout
        self._sock = None
        self._buf = b''
        self._measurements: dict[str, str] = {}
        self._axis_cache: list[float] | None = None
        self._connect()

    # ── transport ───────────────────────────────────────────────────────────
    def _connect(self) -> None:
        self._sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
        self._sock.settimeout(self.timeout)
        self._buf = b''

    def close(self) -> None:
        try:
            if self._sock:
                self._sock.close()
        except Exception:
            pass

    def write(self, cmd: str) -> None:
        self._sock.sendall(cmd.encode() + b'\n')

    def _readline(self) -> str:
        while b'\n' not in self._buf:
            chunk = self._sock.recv(65536)
            if not chunk:
                raise AvError('the instrument closed the connection')
            self._buf += chunk
        line, self._buf = self._buf.split(b'\n', 1)
        raw = line.strip(b'\r')
        try:
            return raw.decode('gbk')
        except UnicodeDecodeError:
            return raw.decode('latin-1')

    def query(self, cmd: str, timeout: float | None = None) -> str:
        old = self._sock.gettimeout()
        self._sock.settimeout(timeout if timeout is not None else self.timeout)
        try:
            self.write(cmd)
            return self._readline()
        finally:
            self._sock.settimeout(old)

    # ── errors ──────────────────────────────────────────────────────────────
    def error(self) -> str:
        """Read one queue entry. Use _error_is_clean for localized replies."""
        try:
            return self.query('SYST:ERR?', timeout=5.0)
        except (socket.timeout, TimeoutError):
            self._buf = b''
            return '<no answer>'

    def clear_errors(self) -> None:
        self.write('*CLS')
        time.sleep(0.1)

    def drain_errors(self, limit: int = 64) -> list[str]:
        """Read the error queue until it is empty.

        The queue is not cleared by reading it, so a stale entry from an earlier step would otherwise be
        blamed on the next command. Everything that checks an error calls this first.
        """
        out = []
        for _ in range(limit):
            e = self.error()
            if e == '<no answer>' or _error_is_clean(e):
                break
            out.append(e)
        return out

    def check(self, what: str) -> None:
        e = self.error()
        if not _error_is_clean(e):
            raise AvError(f'{what}: {e}')

    # ── identity ────────────────────────────────────────────────────────────
    def identify(self) -> str:
        return self.query('*IDN?')

    def points(self) -> int:
        return int(float(self.query('SENS:SWE:POIN?')))

    def ifbw(self) -> int:
        return int(float(self.query('SENS:BAND:RES?')))

    def sweep_time(self) -> float:
        return float(self.query('SENS:SWE:TIME?'))

    # ── sweep ───────────────────────────────────────────────────────────────
    def set_sweep(self, points: int, ifbw: int | None = None,
                  start_hz: float = MIN_FREQ, stop_hz: float = MAX_FREQ) -> None:
        start_hz = max(MIN_FREQ, min(start_hz, MAX_FREQ))
        stop_hz = max(MIN_FREQ, min(stop_hz, MAX_FREQ))
        self.write(f'SENS:FREQ:STAR {start_hz:.1f}')
        self.write(f'SENS:FREQ:STOP {stop_hz:.1f}')
        self.write(f'SENS:SWE:POIN {int(points)}')
        if ifbw:
            self.write(f'SENS:BAND:RES {int(min(ifbw, MAX_IFBW))}')
        self.write('INIT:CONT OFF')
        time.sleep(0.4)
        self._axis_cache = None

    def axis(self) -> list[float]:
        """The stimulus grid. This instrument has no axis query, so it is computed (linear sweep)."""
        if self._axis_cache is not None:
            return list(self._axis_cache)
        n = self.points()
        start = float(self.query('SENS:FREQ:STAR?'))
        stop = float(self.query('SENS:FREQ:STOP?'))
        if n < 2:
            raise AvError(f'sweep has {n} points')
        step = (stop - start) / (n - 1)
        self._axis_cache = [start + step * i for i in range(n)]
        return list(self._axis_cache)

    # ── measurements ────────────────────────────────────────────────────────
    def measurements(self) -> dict[str, str]:
        """{'S11': 'CH1_WIN1_LINE2_PARAM1', ...} as the instrument names them."""
        if not self._measurements:
            cat = self.query('CALC:PAR:CAT?')
            names = [p.strip() for p in cat.split(',') if p.strip()]
            for name, sp in zip(names[0::2], names[1::2]):
                self._measurements[sp.upper()] = name
        return dict(self._measurements)

    def setup_traces(self, spars=('S11', 'S21', 'S12', 'S22')) -> None:
        have = self.measurements()
        missing = [s for s in spars if s not in have]
        if missing:
            raise AvError(f'the instrument has no measurement for {missing} (has {sorted(have)})')

    def select(self, sparam: str) -> None:
        name = self.measurements().get(sparam.upper())
        if name is None:
            raise AvError(f'no measurement for {sparam}')
        self.write(f'CALC:PAR:SEL "{name}"')
        time.sleep(0.05)

    # ── measurement ─────────────────────────────────────────────────────────
    def single_sweep(self, sweep_s: float | None = None) -> None:
        self.write('INIT:IMM')
        self.query('*OPC?', timeout=max(60.0, (sweep_s or 1.0) * 8 + 30))

    def read_param(self, sparam: str, sweep_s: float | None = None) -> list[complex]:
        """One S-parameter trace, corrected or raw according to the correction switch."""
        self.select(sparam)
        self.single_sweep(sweep_s)
        return self._read_selected(sparam)

    def read_selected(self, sparam: str) -> list[complex]:
        """Read the already-selected measurement without triggering a new sweep."""
        return self._read_selected(sparam)

    def _read_selected(self, sparam: str) -> list[complex]:
        txt = self.query('CALC:DATA? SDATA', timeout=120)
        if txt[:1] not in '+-0123456789':
            raise AvError(f'{sparam}: {txt.strip() or "empty reply"}')
        v = [float(x) for x in txt.split(',') if x.strip()]
        n = self.points()
        if len(v) != 2 * n:
            raise AvError(f'{sparam}: got {len(v) // 2} points, expected {n}')
        return [complex(v[2 * i], v[2 * i + 1]) for i in range(n)]

    def read_all(self, spars=('S11', 'S21', 'S12', 'S22'), sweep_s: float | None = None) -> dict:
        """All four S-parameters of one sweep (the channel sweeps them together)."""
        self.single_sweep(sweep_s)
        return {s: (self.select(s), self._read_selected(s))[1] for s in spars}

    # ── correction state ────────────────────────────────────────────────────
    def correction_on(self) -> bool:
        return self.query('SENS:CORR:STAT?').strip().upper() in ('ON', '1')

    def set_correction(self, on: bool) -> None:
        self.write(f'SENS:CORR:STAT {"ON" if on else "OFF"}')
        time.sleep(0.2)

    def correction_type(self) -> str:
        return self.query('SENS:CORR:COLL:METH?').strip()

    # ── error-term arrays ───────────────────────────────────────────────────
    def check_data_routing(self) -> None:
        """Reject stale CALC:DATA selectors before trusting SCORR or changing state.

        On a disturbed 1.2.5 unit even a SCORR12 query returned valid SDATA.
        A scalar display makes FDATA distinguishable by length. Finish with
        SDATA so the observed 12-place delay cannot leave FDATA pending.
        """
        fmt = self.query('CALC:FORM?').strip().upper()
        if fmt not in ('MLOG', 'MLOGARITHMIC', 'MLIN', 'MLINEAR', 'REAL', 'IMAG',
                       'IMAGINARY', 'PHAS', 'PHASE', 'SWR'):
            raise AvError('Select a scalar trace (e.g. log magnitude) before calibration')
        n = self.points()
        mismatch = None
        for mode in 'SFSFFS' + 'S' * 12:
            cmd = f'CALC:DATA? {mode}DATA'
            reply = self.query(cmd, timeout=120).strip().rstrip(',')
            count = reply.count(',') + 1
            expected = n if mode == 'F' else 2 * n
            if mismatch is None and (count != expected or not reply or reply[0] not in '+-0123456789'):
                mismatch = f'{cmd}: expected {expected} values, received {count}'
        if mismatch:
            raise AvError(f'Unsafe AV3629A data routing ({mismatch}); do not write calibration terms')
        self.check('AV3629A data routing')

    def _scorr(self, k: int, values: list[complex] | None = None):
        """Write (values given) or read (values None) one SCORR array."""
        if values is None:
            txt = self.query(f'CALC:DATA? SCORR{k}', timeout=60)
            if txt[:1] not in '+-0123456789':
                return None
            v = [float(x) for x in txt.split(',') if x.strip()]
            return [complex(v[2 * i], v[2 * i + 1]) for i in range(len(v) // 2)]
        payload = f'CALC:DATA SCORR{k},' + ','.join(f'{z.real:.9e},{z.imag:.9e}' for z in values)
        self._sock.sendall(payload.encode() + b'\n')
        time.sleep(0.1)
        return None

    def has_error_arrays(self) -> bool:
        a = self._scorr(1)
        return a is not None and len(a) == self.points()

    def seed_error_arrays(self, log=print) -> None:
        """Run a throwaway full-2-port calibration so the SCORR arrays exist.

        The sequence follows the manual's Perform-a-Calibration example: forward standards with SFORward ON,
        reverse standards with SFORward OFF, then the through and isolation with TSTandards ON. A shortened
        sequence that skips the forward/reverse split leaves the arrays uncreated.

        The values the instrument computes are irrelevant — every array is overwritten straight afterwards.
        Whatever is connected is measured, which is enough.
        """
        self.check_data_routing()
        log('    creating the error-term arrays (throwaway calibration)')
        n = self.points()
        self.set_correction(False)
        self.select('S11')
        self.write('SENS:CORR:ISOL ON')
        self.write('SENS:CORR:COLL:METH SPARSOLT')
        self.write('SENS:CORR:COLL:CKIT:SEL 9')
        self.write('SENS:CORR:TSTandards OFF')
        self.write('SENS:CORR:SFORward ON')
        time.sleep(0.3)
        for std in ('STAN1', 'STAN2', 'STAN3'):
            self.write(f'SENS:CORR:COLL {std}')
            self.query('*OPC?', timeout=180)
        self.write('SENS:CORR:SFORward OFF')
        time.sleep(0.2)
        for std in ('STAN1', 'STAN2', 'STAN3'):
            self.write(f'SENS:CORR:COLL {std}')
            self.query('*OPC?', timeout=180)
        self.write('SENS:CORR:TSTandards ON')
        time.sleep(0.2)
        for std in ('STAN4', 'STAN5'):
            self.select('S11')
            self.write(f'SENS:CORR:COLL {std}')
            self.query('*OPC?', timeout=180)
        self.select('S11')
        self.write('SENS:CORR:COLL:SAVE')
        time.sleep(1.2)
        self.drain_errors()
        for attempt in range(4):
            if self.has_error_arrays():
                self.set_correction(False)
                return
            time.sleep(1.0)
        raise AvError(f'the instrument did not create {n}-point error arrays')

    def _ensure_error_arrays(self, log=print) -> None:
        if not self.has_error_arrays():
            self.seed_error_arrays(log)

    def _write_terms(self, terms, log=print) -> dict:
        self.set_correction(False)
        stale = self.drain_errors()
        if stale:
            log(f'    (cleared {len(stale)} queued instrument messages)')
        ordered = []
        for k, kind, r, s in SCORR_ORDER:
            if kind in ('ED', 'ES', 'ER'):
                vals = getattr(terms, kind.lower())[r]
            else:
                vals = getattr(terms, kind.lower())[(r, s)]
            ordered.append((k, kind, r, s, vals))
        for k, kind, r, s, vals in ordered:
            self._scorr(k, vals)
            e = self.error()
            if not _error_is_clean(e):
                raise AvError(f'SCORR{k} ({kind},{r},{s}): {e}')
        return {k: vals for k, _, _, _, vals in ordered}
    def _readback(self, written: dict) -> int:
        bad = 0
        for k, vals in written.items():
            got = self._scorr(k)
            if got is None or len(got) != len(vals):
                bad += 1
                continue
            # every 37th point is enough: a truncated or shifted write shows up immediately
            for i in range(0, len(vals), 37):
                if abs(got[i] - vals[i]) > 1e-6 * max(1.0, abs(vals[i])):
                    bad += 1
                    break
        return bad

    def _apply(self) -> None:
        for sp in ('S11', 'S21', 'S12', 'S22'):
            if sp not in self.measurements():
                continue
            self.select(sp)
            self.write('SENS:CORR:COLL:APPLy')
            time.sleep(0.1)
            e = self.error()
            if not _error_is_clean(e):
                raise AvError(f'APPLy for {sp}: {e}')
        self.set_correction(True)

    def apply_terms(self, terms, log=print) -> int:
        """Write a solved term set, apply it, and confirm by reading every array back.

        The seed calibration runs every time rather than only when the arrays are missing: `APPLy` rejects
        a measurement whose calibration state does not match the current method (521), so leaving the
        instrument's previous state in place makes the apply fail depending on what ran before. Rebuilding
        the arrays first makes the sequence deterministic, and costs eight sweeps.

        Two things limit what this can achieve on this firmware, so the result should not be treated as a
        working calibration:

        * the reverse transmission terms are ignored by the engine (`REVERSE_TRACKING_WORKS`), so S12 cannot
          be corrected at all;
        * a set solved against the LibreCAL FACTORY data is referenced to standards the instrument does not
          assume (`TERMS_MATCH_INSTRUMENT_CONVENTION`).

        `correct_software()` is the accurate path.
        """
        self.seed_error_arrays(log)
        written = self._write_terms(terms, log)
        bad = self._readback(written)
        if bad:
            raise AvError(f'{bad} SCORR arrays failed readback; refusing APPLy')
        self._apply()
        return bad

    def correct_software(self, terms, raw: dict) -> dict:
        """Correct a raw two-port reading in software.

        This is the path that works: it applies the complete 12-term model, including the reverse direction
        the instrument's engine cannot use. `raw` holds m11/m21/m12/m22; the return value holds
        s11/s21/s12/s22.
        """
        from ..solvers import correct_two_port
        return correct_two_port(terms, raw)

    # ── convenience ─────────────────────────────────────────────────────────
    def prepare_for_raw(self) -> None:
        self.set_correction(False)
        self.write('INIT:CONT OFF')
        time.sleep(0.15)

    def hand_back(self) -> None:
        """Leave the instrument sweeping on its front panel with the correction as it stands."""
        self.write('TRIG:SOUR IMM')
        self.write('INIT:CONT ON')
        time.sleep(0.2)
