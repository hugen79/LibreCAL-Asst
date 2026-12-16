# Verified results

Everything in this project was exercised on the bench setup below. Anything that was only written or only
tested against a mock was left out.

## Bench setup

| Item | Detail |
|---|---|
| VNA | Agilent E5071C, firmware **B.12.04**, 4 ports, 100 kHz – 8.5 GHz |
| Connection | VXI-11 only: `TCPIP0::<vna-ip>::inst0::INSTR` (the instrument has no raw SCPI socket) |
| Calibration module | LibreCAL, firmware 0.3.0, 4 ports, FACTORY set, 1202 points per coefficient |
| Wiring | E5071C port 1/2/3/4 ↔ LibreCAL port 1/2/3/4, one-to-one |
## Port subsets

Every 2-, 3- and 4-port combination of the four ports was calibrated and then verified by re-measuring every
through pair with correction on and comparing against the LibreCAL FACTORY data. The coefficient arrays were
read back after writing in every case; all runs reported **0 readback mismatches**.

| Ports | Method | Term arrays | Mean through error | Worst point |
|---|---|---|---|---|
| 1-2 | `SOLT2 1,2` | 12 | 0.00041 | 0.00116 |
| 1-3 | `SOLT2 1,3` | 12 | 0.00041 | 0.00117 |
| 1-4 | `SOLT2 1,4` | 12 | 0.00045 | 0.00119 |
| 2-3 | `SOLT2 2,3` | 12 | 0.00041 | 0.00114 |
| 2-4 | `SOLT2 2,4` | 12 | 0.00037 | 0.00109 |
| 3-4 | `SOLT2 3,4` | 12 | 0.00040 | 0.00114 |
| 1-2-3 | `SOLT3 1,2,3` | 27 | 0.00046 | 0.00129 |
| 1-2-4 | `SOLT3 1,2,4` | 27 | 0.00049 | 0.00141 |
| 1-3-4 | `SOLT3 1,3,4` | 27 | 0.00052 | 0.00146 |
| 2-3-4 | `SOLT3 2,3,4` | 27 | 0.00051 | 0.00155 |
| 1-2-3-4 | `SOLT4 1,2,3,4` | 48 | 0.00011 | 0.00060 |

The 2- and 3-port rows were measured at 801 points / 300 Hz IFBW; the 4-port row is the run recorded in
`data/cal-201-if300.json`.

## Sweep settings

Same 4-port procedure, re-run per configuration. All configurations solved to ~1e-16 reproduction of their own
standards and read back with 0 mismatches.

| Points | IFBW | Sweep time | Mean through error | Worst point |
|---|---|---|---|---|
| 201 | 70 kHz | 0.011 s | 0.00020 | 0.00126 |
| 401 | 70 kHz | 0.019 s | 0.00020 | 0.00106 |
| 801 | 70 kHz | 0.033 s | 0.00020 | 0.00105 |
| 1601 | 70 kHz | 0.061 s | 0.00019 | 0.00116 |
| 201 | 300 Hz | 0.651 s | 0.00004 | 0.00049 |
| 801 | 300 Hz | 2.586 s | 0.00005 | 0.00062 |
| 201 | 30 Hz | 6.440 s | 0.00012 | 0.00043 |
| 201 | 1.5 MHz | 0.008 s | 0.00151 | 0.29264 |

Notes:

- The instrument accepts 100 kHz, 300 kHz, 1 MHz and 1.5 MHz IF bandwidth; asking for 3 MHz is clamped to
  1.5 MHz. 1.5 MHz is the widest setting and the fastest sweep, but the standards themselves get noisy there
  (an OPEN standard reads 0.864 instead of 0.997), which shows up as single-point outliers of up to 0.29 even
  though the mean stays low.
- Narrow IFBW is the most accurate. 300 Hz at 201 or 801 points reaches ~0.00004.
- Sweep time is reported per trace by the instrument, so a full measurement takes several times `SWE:TIME?`.

## What the verification numbers mean

Each figure is `|corrected − FACTORY|` over all 201 sweep points, for the S-parameters of the through in place.
The through is the strongest test available with this kit: it exercises both reflection and transmission terms
of both directions of a pair, and its true value comes from the LibreCAL's own measurement rather than a
parametric model, so the residual is the calibration error itself.

## Reproducing

```bash
# identify both instruments
python -m librecal_asst.e5071c.cli info

# full 4-port calibration at 201 points / 300 Hz, caching the FACTORY coefficients
python -m librecal_asst.e5071c.cli calibrate --ports 1,2,3,4 --points 201 --ifbw 300 \
    --cache data/factory-cache.json --out data/cal.json

# any other subset, using the cached coefficients
python -m librecal_asst.e5071c.cli calibrate --ports 2,4 --points 201 --ifbw 300 \
    --coefficients data/factory-cache.json --out data/cal-p24.json

# re-apply a saved calibration and verify it
python -m librecal_asst.e5071c.cli verify --result data/cal.json
```
