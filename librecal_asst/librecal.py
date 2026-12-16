"""
LibreCAL over its USB virtual COM port (https://github.com/jankae/LibreCAL).

Verified on a LibreCAL 0.3.0 driving an Agilent E5071C:
  :IDN?, :PORTS?, :TEMPerature?, :TEMPerature:STABLE?, :PORT <p> OPEN|SHORT|LOAD|NONE,
  :PORT <p> THROUGH <dest>, :PORT? <p>, :COEFFicient:LIST?, :COEFFicient:NUMber?,
  :COEFFicient:GET? (1202 points per coefficient, 4 S-parameters for a through).

Practical findings from the hardware runs:
  - Every command answers exactly one CRLF-terminated line (empty on success, 'ERROR...' on failure).
  - Standard names are case sensitive (OPEN, not open); one command per line.
  - The relay needs time to settle: 0.5 s was not always enough and 3.5 s was, so the calibration
    scripts switch, wait ~3-4 s, then verify the reading before trusting it.
  - Long coefficient reads occasionally drop a reply; coefficient() retries each point.
"""
from __future__ import annotations

import threading
import time

VID, PID = 0x1209, 0x4122
STANDARDS = ('OPEN', 'SHORT', 'LOAD', 'NONE')
REFLECTION = ('OPEN', 'SHORT', 'LOAD')


class LibreCALError(RuntimeError):
    pass


def list_ports() -> list[dict]:
    """Serial ports, LibreCALs first: [{device, description, librecal}]."""
    try:
        from serial.tools import list_ports as lp
    except ImportError:
        return []
    out = []
    for p in lp.comports():
        out.append({'device': p.device, 'description': p.description or '',
                    'librecal': (p.vid, p.pid) == (VID, PID) or 'LibreCAL' in (p.product or p.description or '')})
    return sorted(out, key=lambda p: (not p['librecal'], p['device']))


def find_librecal() -> str | None:
    """The first serial port that looks like a LibreCAL (USB 1209:4122), or None."""
    for p in list_ports():
        if p['librecal']:
            return p['device']
    return None


class LibreCAL:
    def __init__(self, link, timeout: float = 2.0):
        self.link = link
        self.timeout = timeout
        self.lock = threading.RLock()
        self.log: list[tuple[str, str]] = []

    @classmethod
    def open(cls, device: str, timeout: float = 2.0) -> 'LibreCAL':
        try:
            import serial
        except ImportError as exc:
            raise LibreCALError('pyserial is not installed: pip install pyserial') from exc
        try:
            link = serial.Serial(device, 115200, timeout=timeout, write_timeout=timeout)
        except (serial.SerialException, OSError) as exc:
            raise LibreCALError(f'cannot open {device}: {exc}') from exc
        dev = cls(link, timeout)
        dev._drain()
        return dev

    def close(self) -> None:
        try:
            self.link.close()
        except Exception:
            pass

    def _drain(self) -> None:
        time.sleep(0.05)
        try:
            self.link.reset_input_buffer()
        except Exception:
            pass

    def command(self, line: str) -> str:
        """Send one line, return its one-line reply. Raises on timeout or an ERROR reply."""
        with self.lock:
            self.link.write((line + '\n').encode())
            reply = self.link.readline()
            if not reply.endswith(b'\n'):
                raise LibreCALError(f'no reply to {line!r} (is it a LibreCAL? is the port right?)')
            text = reply.decode(errors='replace').strip()
            self.log.append((line, text))
            if text.startswith('ERROR'):
                raise LibreCALError(f'{line!r} -> {text}')
            return text

    # ── info ────────────────────────────────────────────────────────────────
    def identify(self) -> dict:
        idn = self.command('*IDN?')
        parts = idn.split(',')
        if len(parts) < 4 or parts[0] != 'LibreCAL':
            raise LibreCALError(f'not a LibreCAL: {idn!r}')
        info = {'idn': idn, 'serial': parts[2], 'firmware': parts[3],
                'ports': int(self.command(':PORTS?'))}
        try:
            info['temperature'] = float(self.command(':TEMPerature?'))
            info['stable'] = self.command(':TEMPerature:STABLE?') == 'TRUE'
        except (LibreCALError, ValueError):
            info['temperature'], info['stable'] = None, None
        return info

    # ── ports ───────────────────────────────────────────────────────────────
    def set_port(self, port: int, standard: str, dest: int | None = None) -> None:
        standard = standard.upper()
        if standard == 'THROUGH':
            if dest is None:
                raise LibreCALError('THROUGH needs a destination port')
            self.command(f':PORT {port} THROUGH {dest}')
            want = f'THROUGH {dest}'
        elif standard in STANDARDS:
            self.command(f':PORT {port} {standard}')
            want = standard
        else:
            raise LibreCALError(f'unknown standard {standard}')
        got = self.get_port(port)
        if got != want:
            raise LibreCALError(f'port {port} reads {got!r} after setting {want}')

    def get_port(self, port: int) -> str:
        return self.command(f':PORT? {port}')

    def release(self, ports: int = 4) -> None:
        for p in range(1, ports + 1):
            self.command(f':PORT {p} NONE')

    # ── coefficients ────────────────────────────────────────────────────────
    def coefficient_sets(self) -> list[str]:
        return [s for s in self.command(':COEFFicient:LIST?').split(',') if s]

    def coefficient(self, set_name: str, name: str, progress=None) -> list[tuple[float, list[complex]]]:
        """[(f_Hz, [S...])]; reflection standards carry one S-parameter, a through carries four."""
        n = int(self.command(f':COEFFicient:NUMber? {set_name} {name}'))
        out = []
        for i in range(n):
            cmd = f':COEFFicient:GET? {set_name} {name} {i}'
            for attempt in range(5):
                try:
                    vals = [float(v) for v in self.command(cmd).split(',')]
                    break
                except LibreCALError:
                    if attempt == 4:
                        raise
                    time.sleep(0.05 * (attempt + 1))
            s = [complex(vals[k], vals[k + 1]) for k in range(1, len(vals) - 1, 2)]
            out.append((vals[0] * 1e9, s))
            if progress:
                progress(i + 1, n)
        return out
