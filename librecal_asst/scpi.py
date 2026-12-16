"""
SCPI transports for the ENA family.

Three are provided:

* `VisaTransport` — VXI-11 through pyvisa, addressed as `TCPIP0::<ip>::inst0::INSTR`. Needs no panel setting.
* `SiclLanTransport` — SICL-LAN, addressed as `sicl://<ip>:<server>,<gpib>`. Speaks VXI-11 directly through
  pyvisa-py's protocol layer, so no VISA resource string is involved.
* `SocketTransport` — a plain TCP socket on port 5025. The E5071C offers this once its telnet server is
  switched on (`System > Misc Setup > Network Setup > Telnet Server [ON]`); the port is closed otherwise.

All three expose the same small interface — `write()`, `query()`, `close()`, a `lock`, and an `inst` handle
whose `.timeout` is in **milliseconds** — because `E5071C.single_sweep()` widens that timeout around a long
blocking read.

Two behaviours learned on the instrument:
  - Queries must be atomic. Splitting write and read desynchronises the session and the next command fails
    with VI_ERROR_IO.
  - When the session does break, reopening recovers it, so I/O errors are retried once after a reconnect.
"""
from __future__ import annotations

import random
import socket
import threading
import time


class ScpiError(RuntimeError):
    pass


class _Inst:
    """The slice of a pyvisa instrument object that callers reach for: a millisecond timeout."""

    def __init__(self, timeout_ms: int = 15000):
        self.timeout = timeout_ms


class SiclLanTransport:
    """SICL-LAN gateway: VXI-11 reached through a `<server>,<gpib>` device name.

    Verified on an E5071C (B.12.04) with the panel's SICL-LAN Address set to 17: the device name
    `"<server>,<gpib>"` opens and carries SCPI traffic, and its replies are identical to the plain `inst0`
    path. Only `9` and `10` worked as the server component in testing; the GPIB component must match the
    panel setting exactly (17), otherwise every write fails with `io_timeout`.

    A bare device name such as `"9"` opens a link but cannot transfer data, and pyvisa's
    `TCPIP0::<ip>::gpib,<n>::INSTR` spelling is refused outright — so neither is usable.
    """

    def __init__(self, host: str, device: str, timeout: float = 15.0):
        try:
            from pyvisa_py.protocols import vxi11
        except ImportError as exc:
            raise ScpiError('pyvisa-py is not installed: pip install pyvisa pyvisa-py') from exc
        self.host, self.device, self.timeout = host, device, timeout
        self.lock = threading.RLock()
        self.inst = _Inst(int(timeout * 1000))
        self._vxi11 = vxi11
        self._open()

    def _open(self) -> None:
        try:
            self._client = self._vxi11.CoreClient(self.host, int(self.timeout * 1000))
            error, link, _, _ = self._client.create_link(
                random.getrandbits(31), 0, int(self.timeout * 1000), self.device)
        except Exception as exc:
            raise ScpiError(f'cannot reach {self.host} over SICL-LAN: {exc}') from exc
        if error:
            raise ScpiError(
                f'SICL-LAN create_link({self.device!r}) failed: '
                f'{self._vxi11.ErrorCodes(error).name}. The device name is "<server>,<gpib>", and the GPIB '
                f'part must equal the SICL-LAN Address shown on the instrument.'
            ) from None
        self._link = link

    def reconnect(self) -> None:
        try:
            self._client.destroy_link(self._link)
        except Exception:
            pass
        self._open()

    def write(self, line: str) -> None:
        with self.lock:
            flags = self._vxi11.OP_FLAG_TERMCHAR_SET | self._vxi11.OP_FLAG_END
            timeout = int(max(self.inst.timeout, 1000))
            error, _ = self._client.device_write(
                self._link, timeout, timeout, flags, line.encode() + b'\n')
            if error:
                raise ScpiError(
                    f'SICL-LAN write failed ({line!r}): {self._vxi11.ErrorCodes(error).name}')

    def query(self, cmd: str) -> str:
        with self.lock:
            self.write(cmd)
            flags = self._vxi11.OP_FLAG_TERMCHAR_SET | self._vxi11.OP_FLAG_END
            timeout = int(max(self.inst.timeout, 1000))
            out = b''
            while True:
                error, reason, chunk = self._client.device_read(
                    self._link, timeout, timeout, flags, 65536, 0x0A)
                if error:
                    raise ScpiError(
                        f'SICL-LAN read failed ({cmd!r}): {self._vxi11.ErrorCodes(error).name}')
                out += chunk
                if reason & (self._vxi11.RX_END | self._vxi11.RX_CHR):
                    return out.decode('latin-1').strip()

    def close(self) -> None:
        try:
            self._client.destroy_link(self._link)
        except Exception:
            pass


class SocketTransport:
    """Raw SCPI socket, the port the manual assigns to program control (5025).

    Verified on an E5071C (B.12.04): the server sends no banner, answers one line per query, and accepts
    either LF or CRLF as the command terminator. Replies are LF-terminated. Port 5024 is the interactive
    telnet session instead — it echoes commands and prints a `SCPI> ` prompt, so it is not usable here.
    """

    def __init__(self, host: str, port: int = 5025, timeout: float = 15.0):
        self.host, self.port = host, port
        self.timeout = timeout
        self.lock = threading.RLock()
        self.inst = _Inst(int(timeout * 1000))
        self._buf = b''
        self._open()

    def _open(self) -> None:
        try:
            self._sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
            self._sock.settimeout(self.timeout)
        except Exception as exc:
            raise ScpiError(
                f'cannot open {self.host}:{self.port}: {exc}. On the E5071C this port is only open when '
                f'Telnet Server is ON (System > Misc Setup > Network Setup).'
            ) from exc
        self._buf = b''

    def reconnect(self) -> None:
        try:
            self._sock.close()
        except Exception:
            pass
        self._open()

    def _readline(self) -> str:
        while b'\n' not in self._buf:
            chunk = self._sock.recv(65536)
            if not chunk:
                raise ScpiError('the instrument closed the connection')
            self._buf += chunk
        line, self._buf = self._buf.split(b'\n', 1)
        return line.strip(b'\r').decode('latin-1')

    def write(self, line: str) -> None:
        with self.lock:
            self._sock.sendall(line.encode() + b'\n')

    def query(self, cmd: str) -> str:
        with self.lock:
            self._sock.settimeout(max(self.inst.timeout, 1000) / 1000.0)
            try:
                self._sock.sendall(cmd.encode() + b'\n')
                return self._readline().strip()
            except (socket.timeout, TimeoutError) as exc:
                # A timeout leaves the reply pending, which would shift every later answer.
                self._buf = b''
                raise ScpiError(f'socket query timed out ({cmd!r})') from exc
            except OSError as exc:
                self.reconnect()
                raise ScpiError(f'socket query failed ({cmd!r}): {exc}') from exc

    def close(self) -> None:
        try:
            self._sock.close()
        except Exception:
            pass


class VisaTransport:
    def __init__(self, resource: str, timeout: float = 15.0):
        try:
            import pyvisa
        except ImportError as exc:
            raise ScpiError('pyvisa is not installed: pip install pyvisa pyvisa-py') from exc
        self.resource = resource
        self.rm = pyvisa.ResourceManager('@py')
        self.timeout = timeout
        self.lock = threading.RLock()
        self._open()

    def _open(self) -> None:
        try:
            self.inst = self.rm.open_resource(self.resource, timeout=int(self.timeout * 1000))
            self.inst.write_termination = '\n'
            self.inst.read_termination = '\n'
        except Exception as exc:
            raise ScpiError(f'cannot open {self.resource}: {exc}') from exc

    def reconnect(self) -> None:
        try:
            self.inst.close()
        except Exception:
            pass
        self._open()

    @staticmethod
    def _io_error(exc) -> bool:
        return getattr(exc, 'error_code', None) in (-1073807298, -1073807339) or 'VI_ERROR_IO' in str(exc)

    def write(self, line: str) -> None:
        with self.lock:
            for attempt in range(2):
                try:
                    self.inst.write(line)
                    return
                except Exception as exc:
                    if self._io_error(exc) and attempt == 0:
                        self.reconnect()
                        continue
                    raise ScpiError(f'VISA send failed ({line!r}): {exc}') from exc

    def query(self, cmd: str) -> str:
        with self.lock:
            for attempt in range(2):
                try:
                    return str(self.inst.query(cmd)).strip()
                except Exception as exc:
                    if self._io_error(exc) and attempt == 0:
                        self.reconnect()
                        continue
                    raise ScpiError(f'VISA query failed ({cmd!r}): {exc}') from exc

    def close(self) -> None:
        try:
            self.inst.close()
        except Exception:
            pass
        try:
            self.rm.close()
        except Exception:
            pass
