#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render the LO placement schematic doc/radio/lo-placement.svg.

A schematic, not data: three spectra of one stream on a frequency axis that is not to scale
(1 MHz is 40 px). Row 1: the LO on the wanted channel, so the LO leakage, the DC offset and the
1/f noise fall inside it. Row 2: the LO 4 MHz below the channel, so they stay outside. Row 3: the
same stream after the software shift by -4 MHz, the channel at DC. The offset is read from the
text of doc/radio/_tuning/05-lo-placement.md, so the figure cannot drift from the page.

Run: python3 doc/radio/lo-placement.py writes the SVG next to this file; --check compares.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import figlib  # noqa: E402
from figlib import INK2, GRAY1, GRAY_COL, AXIS, HUE, SMALL, TEXT  # noqa: E402

HERE = Path(__file__).resolve().parent

CAPTION = ("Schematic: an LO 4 MHz below the channel keeps the leakage and the DC offset out of it; "
           "a software shift then puts the channel at DC.")
ALT = ("Schematic of three spectra on a frequency axis, not to scale. First, the LO on the channel: "
       "the LO leakage, the DC offset and the 1/f noise lie inside the channel. Second, the LO 4 MHz "
       "below the channel: the leakage sits at the LO, the channel 4 MHz above it, clear of the "
       "leakage. Third, after a software shift by minus 4 MHz: the channel at DC and the leakage 4 "
       "MHz below it.")

SOURCE = "doc/radio/_tuning/05-lo-placement.md"
DATA = [figlib.Datum("offset", "4 MHz below the channel", "none", SOURCE)]

W, H = 900, 450
PX_PER_MHZ = 40
OFFSET = figlib.numbers(DATA[0].text)[0] * PX_PER_MHZ  # px for the LO offset
X0 = 360  # the stream's 0 Hz in every row
AX_L, AX_R = 100, 880
BASES = [130, 260, 390]
CH_W, CH_H = 80, 40  # the channel, drawn 2 MHz wide


def channel(svg, xc, base, outside=False):
    svg.rect(xc - CH_W / 2, base - CH_H, CH_W, CH_H, fill=GRAY1, stroke=INK2, stroke_width=1)
    if outside:  # the LO line runs through the box: label it from the left
        svg.text(xc - CH_W / 2 - 6, base - CH_H / 2 + 5, "channel", SMALL, "end")
    else:
        svg.text(xc, base - CH_H / 2 + 5, "channel", SMALL, "middle")


def leakage(svg, x, base):
    f = figlib.fmt
    svg.path(f"M{f(x - 70, 2)} {base}Q{f(x - 12, 2)} {base - 4}{f(x - 3, 2)} {base - 30}"
             f"L{f(x + 3, 2)} {base - 30}Q{f(x + 12, 2)} {base - 4}{f(x + 70, 2)} {base}Z",
             fill=GRAY_COL, stroke=INK2, stroke_width=1)
    svg.line(x, base, x, base - 56, HUE, 3)
    svg.text(x, base - 64, "LO leakage, DC offset, 1/f noise", SMALL, "middle")


def tick(svg, x, base, label):
    svg.line(x, base, x, base + 5, AXIS, 1)
    svg.text(x, base + 20, label, SMALL, "middle", INK2)


def row(svg, base, title, note):
    svg.line(AX_L, base, AX_R, base, AXIS, 1)
    svg.text(8, base - 96, title, TEXT)
    svg.text(600, base - 20, note, SMALL, fill=INK2)


def figure():
    svg = figlib.Svg(W, H, "LO placement relative to the wanted channel", ALT)
    svg.text(W - 8, 20, "schematic, not to scale", SMALL, "end", INK2, font_style="italic")
    a, b, c = BASES
    row(svg, a, "LO on the channel", "leakage inside the channel")
    channel(svg, X0, a, outside=True)
    leakage(svg, X0, a)
    tick(svg, X0, a, "LO")
    row(svg, b, "LO 4 MHz below the channel", "channel clear of the leakage")
    channel(svg, X0 + OFFSET, b)
    leakage(svg, X0, b)
    tick(svg, X0, b, "LO")
    tick(svg, X0 + OFFSET, b, "+4 MHz")
    row(svg, c, "After the software shift by -4 MHz", "channel at DC")
    channel(svg, X0, c)
    leakage(svg, X0 - OFFSET, c)
    tick(svg, X0, c, "0 Hz")
    tick(svg, X0 - OFFSET, c, "-4 MHz")
    svg.text(AX_R, H - 8, "frequency", SMALL, "end", INK2)
    return svg.out()


PLOTS = {"lo-placement.svg": figure}


def main():
    return figlib.run(HERE, PLOTS, DATA)


if __name__ == "__main__":
    sys.exit(main())
