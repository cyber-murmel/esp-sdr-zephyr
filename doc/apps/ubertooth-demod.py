#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render the figure doc/apps/ubertooth-demod.svg (F8).

ubertooth-demod.svg: the full path's cycles a sample on the bench against the 60 cycle budget,
one mark per demodulator variant, the table "Cycles a sample, step by step" of
doc/apps/ubertooth-internals-demod.md. A range is a bar, a single value a dot. Every value is
measured: solid marks (see doc/figlib.py).

Run: python3 doc/apps/ubertooth-demod.py writes the SVG next to this file.
--check: exit 1 if the committed SVG differs or a datum is not in its source file.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import figlib  # noqa: E402
from figlib import GRID, HUE, INK2, SMALL, TEXT  # noqa: E402

HERE = Path(__file__).resolve().parent
NOTE = "doc/apps/ubertooth-internals-demod.md"
BUDGET = 60

ALT = ("Chart of the demodulator's full path in cycles a sample on the bench, against a budget "
       "line at 60: 75 to 77 before the vector unit, 68 to 70 with the FIR on the unit, 65 to 67 "
       "with the discriminator too, 59 with the slicer in assembly and 50 to 52 with the group "
       "logic in assembly too.")

# (label, exact text of the table row in the note); the numbers are parsed from the text.
ROWS = [
    ("Before the vector unit", "| Before the vector unit | 75 to 77 | 74 |"),
    ("FIR on the unit", "| The FIR on the unit | 68 to 70 | 67 |"),
    ("Discriminator too", "| The discriminator too | 65 to 67 | 62 |"),
    ("Slicer in assembly", "| The slicer in assembly | 59 | 57 to 59 |"),
    ("Group logic too (now)", "| The group logic too (now) | 50 to 52 | 53 to 55 |"),
]
DATA = [figlib.Datum(f"cycles {i}", t, "measured", NOTE) for i, (_, t) in enumerate(ROWS)]


def points():
    """[(label, least, most)] of the bench column: the first range or value after the label."""
    out = []
    for label, text in ROWS:
        cells = [c.strip() for c in text.strip("|").split("|")]
        nums = [float(n) for n in cells[1].replace(" to ", " ").split()]
        out.append((label, nums[0], nums[-1]))
    return out


def figure():
    pts = points()
    W, H = 760, 340
    left, right, top, bottom = 200, 700, 50, 270
    svg = figlib.Svg(W, H, "Cycles a sample against the budget", ALT)
    xs = figlib.Scale(40, 80, left, right)
    row = (bottom - top) / len(pts)
    for v in range(40, 81, 10):
        x = xs(v)
        svg.line(x, top, x, bottom, GRID, 1)
        svg.text(x, bottom + 20, str(v), SMALL, "middle", INK2)
    svg.text(left - 8, top - 22, "full path, bench", SMALL, "end", INK2)
    svg.text((left + right) / 2, bottom + 44, "Cycles a sample", TEXT, "middle", INK2)
    xb = xs(BUDGET)
    svg.line(xb, top - 8, xb, bottom, INK2, 1.5, stroke_dasharray="6 4")
    svg.text(xb, top - 14, f"budget {BUDGET}", SMALL, "middle", INK2)
    for i, (label, lo, hi) in enumerate(pts):
        yc = top + row * (i + 0.5)
        svg.text(left - 12, yc + 4.5, label, SMALL, "end")
        if hi > lo:
            figlib.measured(svg, xs(lo), xs(hi), yc, 14)
            text = f"{figlib.fmt(lo, 0)} to {figlib.fmt(hi, 0)}"
            x_text, anchor = xs(hi) + 10, "start"
        else:
            svg.raw(f'<circle cx="{figlib.fmt(xs(lo), 2)}" cy="{figlib.fmt(yc, 2)}" r="6" '
                    f'fill="{HUE}"/>')
            text = figlib.fmt(lo, 0)
            x_text, anchor = xs(lo) - 12, "end"  # left of the dot: the budget line is on its right
        svg.text(x_text, yc + 4.5, text, SMALL, anchor)
    figlib.legend(svg, left, H - 12, [("measured", "measured")])
    return svg.out()


PLOTS = {"ubertooth-demod.svg": figure}


def main():
    return figlib.run(HERE, PLOTS, DATA)


if __name__ == "__main__":
    sys.exit(main())
