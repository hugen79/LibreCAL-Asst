# Instrument support: E5062A and E8358A

Feasibility study for running the LibreCAL per-point calibration on two more VNA families.
Everything below comes from the vendor documentation; only the E5071C has been exercised on
this bench.

**Verdict**

| Instrument | Write calibration coefficients? | Status |
|---|---|---|
| E5071C (verified) | yes, `:SENS:CORR:COEF` | works today |
| E8358A (PNA) | yes, but through a different command family (`:SENS:CORR:CSET:DATA`) | feasible, needs a new driver |
| E5062A (ENA-L) | **no — the array commands are read-only** | **cannot do the current design**; needs a software-correction mode |

The blocker for the E5062A is not a detail of the command spelling. It is that the instrument
has no documented way to inject an error-term array, and this project's whole method *is*
injecting error-term arrays. The E8358A does have one, so it is a driver-writing exercise.

---

## E5062A (ENA-L, 300 kHz – 3 GHz)

The E5062A is the low-cost ENA. Its SCPI is a subset of the E5071C's, and the missing part is
exactly the part LibreCAL needs.

**The coefficient arrays are query-only.** Both vendor documents say so:

- The E5071C manual reprints the E5061A/E5062A command tree with `:CORRection:COEFficient[:DATA]?`
  marked `[Query only]` — see the E5061A/E5062A command table in
  [the E5071C user's guide](https://www.manualshelf.com/manual/agilent-technologies/e5071c/user-s-guide-english.html#16).
- The E5061A/E5062A COM/VBA reference documents `SCPI.SENSe(Ch).CORRection.COEFficient.DATA` as
  "(Read only)" ([E5061-90033 VBA Programmer's Guide](https://www.testunlimited.com/pdf/an/E5061-90033.pdf),
  section 7).

There is no `:CORR:COEF:METH:` write path and no `:CORR:COEF:SAVE` on this model. The instrument
can *report* the coefficients it computed from its own front-panel calibration, but it cannot be
told what they should be.

Other limits that matter:

- 2 ports only. Option 150/175 is a T/R test set with no reverse measurement at all (only S11/S21);
  a full 12-term calibration needs option 250/275.
- 2 to 1601 points per sweep, IF bandwidth 10 Hz – 30 kHz in 1/3 steps.
- Frequency range 300 kHz – 3 GHz, so the sweep cannot start at the 100 kHz the E5071C path uses.

### What can still be done

Two workable routes, neither of which is the current design:

1. **Software correction.** Read the raw (correction-off) S-parameters for the DUT, then apply the
   twelve-term inversion in Python. `solvers.correct_two_port()` already does exactly this — it is
   used today as a self-check on the E5071C. The calibration data stays in LibreCAL; the VNA only
   has to be a raw measurement engine. Cost: the instrument's own display stays uncorrected, so
   anything that needs corrected data on the front panel (markers, limit lines, S2P save on the
   instrument) does not work.
2. **Front-panel calibration with real standards.** Ignore LibreCAL on this instrument.

Route 1 is genuinely useful and is a small amount of work, but it is a different product promise:
"corrected numbers from the tool" rather than "a calibrated instrument".

One open question worth one hardware test before writing it off: newer E5062A firmware may accept
`:SENS:CORR:COEF` writes even though they are undocumented, the way some ENA commands are quietly
supported. A single `:SENS1:CORR:COEF:METH:SOLT2 1,2` followed by an error query would answer it in
under a minute on a real unit.

---

## E8358A (PNA, 300 kHz – 9 GHz)

The E8358A is a 2-port PNA. It **can** be loaded with error terms, but the PNA family does not use
`SENS:CORR:COEF` at all — that is an ENA command. The PNA stores correction in a **Cal Set** and
loads it through a separate set of commands.

All of this is from the
[PNA Series User's and Programming Guide](https://valuetronics.com/cdn/shop/files/Agilent_PNA_Series_Users_and_Programming_Guide.pdf).

```
SENS:CORR:CSET:CRE 'LibreCAL'            create an empty Cal Set and attach it to the channel
SENS:CORR:CSET:DATA EDIR,1,1,<block>     write one error-term array (binary block)
...                                       all twelve arrays
SENS:CORR:CSET:ACT 'LibreCAL',1           select the Cal Set, applying its stimulus values
```

The twelve arrays for a two-port, with the manual's own port convention:

| LibreCAL term | PNA term | ports |
|---|---|---|
| ED (port 1) | `EDIR` | 1,1 |
| ES (port 1) | `ESRM` | 1,1 |
| ER (port 1) | `ERFT` | 1,1 |
| EL (port 1, driven by 2) | `ELDM` | 1,2 |
| ET (1←2) | `ETRT` | 1,2 |
| EX (1←2) | `EXTLK` | 1,2 |
| ED, ES, ER (port 2) | `EDIR`/`ESRM`/`ERFT` | 2,2 |
| EL (port 2, driven by 1) | `ELDM` | 2,1 |
| ET (2←1) | `ETRT` | 2,1 |
| EX (2←1) | `EXTLK` | 2,1 |

`ELDM` carries the load match of `portA` while driven by `portB` — the same meaning as this
project's `(response, stimulus)` keys, so `PortTerms` maps across without re-derivation.

Differences the driver has to absorb:

- **Data arrives as binary blocks**, not comma-separated ASCII. `FORM:DATA` selects the format; the
  current transport assumes ASCII, so `VisaTransport` needs a binary read path
  (`read_raw()` / `query_binary_values`).
- **The PNA needs a DUT calibration type declared**, or `CSET:DATA` writes are rejected. There is a
  legacy `SENS:CORR:COLL:METHod SPARSOLT` + `CALC:DATA SCORR<n>` route (12 terms, `SCORR1`–`SCORR12`)
  that older firmware used; both are worth trying on real firmware, and the `CSET` route is the
  documented one.
- **Point count and IFBW differ**: 2–1601 points, IF bandwidth 1–40 kHz. The 100 kHz–8.5 GHz default
  sweep is out of range; the driver must carry its own defaults.
- **A Cal Set is length-locked to the stimulus**, like the ENA arrays. Same rule applies: set the
  sweep first, never change it afterwards.
- The E8358A is 2-port, so 3- and 4-port calibrations do not apply to it.

`skrf`'s PNA driver lists E8358A and uses these same `CORR:CSET` commands, which is independent
confirmation that the family supports them.

---

## What this means for the code

The calibration core (`calibration.py`, `solvers.py`) is already instrument-agnostic: it only ever
calls a plain measurement interface. The work is to make that interface explicit and write one
driver per family.

Interface the core relies on today, all satisfied by `E5071C`:

| method | job |
|---|---|
| `identify()` | `*IDN?` |
| `set_sweep(points, ifbw)` | frequency range, points, IFBW |
| `sweep_time()` | seconds per sweep |
| `axis()` | frequency list |
| `setup_traces()` | enable the traces the calibration reads |
| `prepare_for_raw()` | correction off, manual trigger, ready for raw reads |
| `read_param(sp)` | one S-parameter trace |
| `apply_terms(terms)` | write the arrays, activate, verify by readback |
| `hand_back()` | leave the instrument sweeping for the operator |

`apply_terms` is the only method with real per-family differences — it is the one to put behind
the driver, and it should keep its readback contract on every model:

- E5071C: `CORR:COEF` + `CORR:COEF:SAVE` + `CORR:COEF?` readback.
- E8358A: `CSET:DATA` + `CSET:ACT` + `CSET:DATA?` readback.
- E5062A: no array write exists; software correction only.

A proposed split:

```
librecal_asst/vna/base.py          the interface above, plus a capability flag
librecal_asst/vna/e5071c.py        current instrument.py, moved
librecal_asst/vna/pna.py           E8358A (and other PNA models)
```

Each driver declares whether it can write coefficients. With `can_write_terms = False` (E5062A),
`calibrate()` would fall back to writing the solved terms to a JSON file and doing correction in
`correct_two_port()` instead of calling `apply_terms()`.

---

## Recommendation

1. **E8358A: worth doing.** The method transfers unchanged; it is a new driver plus a binary
   transport, and the term mapping above is the whole of the intellectual work. Needs a unit on the
   bench — nothing here has been run on real PNA firmware.
2. **E5062A: not worth doing in the current form.** The coefficients cannot be loaded, so the
   deliverable would change from "a calibrated instrument" to "a correction utility", at lower value
   and with a worse user story. Confirm on hardware first — one undocumented-write probe settles it.

Neither has been tested on hardware. The E5062A "query only" finding is from two independent vendor
documents, which is as solid as it gets without a unit in front of us; the E8358A path is documented
but unexercised.
