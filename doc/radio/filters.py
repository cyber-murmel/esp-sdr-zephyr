#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render the receive filter plots doc/radio/filters-*.svg.

filters-rx-codes.svg: the receive low-pass capacitor code against the two-sided bandwidth, per
chip. These are the curves esp_sdr_rx_set_bandwidth() interpolates in (upstream's
modules/lib/esp-sdr/main/common/rx_bandwidth.h, included by lib/esp_sdr/src/esp_sdr_rx.c):
approximate full -3 dB widths from median noise spectra.

filters-attenuation.svg: how far a line drops below its pass-band level by its distance from the
LO, every chip and setting the sources measured in one plot, as a datasheet compares parts: the
ESP32-S31's low-pass settings (points past the measurement floor sit on it with a downward
marker), and the spans and bounds the sources give for the S31's widest setting and for the
ESP32-C6's and ESP32-S3's channel modes.

The data tables come first; finer measurements replace them there. The drawing (plain SVG,
<text> labels, deterministic output) follows, then main().

Run: python3 doc/radio/filters.py writes the SVGs next to this file.
--check: exit 1 if a committed SVG differs from what the script would write.

Drawing (doc/figlib.py theme): the codes plot is six small panels, one chip each in the hue with
the other five behind it in gray, the panel title naming the chip. The attenuation plot labels
every curve at its end; the S31 low-pass settings in MHz are steps of one ordered parameter, so
they share one blue ramp from narrow (light) to wide (dark), made from the data rows; AUTO is the
PHY's own choice, not a step, so it is neutral ink and dashed. Marks: everything here is measured: a line is a curve, a tinted box
with a solid outline, a solid bar or a dot is a span, bound or single point (not joined); an
open chevron = more than FLOOR dB down (past the measurement floor).
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import figlib  # noqa: E402
from figlib import AXIS, GRAY1, GRID, HUE, INK, INK2, SMALL, TEXT, Scale, Svg, fmt, text_w  # noqa: E402

HERE = Path(__file__).resolve().parent

# Code to two-sided bandwidth in MHz, (code, MHz), from rx_bandwidth.h.
RX_CODES = [
    ("ESP32-S3", [(0, 69), (4, 51), (8, 45), (16, 33), (24, 25), (32, 21), (48, 16), (60, 13)]),
    ("ESP32-C6", [(0, 54), (4, 48), (8, 39), (12, 33), (16, 28), (24, 23), (32, 20), (40, 17),
                  (48, 15), (60, 12)]),
    ("ESP32-C5, mode 0", [(0, 23), (4, 22), (8, 21), (12, 20), (16, 18), (24, 16), (32, 15),
                          (40, 13), (48, 12), (60, 11)]),
    ("ESP32-C5, mode 1", [(0, 48), (4, 45), (8, 42), (12, 40), (16, 37), (24, 34), (32, 30),
                          (40, 27), (48, 25), (56, 23), (60, 22)]),
    ("ESP32-S31", [(0, 54), (8, 36), (16, 30), (28, 21), (32, 18), (48, 15), (60, 13)]),
    ("ESP32 (7-bit codes)", [(8, 67), (12, 55), (16, 48), (24, 38), (32, 32), (48, 25), (64, 20),
                             (80, 17), (96, 15), (112, 14), (127, 12)]),
]

# Attenuation: dB below a line's pass-band level, by the line's distance from the LO in MHz, every
# chip in one plot. Kinds:
# - "line": measured points; None is past the measurement floor (over FLOOR dB down), and a list
#   ends where it was not measured further.
# - "range": (MHz, least, most) bars where the source gives a span, (MHz, dB) points otherwise;
#   not joined, since nothing is known in between.
# - "band": (from MHz, to MHz, dB): within that many dB of the pass band over the span.
FLOOR = 40
ATTENUATION = [
    # Fixed gain, 80 MS/s, by low-pass setting.
    ("line", "ESP32-S31, 13 MHz", [(6, 2), (7, 10), (8, 19), (9, 23), (10, 31), (12, None)]),
    ("line", "ESP32-S31, 15 MHz", [(6, 0), (7, 1), (8, 5), (9, 14), (10, 19), (12, 31), (14, None)]),
    ("line", "ESP32-S31, 17 MHz", [(6, 0), (7, 1), (8, 1), (9, 0), (10, 7), (12, 20), (14, 26),
                                   (16, 36)]),
    ("line", "ESP32-S31, 21 MHz", [(6, 0), (7, 2), (8, 0), (9, 2), (10, 1), (12, 8), (14, 18),
                                   (16, 28), (20, None)]),
    ("line", "ESP32-S31, AUTO", [(6, 0), (7, 1), (8, 1), (9, 1), (10, 2), (12, 8), (14, 18),
                                 (16, 28), (20, 31)]),
    # The widest setting: "within some 3 dB out to 25 MHz, some 7 dB down at 30" (one snapshot each).
    ("range", "ESP32-S31, 54 MHz", [(25, 3), (30, 7)]),
    # The WHY2025 survey: "16 to 21 dB down at +-25 MHz and some 35 dB at +-35 MHz".
    ("range", "ESP32-C6, 40 MHz mode", [(25, 16, 21), (35, 35)]),
    # Widest low-pass: an 802.15.4 sender within 7 dB of its level from +-15 out to +-35 MHz.
    ("band", "ESP32-C6, 20 MHz mode", [(15, 35, 7)]),
    # cbw 2, TX and RX end to end: +-18 MHz within +-3 dB.
    ("band", "ESP32-S3, 40 MHz mode (TX+RX)", [(5, 18, 3)]),
]

# Drawing.

CAPTION = {
    "filters-rx-codes.svg": "The bandwidth falls as the capacitor code rises on every chip, from "
                            "23 to 69 MHz at code 0 to 11 to 22 MHz at code 60.",
    "filters-attenuation.svg": "Each narrower ESP32-S31 low-pass setting drops sooner: 31 dB down "
                               "at 10 MHz at the 13 MHz setting, still within 2 dB with AUTO.",
}
ALT = {
    "filters-rx-codes.svg": "Receive low-pass: code against bandwidth",
    "filters-attenuation.svg": "Receive low-pass attenuation",
}
DESC = {
    "filters-rx-codes.svg": ALT["filters-rx-codes.svg"] + ". " + CAPTION["filters-rx-codes.svg"]
    + " Six panels, one per chip, each with the other chips in gray: two-sided bandwidth in MHz "
    "against capacitor code, approximate full -3 dB widths from median noise spectra.",
    "filters-attenuation.svg": ALT["filters-attenuation.svg"] + ". "
    + CAPTION["filters-attenuation.svg"] + " Level against the pass band in dB by distance of "
    "the line from the LO in MHz: lines are measured curves, tinted boxes, bars and dots are "
    "measured spans, bounds and single points, open chevrons are over 40 dB down.",
}

TINT = "#dbe8f5"  # light fill of the measured spans and bounds
RAMP_FROM, RAMP_TO = (0x8f, 0xb8, 0xe0), (0x1e, 0x56, 0x96)  # narrowest setting to widest
W = 760
FILTERS = "doc/radio/filters.md"
HEADER = "modules/lib/esp-sdr/main/common/rx_bandwidth.h"  # a west module: not in every checkout


def ramp(n):
    """n colors from light to dark, evenly spaced between RAMP_FROM and RAMP_TO."""
    return ["#%02x%02x%02x" % tuple(round(a + (b - a) * i / max(n - 1, 1))
                                    for a, b in zip(RAMP_FROM, RAMP_TO)) for i in range(n)]


def setting(name):
    """The low-pass setting of a curve name: "ESP32-S31, 13 MHz" -> 13.0, AUTO -> None."""
    tail = name.split(", ")[-1]
    return None if tail == "AUTO" else figlib.numbers(tail)[0]


def header_text(points):
    """The points of a code curve as the header writes them: {0,69},{4,51},..."""
    return ",".join(f"{{{c},{m}}}" for c, m in points)


# The plotted values against their source: the code curves in the header (checked where the west
# module is checked out), the spans and bounds in the prose of doc/radio/filters.md. The S31
# curves per low-pass setting are measurements held in ATTENUATION only (the page has no table of
# them), apart from the 21 MHz anchor the header names.
DATA = [figlib.Datum(f"codes {name}", header_text(points[:3]) if name == "ESP32-S31"
                     else header_text(points), "measured", HEADER) for name, points in RX_CODES]
DATA += [
    figlib.Datum("codes ESP32-S31 (28)", header_text(RX_CODES[4][1][3:4]), "measured", HEADER),
    figlib.Datum("codes ESP32-S31 (rest)", header_text(RX_CODES[4][1][4:]), "measured", HEADER),
    figlib.Datum("ESP32-S31, 21 MHz anchor", "21 MHz anchor", "measured", HEADER),
    figlib.Datum("ESP32-S31, 54 MHz", "the widest setting (54 MHz)", "measured", FILTERS),
    figlib.Datum("ESP32-S31, 54 MHz points", "within some 3 dB out to 25 MHz and some 7 dB down "
                 "at 30", "measured", FILTERS),
    figlib.Datum("ESP32-C6, 40 MHz mode", "16 to 21 dB down at +-25 MHz and some 35 dB at +-35 MHz",
                 "measured", FILTERS),
    figlib.Datum("ESP32-C6, 20 MHz mode", "within 7 dB of its level at +-15 MHz out to +-35 MHz",
                 "measured", FILTERS),
    figlib.Datum("ESP32-S3, 40 MHz mode (TX+RX)", "passes +-18 MHz within +-3 dB", "measured",
                 FILTERS),
]


def rx_codes():
    cols, rows = 2, 3
    pw, ph, left, top, pitch_y, gap = 290, 130, 48, 98, 200, 70
    h = top + rows * pitch_y - 14
    svg = Svg(W, h, ALT["filters-rx-codes.svg"], DESC["filters-rx-codes.svg"])
    svg.text(left - 40, 24, "Two-sided bandwidth (MHz) against capacitor code (larger is narrower)",
             TEXT, fill=INK)
    svg.text(left - 40, 44, "Approximate full -3 dB widths from median noise spectra "
             "(rx_bandwidth.h); the other chips in gray.", SMALL, fill=INK2)
    for n, (name, points) in enumerate(RX_CODES):
        x0 = left + (n % cols) * (pw + gap)
        y0 = top + (n // cols) * pitch_y
        sx = Scale(0, 128, x0, x0 + pw)
        sy = Scale(0, 70, y0 + ph, y0)
        for v in range(0, 71, 10):
            svg.line(x0, sy(v), x0 + pw, sy(v), GRID, 1)
            svg.text(x0 - 6, sy(v) + 4, str(v), SMALL, "end", INK2)
        figlib.axis(svg, sx, y0 + ph, 32, grid_to=y0)
        svg.text(x0, y0 - 10, name, TEXT, fill=INK, font_weight="bold")
        for m, (_, other) in enumerate(RX_CODES):
            if m != n:
                d = "M" + " L".join(f"{fmt(sx(c), 2)} {fmt(sy(b), 2)}" for c, b in other)
                svg.path(d, fill="none", stroke=GRAY1, stroke_width=1, stroke_linejoin="round")
        d = "M" + " L".join(f"{fmt(sx(c), 2)} {fmt(sy(b), 2)}" for c, b in points)
        svg.path(d, fill="none", stroke=HUE, stroke_width=2, stroke_linejoin="round")
        for c, b in points:
            svg.raw(f'<circle cx="{fmt(sx(c), 2)}" cy="{fmt(sy(b), 2)}" r="3" fill="{HUE}"/>')
        c, b = points[-1]
        svg.text(sx(c) + 6, sy(b) + 4, f"{b} MHz", SMALL, fill=INK)
    return svg.out()


def attenuation():
    left, right, top, bot = 62, 22, 100, 56
    h = 500
    svg = Svg(W, h, ALT["filters-attenuation.svg"], DESC["filters-attenuation.svg"])
    sx = Scale(4, 36, left, W - right)
    sy = Scale(-45, 2, h - bot, top)
    # Legend row: mark styles.
    y = 26
    svg.line(left, y - 5, left + 28, y - 5, HUE, 2)
    svg.raw(f'<circle cx="{left + 14}" cy="{y - 5}" r="3" fill="{HUE}"/>')
    svg.text(left + 36, y, "measured curve", SMALL)
    x = left + 36 + text_w("measured curve", SMALL) + 24
    svg.rect(x, y - 11, 26, 12, fill=TINT, stroke=HUE, stroke_width=1.5)
    svg.raw(f'<circle cx="{x + 38}" cy="{y - 5}" r="4" fill="{HUE}"/>')
    svg.text(x + 50, y, "measured span or bound", SMALL)
    x += 50 + text_w("measured span or bound", SMALL) + 24
    svg.path(f"M{x + 6} {y - 9}L{x + 13} {y - 1}L{x + 20} {y - 9}", fill="none", stroke=INK2,
             stroke_width=2)
    svg.text(x + 30, y, f"over {FLOOR} dB down", SMALL)
    svg.text(left, 50, "ESP32-S31 lines: fixed gain, 80 MS/s, labeled by low-pass setting in MHz "
             "(AUTO: the PHY's own, dashed).", SMALL, fill=INK2)
    # Grid and axes.
    for v in range(-40, 1, 10):
        svg.line(left, sy(v), W - right, sy(v), GRID, 1)
        svg.text(left - 8, sy(v) + 4, str(v), SMALL, "end", INK2)
    svg.line(left, sy(-45), left, sy(2), AXIS, 1)
    figlib.axis(svg, sx, sy(-45), 5, grid_to=sy(2))
    svg.text((left + W - right) / 2, h - 12, "Distance of the line from the LO (MHz)", TEXT,
             "middle")
    svg.text(left, 76, "Level against the pass band (dB)", TEXT)
    svg.line(left, sy(-FLOOR), W - right, sy(-FLOOR), INK2, 1, stroke_dasharray="3 3")
    svg.text(W - right - 4, sy(-FLOOR) - 6, "measurement floor", SMALL, "end", INK2)
    # Bands (measured spans): light tint, solid outline.
    for kind, name, data in ATTENUATION:
        if kind != "band":
            continue
        for x0, x1, db in data:
            svg.rect(sx(x0), sy(0), sx(x1) - sx(x0), sy(-db) - sy(0), fill=TINT,
                     stroke=HUE, stroke_width=1.5)
    # S31 curves: the numeric settings share one ramp from narrow (light) to wide (dark), in the
    # order of the setting; AUTO is not a step of it, so it is neutral ink and dashed.
    lines = [(k, name, data) for k, name, data in ATTENUATION if k == "line"]
    steps = sorted((setting(name), name) for _, name, _ in lines if setting(name) is not None)
    color = dict(zip((name for _, name in steps), ramp(len(steps))))
    for _, name, data in lines:
        auto = setting(name) is None
        col = INK if auto else color[name]
        pts = [(x, -FLOOR if a is None else -a, a is None) for x, a in data]
        d = "M" + " L".join(f"{fmt(sx(x), 2)} {fmt(sy(v), 2)}" for x, v, _ in pts)
        extra = {"stroke_dasharray": "6 4"} if auto else {}
        svg.path(d, fill="none", stroke=col, stroke_width=2, stroke_linejoin="round", **extra)
        for x, v, past in pts:
            px, py = sx(x), sy(v)
            if past:
                svg.path(f"M{fmt(px - 6, 2)} {fmt(py - 7, 2)}L{fmt(px, 2)} {fmt(py, 2)}"
                         f"L{fmt(px + 6, 2)} {fmt(py - 7, 2)}", fill="none", stroke=col,
                         stroke_width=2)
            else:
                svg.raw(f'<circle cx="{fmt(px, 2)}" cy="{fmt(py, 2)}" r="3" fill="{col}"/>')
        x, v, past = pts[-1]
        short = name.split(", ")[-1].removesuffix(" MHz")
        if past:
            svg.text(sx(x), sy(v) + 18, short, SMALL, "middle", INK, font_weight="bold")
        else:
            svg.text(sx(x) + 7, sy(v) + 4, short, SMALL, "start", INK, font_weight="bold")
    # S31 widest setting: solid points (not joined), one label under them with a leader to each.
    for kind, name, data in ATTENUATION:
        if kind == "range" and name.startswith("ESP32-S31"):
            for x, db in data:
                svg.raw(f'<circle cx="{fmt(sx(x), 2)}" cy="{fmt(sy(-db), 2)}" r="4" '
                        f'fill="{HUE}"/>')
                svg.line(sx(x), sy(-db) + 5, sx(x), sy(-data[-1][1]) + 12, INK2, 1)
            svg.text(sx(data[-1][0]) + 6, sy(-data[-1][1]) + 24, name + " setting", SMALL, "end")
        elif kind == "range":
            for p in data:
                x = sx(p[0])
                if len(p) == 3:
                    y0, y1 = sy(-p[1]), sy(-p[2])
                    svg.rect(x - 4, y0, 8, y1 - y0, fill=HUE)
                    svg.text(x + 12, (y0 + y1) / 2 + 4, name, SMALL)
                else:
                    svg.raw(f'<circle cx="{fmt(x, 2)}" cy="{fmt(sy(-p[1]), 2)}" r="4" '
                            f'fill="{HUE}"/>')
                    svg.text(x - 8, sy(-p[1]) + 4, name, SMALL, "end")
        elif kind == "band":
            x0, x1, db = data[0]
            if name.startswith("ESP32-C6"):
                svg.text(sx(x0) + 8, sy(-db) - 8, name, SMALL)
            else:
                svg.text(sx(x0), sy(2) - 4, name, SMALL)
    return svg.out()


PLOTS = {"filters-rx-codes.svg": rx_codes, "filters-attenuation.svg": attenuation}


def main():
    return figlib.run(HERE, PLOTS, DATA)


if __name__ == "__main__":
    sys.exit(main())
