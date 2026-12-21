# LibreCAL-Asst — User Manual

## Graphical interface · E5071C / Siglent SNA5000X series

*Version 1.1.0 · December 2026*

For AV3629A and AV3656B, see the included model guides. No model uses the electronic module for isolation calibration.


## 1  Overview

LibreCAL-Asst calibrates a vector network analyzer (VNA) point by point with a LibreCAL electronic calibration module: the software switches the module through OPEN / SHORT / LOAD / THRU, reads the VNA's raw measurement at every frequency point, solves the VNA error model against the module's FACTORY reference data point by point, and writes the error terms into the VNA, which then applies the correction itself.

This manual covers the graphical version (librecal-asst.exe). A Python command-line version is also included in the repository; see the project README.

Main features:

- Automatic instrument identification (E5071C family / Siglent SNA5000X family);
- Automatic detection of measurement channels, their ports and sweep settings — no manual port selection;
- Independent per-channel calibration: each channel has its own sweep and its own coefficients;
- The calibration type is chosen automatically from the most a channel can measure: full SOLT, single-port, response (thru), or enhanced response (reflection + transmission);
- Optional verification after writing;
- Chinese / English interface follows the system language automatically;
- Reading the instrument runs in a background thread, so a wrong address does not freeze the window;
- The run can be stopped at any time.


### Supported instruments (verified on hardware)

| Instrument | Firmware / configuration | Ports | Status |
|---|---|---|---|
| Agilent / Keysight E5071C | B.12.04, 9 channels / 9 traces | up to 4 | Verified on hardware |
| Siglent SNA5026X-E | V1.0.0.2.15.R2 | 2 | Verified on hardware |

Other models and port options are not verified. Devices such as the AV3629A can be measured but cannot accept a calibration; see the docs directory.


## 2  Environment and files

- Operating system: Windows XP through Windows 11 (built with Qt 5.5.1).
- Delivery: LibreCAL-Asst.zip. Extract it and run librecal-asst.exe; the exe needs the Qt DLLs and platforms/qwindows.dll next to it, so extract the whole folder and never copy the exe alone.
- No Python, browser or driver installation is needed (LibreCAL is a USB CDC serial device).
- The interface language follows the system locale: Chinese locale shows Chinese, otherwise English.

Hardware connection:

- The PC connects to the VNA over LAN;
- The LibreCAL module connects to the PC by USB and its RF ports connect to the VNA test ports to calibrate (2- or 4-port module, depending on the module configuration).


## 3  Connecting the VNA

Fill in the "Instrument (VNA)" group at the top of the window:

| Field | Default | Meaning |
|---|---|---|
| IP address | 127.0.0.1 | VNA IP address (local or remote) |
| SICL-LAN | 9,17 | SICL-LAN device name, of the form <server>,<GPIB address>; measured as 9,17 on the E5071C |
| VXI-11 name | inst0 | VXI-11 device name |
| Socket port | 5025 | Raw socket port; the E5071C needs System > Misc Setup > Network Setup > Telnet Server [ON] |

Click "Read instrument settings". The program tries **SICL-LAN → VXI-11 → raw socket** in order and uses the first transport that succeeds. On success the info label shows the model, port count, transport and channel count.

- Reading runs in a background thread. With a wrong address the window stays responsive; after about 3–9 s the info label shows "Connection failed" and the reason is written to the log.
- The last working IP is remembered and tried automatically on the next launch.
- Reading never writes anything to the instrument.


## 4  The window

The window has five groups, top to bottom:

1. **Instrument (VNA)**: IP and transport parameters, the "Read instrument settings" button, and the instrument info. The button is disabled while a read is running.
2. **LibreCAL**: serial port (VID:PID = 1209:4122 devices are listed automatically), coefficient set (FACTORY), Refresh ports, module info and temperature state.
3. **Calibration items (auto-detected: every channel and port, all calibrated on run)**: one row per channel with the channel number, calibration level, ports, points, IFBW and frequency range; the row border colour is the level (section 6). Below it: the LibreCAL temperature hint, two checkboxes and two buttons:
     - "Allow calibration before temperature stabilises": starting is blocked while the module temperature is unstable unless this is ticked;
     - "Verify calibration" (on by default): re-measure after the calibration and report the worst error; turning it off saves about 30% of the time;
     - "Start calibration", "Stop", and the result label.
4. **Measurement steps**: the step table of the run (number, item, connection, status: Pending / Measuring / Done / Failed).
5. **Log**: live record of instrument reads, solved terms, coefficient writes and verification errors.

Ports are fully auto-detected; there is nothing to tick.


![Figure 1 LibreCAL-Asst main window](figures/main-window-en.png)

*Figure 1  LibreCAL-Asst main window (3 channels and 32 calibration items after reading an E5071C)*

## 5  Preparing the instrument

The software uses the instrument's current settings and does not change the sweep. Before calibrating, check every channel you want to calibrate on the VNA:

- **Measurement traces (S-parameters)**: the software infers the ports involved in a channel from its traces (and from the declared calibration type);
- **Frequency range, points, IFBW**: coefficients are tied to the sweep grid; after changing the point count or frequency range you must recalibrate;
- **Frequency range**: must lie inside the LibreCAL module's coefficient range (for this module about 9 kHz–8.5 GHz, using the actual first/last points of the FACTORY data). Outside it the software refuses and says so;
- **Cabling**: every port the calibration needs must be connected to the module; a port that does not respond is skipped and reported in the log;
- Do not change instrument settings or control the instrument from another program during the run.

Instrument-specific notes:

- **E5071C (ENA)**: the channels on screen are given by the window layout (e.g. D12_33 means channels 1, 2, 3); the program calibrates every displayed channel plus the active channel. A channel's ports come from its traces and declared calibration type, and the calibration is a full SOLT over the channel's ports.
- **Siglent SNA5000X**: channels are probed on a separate socket (channels without traces are found too); which parameters a channel can measure is determined by what the instrument actually answers. If a channel measures reflection and transmission (e.g. S11 + S21), enhanced response is used; if it can only measure transmission, response (thru) is used.


## 6  Calibration types and colours

The border colour of a channel row is the calibration type chosen for the run, decided automatically:

| Colour | Level | Calibration type | Meaning and when it applies |
|---|---|---|---|
| Blue | 3 | Enhanced response (ERES) | The channel measures reflection on one port and transmission in one direction (e.g. S11, S21). ED/ES/ER for that port and ET for that direction are written and applied together. Other parameters (e.g. S12, S22) are outside what the channel measures |
| Green | 2 | Full SOLT (SOLTn) | OPEN/SHORT/LOAD on every port of the channel plus through on every port pair; n ports write 3n + 3n(n−1) coefficient arrays (12 for 2 ports, 48 for 4 ports) |
| Yellow | 1 | Single-port SOLT1 | The channel involves reflection on one port only |
| Orange | 0 | Response (thru) calibration | The channel can only measure transmission: ET = measured / reference is written and the instrument normalises by ET (verified) |

Notes:

- Reflection: 3 terms per port (ED/ES/ER); transmission: 3 terms per ordered port pair (EL/ET/EX); this software writes EX = 0 (measured leakage 0.0002–0.005, negligible).
- A channel can apply only one calibration type at a time: on the E5071C, writing ET together with SOLT1 stores ET but the correction engine ignores it (measured). Use enhanced response to correct reflection and transmission together.
- On the E5071C, narrowing the calibration type manually clears the coefficients of the removed ports; widening it again only creates unit values. Do not edit the written calibration type by hand; rerun the calibration to change the ports.


![Figure 2 Calibration types and colours](figures/types-en.png)

*Figure 2  Calibration types and colours (chosen automatically from what a channel can measure)*

## 7  Procedure

> **Return to local control:** Some analyzers stay in remote mode after a settings read or calibration. Wait for the operation to finish, then follow the instrument's prompt and press **Local** or **ESC** on the front panel. Do not switch modes during calibration.

1. Connect the hardware and power up.
2. Set the traces and sweep (points, IFBW, span) on the VNA for every channel to calibrate.
3. Enter the IP in the software, click "Read instrument settings", and check the instrument info and the calibration item list.
4. Confirm the LibreCAL serial port, coefficient set (FACTORY) and temperature. Wait for stability, or tick "Allow calibration before temperature stabilises".
5. Click "Start calibration". When several channels are detected a dialog lists the channels that will be calibrated in turn; confirm to start.
6. The calibration runs automatically: the module switches the standards, the software reads, solves, writes coefficients and (by default) verifies; the step table shows progress. Do not touch the instrument, module or RF connections.
7. When finished the result label shows "Calibration complete" and the log lists each channel's result and worst error; "Stop" cancels at any time.
8. If a port or channel is skipped, the log explains why; fix the cause and rerun.

**Note**: the LibreCAL module switches OPEN/SHORT/LOAD/THRU automatically; you do not swap standards by hand. Just make sure the module's RF ports are correctly and firmly connected to the VNA test ports.


![Figure 3 Calibration workflow](figures/workflow-en.png)

*Figure 3  Calibration workflow*

## 8  How the calibration runs (for reference)

1. Read and save the instrument state (sweep, trace parameters and count, trigger mode and scope, active channel, correction switch, ...).
2. To speed up the measurement, on the E5071C the software temporarily keeps one trace and triggers only the target channel (making it the active channel); everything is restored at the end.
3. Measure OPEN/SHORT/LOAD on every port and solve ED/ES/ER point by point.
4. Measure through on every port pair and solve EL/ET/EX (EX = 0).
5. Write the coefficients (:CORR:COEF), save (:CORR:COEF:SAVE), and switch correction on (:CORR:STAT 1).
6. Optional verification: measure the standard/through again and compare with the LibreCAL FACTORY reference, reporting the worst error.
7. Restore the saved instrument state; after a successful run the correction switch stays on.
8. The coefficients live in the VNA and do not depend on this software afterwards.


## 9  Command line

The same exe supports unattended tests. Use --log <file> for output; the LIBRECAL_LOG=<file> environment variable saves the GUI run log.

```
librecal-asst.exe --host <IP> --dump-plan --log plan.txt
    Read the instrument and print the detected calibration plan; nothing is written.

librecal-asst.exe --host <IP> --run-plan --log run.txt
    Read and run the plan directly (no interaction, auto-confirm).

librecal-asst.exe --selftest <IP> 9,17
    Connect to the instrument and LibreCAL and query the key SCPI (model, port count, points, ...).

librecal-asst.exe --selftest <IP> 9,17 --diag
    Print diagnostic query replies (including the channel list).

librecal-asst.exe --selftest <IP> 9,17 --calibrate --ports 1,2 --points 201 --ifbw 300
    Run one calibration directly (self-test).
```

--run-plan uses the instrument's current settings, writes the coefficients and switches correction on; check the instrument state first.


## 10  Troubleshooting

| Symptom | Possible cause | What to do |
|---|---|---|
| "Connection failed" after reading | Wrong IP / network; instrument offline; wrong SICL address; port 5025 closed | Check IP, cable / subnet, SICL-LAN device name (default 9,17); for the raw socket enable Telnet Server on the instrument. The window does not freeze; the log gives the reason |
| No calibration items detected | Not read; no usable traces on the instrument; frequency outside the module range | Show the required traces for the channels on the instrument and set the sweep; click "Read instrument settings" again |
| A port is skipped | Module not connected to that port, or port not enabled; standard switch failed | Check the RF connection and port settings; the other ports / channels continue |
| A channel is skipped, data not updating | Channel on Hold or without a displayed trace | Show a trace for that channel and let it sweep on the instrument; recalibrate |
| Sweep outside the LibreCAL range | Frequency outside the module coefficient range (about 9 kHz–8.5 GHz) | Narrow the sweep or use a channel inside the range |
| Log says the channel measures no usable S-parameter | The channel has no usable S-parameter | Check the channel traces / measurement parameter settings |
| Large or inconsistent calibration error | Instrument touched during the run; loose connection; module not settled | Do not operate the instrument during the run; check connections; rerun |
| A channel corrects only some parameters | The channel only measures those parameters (e.g. a single port gets SOLT1) | Configure the ports / traces on the instrument and recalibrate to correct more |
| Coefficients stop working after changing points | Coefficients are tied to the sweep grid | Recalibrate; do not change points / span after calibrating |
| Very long run (e.g. 30 Hz, 1601 points) | Each sweep takes about 51 s | Normal; the software extends the link timeout to the sweep time and sweeps only the current channel. Raise the IFBW or reduce the points |
| Temperature shown as unstable | Module is warming up | Wait, or tick "Allow calibration before temperature stabilises" |
| Only one channel calibrated | The instrument displays one channel, or the read was wrong | Display the channels you need on the instrument and read again; the program calibrates the displayed channels plus the active channel |


## 11  Known limitations

- Only verified instruments / firmware: E5071C (B.12.04, 4 ports) and SNA5026X-E (2 ports); other port options, models and firmware are untested.
- Isolation EX is written as 0.
- Calibration type / coefficient details for the E5071C and the SNA are in docs/e5071c.md and docs/sna.md; this software never changes the sweep — the sweep must match the calibration.
- On the SNA the measurable parameters are judged from the instrument's actual replies, and there is no calibration-type query.
- The worst error is the maximum difference from the LibreCAL FACTORY reference, not the measurement uncertainty for an arbitrary DUT.
- Do not operate the instrument from the panel or from another program during a run.
- LibreCAL coefficient coverage is limited by the module (about 9 kHz–8.5 GHz for this one).


## 12  Measured results (examples)

Worst through error measured with an E5071C (4 ports) and a LibreCAL module (corrected value versus reference, shown to 5 decimals; 0.00000 means below the display precision):

| Points / IFBW | Configuration | Result (CH1 / CH2 / CH3) |
|---|---|---|
| 201 pts / 70 kHz | CH1 SOLT2, CH2 SOLT2, CH3 SOLT4 | 0.00089 / 0.00089 / 0.00147 |
| 1601 pts / 300 Hz | same | 0.00033 / 0.00050 / 0.00063 |
| 1601 pts / 30 Hz | same (about 78 minutes total) | 0.00015 / 0.00012 / 0.00000 |

Another 4-port verification at 201 points / 300 Hz: 48 coefficient arrays, worst through error across the six pairs 0.00063.
