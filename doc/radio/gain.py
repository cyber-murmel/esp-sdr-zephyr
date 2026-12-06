#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render the gain figures doc/radio/gain-level.svg and doc/radio/gain-packets.svg.

gain-level.svg (F5): the level against the gain index, the table "Level per index" of
doc/radio/gain.md, as a line of nine measured points. The level is drawn as dB against index 60
(the table gives "dB lower than at 60", drawn downward).

gain-packets.svg (F6): the packets decoded in 10 s against the analog gain on the ESP32-C6, the
table "Packets against analog gain" of doc/radio/gain.md, as dots; gain 60 is a range bar
(161 to 214); the PHY's own gain control is a dashed reference line. Every value is measured: solid
marks (see doc/figlib.py).

Run: python3 doc/radio/gain.py writes the SVGs next to this file.
--check: exit 1 if a committed SVG differs or a datum is not in its source file.
"""

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import figlib  # noqa: E402
from figlib import AXIS, GRID, HUE, INK2, SMALL, TEXT  # noqa: E402

HERE = Path(__file__).resolve().parent
GAIN = "doc/radio/gain.md"

LEVEL_ALT = ("Line chart of the receive level against the gain index, nine measured points: 0 dB "
             "at index 60, 6.1 dB lower at 56, 8.4 at 52, 11.4 at 48, 17.0 at 44, 21.1 at 40, "
             "25.2 at 36, 28.6 at 32 and 32.7 dB lower at index 28.")
PACKETS_ALT = ("Dot chart of the packets the ESP32-C6 decoded in 10 s against the analog gain: "
               "16 at gain 30, 48 at 40, 64 at 50, 161 to 214 at 60 and 100 at 64. A dashed line "
               "marks 74 with the PHY's own gain control.")

# Level rows: exact text of the table rows in gain.md; the numbers are parsed from the text.
LEVEL = [figlib.Datum(f"level {i}", t, "measured", GAIN) for i, t in [
    (60, "| 60 | 0 |"), (56, "| 56 | 6.1 |"), (52, "| 52 | 8.4 |"), (48, "| 48 | 11.4 |"),
    (44, "| 44 | 17.0 |"), (40, "| 40 | 21.1 |"), (36, "| 36 | 25.2 |"), (32, "| 32 | 28.6 |"),
    (28, "| 28 | 32.7 |")]]
# Packet rows: the same way. The last one has no gain, it is the PHY's own gain control.
PACKETS = [figlib.Datum(f"packets {i}", t, "measured", GAIN) for i, t in [
    (30, "| 30 | 16 of one device |"), (40, "| 40 | 48 of 7 devices |"),
    (50, "| 50 | 64 of 15 |"), (60, "| 60 | 161 to 214 of 23 to 30 |"),
    (64, "| 64 | 100 |"), ("PHY", "| the PHY's own gain control | 74 |")]]
DATA = LEVEL + PACKETS

PACKET_ROW = re.compile(r"\|\s*(\d+)\s*\|\s*(\d+)(?:\s+to\s+(\d+))?")


def level_points():
    return [(figlib.numbers(d.text)[0], figlib.numbers(d.text)[1]) for d in LEVEL]


def packet_points():
    """[(gain, least, most)] of the gain rows; the PHY row as (None, value, value)."""
    out = []
    for d in PACKETS:
        if d.key.endswith("PHY"):
            v = figlib.numbers(d.text)[0]
            out.append((None, v, v))
            continue
        m = PACKET_ROW.search(d.text)
        lo = float(m.group(2))
        out.append((float(m.group(1)), lo, float(m.group(3) or lo)))
    return out


def level_figure():
    pts = sorted(level_points())
    W, H = 760, 340
    left, right, top, bottom = 80, 700, 40, 270
    svg = figlib.Svg(W, H, "Level against the gain index", LEVEL_ALT)
    xs = figlib.Scale(28, 60, left, right)
    ys = figlib.Scale(-40, 0, bottom, top)
    for v in range(-40, 1, 5):
        y = ys(v)
        svg.line(left, y, right, y, GRID, 1)
        svg.text(left - 8, y + 4.5, figlib.fmt(v, 0), SMALL, "end", INK2)
    svg.text(left - 8, top - 16, "dB against index 60", SMALL, "start", INK2)
    figlib.axis(svg, xs, bottom, 4)
    svg.text((left + right) / 2, bottom + 44, "Gain index", TEXT, "middle", INK2)
    coords = [(xs(g), ys(-d)) for g, d in pts]
    svg.path("M" + "L".join(f"{figlib.fmt(x, 2)} {figlib.fmt(y, 2)}" for x, y in coords),
             fill="none", stroke=HUE, stroke_width=2)
    for (x, y), (g, d) in zip(coords, pts):
        svg.raw(f'<circle cx="{figlib.fmt(x, 2)}" cy="{figlib.fmt(y, 2)}" r="5" fill="{HUE}"/>')
        label = "0" if d == 0 else f"-{d:.1f}"
        svg.text(x + 8, y + 18, label, SMALL, "start")
    figlib.legend(svg, left, H - 12, [("measured", "measured")])
    return svg.out()


def packets_figure():
    pts = packet_points()
    W, H = 760, 340
    left, right, top, bottom = 80, 700, 40, 270
    svg = figlib.Svg(W, H, "Packets against the analog gain", PACKETS_ALT)
    xs = figlib.Scale(25, 70, left, right)
    ys = figlib.Scale(0, 250, bottom, top)
    for v in range(0, 251, 50):
        y = ys(v)
        svg.line(left, y, right, y, GRID, 1)
        svg.text(left - 8, y + 4.5, str(v), SMALL, "end", INK2)
    svg.text(left - 8, top - 16, "packets in 10 s", SMALL, "start", INK2)
    svg.line(left, bottom, right, bottom, AXIS, 1)
    for g, lo, hi in pts:
        if g is None:
            continue
        x = xs(g)
        svg.line(x, bottom, x, bottom + 5, AXIS, 1)
        svg.text(x, bottom + 20, figlib.fmt(g, 0), SMALL, "middle", INK2)
    svg.text((left + right) / 2, bottom + 44, "Analog gain", TEXT, "middle", INK2)
    for g, lo, hi in pts:
        if g is None:
            y = ys(lo)
            svg.line(left, y, right, y, INK2, 1.5, stroke_dasharray="6 4")
            svg.text(left + 8, y - 6, "the PHY's own gain control: " + figlib.fmt(lo, 0), SMALL,
                     "start", INK2)
            continue
        x = xs(g)
        if hi > lo:
            svg.rect(x - 5, ys(hi), 10, ys(lo) - ys(hi), fill=HUE)
            label = f"{figlib.fmt(lo, 0)} to {figlib.fmt(hi, 0)}"
            svg.text(x + 12, ys(hi) + 4.5, label, SMALL, "start")
        else:
            svg.raw(f'<circle cx="{figlib.fmt(x, 2)}" cy="{figlib.fmt(ys(lo), 2)}" r="6" '
                    f'fill="{HUE}"/>')
            svg.text(x + 12, ys(lo) + 4.5, figlib.fmt(lo, 0), SMALL, "start")
    figlib.legend(svg, left, H - 12, [("measured", "measured")])
    return svg.out()


PLOTS = {"gain-level.svg": level_figure, "gain-packets.svg": packets_figure}


def main():
    return figlib.run(HERE, PLOTS, DATA)


if __name__ == "__main__":
    sys.exit(main())
