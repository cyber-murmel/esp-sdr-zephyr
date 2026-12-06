#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render the VCO capacitor code figure doc/dev/tuning-codes.svg.

The quantity: the capacitor code the vendor's calibration picks, against the PLL frequency, on the
ESP32-S3 and the ESP32-C6, from the tables of the bench entry 2026-10-09 in
doc/dev/tuning-measurements.md. Two panels share the code axis. The line is measured data. A
light column shows where the PLL locks on air, a darker one the VCO window (the span in which the
window flag reports no -ERANGE). The erratic codes of the C6 above 2884 MHz are not drawn.

Run: python3 doc/dev/tuning-measurements.py writes the SVG next to this file; --check compares.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import figlib  # noqa: E402
from figlib import INK2, GRAY_COL, GRAY1, AXIS, GRID, HUE, SMALL, TEXT  # noqa: E402

HERE = Path(__file__).resolve().parent

CAPTION = ("A higher PLL frequency needs a lower capacitor code. Below the VCO window the code "
           "stays at its maximum (383 on the ESP32-S3, 351 on the ESP32-C6), above it at 0.")
ALT = ("Line chart of the VCO capacitor code (0 to 400) against the PLL frequency in MHz on two "
       "panels. ESP32-S3: 383 up to 2210 MHz, falling to 293 at 2300, 208 at 2412, 88 at 2600, 34 "
       "at 2700 and 0 at 2780 MHz. ESP32-C6: 351 up to 2140 MHz, falling to 189 at 2412, 102 at "
       "2600, 29 at 2800 and 0 at 2904 MHz. The PLL locks on air from 2180 to 2793 MHz (S3) and "
       "2128 to at least 2856 MHz (C6); the VCO window is 2193 to 2781 and 2140 to 2884 MHz.")

LOG = "doc/dev/tuning-measurements.md"
S3 = ["2170 to 2192 | 383", "2210 | 371", "2300 | 293", "2412 | 208", "2500 | 148",
      "2600 | 88", "2700 | 34", "2750 | 9", "2780, 2781 | 0"]
C6 = ["2110 to 2138 | 351", "2412 | 189", "2600 | 102", "2800 | 29", "2884 | 3", "2904 | 0"]
DATA = ([figlib.Datum("S3 code", t, "measured", LOG) for t in S3]
        + [figlib.Datum("C6 code", t, "measured", LOG) for t in C6]
        + [figlib.Datum("S3 lock", "2180 to 2793 MHz", "measured", LOG),
           figlib.Datum("S3 window", "2193 to 2781 MHz", "measured", LOG),
           figlib.Datum("C6 lock", "2128 to at least 2856 MHz", "atleast", LOG),
           figlib.Datum("C6 window", "2140 to 2884 MHz", "measured", LOG)])

W, H = 900, 380
TOP, BOT = 70, 280
CODE = figlib.Scale(0, 400, BOT, TOP)
PANELS = {"ESP32-S3": ("S3", 2150, 2800, 90, 440), "ESP32-C6": ("C6", 2100, 2950, 530, 880)}


def points(chip):
    """The (MHz, code) points of a chip, in table order; a range keeps its one code at both ends
    and "2780, 2781" lists two frequencies."""
    out = []
    for d in DATA:
        if d.key == chip + " code":
            n = figlib.numbers(d.text)
            out += [(f, n[-1]) for f in n[:-1]]
    return out


def span(key):
    n = figlib.numbers(next(d.text for d in DATA if d.key == key))
    return n[0], n[1]


def panel(svg, name, chip, d0, d1, p0, p1):
    s = figlib.Scale(d0, d1, p0, p1)
    svg.text(p0, TOP - 36, name, TEXT)
    lo, hi = span(chip + " lock")
    svg.rect(s(lo), TOP, s(hi) - s(lo), BOT - TOP, fill=GRAY_COL)
    lo, hi = span(chip + " window")
    svg.rect(s(lo), TOP, s(hi) - s(lo), BOT - TOP, fill=GRAY1, opacity="0.55")
    svg.text((s(lo) + s(hi)) / 2, TOP - 8, "VCO window", SMALL, "middle", INK2)
    for v in range(0, 401, 100):
        svg.line(p0, CODE(v), p1, CODE(v), GRID, 1)
        if chip == "S3":
            svg.text(p0 - 8, CODE(v) + 4.5, str(v), SMALL, "end", INK2)
    figlib.axis(svg, s, BOT, 100)
    pts = points(chip)
    d = "M" + "L".join(f"{figlib.fmt(s(f), 2)} {figlib.fmt(CODE(c), 2)}" for f, c in pts)
    svg.path(d, fill="none", stroke=HUE, stroke_width=2)
    for f, c in pts:
        svg.rect(s(f) - 3, CODE(c) - 3, 6, 6, fill=HUE)


def figure():
    svg = figlib.Svg(W, H, "VCO capacitor code against PLL frequency", ALT)
    svg.text(8, TOP - 16, "Capacitor code", SMALL, fill=INK2)
    for name, (chip, d0, d1, p0, p1) in PANELS.items():
        panel(svg, name, chip, d0, d1, p0, p1)
    svg.text(W - 8, H - 28, "PLL frequency, MHz", SMALL, "end", INK2)
    svg.rect(90, H - 16, 26, 12, fill=GRAY_COL, stroke=AXIS, stroke_width=1)
    svg.text(123, H - 6, "PLL locks on air", SMALL)
    svg.rect(260, H - 16, 26, 12, fill=GRAY1, opacity="0.55")
    svg.text(293, H - 6, "VCO window", SMALL)
    svg.rect(400, H - 16, 26, 12, fill=HUE)
    svg.text(433, H - 6, "measured code", SMALL)
    return svg.out()


PLOTS = {"tuning-codes.svg": figure}


def main():
    return figlib.run(HERE, PLOTS, DATA)


if __name__ == "__main__":
    sys.exit(main())
