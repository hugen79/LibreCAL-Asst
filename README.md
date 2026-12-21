# LibreCAL-Asst

[Windows download / Windows 免安装版](https://github.com/hugen79/LibreCAL-Asst/releases/latest) · [v1.1.0 更新说明 / Release notes](docs/release-1.1.0.md)

> **恢复面板操作**：部分仪器在远程读取或校准结束后仍处于远程模式。请等软件操作结束，再按仪器屏幕提示，按前面板的 **本地（Local）** 或 **ESC** 键，切回本地操作。校准过程中不要切换。
>
> **Return to local control:** Some analyzers stay in remote mode after a settings read or calibration. Wait for the operation to finish, then follow the instrument's prompt and press **Local** or **ESC** on the front panel. Do not switch modes during calibration.

Per-point VNA calibration driven by a LibreCAL electronic calibration module. The VNA's error terms are solved
at **every sweep point** against the LibreCAL's own measured standards, then written into the instrument's
coefficient arrays so the VNA applies the correction itself.

No cal-kit model, no polynomial fit, no fit residual: the reference is the LibreCAL's measured data.

## Qt GUI

**No electronic isolation calibration:** all GUI SOLT paths write zero EX in both
directions for every calibrated pair and verify those zeros. LOAD remains a
reflection standard. No isolation acquisition is requested for single-port,
response or enhanced response either. Recalibrate instead of recalling old
profiles with measured leakage. Check isolation with independent 50-ohm loads.

**CETC41 AV3629A 1.2.5:** TCP 1024, single CH1 only, four log-magnitude traces.
Uses SPARSOLT and reciprocal S21/S12 DIV. [Quick start](docs/AV3629A.txt).

A native Windows GUI (`gui-qt/`, C++ / Qt 5.5.1, Windows XP–11) runs the same calibration engine:

- detects every measurement channel and port automatically and calibrates each channel independently;
- chooses the strongest calibration a channel can take: full SOLT, single-port, response (through), or
  enhanced response (reflection + transmission);
- verifies the result and reports the worst through error per channel;
- the LibreCAL module switches standards by itself — the run is automatic, the window stays responsive
  and the instrument state is restored afterwards.

**Experimental CETC41 AV3656B (firmware 1.3.0 only):** set Socket port to **1024** and read settings.
The preview plans SOLT2 per channel and temporarily adds missing S-parameters in a spare window.
Use Immediate triggering. Back up **all** channels first. An uninitialized NONE/NONE single CH1 with the
standard S11-only or four-trace layout can be initialized automatically from the `LibreCAL-init.cst`
or `LibreCAL-init4.cst` seed in the instrument, after backing up the current state to
`LibreCAL-before-init.cst`. From 2026-12-20 the Qt GUI also accepts a single CH1 with multiple windows or
non-standard traces: it initializes that channel in place with the same native CH1 path instead of
loading a layout-changing seed, then calibrates and saves the complete current state as
`LibreCAL-preferred.cst`. On a fresh post-restart default state the Qt read path automatically loads
that complete-state seed to restore the multi-channel/multi-window layout and calibration structure;
correction is turned off because seeds do not restore current live calibration arrays. Multi-channel
states with any NONE/NONE channel are refused before the native `COLL:SAVE` (safe mode); a CH2
native-init attempt on 2026-12-20 reproduced the known timeout and required an SNA restart. Already
initialized multi-channel states can be calibrated and saved/restored through the preferred seed.
Python `make-seed` / `--auto-init` remains restricted to the standard single-window CH1 layouts. If a
required canonical seed is missing, the driver first generates it with the original AV `CORR:COLL`
command path and LibreCAL (requires the 85033E kit), then overwrites it with fresh LibreCAL
measurements; verification is mandatory. Normal calibration never runs native `COLL:SAVE`; only the
single-CH1 seed-generation path does. The native SAVE warning is accepted only when the subsequent
LibreCAL calibration and verification succeed. Seed generation remains experimental: earlier external
acquisition caused unresponsiveness, so keep backups and stop if the panel freezes. See
[AV3656B quick start](docs/AV3656B.txt) and
[bench notes](docs/av3656b.md). The AV3629A uses a separate workflow.

**Combination reliability (2026-12-19):** single-channel Python calibration passed at 201–8001 points,
30 kHz–100 Hz and several point/IFBW combinations; Qt auto-init, seed generation, S-parameter subsets
and 2/3-channel baselines passed. One Qt run with three channels and 8001 points hung during coefficient
upload and required an SNA restart; two-channel 8001-point retests passed. Treat three-channel,
high-point-count runs as unverified and keep backups. Details are in the bench notes.

Chinese-localized AV3656B replies (for example `没有错误` and `通道未发现。`) are supported. A
missing-channel matching bug that affected sparse channel layouts in the GUI was fixed on
2026-12-20 and verified on the Chinese-language instrument.

Calibration now also preserves each display window's pre-calibration maximize state across seed
loading and temporary trace windows. Verified on the Chinese instrument with both maximized and
non-maximized windows.

![LibreCAL-Asst main window](docs/figures/main-window-en.png)

| Manual | Markdown | Word | PDF |
|---|---|---|---|
| English | [English](docs/LibreCAL-Asst-User-Manual-en.md) | [DOCX](docs/LibreCAL-Asst-User-Manual-en.docx) | [PDF](docs/LibreCAL-Asst-User-Manual-en.pdf) |
| 中文 | [中文](docs/LibreCAL-Asst-User-Manual-zh.md) | [DOCX](docs/LibreCAL-Asst-User-Manual-zh.docx) | [PDF](docs/LibreCAL-Asst-User-Manual-zh.pdf) |

The Windows release package is `LibreCAL-Asst.zip`. Build and deployment notes are in
[gui-qt/README.md](gui-qt/README.md).

## What is in here


Only what was exercised on real hardware. The bench setup and every measured number are in
[docs/verified.md](docs/verified.md); the instrument notes are in [docs/e5071c.md](docs/e5071c.md).

| Path | Contents |
|---|---|
| `gui-qt/` | Qt GUI for Windows (C++), deployment notes |
| `librecal_asst/` | Python package and command-line tools |
| `gui/` | browser-based GUI (legacy, E5071C) on the same Python engine |
| `docs/` | bench notes, user manual (English / 中文) and figures |
| `data/` | recorded verification results and the FACTORY coefficient cache |
| `tests/` | hardware-free solver tests |

Support for other VNAs (E5062A, E8358A) was studied but not implemented — see
[docs/instruments.md](docs/instruments.md).

The **Siglent SNA5000X series** is supported: `librecal_asst/sna/` drives a SNA5026X-E over its SCPI
socket, and the Qt GUI adapts to it automatically by reading `*IDN?`. Measured 2-port accuracy is
0.0024 worst through error. See [docs/sna.md](docs/sna.md) for the command differences from the
E5071C.

The AV3629A Qt workflow combines native SOLT and complex trace division. Use the Python
`export-hybrid` command for corrected Touchstone data, not transmission SDATA alone.
See [instrument notes](docs/av3629a.md).

| Module | Purpose |
|---|---|
| `librecal_asst/solvers.py` | per-point error models: one-port 3-term, and `EL/ET/EX` per pair; `solve_ports()` handles any 2-, 3- or 4-port subset |
| `librecal_asst/mathx.py` | 3x3 complex solve, coefficient interpolation |
| `librecal_asst/calibration.py` | the measured-solve-write-confirm-verify cycle |
| `librecal_asst/librecal.py` | LibreCAL serial protocol |
| `librecal_asst/scpi.py` | SCPI transports: VXI-11 (pyvisa), SICL-LAN gateway, and the raw socket on port 5025 |
| `librecal_asst/e5071c/instrument.py` | E5071C control: sweep, trace/data reads, coefficient write and readback |
| `librecal_asst/e5071c/cli.py` | `info` / `calibrate` / `verify` commands |
| `librecal_asst/sna/instrument.py` | Siglent SNA5000X control; reads honour the S-parameter argument |
| `librecal_asst/sna/cli.py` | `info` / `calibrate` / `verify` for the SNA |
| `librecal_asst/av3629a/` | CETC41 AV3629A control over its SCPI socket (port 1024) |

## Verified accuracy

Mean through error `|corrected − FACTORY|`, after writing the coefficients and reading them back:

| Ports | Method | Term arrays | Mean error |
|---|---|---|---|
| 2 ports (all six combinations) | `SOLT2` | 12 | 0.00037 – 0.00045 |
| 3 ports (all four combinations) | `SOLT3` | 27 | 0.00046 – 0.00052 |
| 4 ports | `SOLT4` | 48 | 0.00011 |

Across sweep settings from 201 to 1601 points and IF bandwidths from 30 Hz to 1.5 MHz. Narrow IFBW is the most
accurate (300 Hz reaches ~0.00004); the widest 1.5 MHz keeps a low mean but has single-point outliers because
the standards get noisy.

## Install

Python 3.9 or newer.

```
pip install .                          # package + dependencies
# or, when running from this checkout:
pip install pyvisa pyvisa-py pyserial
```

## Use

```bash
# identify both instruments
python -m librecal_asst.e5071c.cli info

# full 4-port calibration, caching the LibreCAL FACTORY coefficients for later runs
python -m librecal_asst.e5071c.cli calibrate --ports 1,2,3,4 --points 201 --ifbw 300 \
    --cache data/factory-cache.json --out data/cal.json

# any subset, reusing the cache
python -m librecal_asst.e5071c.cli calibrate --ports 2,4 --points 201 --ifbw 300 \
    --coefficients data/factory-cache.json --out data/cal-p24.json

# re-apply a saved calibration and check it
python -m librecal_asst.e5071c.cli verify --result data/cal.json

# Siglent SNA5000X series: same workflows, its own module
python -m librecal_asst.sna.cli info --resource socket://<sna-ip>
python -m librecal_asst.sna.cli calibrate --resource socket://<sna-ip> --ports 1,2 \
    --points 201 --ifbw 10000 --coefficients data/factory-cache.json --out data/sna-cal.json
```

Defaults: `--librecal COM5`. The VNA address is installation-specific — pass one of

- `--resource TCPIP0::<vna-ip>::inst0::INSTR` — VXI-11, no panel setting needed
- `--resource sicl://<vna-ip>:9,17` — SICL-LAN gateway (device name `<server>,<gpib>`)
- `--resource socket://<vna-ip>:5025` — raw socket, needs `Telnet Server [ON]`

or set `LIBRECAL_ASST_RESOURCE`. All three were verified to give the same calibration accuracy; see
[docs/sicl-lan-e5071c.md](docs/sicl-lan-e5071c.md) for how the SICL-LAN device name was determined.

From Python:

```python
from librecal_asst.calibration import calibrate
from librecal_asst.e5071c import E5071C
from librecal_asst.librecal import LibreCAL

vna = E5071C('TCPIP0::<vna-ip>::inst0::INSTR')     # or 'sicl://<ip>:9,17' / 'socket://<ip>:5025'
cal = LibreCAL.open('COM5')
res = calibrate(vna, cal, coefficient_source, ports=(1, 2, 3, 4), points=201, ifbw=300)
vna.close(); cal.close()
print(res.message, res.readback_mismatches)
```

`coefficient_source(name)` returns the LibreCAL's `[(f_Hz, [S...])]` rows for a standard such as `P1_OPEN` or
`P12_THROUGH`; `cli._coefficient_source(path)` builds one from a cached JSON file.

## How the cycle works, and why each step is there

1. **Fix the sweep first.** Coefficient arrays are locked to the point count, so the sweep is set before
   measuring and never changed afterwards.
2. **Correction off for raw reads.** The data query answers with the selected trace, corrected or not.
3. **Wait out the LibreCAL relay.** After switching a standard the reflection is checked against the expected
   range for OPEN / SHORT / LOAD; a relay that has not moved reads like the previous standard and would
   otherwise be captured silently.
4. **Solve per point**, then check the terms reproduce their own standards (expected ~1e-16).
5. **Write, save, and switch correction on.** All required terms for the declared method must be written or the
   instrument rejects the SAVE.
6. **Read the coefficients back.** A mismatch means the instrument ignored or truncated a write; the run is
   aborted rather than verified against a wrong calibration.
7. **Verify against the through**, which exercises both reflections and both transmission directions of a pair.

## Tests

```
python -m unittest discover -s tests -t .
```

The tests build a synthetic error box, solve it from synthetic standards, and confirm a DUT read through the
box comes back unchanged. They need no hardware.

## Limitations

- Only the instruments that were actually run are implemented. The E8358A would need a separate driver
  (different command family), and the E5062A has no documented way to load error terms at all — see
  [docs/instruments.md](docs/instruments.md).
- The Siglent SNA has no `:SENS:CORR:TYPE?` query, so the calibration type cannot be read back; the
  coefficient arrays are confirmed by readback instead.
- AV3629A: direct SCORR upload alone is insufficient. Keep correction and both DIV traces active.
- The E5071C's raw socket (port 5025) is only open when `Telnet Server [ON]` is set on the instrument. VXI-11
  needs no panel setting and is the default; both were verified to give the same calibration accuracy.
- Never use the module's internal LOAD-to-LOAD leakage as an instrument isolation reference.
- 1.5 MHz IFBW is fast but produces single-point outliers up to 0.29. Prefer 300 Hz or 70 kHz for measurements
  that must be accurate point by point.

## License

LibreCAL-Asst is free software: you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation, version 3. See [LICENSE](LICENSE).

It interfaces with the [LibreCAL](https://github.com/jankae/LibreCAL) project (GPL-3.0) and includes its
icon files under `gui-qt/resources/`.
