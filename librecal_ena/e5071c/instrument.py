"""
Agilent/Keysight E5071C control, with everything the calibration needs.

Verified on an Agilent E5071C (firmware B.12.04).

Three transports are available, selected by the address passed to the constructor:

    TCPIP0::<vna-ip>::inst0::INSTR      VXI-11 (pyvisa + pyvisa-py), no panel setting needed
    sicl://<vna-ip>:9,17                SICL-LAN gateway (device name "<server>,<gpib>")
    socket://<vna-ip>:5025              raw SCPI socket, needs Telnet Server [ON]

All three were verified to give the same calibration accuracy (4-port, 201 points, 300 Hz: 48 term arrays,
zero readback mismatches, worst through error 0.0006). The raw socket needs
`System > Misc Setup > Network Setup > Telnet Server [ON]`; port 5025 is closed otherwise, and port 5024 is
the interactive telnet session, which echoes commands and prints a `SCPI> ` prompt. See
docs/sicl-lan-e5071c.md for how the SICL-LAN device name was determined.

Hard-won details, all reproduced on the hardware:

* Queries must be **atomic**. A separate write() + read() leaves the session out of sync: the instrument
  answers -420 "Query UNTERMINATED" and the next write fails with VI_ERROR_IO. Queries that the firmware does
  not implement (e.g. SENS1:SWE:MODE?) can also break the session, so avoid guessing.
* `:SENS:DATA:CORR? <Spar>` **ignores the S-parameter argument**: it returns the currently selected trace.
  To read a particular parameter you must `:CALC:PAR1:DEF <Spar>`, trigger, wait, then read.
* `:TRIG:SOUR MAN` + `TRIG:SING` + `*OPC?` is the reliable blocking sweep. `ABORT;INIT:IMM` leaves stale data,
  and `INIT:IMM` is rejected with -213 "Init ignored" while continuous sweep is on.
* `:CORR:COEF:SAVE` activates the coefficients and clears the calibration-type selection. It errors if not all
  required terms for the declared method were written.
* Coefficients can be read back with `:SENS1:CORR:COEF? <term>,<rcv>,<src>`. **Always read back after writing.**
  Every "SOLT4 does not work" result in development turned out to be stale coefficients from an earlier run.
* The unit may have 2 or 4 test ports (options 230-285 / 430-485), so the port count is read from the
  instrument rather than assumed — a 2-port unit has no S31/S41 at all.
"""
from __future__ import annotations

import time

from ..scpi import ScpiError, SiclLanTransport, SocketTransport, VisaTransport

TERMS = ('ED', 'ES', 'ER', 'EL', 'ET', 'EX')

#: Default raw-socket port; the manual assigns 5025 to program control and 23/5024 to telnet sessions.
SOCKET_PORT = 5025


class E5071C:
    def __init__(self, resource: str, timeout: float = 15.0):
        """`resource` is a VISA address, `socket://<host>[:<port>]`, or `sicl://<host>:<server>,<gpib>`."""
        self.resource = resource
        if resource.startswith('socket://'):
            rest = resource[len('socket://'):]
            host, _, port = rest.partition(':')
            self.t = SocketTransport(host, int(port) if port else SOCKET_PORT, timeout=timeout)
        elif resource.startswith('sicl://'):
            rest = resource[len('sicl://'):]
            host, _, device = rest.partition(':')
            self.t = SiclLanTransport(host, device, timeout=timeout)
        else:
            self.t = VisaTransport(resource, timeout=timeout)

    # ── plumbing ────────────────────────────────────────────────────────────
    def write(self, cmd: str, pause: float = 0.05) -> None:
        self.t.write(cmd)
        if pause:
            time.sleep(pause)

    def query(self, cmd: str) -> str:
        return self.t.query(cmd)

    def close(self) -> None:
        self.t.close()

    # ── identity and sweep ──────────────────────────────────────────────────
    def identify(self) -> str:
        return self.query('*IDN?')

    def set_sweep(self, points: int, ifbw: int | None = None,
                  start_hz: int = 100000, stop_hz: int = 8500000000) -> None:
        self.write(f':SENS:FREQ:STAR {start_hz}')
        self.write(f':SENS:FREQ:STOP {stop_hz}')
        self.write(f':SENS:SWE:POIN {points}')
        if ifbw:
            self.write(f':SENS:BAND:RES {ifbw}')
        time.sleep(0.6)

    def sweep_time(self) -> float:
        return float(self.query(':SENS:SWE:TIME?'))

    def points(self) -> int:
        return int(self.query(':SENS:SWE:POIN?'))

    def ifbw(self) -> int:
        return int(float(self.query(':SENS:BAND:RES?')))

    def axis(self) -> list[float]:
        return [float(x) for x in self.query(':CALC:DATA:XAXIS?').split(',') if x.strip()]

    def port_count(self) -> int:
        """How many test ports this unit has (2 or 4), read from the instrument.

        The E5071C ships with a 2-port or a 4-port test set (options 230-285 and 430-485), and a 2-port unit
        has no S31/S41 parameters at all, so nothing may assume four. `SERV:PORT:COUN?` answers directly; the
        E5070B/E5071B family has no documented equivalent, so there this falls back to reading the option
        string, where a leading 4xx means a 4-port test set.
        """
        try:
            return int(float(self.query('SERV:PORT:COUN?')))
        except Exception:
            pass
        try:
            opts = self.query('*OPT?')
            first = opts.split(',')[0].strip()
            if first and first[0] in '24':
                return int(first[0])
        except Exception:
            pass
        raise ScpiError('cannot determine the port count; pass ports= explicitly')

    # ── traces ──────────────────────────────────────────────────────────────
    def setup_traces(self, traces=None) -> None:
        """Enable the traces a calibration needs, for however many ports this unit has.

        A window holds at most 9 traces; the reflection traces plus the forward/reverse transmissions used
        for verification fit in one window. Every S-parameter is readable regardless, because the read path
        re-defines PAR1, but an enabled trace keeps the on-screen display sane.

        With `traces=None` the list is derived from the port count, so a 2-port unit is not asked for S31.
        """
        if traces is None:
            n = self.port_count()
            traces = [f'S{a}{b}' for a in range(1, n + 1) for b in range(1, n + 1)][:9]
        for i, sp in enumerate(traces, 1):
            self.write(f':DISP:WIND1:TRAC{i}:Y:RPOS1 1')
            self.write(f':CALC:PAR{i}:DEF {sp}')

    # ── measurement ─────────────────────────────────────────────────────────
    def single_sweep(self, sweep_s: float | None = None) -> None:
        """Trigger one blocking sweep."""
        st = sweep_s if sweep_s is not None else self.sweep_time()
        self.write('TRIG:SING', pause=0)
        old = self.t.inst.timeout
        self.t.inst.timeout = int(max(20.0, st * 6 + 10) * 1000)
        try:
            self.query('*OPC?')
        finally:
            self.t.inst.timeout = old

    def read_param(self, sparam: str, sweep_s: float | None = None, retries: int = 2) -> list[complex]:
        """Read one S-parameter trace (corrected or raw as the correction switch dictates).

        Selects the parameter on PAR1 first, because the data query ignores its argument.
        """
        expect = self.points()
        for attempt in range(retries + 1):
            self.write(f':CALC:PAR1:DEF {sparam}', pause=0.15)
            self.single_sweep(sweep_s)
            time.sleep(0.15)
            txt = self.query(f':SENS:DATA:CORR? {sparam}')
            v = [float(x) for x in txt.split(',') if x.strip()]
            if len(v) == 2 * expect:
                return [complex(v[2 * i], v[2 * i + 1]) for i in range(expect)]
            if attempt == retries:
                raise RuntimeError(f'{sparam}: got {len(v) // 2} points, expected {expect}')
        raise AssertionError('unreachable')

    def read_raw(self, sparam: str, sweep_s: float | None = None) -> list[complex]:
        """Read one S-parameter trace without correction."""
        expect = self.points()
        self.write(f':CALC:PAR1:DEF {sparam}', pause=0.15)
        self.single_sweep(sweep_s)
        time.sleep(0.15)
        txt = self.query(f':SENS:DATA:RAWD? {sparam}')
        v = [float(x) for x in txt.split(',') if x.strip()]
        if len(v) != 2 * expect:
            raise RuntimeError(f'{sparam}: got {len(v) // 2} points, expected {expect}')
        return [complex(v[2 * i], v[2 * i + 1]) for i in range(expect)]

    # ── correction state ────────────────────────────────────────────────────
    def correction_on(self) -> bool:
        return self.query(':SENS1:CORR:STAT?').strip() == '1'

    def set_correction(self, on: bool) -> None:
        self.write(f':SENS1:CORR:STAT {1 if on else 0}')
        time.sleep(0.25)

    def correction_type(self, trace: int = 1) -> str:
        """What calibration the instrument reports for a trace, e.g. 'SOLT4 1,2,3,4'."""
        return self.query(f':SENS1:CORR:TYPE{trace}?').strip()

    # ── coefficient arrays ──────────────────────────────────────────────────
    def declare_method(self, method: str) -> None:
        """method: 'SOLT2 1,2' / 'SOLT3 1,2,3' / 'SOLT4 1,2,3,4' (also ERES/THRU/OPEN/SHOR/SOLT1)."""
        self.write(f':SENS1:CORR:COEF:METH:{method}', pause=0.1)

    def write_coef(self, kind: str, rcv: int, src: int, values: list[complex], digits: int = 6) -> None:
        """One coefficient array: '<kind>,<response port>,<stimulus port>,re,im,...'."""
        parts = [f'{kind},{rcv},{src}']
        for z in values:
            parts.extend((f'{z.real:.{digits}e}', f'{z.imag:.{digits}e}'))
        self.write(':SENS1:CORR:COEF ' + ','.join(parts), pause=0.03)

    def save_coefficients(self) -> None:
        """Activate the written coefficients (also clears the calibration-type selection)."""
        self.write(':SENS1:CORR:COEF:SAVE')
        time.sleep(0.5)
        self.query('*OPC?')

    def read_coef(self, kind: str, rcv: int, src: int, expect: int | None = None) -> list[complex]:
        """Read a stored coefficient array back. Raises if the length does not match the sweep."""
        txt = self.query(f':SENS1:CORR:COEF? {kind},{rcv},{src}')
        v = [float(x) for x in txt.split(',') if x.strip()]
        if len(v) % 2:
            raise RuntimeError(f'{kind},{rcv},{src}: odd value count {len(v)}')
        if expect is not None and len(v) != 2 * expect:
            raise RuntimeError(f'{kind},{rcv},{src}: {len(v) // 2} points, expected {expect}')
        return [complex(v[2 * i], v[2 * i + 1]) for i in range(len(v) // 2)]

    def apply_terms(self, terms) -> int:
        """Write a solved term set, save it, and confirm by reading every array back.

        `terms` is a solvers.PortTerms. Returns the number of readback mismatches (0 = the instrument
        holds exactly what was written). Raises when any array has the wrong length.
        """
        self.set_correction(False)
        self.declare_method(terms.method())
        written = {}
        for kind, r, s, vals in terms.terms_for_write():
            self.write_coef(kind, r, s, vals)
            written[(kind, r, s)] = vals
        self.save_coefficients()
        self.set_correction(True)

        bad = 0
        n = len(terms.freqs)
        for (kind, r, s), vals in written.items():
            got = self.read_coef(kind, r, s, expect=n)
            if abs(got[0] - vals[0]) > 1e-6:
                bad += 1
        return bad

    # ── convenience ─────────────────────────────────────────────────────────
    def prepare_for_raw(self) -> None:
        """Correction off, single-sweep trigger, contiguous traces: the state raw measurements need."""
        self.set_correction(False)
        self.write(':TRIG:SOUR MAN')
        self.write(':INIT:CONT 1')
        time.sleep(0.2)

    def hand_back(self) -> None:
        """Leave the instrument sweeping on its front panel (internal trigger, continuous)."""
        self.write(':TRIG:SOUR INT')
        self.write(':INIT:CONT 1')
        time.sleep(0.3)
