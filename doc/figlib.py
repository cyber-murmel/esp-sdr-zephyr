# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared pieces of the figure scripts (doc/radio/tuning.py and later ones).

Stdlib only, deterministic output (fixed decimals, no locale, no timestamps). A figure script
imports it with
    sys.path.insert(0, str(Path(__file__).resolve().parents[1])); import figlib
and has this shape: data tables at the top (CAPTION, ALT strings, DATA of figlib.Datum), one
function per SVG that returns the SVG text, a PLOTS dict {file name: function}, and
    main(): return figlib.run(HERE, PLOTS, DATA)
Each SVG carries its own light surface (it is shown on light and dark pages alike), no hover
layer, <title> and <desc> (the alt text source).

API (all coordinates are viewBox pixels; sizes: TEXT 14, SMALL 13, none smaller):
  Theme:   SURFACE, INK (text), INK2 (muted text), GRID, AXIS, HUE (the one series hue), GRAY1,
           GRAY2 (neutral allocation bars), GRAY_COL (very light columns), FONT, TEXT, SMALL.
  fmt(v, d=1)            fixed decimals, trailing zeros trimmed: fmt(2.50) == "2.5", no "-0".
  numbers(text)          the numbers in a text, in order, as floats: "2140 to 2716" -> [2140.0, 2716.0];
           a leading minus (hyphen or U+2212) is a sign: "-3 dB" -> [-3.0].
  Scale(d0, d1, p0, p1, log=False)   call it with a value, get a pixel; .ticks(step) lists ticks
           (linear: step is a number; log: step is a list of decade multipliers such as [1, 2, 5]).
  Svg(w, h, title, desc) builder: .rect .line .path .text .raw(str), .out() returns the text;
           text widths: text_w(s, size) estimates a width for collision tests.
  Evidence classes by mark style (value, class, drawn by):
           measured = solid bar            -> measured(svg, x0, x1, yc, h=14)
           stated or derived = hatched outline (open_right=True leaves the soft end open)
                                           -> stated(svg, x0, x1, yc, h=14, open_right=False)
           "at least" = solid bar + open chevron end -> at_least(svg, x0, x1, yc, h=14)
           not measured = muted text, no mark -> not_measured(svg, x, yc, text="not measured")
           reference range (not data) = neutral gray outline -> outline(svg, x0, x1, yc, h=14)
  legend(svg, x, y, items)   items: [("measured"|"stated"|"atleast"|"none", "label"), ...], one row;
           "none" is the label itself in muted italic, without a swatch.
  axis(svg, scale, y, step, fmt_=None, grid_to=None)  baseline + ticks + tick labels with the fixed
           decimals of the step (fmt_ overrides; log axes use fmt) (+ faint
           gridlines up to grid_to); axis_break(svg, x0, x1, y)  the // marks between panels.
  stagger_flags(items, lanes, bounds=None)  items [(cx, text)] left to right -> [(cx, text, lane, side)], flag
           labels on leaders, side "l"/"r" of the leader, lanes chosen so that no label overlaps
           another or is crossed by a leader; raises ValueError if lanes run out.
  Datum(key, text, grade, source)   one datum: value text, grade (measured, stated, atleast,
           none) and the source file relative to the repository; text must occur in the file.
  check_sources(data) -> list of failure messages (empty when all data are found in their files;
           white space is ignored when the plain text is not found; a source under modules/ that no
           checkout holds is skipped, so CI without the west modules still passes).
  run(here, plots, data=())  the main helper: no argument writes the SVGs next to the script;
           --check exits 1 when a committed SVG differs or a datum is not in its source.
"""

import sys
from collections import namedtuple
from pathlib import Path
from xml.sax.saxutils import escape

REPO = Path(__file__).resolve().parents[1]

SURFACE = "#ffffff"
INK = "#1f2328"
INK2 = "#57606a"
GRID = "#e4e7eb"
AXIS = "#8c959f"
HUE = "#2a6fb0"
GRAY1 = "#b9bec6"
GRAY2 = "#9aa1ab"
GRAY_COL = "#f1f3f5"
FONT = "Helvetica, Arial, sans-serif"
TEXT = 14
SMALL = 13

GRADES = ("measured", "stated", "atleast", "none")
Datum = namedtuple("Datum", "key text grade source")


def fmt(v, d=1):
    s = f"{v:.{d}f}"
    if "." in s:
        s = s.rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


def numbers(text):
    """All numbers of a text, in order, as floats. A minus (hyphen or U+2212) directly before a
    number is its sign unless a word character or digit precedes it: "-3 dB" is -3, "2700-2900"
    is 2700 and 2900."""
    import re
    return [float(m.replace("\u2212", "-")) for m in
            re.findall(r"(?:(?<![\w.])[-\u2212])?\d+(?:\.\d+)?", text)]


def text_w(s, size=TEXT):
    """Estimated advance width of a sans-serif string (0.6 em per glyph, slightly generous)."""
    return 0.6 * size * len(s)


class Scale:
    def __init__(self, d0, d1, p0, p1, log=False):
        import math
        self.d0, self.d1, self.p0, self.p1, self.log = d0, d1, p0, p1, log
        self._f = math.log10 if log else (lambda v: v)

    def __call__(self, v):
        a, b = self._f(self.d0), self._f(self.d1)
        return self.p0 + (self._f(v) - a) / (b - a) * (self.p1 - self.p0)

    def ticks(self, step):
        """Linear: multiples of step inside the domain. Log: step is the list of decade
        multipliers: ticks([1, 2, 5]) gives 100, 200, 500, 1000 ... inside the domain."""
        if self.log:
            import math
            k0, k1 = math.floor(math.log10(self.d0)), math.ceil(math.log10(self.d1))
            return sorted(m * 10 ** k if k >= 0 else m / 10 ** -k
                          for k in range(k0, k1 + 1) for m in step
                          if self.d0 <= (m * 10 ** k if k >= 0 else m / 10 ** -k) <= self.d1)
        out, v =[], (self.d0 // step + 1) * step if self.d0 % step else self.d0
        while v <= self.d1 + 1e-9:
            out.append(v)
            v += step
        return out


class Svg:
    def __init__(self, w, h, title, desc):
        self.w, self.h = w, h
        self.title, self.desc = title, desc
        self.body = []

    @staticmethod
    def _attrs(kw):
        return "".join(f' {k.rstrip("_").replace("_", "-")}="{v}"' for k, v in kw.items())

    def raw(self, s):
        self.body.append(s)

    def rect(self, x, y, w, h, **kw):
        self.raw(f'<rect x="{fmt(x, 2)}" y="{fmt(y, 2)}" width="{fmt(w, 2)}" height="{fmt(h, 2)}"'
                 f'{self._attrs(kw)}/>')

    def line(self, x0, y0, x1, y1, stroke=AXIS, sw=1, **kw):
        self.raw(f'<line x1="{fmt(x0, 2)}" y1="{fmt(y0, 2)}" x2="{fmt(x1, 2)}" y2="{fmt(y1, 2)}" '
                 f'stroke="{stroke}" stroke-width="{fmt(sw, 2)}"{self._attrs(kw)}/>')

    def path(self, d, **kw):
        self.raw(f'<path d="{d}"{self._attrs(kw)}/>')

    def text(self, x, y, s, size=TEXT, anchor="start", fill=INK, **kw):
        self.raw(f'<text x="{fmt(x, 2)}" y="{fmt(y, 2)}" font-size="{size}" '
                 f'text-anchor="{anchor}" fill="{fill}"{self._attrs(kw)}>{escape(s)}</text>')

    def out(self):
        head = (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {self.w} {self.h}" '
                f'width="{self.w}" height="{self.h}" role="img" font-family="{FONT}">\n'
                f'<title>{escape(self.title)}</title>\n<desc>{escape(self.desc)}</desc>\n'
                f'<defs><pattern id="hatch" width="5" height="5" patternUnits="userSpaceOnUse" '
                f'patternTransform="rotate(45)"><line x1="0" y1="0" x2="0" y2="5" '
                f'stroke="{HUE}" stroke-width="1.2"/></pattern></defs>\n'
                f'<rect width="{self.w}" height="{self.h}" fill="{SURFACE}"/>\n')
        return head + "\n".join(self.body) + "\n</svg>\n"


# Evidence marks.

def measured(svg, x0, x1, yc, h=14):
    svg.rect(x0, yc - h / 2, x1 - x0, h, fill=HUE)


def stated(svg, x0, x1, yc, h=14, open_right=False):
    y0, y1 = yc - h / 2, yc + h / 2
    svg.rect(x0, y0, x1 - x0, h, fill="url(#hatch)")
    if open_right:
        svg.path(f"M{fmt(x1, 2)} {fmt(y0, 2)}H{fmt(x0, 2)}V{fmt(y1, 2)}H{fmt(x1, 2)}",
                 fill="none", stroke=HUE, stroke_width=1.5)
    else:
        svg.rect(x0, y0, x1 - x0, h, fill="none", stroke=HUE, stroke_width=1.5)


def at_least(svg, x0, x1, yc, h=14):
    """Solid bar to x1, then an open chevron pointing right (the true end lies beyond)."""
    measured(svg, x0, x1, yc, h)
    k = h / 2
    svg.path(f"M{fmt(x1 + 2, 2)} {fmt(yc - k, 2)}L{fmt(x1 + 2 + k, 2)} {fmt(yc, 2)}"
             f"L{fmt(x1 + 2, 2)} {fmt(yc + k, 2)}", fill="none", stroke=HUE, stroke_width=2)


def outline(svg, x0, x1, yc, h=14):
    """Neutral gray outline, no hatch, no hue: a reference range that is not data."""
    svg.rect(x0, yc - h / 2, x1 - x0, h, fill="none", stroke=INK2, stroke_width=1.5)


def not_measured(svg, x, yc, text="not measured"):
    svg.text(x, yc + 4.5, text, SMALL, fill=INK2, font_style="italic")


def legend(svg, x, y, items, h=12):
    """One row of swatch + label at baseline y."""
    for kind, label in items:
        yc = y - 5
        if kind == "measured":
            measured(svg, x, x + 26, yc, h)
            w = 26
        elif kind == "stated":
            stated(svg, x, x + 26, yc, h)
            w = 26
        elif kind == "atleast":
            at_least(svg, x, x + 20, yc, h)
            w = 32
        else:  # no mark: the label itself in the muted italic of the figure
            svg.text(x, y, label, SMALL, fill=INK2, font_style="italic")
            x += text_w(label, SMALL) + 22
            continue
        svg.text(x + w + 7, y, label, SMALL)
        x += w + 7 + text_w(label, SMALL) + 22


def axis(svg, scale, y, step, fmt_=None, grid_to=None):
    if fmt_ is None:  # fixed decimals of the step (0.5 gives 1.0, 1.5), not trimmed
        d = 0 if isinstance(step, (list, tuple)) else len(fmt(step, 6).partition(".")[2])
        fmt_ = fmt if isinstance(step, (list, tuple)) else (lambda v: f"{v:.{d}f}")
    svg.line(scale.p0, y, scale.p1, y, AXIS, 1)
    for v in scale.ticks(step):
        x = scale(v)
        if grid_to is not None:
            svg.line(x, grid_to, x, y, GRID, 1)
        svg.line(x, y, x, y + 5, AXIS, 1)
        svg.text(x, y + 20, fmt_(v), SMALL, "middle", INK2)


def axis_break(svg, x0, x1, y):
    for x in (x0, x1):
        svg.line(x - 3, y + 5, x + 3, y - 5, INK2, 1.5)


def stagger_flags(items, lanes=4, size=SMALL, gap=8, bounds=None):
    """Flag labels hanging from leader lines at cx. Items [(cx, text)] left to right. Returns
    [(cx, text, lane, side)]: lane 0 is nearest the bars, side "l" puts the text left of its
    leader (anchor end at cx - 4), "r" right of it (anchor start at cx + 4). Searches for the
    fewest lanes such that no label overlaps another in its lane and no leader crosses a label;
    raises ValueError if `lanes` are not enough. bounds=(x0, x1) keeps every label inside."""
    def box(cx, s, side):
        w = text_w(s, size) + 4
        return (cx - w, cx) if side == "l" else (cx, cx + w)

    def fits(cx, s, lane, side, placed):
        b = box(cx, s, side)
        if bounds and (b[0] < bounds[0] or b[1] > bounds[1]):
            return False
        for pcx, ps, pl, pside in placed:
            pb = box(pcx, ps, pside)
            if pl == lane and not (b[1] + gap <= pb[0] or pb[1] + gap <= b[0]):
                return False
            if pl > lane and b[0] - 3 <= pcx <= b[1] + 3:
                return False
            if pl < lane and pb[0] - 3 <= cx <= pb[1] + 3:
                return False
        return True

    def solve(i, limit, placed):
        if i == len(items):
            return placed
        cx, s = items[i]
        for lane in range(limit):
            for side in ("l", "r"):
                if fits(cx, s, lane, side, placed):
                    got = solve(i + 1, limit, placed + [(cx, s, lane, side)])
                    if got:
                        return got
        return None

    for limit in range(1, lanes + 1):
        got = solve(0, limit, [])
        if got:
            return got
    raise ValueError("flag labels do not fit in %d lanes" % lanes)


# Sources.

def _source_text(source):
    """Text of a datum's source file, or None for a file of an external checkout that is not
    there: a source under modules/ (a west module beside or above the repository) is looked up in
    the repository and in each of its parents, and is not an error when no checkout has it."""
    path = REPO / source
    if not path.is_file() and source.startswith("modules/"):
        path = next((p / source for p in REPO.parents if (p / source).is_file()), path)
        if not path.is_file():
            return None
    return path.read_text(encoding="utf-8") if path.is_file() else ""


def check_sources(data):
    """Failure messages. A datum text is found when it occurs in its file verbatim or, failing
    that, with all white space removed from both (a text broken over lines)."""
    failures = []
    for d in data:
        if d.grade not in GRADES:
            failures.append(f"{d.key}: unknown grade {d.grade}")
            continue
        text = _source_text(d.source)
        if text is None:
            continue
        if not text and not (REPO / d.source).is_file():
            failures.append(f"{d.key}: source {d.source} not found")
        elif d.text not in text and "".join(d.text.split()) not in "".join(text.split()):
            failures.append(f"{d.key}: {d.text!r} not found in {d.source}")
    return failures


def run(here, plots, data=()):
    check = "--check" in sys.argv[1:]
    problems = check_sources(data)
    stale = []
    for name, render in plots.items():
        path = Path(here) / name
        svg = render()
        if not path.exists() or path.read_text(encoding="utf-8") != svg:
            stale.append(name)
            if not check and not problems:
                path.write_text(svg, encoding="utf-8")
    if problems:
        sys.exit("figure data not in its source:\n  " + "\n  ".join(problems))
    if check and stale:
        sys.exit("out of date, run doc/figures.py: " + ", ".join(stale))
    return 0
