"""
LibreCAL-Asst: per-point VNA calibration driven by a LibreCAL electronic calibration module.

Only what was validated on real hardware is included here:
  - the E5071C control path over VXI-11 (Agilent E5071C, firmware B.12.04),
  - the LibreCAL serial protocol (LibreCAL 0.3.0),
  - the per-point error-model solvers for arbitrary 2-, 3- and 4-port subsets,
  - the calibration cycle that measures, solves, writes, confirms by readback and verifies.

See docs/verified.md for the measured results and docs/e5071c.md for the instrument notes.
"""

__version__ = '1.0.0'
