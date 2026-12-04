#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Frame success over SNR of lora_ref.py's receivers, the counterpart of test_snr_sweep (LORA_SWEEP)
in main.c: SF8, BW 406 kHz, 2 MS/s, CR 4/6, 24 bytes, 20 kHz carrier offset, IQ inverted, 40 frames
per point. Usage: sweep.py [fw|ideal] (ideal: windowed sinc, half width 3 chips, like the C front end).
Different noise than the C test, so the two columns agree only statistically."""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..",
                                "apps", "lora", "tools"))
import lora_ref as L  # noqa: E402

mode = sys.argv[1] if len(sys.argv) > 1 else "ideal"
bw, fs = 406250.0, 2e6
p = L.Params(sf=8, bw=bw, cr=2, iq_inverted=True)
for snr in range(-9, 0):
    ok = 0
    for t in range(40):
        pay = bytes((i * 29 + t) & 255 for i in range(24))
        x = L.transmit(pay, p, fs, cfo_hz=20e3, timing=(t % 10) / 10.0, snr_db=snr,
                       rng=np.random.default_rng(1000 + t))
        fr = L.Demod(p, fs, mode, ideal_halfwidth=3.0).decode(x)
        ok += any(f.crc_ok and f.payload == pay for f in fr)
    print("%s snr %5.1f dB: %d of 40" % (mode, snr, ok))
