#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render the tuning range figure doc/radio/tuning-range.svg.

The quantity: the range of the LO on air per chip, the "LO on air" column of the table in
doc/radio/tuning.md ("Tuning range"), as bars on two panels of equal scale (1700 to 3000 and 4700
to 6000 MHz) with an axis break between them. Above them a locator strip shows the API range
(esp_sdr_set_freq()) and where the two panels sit in it; below the axis an allocation strip shows
bands of other services. The band list BANDS is provisional: add, drop or relabel a band by
editing one line. Evidence class is the mark style: solid = measured, hatched outline = stated,
chevron end = "at least", muted text = not measured (see doc/figlib.py).

Run: python3 doc/radio/tuning.py writes the SVG next to this file.
--check: exit 1 if the committed SVG differs or a datum is not in its source file.
--bands-table: print BANDS as a Markdown table (label, MHz, region, source).
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import figlib  # noqa: E402
from figlib import INK2, GRAY1, GRAY2, GRAY_COL, AXIS, SMALL, TEXT  # noqa: E402

HERE = Path(__file__).resolve().parent

CAPTION = ("Every chip with a measured or stated range covers the 2.4 GHz band, only the ESP32-C5 "
           "reaches 5 GHz, and only the ESP32-S3 and ESP32-C6 reach down to about 1.8 GHz.")
ALT = ("Bar chart of the LO range on air per chip in MHz, on two panels, 1700 to 3000 and 4700 to "
       "6000 MHz. ESP32-S3 1817 to 2793, ESP32-C6 1774 to at least 2856, ESP32-C5 2140 to 2716 and "
       "4734 to 5900, ESP32-S31 2200 to about 2900 (stated), ESP32 not measured. Bands of other "
       "services are marked below; the API accepts 100 to 6000 MHz.")

TUNING = "doc/radio/tuning.md"
HEADER = "include/esp_sdr/esp_sdr.h"

# Chip data: key, exact text of the source, grade, source file. The numbers are parsed from the
# text, so the plot cannot drift from the source.
DATA = [
    figlib.Datum("ESP32-S3", "1817 to 2793 MHz", "measured", TUNING),
    figlib.Datum("ESP32-C6", "1774 to at least 2856 MHz", "atleast", TUNING),
    figlib.Datum("ESP32-C5", "2140 to 2716 and 4734 to 5900 MHz", "measured", TUNING),
    figlib.Datum("ESP32-S31", "2200 to some 2900 MHz", "stated", TUNING),
    figlib.Datum("ESP32", "| not measured | through the divider", "none", TUNING),
    figlib.Datum("API min", "ESP_SDR_FREQ_MIN_MHZ 100U", "stated", HEADER),
    figlib.Datum("API max", "ESP_SDR_FREQ_MAX_MHZ 6000U", "stated", HEADER),
]
D = {d.key: d for d in DATA}

# Allocation bands: label, row (1 or 2), segments (MHz), label side for row 2 ("l" or "r"),
# region, source. Provisional: the user confirms the list.
LTE = "3GPP TS 36.101 Table 5.5-1"
ITU = "ITU Radio Regulations Article 5"
BANDS = [
    ("LTE B3 DL", 1, [(1805, 1880)], "", "Europe, Asia, parts of the Americas", LTE),
    ("DECT", 1, [(1880, 1900)], "", "Europe", "ETSI EN 300 175"),
    ("LTE B1 DL", 1, [(2110, 2170)], "", "Europe, Asia", LTE),
    ("LTE B40", 1, [(2300, 2400)], "", "Asia, Europe", LTE),
    ("2.4 GHz ISM", 1, [(2400, 2483.5)], "", "worldwide", "47 CFR 15.247; ETSI EN 300 328"),
    ("LTE B41/B7", 1, [(2496, 2690)], "", "B41: US, Asia; B7: Europe", LTE),
    ("S-band radar", 1, [(2700, 2900)], "", "worldwide",
     ITU + " (aeronautical radionavigation 2700-2900 MHz)"),
    ("5 GHz Wi-Fi", 1, [(5150, 5350), (5470, 5725)], "", "US, Europe",
     "47 CFR 15.407; ETSI EN 301 893"),
    ("5.8 GHz ISM", 1, [(5725, 5875)], "", "worldwide", "ITU Radio Regulations No. 5.150"),
    ("Amateur 13 cm", 2, [(2300, 2450)], "r", "varies by region", ITU + "; 47 CFR 97.301"),
    ("Amateur 6 cm", 2, [(5650, 5850)], "l", "varies by region", ITU + "; 47 CFR 97.301"),
]

W, H = 900, 416
LEFT = 8
PANELS = [(1700, 3000, 140, 455), (4700, 6000, 565, 880)]  # MHz from, to, px from, to; 110 px gap
TOP, ROW, AXIS_Y = 80, 34, 252
GRAY_COL2 = "#e1e5ea"  # the column the caption hinges on, one shade darker
HIGHLIGHT = {"2.4 GHz ISM"}
CHIPS = [d.key for d in DATA if d.key.startswith("ESP32")]  # the rows, in DATA order


def panel_x(mhz):
    for lo, hi, p0, p1 in PANELS:
        if lo <= mhz <= hi:
            return figlib.Scale(lo, hi, p0, p1)(mhz)
    raise ValueError(f"{mhz} MHz is in no panel")


def nums(key):
    return figlib.numbers(D[key].text.replace("ESP_SDR_FREQ_MIN_MHZ", "")
                          .replace("ESP_SDR_FREQ_MAX_MHZ", ""))


def edge_labels(svg, s, ends, yc):
    svg.text(s(ends[0]) - 4, yc + 4.5, figlib.fmt(ends[0], 0), SMALL, "end")
    svg.text(s(ends[1]) + 4, yc + 4.5, figlib.fmt(ends[1], 0), SMALL)


def figure():
    svg = figlib.Svg(W, H, "Tuning range per chip", ALT)
    scales = [figlib.Scale(lo, hi, p0, p1) for lo, hi, p0, p1 in PANELS]
    rows_y = [TOP + ROW * i + ROW / 2 for i in range(len(CHIPS))]
    # Locator strip.
    amin, amax = nums("API min")[0], nums("API max")[0]
    loc = figlib.Scale(0, 6000, 140, 880)
    svg.text(loc(amin) - 8, 20, figlib.fmt(amin, 0), SMALL, "start", INK2)
    svg.text(loc(amin) + 40, 20, "accepted by esp_sdr_set_freq()", SMALL, "start", INK2)
    svg.text(loc(amax), 20, figlib.fmt(amax, 0) + " MHz", SMALL, "end", INK2)
    svg.text(LEFT, 36, "API range", TEXT)
    figlib.outline(svg, loc(amin), loc(amax), 32, 12)
    svg.text(LEFT, 58, "Panels below", SMALL, fill=INK2)
    for (lo, hi, p0, p1), s in zip(PANELS, scales):
        a, b = loc(lo), loc(hi)
        svg.rect(a, 48, b - a, 6, fill=INK2)
        svg.path(f"M{figlib.fmt(a, 2)} 54L{p0} {TOP - 6}H{p1}L{figlib.fmt(b, 2)} 54Z",
                 fill=GRAY_COL)
    # Allocation columns behind the chip rows, then grid and axes.
    for label, row, segs, side, region, src in BANDS:
        if row == 1:
            for lo, hi in segs:
                svg.rect(panel_x(lo) + 1, TOP, max(panel_x(hi) - panel_x(lo) - 2, 1), AXIS_Y - TOP,
                         fill=GRAY_COL2 if label in HIGHLIGHT else GRAY_COL)
    for s in scales:
        figlib.axis(svg, s, AXIS_Y, 200, grid_to=TOP)
    figlib.axis_break(svg, PANELS[0][3], PANELS[1][2], AXIS_Y)
    svg.text(LEFT, AXIS_Y + 20, "MHz", SMALL, fill=INK2)
    # Chip rows.
    for chip, yc in zip(CHIPS, rows_y):
        svg.text(LEFT, yc + 5, chip, TEXT)
    for chip, yc in zip(CHIPS, rows_y):
        grade = D[chip].grade
        if grade == "none":
            figlib.not_measured(svg, panel_x(1800), yc)
            continue
        n = nums(chip)
        for lo, hi in zip(n[0::2], n[1::2]):
            s = next(sc for sc, (a, b, _, _) in zip(scales, PANELS) if a <= lo <= b)
            x0, x1 = s(lo), s(hi)
            if grade == "measured":
                figlib.measured(svg, x0, x1, yc)
            elif grade == "stated":
                figlib.stated(svg, x0, x1, yc, open_right=True)
            else:
                figlib.at_least(svg, x0, x1, yc)
            svg.text(x0 - 4, yc + 4.5, figlib.fmt(lo, 0), SMALL, "end")
            svg.text(x1 + {"measured": 4, "stated": 4, "atleast": 18}[grade], yc + 4.5,
                     ("about " if grade == "stated" else "") + figlib.fmt(hi, 0), SMALL)
    # Allocation strip: row 2 above row 1, row 1 labeled by flags below.
    y2, y1 = AXIS_Y + 34, AXIS_Y + 50
    for label, row, segs, side, region, src in BANDS:
        y = y1 if row == 1 else y2
        for lo, hi in segs:
            svg.rect(panel_x(lo) + 1, y - 6, max(panel_x(hi) - panel_x(lo) - 2, 1), 12,
                     fill=GRAY1 if row == 1 else GRAY2)
        if len(segs) > 1:
            svg.line(panel_x(segs[0][1]), y, panel_x(segs[-1][0]), y, GRAY1, 2)
        if row == 2:
            if side == "r":
                svg.text(panel_x(segs[-1][1]) + 6, y + 4.5, label, SMALL)
            else:
                svg.text(panel_x(segs[0][0]) - 6, y + 4.5, label, SMALL, "end")
    svg.text(LEFT, y2 + 4.5, "Other services", SMALL, fill=INK2)
    flags = sorted((panel_x((segs[0][0] + segs[-1][1]) / 2), label)
                   for label, row, segs, side, region, src in BANDS if row == 1)
    lane0 = y1 + 24
    for cx, label, lane, side in figlib.stagger_flags(flags, lanes=4, bounds=(LEFT, W - 4)):
        ly = lane0 + 17 * lane
        svg.line(cx, y1 + 6, cx, ly + 3, AXIS, 1)
        svg.text(cx - 4 if side == "l" else cx + 4, ly, label, SMALL,
                 "end" if side == "l" else "start")
    figlib.legend(svg, LEFT, H - 14, [("measured", "measured"), ("stated", "stated"),
                                      ("atleast", "at least"), ("none", "not measured")])
    return svg.out()


PLOTS = {"tuning-range.svg": figure}


def bands_table():
    rows = ["| Band | MHz | Region | Source |", "|---|---|---|---|"]
    for label, row, segs, side, region, src in BANDS:
        mhz = " and ".join(f"{figlib.fmt(lo)} to {figlib.fmt(hi)}" for lo, hi in segs)
        rows.append(f"| {label} | {mhz} | {region} | {src} |")
    return "\n".join(rows)


def main():
    if "--bands-table" in sys.argv[1:]:
        print(bands_table())
        return 0
    return figlib.run(HERE, PLOTS, DATA)


if __name__ == "__main__":
    sys.exit(main())
