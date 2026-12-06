#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Regenerate or check every generated figure of the documentation.

No argument runs each figure script and rewrites its SVGs. --check runs each script with
--check and exits 1 if any is out of date, printing which. The scripts also work standalone.
"""

import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent

SCRIPTS = [
    "doc/radio/transceiver.py",
    "doc/radio/filters.py",
    "doc/radio/tuning.py",
    "doc/radio/gain.py",
    "doc/radio/lo-placement.py",
    "doc/dev/tuning-measurements.py",
    "doc/samples/rates.py",
    "doc/apps/ubertooth-demod.py",
]


def main():
    flags = [a for a in sys.argv[1:] if a == "--check"]
    failed = []
    for rel in SCRIPTS:
        res = subprocess.run([sys.executable, str(HERE.parent / rel)] + flags)
        if res.returncode:
            failed.append(rel)
    if failed:
        print("figures failed: " + ", ".join(failed), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
