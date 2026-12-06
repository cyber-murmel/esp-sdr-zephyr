#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render the best sample rate figure doc/samples/rates-best.svg.

The quantity: the best rate per board from the two "best figure per board" tables of
doc/samples/rates.md (Receive and Transmit), seven boards in the order of the short table in
README.rst. A dot plot on two panels (Receive, Transmit) that share one log axis from 100 kS/s to
100 MS/s. Per board two marks joined by a thin line: a circle for the rate on the chip, a square
for the rate to or from the host (shape plus hue, never hue alone). Evidence class is the fill:
solid = measured, hatched outline = stated or derived (see doc/figlib.py). A cell with no number
is muted text in the row. The pair sits on two sub-rows so that equal rates do not hide each other.

Run: python3 doc/samples/rates.py writes the SVG next to this file.
--check: exit 1 if the committed SVG differs or a datum is not in its source file.
"""

import math
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import figlib  # noqa: E402
from figlib import INK2, GRID, AXIS, SMALL, TEXT  # noqa: E402

HERE = Path(__file__).resolve().parent

CAPTION = ("Only the S31 CoreBoard carries its full on-chip receive rate to the host, 80 MS/s over "
           "Ethernet. Over USB the host links stay at 2 MS/s or less, except the S31 boards at "
           "20 MS/s over USB high speed, and in transmit only Ethernet on the S31 CoreBoard "
           "passes 400 kS/s.")
ALT = ("Dot plot of the best sample rate per board on a log axis from 100 kS/s to 100 MS/s, in a "
       "receive panel and a transmit panel, each with the rate on the chip and the rate to or from "
       "the host. Values are measured unless marked stated or derived. Receive, chip then host: "
       "XIAO ESP32S3 16 MS/s and 500 kS/s over USB; XIAO ESP32C6 80 MS/s with burst gating and "
       "250 kS/s over USB (stated); ESP32-C5-Zero 40 MS/s and 250 kS/s over USB; S31 CoreBoard "
       "80 MS/s and 80 MS/s over Ethernet; VIEWE ES31S 20 MS/s (derived, the table gives no "
       "separate chip figure) and 20 MS/s over USB; MCH2022 badge snapshots only and 449.6 kS/s "
       "over USB, not gapless; WHY2025 badge 80 MS/s with burst gating as the C6 (stated) and "
       "2 MS/s over USB. Transmit, chip then host: S3 80 MS/s loop and 400 kS/s over USB; C6 "
       "250 kS/s paced (stated) and 125 kS/s over USB; C5 80 MS/s loop and 125 kS/s over USB; S31 "
       "CoreBoard 80 MS/s loop and 40 MS/s over Ethernet, marginal; VIEWE not measured; MCH2022 "
       "none; WHY2025 250 kS/s paced (stated) and 250 kS/s over USB (stated).")

RATES = "doc/samples/rates.md"
REC, TRA = "Receive", "Transmit"

# Cells: (board key, panel, role "chip" or "host"): (value, qualifier, grade, source text) or
# a plain string for a cell without a number (muted text). value is parsed for the plotted number, its
# number occurs in the source text; "derived" and "stated" are drawn as the hatched outline (the
# Datum of a derived cell is graded "stated"). Where a
# cell lists several rates, the best one is plotted and named in the comment.
# Boards: key, README label, chip.
BOARDS = [
    ("S3", "XIAO ESP32S3", "(S3)"),
    ("C6", "XIAO ESP32C6", "(C6)"),
    ("C5", "ESP32-C5-Zero", "(C5)"),
    ("S31", "S31 CoreBoard", "(S31)"),
    ("VIEWE", "VIEWE ES31S", "(S31)"),
    ("MCH", "MCH2022 badge", "(ESP32)"),
    ("WHY", "WHY2025 badge", "(P4, C6)"),
]
CELLS = {
    # Receive table. Column "Gapless receive into RAM" is on the chip, column "Best gapless link
    # to the host without Ethernet" or "Gapless to the host over Ethernet" is the host.
    ("S3", REC, "chip"): ("16 MS/s", "", "measured",
                          "16 MS/s, 10+10 bit, three-bank ring (measured)"),
    ("S3", REC, "host"): ("500 kS/s", "USB", "measured",
                          "500 kS/s of 8 or 4-bit I/Q, gapless in 5 s runs"),
    # C6: 80 MS/s of the radio (not the 1.07 to 1.87 MS/s kept after burst gating).
    ("C6", REC, "chip"): ("80 MS/s", "burst gating", "measured",
                          "80 MS/s, 10+10 bit sent as int8, gapless at the radio for 120 s (measured)"),
    # C6 host: 250 kS/s of 8-bit I/Q (the 125 kS/s of 16 bit is the lower one).
    ("C6", REC, "host"): ("250 kS/s", "USB", "stated",
                          "USB-Serial-JTAG: 250 kS/s of 8-bit I/Q, 125 kS/s of 16 bit (stated)"),
    ("C5", REC, "chip"): ("40 MS/s", "", "measured",
                          "40 MS/s, 4+4 bit, 40 MB/s for 40 s, none skipped (measured)"),
    ("C5", REC, "host"): ("250 kS/s", "USB", "measured",
                          "USB-Serial-JTAG: 250 kS/s of 8-bit I/Q for 60 s without an index jump (measured)"),
    # S31 chip: 80 MS/s of 4+4 bit (wide4) beats the 40 MS/s of 8+8 bit.
    ("S31", REC, "chip"): ("80 MS/s", "", "measured",
                           "80 MS/s, 4+4 bit (`wide4`) (measured)"),
    # S31 host: Ethernet, 80 MS/s of 4+4 bit on the two-core image (not the 40 MS/s lines).
    ("S31", REC, "host"): ("80 MS/s", "Ethernet", "measured",
                           "80 MS/s of 4+4 bit on the two-core image for 10 min, 0 lost (measured)"),
    # VIEWE: the table gives 20 MS/s only over USB and no separate chip number; the chip cell points
    # to the CoreBoard where the pads allow, so the same 20 MS/s is plotted for the chip, graded
    # derived (outline), not measured on the chip.
    ("VIEWE", REC, "chip"): ("20 MS/s", "", "derived", "20 MS/s over USB gapless (measured)"),
    ("VIEWE", REC, "host"): ("20 MS/s", "USB", "measured", "20 MS/s over USB gapless (measured)"),
    ("MCH", REC, "chip"): "snapshots only",
    # MCH host: the cell says "Not gapless", so the qualifier says it too.
    ("MCH", REC, "host"): ("449.6 kS/s", "USB, not gapless", "measured",
                           "Not gapless. Through the FPGA and the RP2040 over USB full speed: "
                           "449.6 kS/s"),
    # WHY chip: the cell holds no number, only "As the XIAO ESP32C6: the radio is the C6's", so
    # the C6 value (80 MS/s, burst gating) is carried over and graded stated, not measured here.
    ("WHY", REC, "chip"): ("80 MS/s", "burst gating, as C6", "stated",
                           "As the XIAO ESP32C6: the radio is the C6's."),
    ("WHY", REC, "host"): ("2 MS/s", "USB", "measured",
                           "2 MS/s gapless in 5 s runs, 4.0 MB/s (measured)"),
    # Transmit table. Columns "Gapless transmit from memory" (chip) and "Best link from the host
    # without Ethernet" or "Gapless from the host over Ethernet" (host).
    ("S3", TRA, "chip"): ("80 MS/s", "loop", "measured",
                          "Loop transmit, 80 or 40 MS/s, gapless for periodic content (measured)"),
    ("S3", TRA, "host"): ("400 kS/s", "USB", "measured",
                          "8-bit 400 kS/s, 100 % on air (measured)"),
    # C6 chip: no loop transmit, so the paced DAC rate of the next column.
    ("C6", TRA, "chip"): ("250 kS/s", "paced", "stated",
                          "Paced transmit, DAC up to 250 kS/s (stated)"),
    ("C6", TRA, "host"): ("125 kS/s", "USB", "measured",
                          "USB-Serial-JTAG: 125 kS/s is reliable, at 250 kS/s about 10 % arrives late (measured)"),
    ("C5", TRA, "chip"): ("80 MS/s", "loop", "measured",
                          "Loop or repeat, 80 or 40 MS/s, about 80 MS/s measured as cycles (measured)"),
    # C5 host: 125 kS/s is the reliable rate; 250 kS/s has conflicting sources.
    ("C5", TRA, "host"): ("125 kS/s", "USB", "measured",
                          "125 kS/s is the reliable rate; USB OUT delivers about 239 kS/s"),
    ("S31", TRA, "chip"): ("80 MS/s", "loop", "measured",
                           "Loop, 80, 40 or 20 MS/s, about 80 MS/s (measured)"),
    # S31 host: 40 MS/s over Ethernet as in the README; the table calls it marginal, 20 MS/s clean.
    ("S31", TRA, "host"): ("40 MS/s", "Ethernet, marginal", "measured",
                           "20 MS/s clean, 40 MS/s is marginal"),
    ("VIEWE", TRA, "chip"): "not measured",
    ("VIEWE", TRA, "host"): "not measured",
    ("MCH", TRA, "chip"): "none",
    ("MCH", TRA, "host"): "none",
    # WHY chip: the C6's paced transmit. Host: the USB link through the P4, forwarded to the C6,
    # is stated at 250 kS/s (the internal SDIO hop P4 to C6, also 250 kS/s, is measured but is
    # not the link from the host, so it is not plotted).
    ("WHY", TRA, "chip"): ("250 kS/s", "paced", "stated",
                           "The C6's paced transmit, 250 kS/s (stated)"),
    ("WHY", TRA, "host"): ("250 kS/s", "USB", "stated",
                           "USB high speed through the P4, forwarded to the C6: 250 kS/s (stated)"),
}
# Cells without a number must occur in the table too: their source text.
TEXT_CELLS = {
    ("MCH", REC, "chip"): ("measured", "No gapless path. Snapshots at 80, 40 or 16 MS/s (stated)"),
    ("VIEWE", TRA, "chip"): ("none", "As the CoreBoard (same chip). Not measured on this board."),
    ("VIEWE", TRA, "host"): ("none", "| Not measured |"),
    ("MCH", TRA, "chip"): ("none", "None: no transmit."),
    ("MCH", TRA, "host"): ("none", "| None | No Ethernet | None |"),
}
NUMBER_ELSEWHERE = {("WHY", REC, "chip")}  # the cell points to another board's value
DATA = []
for _k, _c in CELLS.items():
    _key = "/".join(_k)
    if isinstance(_c, tuple):
        assert _c[0].split()[0] in _c[3] or _k in NUMBER_ELSEWHERE, _key
        DATA.append(figlib.Datum(_key, _c[3], _c[2] if _c[2] in figlib.GRADES else "stated", RATES))
    else:
        DATA.append(figlib.Datum(_key, TEXT_CELLS[_k][1], "none", RATES))

HUE_CHIP = figlib.HUE
HUE_HOST = "#c4570a"
W, H = 940, 478
LABEL_X = 8
PANELS = {REC: (200, 540), TRA: (580, 920)}
TOP, ROW, SUB = 96, 46, 7
AXIS_Y = TOP + ROW * len(BOARDS) + 4
R = 5.5


def rate(value):
    """kS/s of a value string like "16 MS/s" or "449.6 kS/s"."""
    m = re.match(r"([\d.]+) (MS|kS)/s", value)
    return float(m.group(1)) * (1000 if m.group(2) == "MS" else 1)


def scale(panel):
    p0, p1 = PANELS[panel]
    return figlib.Scale(100, 100000, p0, p1, log=True)


def mark(svg, role, x, y, grade):
    hue = HUE_CHIP if role == "chip" else HUE_HOST
    pat = "hatch-chip" if role == "chip" else "hatch-host"
    solid = grade == "measured"
    if role == "chip":
        shape = lambda **kw: svg.raw(  # noqa: E731
            f'<circle cx="{figlib.fmt(x, 2)}" cy="{figlib.fmt(y, 2)}" r="{R}"'
            f'{svg._attrs(kw)}/>')
    else:
        shape = lambda **kw: svg.rect(x - R, y - R, 2 * R, 2 * R, **kw)  # noqa: E731
    if solid:
        shape(fill=hue)
    else:
        shape(fill="#ffffff")
        shape(fill=f"url(#{pat})", stroke=hue, stroke_width=1.5)


def tw(s, size):
    return 0.55 * size * len(s)


def label(svg, x, y, value, qual, anchor, below=False, above=False):
    """Value in ink, qualifier in muted small text, on one baseline. anchor "start": the text
    starts at x; "end": it ends at x. below puts it under the mark, above over it."""
    halo = dict(stroke=figlib.SURFACE, stroke_width=3, paint_order="stroke")
    by = y + (R + 12 if below else -R - 3 if above else 4.5)
    vw = tw(value, TEXT)
    if anchor == "start":
        svg.text(x, by, value, TEXT, **halo)
        if qual:
            svg.text(x + vw + 5, by, qual, SMALL, fill=INK2, **halo)
    else:
        svg.text(x, by, value, TEXT, "end", **halo)
        if qual:
            svg.text(x - vw - 5, by, qual, SMALL, "end", fill=INK2, **halo)


def width(cell):
    return tw(cell[0], TEXT) + (tw(cell[1], SMALL) + 5 if cell[1] else 0)


def place(svg, pts, panel):
    """Marks, connector and labels of one board in one panel."""
    p0, p1 = PANELS[panel]
    limit = W - 6 if panel == TRA else p1 + 30  # labels must not run into the next panel
    if len(pts) == 2:
        (xa, _, ca), (xb, _, cb) = pts["chip"], pts["host"]
        close = abs(xa - xb) < 50
        yc = (pts["chip"][1] + pts["host"][1]) / 2
        ys = {"chip": yc + (-SUB if close else 0), "host": yc + (SUB if close else 0)}
        svg.line(xa, ys["chip"], xb, ys["host"], AXIS, 1.5)
        for role in ("chip", "host"):
            mark(svg, role, pts[role][0], ys[role], pts[role][2][2])
        if close:
            wmax = max(width(ca), width(cb))
            right = max(xa, xb)
            for role in ("chip", "host"):
                cell = pts[role][2]
                if right + R + 4 + wmax <= limit:
                    label(svg, right + R + 4, ys[role], cell[0], cell[1], "start")
                else:
                    label(svg, min(xa, xb) - R - 4, ys[role], cell[0], cell[1], "end")
        else:
            lo, hi = ("chip", "host") if xa < xb else ("host", "chip")
            label(svg, pts[lo][0] - R, ys[lo], pts[lo][2][0], pts[lo][2][1], "start", True)
            cell = pts[hi][2]
            if pts[hi][0] + R + 4 + width(cell) <= limit:
                label(svg, pts[hi][0] + R + 4, ys[hi], cell[0], cell[1], "start")
            else:
                label(svg, pts[hi][0] + R, ys[hi], cell[0], cell[1], "end", above=True)
    else:
        for role, (x, y, cell) in pts.items():
            mark(svg, role, x, y, cell[2])
            if x + R + 4 + width(cell) <= limit:
                label(svg, x + R + 4, y, cell[0], cell[1], "start")
            else:
                label(svg, x - R - 4, y, cell[0], cell[1], "end")


def pretty(kss):
    return figlib.fmt(kss / 1000, 3) + " MS/s" if kss >= 1000 else figlib.fmt(kss, 1) + " kS/s"


def figure():
    svg = figlib.Svg(W, H, "Best sample rate per board", ALT)
    svg.raw('<defs>' + "".join(
        f'<pattern id="{i}" width="4" height="4" patternUnits="userSpaceOnUse" '
        f'patternTransform="rotate(45)"><line x1="0" y1="0" x2="0" y2="4" stroke="{c}" '
        f'stroke-width="1.2"/></pattern>'
        for i, c in (("hatch-chip", HUE_CHIP), ("hatch-host", HUE_HOST), ("hatch-key", INK2)))
        + '</defs>')
    # Legend, two rows: shape and hue, then fill.
    lx = LABEL_X
    mark(svg, "chip", lx + 6, 20, "measured")
    svg.text(lx + 18, 25, "on the chip", TEXT)
    mark(svg, "host", lx + 170, 20, "measured")
    svg.text(lx + 182, 25, "to or from the host", TEXT)
    svg.rect(lx + 400, 14, 26, 12, fill=INK2)
    svg.text(lx + 433, 25, "solid: measured", SMALL)
    svg.rect(lx + 570, 14, 26, 12, fill="url(#hatch-key)", stroke=INK2, stroke_width=1.5)
    svg.text(lx + 603, 25, "outline: stated or derived", SMALL)
    svg.text(lx + 400, 45, "muted text: no number in the table", SMALL, fill=INK2,
             font_style="italic")
    # Panels.
    for panel, (p0, p1) in PANELS.items():
        s = scale(panel)
        svg.text((p0 + p1) / 2, 76, panel, TEXT, "middle", font_weight="bold")
        for e in range(0, 4):
            for m in (1, 2, 5):
                v = m * 10 ** e * 100
                if v > 100000:
                    continue
                x = s(v)
                if m == 1:
                    svg.line(x, TOP - 4, x, AXIS_Y, GRID, 1)
                svg.line(x, AXIS_Y, x, AXIS_Y + (6 if m == 1 else 4), AXIS, 1)
                lab = f"{int(v)}k" if v < 1000 else f"{int(v / 1000)}M"
                svg.text(x, AXIS_Y + 21, lab, SMALL, "middle", INK2)
        svg.line(p0, AXIS_Y, p1, AXIS_Y, AXIS, 1)
        svg.text((p0 + p1) / 2, AXIS_Y + 42, "samples per second (log scale)", SMALL, "middle", INK2)
    # Rows.
    for i, (key, name, chip) in enumerate(BOARDS):
        yc = TOP + ROW * i + ROW / 2
        if i:
            svg.line(LABEL_X, TOP + ROW * i, PANELS[TRA][1], TOP + ROW * i, GRID, 1)
        svg.text(LABEL_X, yc - 1, name, TEXT)
        svg.text(LABEL_X, yc + 15, chip, SMALL, fill=INK2)
        for panel in PANELS:
            s = scale(panel)
            pts = {}
            for role, dy in (("chip", -SUB), ("host", SUB)):
                cell = CELLS[(key, panel, role)]
                if isinstance(cell, str):
                    x0 = PANELS[panel][0] + 6
                    if cell == "none" and CELLS[(key, panel, "host" if role == "chip" else "chip")] == "none":
                        if role == "chip":
                            svg.text(x0, yc + 4.5, "none", SMALL, fill=INK2, font_style="italic")
                    else:
                        svg.text(x0, yc + dy + 4.5, cell, SMALL, fill=INK2, font_style="italic")
                else:
                    pts[role] = (s(rate(cell[0])), yc + dy, cell)
            place(svg, pts, panel)
    return svg.out()


PLOTS = {"rates-best.svg": figure}


def main():
    return figlib.run(HERE, PLOTS, DATA)


if __name__ == "__main__":
    sys.exit(main())
