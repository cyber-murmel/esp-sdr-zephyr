# SPDX-License-Identifier: GPL-3.0-or-later
"""Figures of the documentation: every SVG is used (or pending), every image has alt text, and
the generated figures carry <title> and <desc> (doc/figures.py, doc/figlib.py)."""

import re
import subprocess
import sys

from conftest import REPO, doc_sources, is_fragment, load, page_of

# SVGs generated but not yet embedded. An entry leaves the list when the SVG is embedded.
PENDING = {
    "doc/radio/tuning-range.svg",  # leaves the list when doc/radio/tuning.md embeds it
    "doc/samples/rates-best.svg",  # leaves the list when doc/samples/rates.md embeds it
}

SKIP_DIRS = ("logo", "_build", "_doxygen", "_extra")

MD_IMAGE = re.compile(r"!\[([^\]]*)\]\(([^)\s]+)")
RST_IMAGE = re.compile(
    r"^\.\. (?:image|figure)::[ \t]*(\S+)[^\n]*\n((?:[ \t]+:[^\n]*\n|[ \t]*\n)*)", re.M)
RST_ALT = re.compile(r"^[ \t]+:alt:[ \t]*(\S.*)$", re.M)

# Scripts exempt from the <title>/<desc> test (none: filters.py now uses figlib).
LEGACY = set()


def doc_svgs():
    for path in sorted((REPO / "doc").rglob("*.svg")):
        rel = path.relative_to(REPO / "doc").parts
        if not rel[0].startswith(SKIP_DIRS):
            yield path


def references():
    """(source file, alt text, resolved target path) of every image reference."""
    for src in doc_sources():
        text = src.read_text(encoding="utf-8")
        base = page_of(src).parent if is_fragment(src) else src.parent  # a fragment is included
        for m in MD_IMAGE.finditer(text):
            yield src, m.group(1).strip(), (base / m.group(2)).resolve()
        for m in RST_IMAGE.finditer(text):
            alt = RST_ALT.search(m.group(2))
            yield src, alt.group(1).strip() if alt else "", (base / m.group(1)).resolve()


def figure_scripts():
    return load("doc/figures.py").SCRIPTS


def test_every_svg_is_referenced_or_pending():
    used = {target for _, _, target in references()}
    unused = [p.relative_to(REPO).as_posix() for p in doc_svgs()
              if p.resolve() not in used and p.relative_to(REPO).as_posix() not in PENDING]
    assert not unused, f"not referenced by any page (embed it or add it to PENDING): {unused}"


def test_pending_entries_exist_and_are_unused():
    used = {target for _, _, target in references()}
    for rel in PENDING:
        assert (REPO / rel).is_file(), f"{rel} in PENDING does not exist"
        assert (REPO / rel).resolve() not in used, f"{rel} is embedded: remove it from PENDING"


def test_images_have_alt_text():
    empty = [f"{src.relative_to(REPO)}: {target.name}" for src, alt, target in references()
             if not alt]
    assert not empty, f"image without alt text: {empty}"


def test_figure_scripts_exist():
    for rel in figure_scripts():
        assert (REPO / rel).is_file(), rel


def written_svgs(rel):
    """(file name, SVG text) of every SVG a figure script writes: its PLOTS functions, or for a
    script without PLOTS, the SVG files next to it that its text names."""
    mod = load(rel)
    if hasattr(mod, "PLOTS"):
        return [(name, render()) for name, render in mod.PLOTS.items()]
    path = REPO / rel
    names = sorted(set(re.findall(r"[\w-]+\.svg", path.read_text(encoding="utf-8"))))
    return [(n, (path.parent / n).read_text(encoding="utf-8")) for n in names
            if (path.parent / n).is_file()]


def test_generated_svgs_have_title_and_desc():
    for rel in figure_scripts():
        if rel in LEGACY:
            continue
        svgs = written_svgs(rel)
        assert svgs, f"{rel}: no SVG found"
        for name, svg in svgs:
            assert re.search(r"<title>[^<]+</title>", svg), f"{rel}: {name}"
            assert re.search(r"<desc>[^<]+</desc>", svg), f"{rel}: {name}"
            assert chr(0x2014) not in svg, f"{rel}: {name}"


def test_figures_are_up_to_date():
    res = subprocess.run([sys.executable, str(REPO / "doc/figures.py"), "--check"],
                         capture_output=True, text=True)
    assert res.returncode == 0, res.stdout + res.stderr


def test_check_sources_names_the_datum():
    figlib = load("doc/figlib.py")
    bad = figlib.Datum("x", "no such text", "measured", "doc/radio/tuning.md")
    good = figlib.Datum("y", "1817 to 2793 MHz", "measured", "doc/radio/tuning.md")
    msgs = figlib.check_sources([bad, good])
    assert len(msgs) == 1 and msgs[0].startswith("x:")


def test_log_scale_ticks():
    figlib = load("doc/figlib.py")
    s = figlib.Scale(100, 1e5, 0, 1, log=True)
    assert s.ticks([1]) == [100, 1000, 10000, 100000]
    assert s.ticks([1, 2, 5])[:4] == [100, 200, 500, 1000]


def test_numbers_keep_the_sign():
    figlib = load("doc/figlib.py")
    assert figlib.numbers("-3 dB") == [-3.0]
    assert figlib.numbers("\u22123.5 dB at +-25 MHz") == [-3.5, -25.0]
    assert figlib.numbers("2700-2900 MHz, ESP32-S3") == [2700.0, 2900.0, 32.0, 3.0]
    assert figlib.numbers("2140 to 2716") == [2140.0, 2716.0]


def test_axis_labels_have_fixed_decimals():
    figlib = load("doc/figlib.py")
    svg = figlib.Svg(100, 40, "t", "d")
    figlib.axis(svg, figlib.Scale(0, 2, 0, 100), 20, 0.5)
    labels = re.findall(r">([\d.]+)</text>", svg.out())
    assert labels == ["0.0", "0.5", "1.0", "1.5", "2.0"]
