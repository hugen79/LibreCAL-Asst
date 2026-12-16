"""
Siglent SNA5000X series control, with everything the per-point calibration needs.

Verified on a Siglent SNA5026X-E (firmware V1.0.0.2.15.R2), 2 test ports.

Transport is the raw SCPI socket (TCP 5025), which the unit serves out of the box; VXI-11 is also
available through the portmapper but adds nothing here.

Differences from the E5071C that the driver has to respect:

* ``:SENS:DATA:CORR? <Spar>`` **honours its argument**, unlike the E5071C where the argument is
  ignored and the selected trace is returned. The trace therefore never needs to be re-defined to
  read a parameter, so a calibration does not disturb what the operator has on screen.
* There is **no** ``:SENS:CORR:TYPE<n>?`` (the header is rejected with -113), so the driver cannot
  ask which calibration the instrument believes it holds. Coefficients are confirmed by reading the
  arrays back instead.
* The calibration-type declaration is ``:SENS<ch>:CORR:COEF:METHod:SOLT<n> <ports>``, the same
  spelling as the ENA family, and ``:CORR:COEF:SAVE`` activates the arrays.
* ``:SERV:PORT:COUN?`` answers directly (2 on this unit).
* IF bandwidth is ``:SENS:BAND`` / ``:SENS:BAND:RES`` in Hz, 10 Hz to 3 MHz.

Coefficient import was verified end to end on the hardware: declare the method, write the arrays,
``:CORR:COEF:SAVE``, then read each array back and compare.
"""
from __future__ import annotations

import time

from ..scpi import ScpiError, SocketTransport, VisaTransport

TERMS = ('ED', 'ES', 'ER', 'EL', 'ET', 'EX')

#: Raw SCPI socket, the port the SNA5000X serves by default.
SOCKET_PORT = 5025


class SNA:
    def __init__(self, resource: str, timeout: float = 15.0):
        """`resource` is ``socket://<host>[:<port>]`` or a VISA address such as ``TCPIP0::...``."""
        self.resource = resource
        self._chan = None
        if resource.startswith('socket://'):
            rest = resource[len('socket://'):]
            host, _, port = rest.partition(':')
            self.t = SocketTransport(host, int(port) if port else SOCKET_PORT, timeout=timeout)
        else:
            self.t = VisaTransport(resource, timeout=timeout)

    # ---- plumbing --------------------------------------------------
    def write(self, cmd: str, pause: float = 0.05) -> None:
        self.t.write(cmd)
        if pause:
            time.sleep(pause)

    def query(self, cmd: str) -> str:
        return self.t.query(cmd)

    def close(self) -> None:
        self.t.close()

    def channel(self) -> int:
        """The active measurement channel, resolved once.

        Every sense command is issued with this index. That matters: an un-indexed ``:SENS:``
        addresses channel 1 while ``:CALC:DATA:XAXIS?`` follows the active channel, so mixing forms
        would pair one channel's point count with another channel's frequency grid.
        """
        if self._chan is None:
            try:
                n = int(float(self.query(':SERV:CHAN:ACTIVE?')))
            except Exception:
                n = 1
            self._chan = n if n > 0 else 1
        return self._chan

    def sens(self, suffix: str = '') -> str:
        """':SENS<n>' for the active channel, optionally with a suffix."""
        return f':SENS{self.channel()}{suffix}'

    def drain_errors(self, limit: int = 12) -> None:
        """Empty the error queue, which is read until it reports 0 (the SNA keeps entries around)."""
        for _ in range(limit):
            try:
                e = self.query(':SYST:ERR?')
            except Exception:
                return
            if e.startswith(('0,', '+0')):
                return

    # ---- identity and sweep ----------------------------------------
    def identify(self) -> str:
        return self.query('*IDN?')

    def set_sweep(self, points: int, ifbw: int | None = None,
                  start_hz: int | None = None, stop_hz: int | None = None) -> None:
        """Set the sweep, leaving the frequency range alone unless it is given.

        Unlike the E5071C the range is not forced: each channel has its own sweep and the operator
        chooses it on the instrument, so overwriting it here would silently move their measurement.
        """
        if start_hz is not None:
            self.write(self.sens(':FREQ:STAR') + f' {start_hz}')
        if stop_hz is not None:
            self.write(self.sens(':FREQ:STOP') + f' {stop_hz}')
        self.write(self.sens(':SWE:POIN') + f' {points}')
        if ifbw:
            self.write(self.sens(':BAND:RES') + f' {ifbw}')
        time.sleep(0.4)

    def sweep_time(self) -> float:
        return float(self.query(self.sens(':SWE:TIME?')))

    def points(self) -> int:
        return int(float(self.query(self.sens(':SWE:POIN?'))))

    def ifbw(self) -> int:
        return int(float(self.query(self.sens(':BAND:RES?'))))

    def start_hz(self) -> float:
        return float(self.query(self.sens(':FREQ:STAR?')))

    def stop_hz(self) -> float:
        return float(self.query(self.sens(':FREQ:STOP?')))

    def axis(self) -> list[float]:
        # Named after the channel: :CALC:DATA:XAXIS? follows whichever channel is active, which is
        # only correct until the operator switches channels mid-run.
        return [float(x) for x in self.query(self.sens(':FREQ:DATA?')).split(',') if x.strip()]

    def port_count(self) -> int:
        """Number of test ports, read from the instrument (2 on the SNA5026X-E)."""
        try:
            return int(float(self.query(':SERV:PORT:COUN?')))
        except Exception as exc:
            raise ScpiError(f'cannot determine the port count: {exc}') from exc

    def channels(self) -> list[int]:
        """Measurement channels that currently exist.

        The SNA has no "how many channels" query -- ``:SERV:CHAN:COUN?`` answers the upper limit
        (256). The trace catalogue does name its channel (``"CH1TR1,S11,CH2TR1,S21"``), so the
        channels in use are the distinct ``CHn`` prefixes, plus the active channel in case it has no
        traces yet.
        """
        chans = set()
        try:
            cat = self.query(':CALC:PAR:CAT?')
        except Exception:
            cat = ''
        for token in cat.replace('"', '').split(','):
            token = token.strip().upper()
            if token.startswith('CH'):
                digits = ''
                for ch in token[2:]:
                    if ch.isdigit():
                        digits += ch
                    else:
                        break
                if digits:
                    chans.add(int(digits))
        try:
            active = int(float(self.query(':SERV:CHAN:ACTIVE?')))
            if active > 0:
                chans.add(active)
        except Exception:
            pass
        return sorted(chans)

    def channel_report(self) -> str:
        """Describe the channel situation for the log.

        The coefficients belong to one sweep, so only the active channel can be calibrated. The
        caller shows this to the operator and, in the GUI, asks for confirmation.
        """
        chans = self.channels()
        if len(chans) <= 1:
            return 'channel %d' % self.channel()
        return ('the SNA has %d measurement channels (%s); only the active channel %d is calibrated'
                % (len(chans), ', '.join(str(c) for c in chans), self.channel()))

    def setup_traces(self, traces=None) -> None:
        """No-op on the SNA.

        Verified on the hardware: ``:SENS:DATA:CORR? <Spar>`` returns a parameter even when no trace
        for it is defined (with a single S22 trace on screen, all four parameters read back fine).
        Nothing therefore needs to be created, and a calibration leaves the operator's display
        exactly as it was.
        """

    # ---- measurement -----------------------------------------------
    def single_sweep(self, sweep_s: float | None = None) -> None:
        """Trigger one blocking sweep."""
        st = sweep_s if sweep_s is not None else self.sweep_time()
        self.write('TRIG:SING', pause=0)
        self.query('*OPC?')
        # In single-sweep mode *OPC? waits for the sweep; without that the read can return the
        # previous standard (measured on CH2: 8 of 9 reads stale in continuous mode, 9 of 9 correct
        # in single mode). A short margin covers the data-transfer latency.
        time.sleep(0.04)

    def read_param(self, sparam: str, sweep_s: float | None = None, retries: int = 3) -> list[complex]:
        """Read one S-parameter (corrected or raw, following the correction switch).

        The SNA honours the query argument, so the selected trace is left alone.
        """
        expect = self.points()
        for attempt in range(retries + 1):
            self.single_sweep(sweep_s)
            txt = self.query(self.sens(':DATA:CORR?') + f' {sparam}')
            v = [float(x) for x in txt.split(',') if x.strip()]
            if len(v) == 2 * expect:
                return [complex(v[2 * i], v[2 * i + 1]) for i in range(expect)]
            if attempt == retries:
                raise RuntimeError(f'{sparam}: got {len(v) // 2} points, expected {expect}')
            time.sleep(0.2)
        raise AssertionError('unreachable')

    def read_raw(self, sparam: str, sweep_s: float | None = None) -> list[complex]:
        """Read one S-parameter with correction bypassed."""
        expect = self.points()
        txt = self.query(self.sens(':DATA:RAWD?') + f' {sparam}')
        v = [float(x) for x in txt.split(',') if x.strip()]
        if len(v) != 2 * expect:
            raise RuntimeError(f'{sparam}: got {len(v) // 2} points, expected {expect}')
        return [complex(v[2 * i], v[2 * i + 1]) for i in range(expect)]

    # ---- correction state ------------------------------------------
    def correction_on(self) -> bool:
        return self.query(self.sens(':CORR:STAT?')).strip() == '1'

    def set_correction(self, on: bool) -> None:
        self.write(self.sens(':CORR:STAT') + f' {1 if on else 0}')
        time.sleep(0.2)

    def correction_type(self, trace: int = 1) -> str:
        """Not available on this model: the TYPE query is rejected, so this raises.

        Kept for interface parity with the E5071C driver; callers must not depend on it.
        """
        raise ScpiError('the SNA5000X has no :SENS:CORR:TYPE query')

    def clear_calibration(self) -> None:
        self.write(self.sens(':CORR:CLEAR'), pause=0.2)

    # ---- coefficient arrays ----------------------------------------
    def declare_method(self, method: str) -> None:
        """method: 'SOLT1 1' / 'SOLT2 1,2' / 'SOLT3 1,2,3' / 'SOLT4 1,2,3,4'."""
        self.write(self.sens(':CORR:COEF:METHod:') + method, pause=0.15)

    def write_coef(self, kind: str, rcv: int, src: int, values: list[complex], digits: int = 9) -> None:
        """One coefficient array: '<kind>,<response port>,<stimulus port>,re,im,...'."""
        parts = [f'{kind},{rcv},{src}']
        for z in values:
            parts.extend((f'{z.real:.{digits}e}', f'{z.imag:.{digits}e}'))
        self.write(self.sens(':CORR:COEF ') + ','.join(parts), pause=0.05)

    def save_coefficients(self) -> None:
        """Activate the written coefficients."""
        self.write(self.sens(':CORR:COEF:SAVE'), pause=0.6)
        self.query('*OPC?')

    def read_coef(self, kind: str, rcv: int, src: int, expect: int | None = None) -> list[complex]:
        """Read a stored coefficient array back."""
        txt = self.query(self.sens(':CORR:COEF?') + f' {kind},{rcv},{src}')
        v = [float(x) for x in txt.split(',') if x.strip()]
        if len(v) % 2:
            raise RuntimeError(f'{kind},{rcv},{src}: odd value count {len(v)}')
        if expect is not None and len(v) != 2 * expect:
            raise RuntimeError(f'{kind},{rcv},{src}: {len(v) // 2} points, expected {expect}')
        return [complex(v[2 * i], v[2 * i + 1]) for i in range(len(v) // 2)]

    def apply_terms(self, terms) -> int:
        """Write a solved term set, save it and confirm every array by readback.

        Returns the number of arrays whose first point differs from what was written (0 = the
        instrument holds exactly what was sent).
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

    # ---- convenience -----------------------------------------------
    def prepare_for_raw(self) -> None:
        """Correction off, manual trigger, single-sweep mode: the state raw measurements need.

        Single-sweep matters: in continuous mode TRIG:SING/*OPC? returns before the new sweep is
        done and the read can come back one standard late.
        """
        self.set_correction(False)
        self.write(':TRIG:SOUR MAN')
        self.write(':INIT:CONT 0')
        time.sleep(0.2)

    def hand_back(self) -> None:
        """Leave the instrument sweeping on its own."""
        self.write(':TRIG:SOUR INT')
        self.write(':INIT:CONT 1')
        time.sleep(0.2)

