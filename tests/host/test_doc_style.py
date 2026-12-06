# SPDX-License-Identifier: GPL-3.0-or-later
"""The documentation's style rules that a machine can check (doc/dev/writing.md): one function per
rule, each returning [(path, line, message)] for one file.

R1 opener, R2 addresses, R3 dates, R5 sentences, R6 blocks, R8 further reading, R10 collapsed
blocks, and the em dash (U+2014) anywhere. The rules look at a page's kind (conftest.page_kind) and
at the zone of a line (conftest.classify): main text, collapsed block, table, heading, code or skip.

Ratchet: doc_style_known.json holds {rule: {path: count}}, the hits of each file when it was
recorded. A rule passes while no file has more hits than recorded, fails when one does (or an
unrecorded file has hits) and warns when a count shrank or an entry is stale. DOC_STYLE_RECORD=1
rewrites the file. The em dash has no ratchet.

Run as a script for the stage report: python3 tests/host/test_doc_style.py prints the hits and
pages per rule; --page PATH lists every hit of one page and its fragments.

Marker: end a Markdown line with `<!-- hex-ok -->` (RST: a comment line `.. hex-ok` before the
paragraph) when it names a hex count or protocol constant that is not an address (R2 skips it).
Excluded from every rule: apps/vrt_49_2/, doc/apps/vrt_49_2/ and the generated register pages."""

import json
import os
import posixpath
import re
import sys
import warnings
from collections import Counter
from pathlib import Path

import pytest

from conftest import (MAIN_PATH_KINDS, MD_INCLUDE, REPO, classify, doc_sources, is_fragment, page_kind, page_of,
                      placeholder_target, rendered, rst_heading_map)

KNOWN_FILE = Path(__file__).with_name("doc_style_known.json")
EXCLUDED_PREFIXES = ("apps/vrt_49_2/", "doc/apps/vrt_49_2/")
EM_DASH = chr(0x2014)

MAX_OPENER = 60
MAX_SENTENCE = 30
MAX_PARENS = 1
MAX_CODE_SPANS = 3
MAX_PARAGRAPH = 90
MAX_ITEM = 60
MAX_CELL = 100
MAX_LINKS = 6
MAX_CLAUSE = 12
LABELS = ["Use it", "Go deeper", "Evidence", "Look up"]
FR_KINDS = ("concept", "chip", "howto", "matrix")
PROSE_ZONES = ("main", "table", "heading", "collapsed")

COMMENT = re.compile(r"<!--.*?-->")
CODE_SPAN = re.compile(r"(`+)(?!`)(.*?)(?<!`)\1(?!`)")
HEX_LITERAL = re.compile(r"(?<![\w])0x[0-9A-Fa-f]{4,}(?![\w])")
HASH = re.compile(r"(?<![\w-])[0-9a-f]{7,12}(?![\w-])")
COMMIT = re.compile(r"\bcommit\s+([0-9a-f]{7,12})(?![\w-])")
SERIAL = re.compile(r"(?<![\w])[0-9A-F]{12}(?![\w])")
MAC = re.compile(r"(?<![\w:])[0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5}(?![\w:])")
MAC_PLACEHOLDER = "aa:bb:cc:dd:ee:ff"
BLOCK_REG = re.compile(r"(?<![\w])0x[0-9A-Fa-f]{1,3}:\d+(?:\[\d+(?::\d+)?\])?")
BIT_FIELD = re.compile(r"(?<![\w.\]])[A-Za-z_][A-Za-z0-9_]*\[(?:\d+:\d+|(?:[0-5]?\d)(?!\d))\]")
BIT_RANGE = re.compile(r"(?<![\w:])(?:[Bb]its? \d{1,2}:\d{1,2}|[A-Z][A-Z0-9]{0,3} \d{1,2}:\d{1,2})(?![\w:])")
BITS_CELL = re.compile(r"(?<=\|)\s*\d{1,2}:\d{1,2}\s*(?=\|)")
ANALOG_BLOCK = re.compile(r"\b(?:analog )?block 0x[0-9A-Fa-f]{1,3}\b(?!:\d)", re.I)
ISO_DATE = re.compile(r"(?<![\w-])20\d\d-(?:0[1-9]|1[0-2])-(?:0[1-9]|[12]\d|3[01])(?![\w-])")
BULLET = re.compile(r"^\s*(?:[-*+]|\d+[.)]|#\.)\s+(.*)$")
ABBREV = re.compile(r"\b(e\.g|i\.e|vs|etc|cf|approx|incl|resp|Fig|No)\.", re.I)
SENTENCE_END = re.compile(r"(?<=[.!?])\s+(?=[A-Z\x01\"'(\[])")
ROLE_TEXT = ("ref", "doc", "term", "numref", "download")
MD_LINK = re.compile(r"\[((?:[^\[\]]|\[[^\]]*\])*)\]\((?:[^()]|\([^()]*\))*\)")
MD_IMAGE = re.compile(r"!\[[^\]]*\]\((?:[^()]|\([^()]*\))*\)")
MD_LINK_TARGET = re.compile(r"\]\(([^)\s]*)")
RST_LINK_TARGET = re.compile(r"`[^`<]*?\s*<([^>]*)>`_{1,2}")
RST_ROLE_LINK = re.compile(r":(?:doc|ref):`[^`]*`")
URL = re.compile(r"https?://[^\s)>\]]+")
EMPHASIS = re.compile(r"(\*{1,2}|_{1,2})(?=\S)([^*_]*?\S)\1")
MD_HEADING_RE = re.compile(r"^\s{0,3}#{1,6}\s")


# ---- helpers ----------------------------------------------------------------------------------

def rel_of(path):
    return path.relative_to(REPO).as_posix()


def kind_of(path):
    """The page kind; "other" for a file without one (test_every_source_has_a_kind reports it)."""
    try:
        return page_kind(path)
    except LookupError:
        return "other"


def excluded(path):
    if rel_of(path).startswith(EXCLUDED_PREFIXES):
        return True
    return kind_of(path) == "generated"


def no_targets(raw):
    """A line without link targets and URLs (an anchor may carry a register's address)."""
    raw = re.sub(r"\]\((?:[^()]|\([^()]*\))*\)", "]", raw)
    raw = re.sub(r"\]\[[^\]]*\]|(?<=\w)\s*<[^>\s]*>(?=`_)", "]", raw)
    return URL.sub("", raw)


def uncomment(raw):
    """A line without its HTML comments."""
    return COMMENT.sub("", raw).split("<!--", 1)[0]


def clean(text, keep_code=False):
    """Rendered prose of a paragraph: a code span becomes one word (its content with keep_code),
    link text stays, link targets, images and URLs go."""
    codes = []

    def stash(m):
        codes.append(m.group(2).strip())
        return "\x01%d\x01" % (len(codes) - 1)

    text = re.sub(r"\{[\w:-]+\}`([^`]*)`", r"\1", text)
    text = re.sub(r"`([^`<]+)`_{1,2}(?!_)", r"\1", text)
    text = RST_LINK_TARGET.sub(lambda m: m.group(0).split("<")[0].strip("` "), text)
    text = re.sub(r":([\w:-]+):`([^`]*)`",
                  lambda m: m.group(2) if m.group(1) in ROLE_TEXT else "`%s`" % m.group(2), text)
    text = CODE_SPAN.sub(stash, text)
    text = MD_IMAGE.sub("", text)
    text = MD_LINK.sub(r"\1", text)
    text = re.sub(r"\]\[[^\]]*\]", "", text)
    text = re.sub(r"<(?:https?|mailto):[^>]*>", "", text)
    text = URL.sub("", text)
    text = re.sub(r"</?[A-Za-z][^>]*>", "", text)
    text = EMPHASIS.sub(r"\2", text)
    if keep_code:
        text = re.sub(r"\x01(\d+)\x01", lambda m: codes[int(m.group(1))], text)
    else:
        text = re.sub(r"\x01\d+\x01", "\x01", text)
    return text


def words(text):
    return [w for w in text.split() if re.search(r"[A-Za-z0-9\x01]", w)]


def sentences(text):
    """Split prose at sentence ends; not after e.g., i.e., vs., etc., not inside decimals."""
    text = ABBREV.sub(lambda m: m.group(0)[:-1] + "\x02", text)
    return [s.replace("\x02", ".") for s in SENTENCE_END.split(text)]


def units(text, md):
    """Paragraphs and list items of the main zone: [(first line, is_item, joined raw text)]."""
    out, cur = [], None

    def flush():
        nonlocal cur
        if cur:
            out.append((cur[0], cur[1], " ".join(cur[2])))
        cur = None

    for ln in classify(text, md):
        body = uncomment(ln.raw) if md else ln.raw
        if ln.zone != "main" or not body.strip() or MD_IMAGE.fullmatch(body.strip()) \
                or re.fullmatch(r"\s*\[[^\]]+\]:\s*\S+.*", body):
            flush()
            continue
        item = BULLET.match(body)
        if item:
            flush()
            cur = [ln.number, True, [item.group(1).strip()]]
        elif cur:
            cur[2].append(body.strip().lstrip("> ").strip())
        else:
            cur = [ln.number, False, [body.strip().lstrip("> ").strip()]]
    flush()
    return out


def headings(text, md):
    """[(line, level, title)] of the headings outside code and collapsed blocks. RST levels are
    the order of first appearance of the adornment style."""
    lines = text.splitlines()
    zones = {ln.number: ln.zone for ln in classify(text, md)}
    out = []
    if md:
        for i, raw in enumerate(lines, 1):
            m = re.match(r"^(#{1,6})\s+(.*?)\s*#*\s*$", raw)
            if m and zones[i] == "heading":
                out.append((i, len(m.group(1)), m.group(2)))
        return out
    heads, order = rst_heading_map(lines), []
    for i in sorted(heads):
        style, part = heads[i]
        if part == "text" and zones[i + 1] == "heading":
            if style not in order:
                order.append(style)
            out.append((i + 1, order.index(style) + 1, lines[i].strip()))
    return out


# ---- the rules --------------------------------------------------------------------------------

def r1_opener(path, text=None):
    if kind_of(path) in ("generated", "glossary") or is_fragment(path) or placeholder_target(path):
        return []
    md = path.suffix == ".md"
    text = rendered(path) if text is None else text
    heads = headings(text, md)
    if not heads:
        return []
    title = heads[0]
    end = next((h[0] for h in heads[1:] if h[1] > title[1]), None)
    count, first = 0, None
    for ln in classify(text, md):
        if ln.number <= title[0] or (end is not None and ln.number >= end):
            continue
        if ln.zone in ("main", "table", "collapsed"):
            n = len(words(clean(uncomment(ln.raw) if md else ln.raw)))
            if n and first is None:
                first = ln.number
            count += n
    if count > MAX_OPENER:
        return [(rel_of(path), first or title[0], f"opener has {count} words before the first "
                 f"second-level heading (limit {MAX_OPENER})")]
    return []


def r2_addresses(path, text=None):
    if kind_of(path) not in MAIN_PATH_KINDS:
        return []
    out = []
    md = path.suffix == ".md"
    text = path.read_text() if text is None else text
    for ln in classify(text, md):
        if ln.zone not in PROSE_ZONES or ln.hex_ok:
            continue
        raw = no_targets(uncomment(ln.raw) if md else ln.raw)
        where = (rel_of(path), ln.number)
        for m in HEX_LITERAL.finditer(raw):
            out.append((*where, f"hex literal {m.group(0)}"))
        for span in CODE_SPAN.finditer(raw):
            for m in HASH.finditer(span.group(2)):
                if re.search(r"\d", m.group(0)) and re.search(r"[a-f]", m.group(0)):
                    out.append((*where, f"commit hash {m.group(0)}"))
        for m in COMMIT.finditer(raw):
            if re.search(r"\d", m.group(1)) and re.search(r"[a-f]", m.group(1)):
                out.append((*where, f"commit hash {m.group(1)}"))
        for m in SERIAL.finditer(raw):
            if re.search(r"\d", m.group(0)) and re.search(r"[A-F]", m.group(0)):
                out.append((*where, f"board serial {m.group(0)}"))
        for m in MAC.finditer(raw):
            if m.group(0).lower() != MAC_PLACEHOLDER:
                out.append((*where, f"MAC address {m.group(0)}"))
        if ln.zone != "collapsed":
            for m in BLOCK_REG.finditer(raw):
                out.append((*where, f"block:reg notation {m.group(0)}"))
            for m in BIT_FIELD.finditer(raw):
                out.append((*where, f"bit field {m.group(0)}"))
            for m in BIT_RANGE.finditer(raw):
                out.append((*where, f"bit range {m.group(0)}"))
            for m in ANALOG_BLOCK.finditer(raw):
                out.append((*where, f"analog block number {m.group(0)}"))
            if ln.zone == "table":
                for m in BITS_CELL.finditer(raw):
                    out.append((*where, f"bit range {m.group(0).strip()}"))
    return out


def r3_dates(path, text=None):
    if kind_of(path) not in MAIN_PATH_KINDS:
        return []
    out = []
    text = path.read_text() if text is None else text
    for ln in classify(text, path.suffix == ".md"):
        if ln.zone in PROSE_ZONES:
            for m in ISO_DATE.finditer(no_targets(uncomment(ln.raw) if path.suffix == ".md"
                                                  else ln.raw)):
                out.append((rel_of(path), ln.number, f"date {m.group(0)}"))
    return out


def r5_sentences(path, text=None):
    if kind_of(path) not in MAIN_PATH_KINDS:
        return []
    out = []
    text = path.read_text() if text is None else text
    for number, _, raw in units(text, path.suffix == ".md"):
        for sent in sentences(clean(raw)):
            reasons = []
            n = len(words(sent))
            if n > MAX_SENTENCE:
                reasons.append(f"{n} words")
            if sent.count("(") > MAX_PARENS:
                reasons.append(f"{sent.count('(')} parentheses")
            if sent.count("\x01") > MAX_CODE_SPANS:
                reasons.append(f"{sent.count(chr(1))} code spans")
            if reasons:
                head = " ".join(sent.split()[:6]).replace("\x01", "`..`")
                out.append((rel_of(path), number, "sentence with " + ", ".join(reasons)
                            + f": {head} ..."))
    return out


def split_cells(row):
    stash = []

    def hold(m):
        stash.append(m.group(0))
        return "\x03%d\x03" % (len(stash) - 1)

    row = CODE_SPAN.sub(hold, row.strip())
    cells = re.split(r"(?<!\\)\|", row)
    if cells and not cells[0].strip():
        cells = cells[1:]
    if cells and not cells[-1].strip():
        cells = cells[:-1]
    return [re.sub(r"\x03(\d+)\x03", lambda m: stash[int(m.group(1))], c).strip() for c in cells]


RST_BORDER = re.compile(r"^\s*([=-])\1+(?:\s+\1+)+\s*$")
LIST_CELL = re.compile(r"^\s*(?:\*\s+)?-\s+(.*)$")


def rst_cells(text):
    """[(line, cell text)] of the tables of an RST source: simple tables (columns cut at the gaps of
    the border), grid tables and the bodies of list-table directives."""
    out, cols, open_cell = [], None, None
    for ln in classify(text, False):
        if ln.zone != "table":
            cols, open_cell = None, None
            continue
        raw = ln.raw
        if RST_BORDER.match(raw):
            cols = [(m.start(), m.end()) for m in re.finditer(r"[=-]+", raw)]
            continue
        if re.match(r"^\s*\+[-=+]+\+\s*$", raw):
            continue
        if cols:
            last = len(cols) - 1
            for i, (a, _) in enumerate(cols):
                end = cols[i + 1][0] if i < last else len(raw)
                out.append((ln.number, raw[a:end].strip()))
        elif raw.lstrip().startswith("|"):
            out += [(ln.number, c) for c in split_cells(raw)]
        else:
            m = LIST_CELL.match(raw)
            if m:
                open_cell = [ln.number, m.group(1).strip()]
                out.append(open_cell)
            elif raw.strip() and open_cell is not None:
                open_cell[1] += " " + raw.strip()
    return [(n, c) for n, c in map(tuple, out)]


def r6_blocks(path, text=None):
    if kind_of(path) not in MAIN_PATH_KINDS:
        return []
    out = []
    md = path.suffix == ".md"
    text = path.read_text() if text is None else text
    for number, item, raw in units(text, md):
        n = len(words(clean(raw)))
        limit = MAX_ITEM if item else MAX_PARAGRAPH
        if n > limit:
            out.append((rel_of(path), number, f"{'list item' if item else 'paragraph'} of {n} "
                        f"words (limit {limit})"))
    if md:
        cells = [(ln.number, c) for ln in classify(text, md) if ln.zone == "table"
                 and not re.fullmatch(r"[\s|:-]+", uncomment(ln.raw)) for c in split_cells(uncomment(ln.raw))]
    else:
        cells = rst_cells(text)
    for number, cell in cells:
        plain = clean(cell, keep_code=True).strip()
        if len(plain) > MAX_CELL and re.search(r"[A-Za-z0-9]", CODE_SPAN.sub("", cell)):
            out.append((rel_of(path), number,
                        f"table cell of {len(plain)} characters (limit {MAX_CELL})"))
    return out


def link_targets(text, base, md):
    """Normalized targets of the links in text, relative to the repository root."""
    found = MD_LINK_TARGET.findall(text) if md else RST_LINK_TARGET.findall(text)
    out = []
    for t in found:
        t = t.split("#")[0]
        if t and not re.match(r"[a-z]+:", t):
            out.append(posixpath.normpath(posixpath.join(base, t)))
    return out


def source_of(path, snippet):
    """The file of a page and its includes that holds the text snippet (a fragment's links are
    relative to the fragment's directory)."""
    text = path.read_text()
    if snippet in text:
        return path
    for m in MD_INCLUDE.finditer(text):
        target = (path.parent / m.group(1)).resolve()
        if target.is_file() and target != path:
            found = source_of(target, snippet)
            if snippet in found.read_text():
                return found
    return path


def r8_further_reading(path, text=None):
    kind = kind_of(path)
    md = path.suffix == ".md"
    if is_fragment(path) or placeholder_target(path):
        return []
    rel = rel_of(path)
    if not (kind == "route" or (md and kind in FR_KINDS) or (not md and kind == "app")):
        return []
    text = rendered(path) if text is None else text
    lines = text.splitlines()
    wanted = "Further reading" if md else "See also"
    heads = [h for h in headings(text, md) if h[1] == 2]
    mine = [h for h in heads if h[2] == wanted]
    if kind == "route":
        return [(rel, h[0], f"route page has a '{h[2]}' section") for h in heads
                if h[2] in ("Further reading", "See also")]
    sections = heads if md else [h for h in heads if h[2] != "License"]
    if not mine:
        return [(rel, 1, f"no last '{wanted}' section")]
    if not sections or sections[-1][2] != wanted:
        return [(rel, mine[-1][0], f"'{wanted}' is not the last section")]
    start = mine[-1][0]
    nav_marks = [i for i, line in enumerate(lines, 1)
                 if "<!-- nav-start -->" in line or line.strip() == ".. nav-start"]
    after = [i for i in nav_marks if i > start]
    body = lines[start:(after[0] - 1 if after else len(lines))]
    out = []
    if not md:
        joined = "\n".join(body)
        n = len(RST_LINK_TARGET.findall(joined)) + len(RST_ROLE_LINK.findall(joined))
        if n > MAX_LINKS:
            out.append((rel, start, f"'See also' has {n} links (limit {MAX_LINKS})"))
        return out
    nav = []
    if nav_marks:
        block = "\n".join(lines[nav_marks[-1]:]).split("<!-- nav-end -->")[0]
        nav = link_targets(block, posixpath.dirname(rel), True)
    bullets, cur = [], None
    for i, line in enumerate(body, start + 1):
        if line.startswith("- "):
            cur = [i, line[2:].strip()]
            bullets.append(cur)
        elif line.strip() and cur and line.startswith(" "):
            cur[1] += " " + line.strip()
        elif line.strip():
            out.append((rel, i, "text in 'Further reading' that is not a bullet"))
    if len(bullets) > MAX_LINKS:
        out.append((rel, start, f"'Further reading' has {len(bullets)} bullets (limit {MAX_LINKS})"))
    last = -1
    for i, bullet in bullets:
        m = re.match(r"\*\*([^*:]+):\*\*\s*(.*)$", bullet)
        if not m:
            out.append((rel, i, "bullet does not start with a bold group label"))
            continue
        label, rest = m.groups()
        if label not in LABELS:
            out.append((rel, i, f"unknown group label '{label}' (use {', '.join(LABELS)})"))
        elif LABELS.index(label) < last:
            out.append((rel, i, f"group label '{label}' out of order"))
        else:
            last = LABELS.index(label)
        n_links = len(MD_LINK.findall(rest))
        if n_links != 1:
            out.append((rel, i, f"bullet has {n_links} links (needs one)"))
        n = len(words(clean(MD_LINK.sub("", rest, count=1).strip(" :,;.-"))))
        if n > MAX_CLAUSE:
            out.append((rel, i, f"clause of {n} words (limit {MAX_CLAUSE})"))
        link = MD_LINK.search(rest)
        base = posixpath.dirname(source_of(path, link.group(0) if link else rest).relative_to(REPO)
                                 .as_posix())
        for t in link_targets(rest, base, True):
            if t in nav:
                out.append((rel, i, f"link {t} repeats a Previous, Up or Next link"))
    return out


def r10_dropdowns(path, text=None):
    out = []
    md = path.suffix == ".md"
    text = path.read_text() if text is None else text
    if not md:
        for number, raw in enumerate(text.splitlines(), 1):
            if re.match(r"^\s*(\.\. dropdown::|:::+\{dropdown\})", raw):
                out.append((rel_of(path), number, "dropdown in an RST file"))
        return out
    for ln in classify(text, md):
        if ln.zone != "collapsed":
            continue
        raw = uncomment(ln.raw)
        if MD_HEADING_RE.match(raw):
            out.append((rel_of(path), ln.number, "heading inside a dropdown"))
        elif re.match(r"^\s*\([\w.:-]+\)=\s*$", raw):
            out.append((rel_of(path), ln.number, "link target inside a dropdown"))
    return out


def em_dash(path):
    return [(rel_of(path), n, "em dash U+2014")
            for n, line in enumerate(path.read_text().splitlines(), 1) if EM_DASH in line]


RULES = {
    "R1": r1_opener,
    "R2": r2_addresses,
    "R3": r3_dates,
    "R5": r5_sentences,
    "R6": r6_blocks,
    "R8": r8_further_reading,
    "R10": r10_dropdowns,
}


def sources():
    return [p for p in doc_sources() if not excluded(p)]


_cache = {}


def all_hits():
    """{rule: [(path, line, message)]} over every non-excluded doc source."""
    if not _cache:
        files = sources()
        _cache["hits"] = {name: [h for p in files for h in fn(p)] for name, fn in RULES.items()}
    return _cache["hits"]


def counts(hits):
    return dict(sorted(Counter(path for path, _, _ in hits).items()))


def known():
    return json.loads(KNOWN_FILE.read_text()) if KNOWN_FILE.exists() else {}


def record():
    data = {rule: counts(hits) for rule, hits in all_hits().items() if hits}
    KNOWN_FILE.write_text(json.dumps(data, sort_keys=True, indent=1) + "\n")


# ---- the tests --------------------------------------------------------------------------------

def test_every_source_has_a_kind():
    kinds, missing = Counter(), []
    for path in doc_sources():
        try:
            kinds[page_kind(path)] += 1
        except LookupError:
            missing.append(rel_of(path))
    assert not missing, "no page kind for: " + ", ".join(missing) + "\nkinds: " + ", ".join(
        f"{k} {v}" for k, v in sorted(kinds.items()))


def test_no_em_dash():
    hits = [h for p in sources() for h in em_dash(p)]
    assert not hits, "\n".join(f"{p}:{n}: {m}" for p, n, m in hits[:20])


@pytest.mark.parametrize("rule", sorted(RULES, key=lambda r: int(r[1:])))
def test_rule(rule):
    if os.environ.get("DOC_STYLE_RECORD") == "1":
        record()
        return
    hits = all_hits()[rule]
    now, base = counts(hits), known().get(rule, {})
    failures, stale = [], []
    for path, n in now.items():
        old = base.get(path)
        if old is None or n > old:
            first = [h for h in hits if h[0] == path][:10]
            failures.append(f"{rule} {path}: {n} hits, "
                            + ("not recorded" if old is None else f"recorded {old}") + "\n"
                            + "\n".join(f"  {p}:{ln}: {msg}" for p, ln, msg in first))
        elif n < old:
            stale.append(f"{path} shrank from {old} to {n}")
    stale += [f"{path} has no hits any more" for path in base if path not in now]
    if stale:
        warnings.warn(f"doc_style_known.json {rule}: " + "; ".join(stale[:10])
                      + f" ({len(stale)} entries; DOC_STYLE_RECORD=1 updates)")
    assert not failures, "\n".join(failures)


# ---- unit tests -------------------------------------------------------------------------------
# The rules take the text apart from the path; the path only decides the page kind.

GUIDE = REPO / "doc/radio/tuning.md"      # concept
ROUTE = REPO / "doc/radio/index.md"       # route
LOG = REPO / "doc/dev/zigbit.md"          # roadmap: Reference level
APP = REPO / "apps/pcap/README.rst"       # app
GLOSSARY = REPO / "doc/glossary.md"

NAV = "<!-- nav-start -->\nPrevious: [P](p.md) · Up: [U](index.md) · Next: [N](n.md)\n<!-- nav-end -->\n"
GOOD = ("# T\n\n" + NAV + "\nText.\n\n## Further reading\n\n"
        "- **Use it:** [Gain](gain.md): set the gain\n- **Evidence:** [Log](log.md): the runs\n\n" + NAV)


def msgs(hits):
    return [m for _, _, m in hits]


def test_r2_hex_literal_and_marker():
    assert msgs(r2_addresses(GUIDE, "At 0x3ff4a000 the unit sits.\n")) == ["hex literal 0x3ff4a000"]
    assert r2_addresses(GUIDE, "A count of 0x10000 samples. <!-- hex-ok -->\n") == []
    assert r2_addresses(GUIDE, "The value 0x12 and 0xAB.\n") == []
    assert r2_addresses(GUIDE, "```\n0x3ff4a000\n```\n") == []
    assert r2_addresses(LOG, "At 0x3ff4a000.\n") == []
    assert msgs(r2_addresses(GUIDE, "| a | `0x3ff4a000` |\n")) == ["hex literal 0x3ff4a000"]


def test_r2_rst_marker():
    text = "Text.\n\n.. hex-ok\n\nA sync word 0x10000.\n\nAt 0x10000.\n"
    assert [n for _, n, _ in r2_addresses(APP, text)] == [7]


def test_r2_commit_serial_mac():
    assert msgs(r2_addresses(GUIDE, "The pin `b88e4b76e090` and commit 1a2b3c4d.\n")) == [
        "commit hash b88e4b76e090", "commit hash 1a2b3c4d"]
    assert r2_addresses(GUIDE, "The word `deadbeef` and commit abcdefab.\n") == []
    assert msgs(r2_addresses(GUIDE, "On the XIAO (A4CB8FD1C700): ok\n")) == ["board serial A4CB8FD1C700"]
    assert msgs(r2_addresses(GUIDE, "A peer 22:44:66:88:aa:cc, not aa:bb:cc:dd:ee:ff.\n")) == [
        "MAC address 22:44:66:88:aa:cc"]


def test_r2_block_reg_and_collapsed():
    assert msgs(r2_addresses(GUIDE, "Block 0x62:12[3:2] and 0x6a:7.\n")) == [
        "block:reg notation 0x62:12[3:2]", "block:reg notation 0x6a:7"]
    assert msgs(r2_addresses(GUIDE, "The field GAIN[7:4] and reg[3].\n")) == [
        "bit field GAIN[7:4]", "bit field reg[3]"]
    drop = ":::{dropdown} Fields\nBlock 0x62:12[3:2] and GAIN[7:4], at 0x3ff4a000.\n:::\n"
    assert msgs(r2_addresses(GUIDE, drop)) == ["hex literal 0x3ff4a000"]
    assert r2_addresses(GUIDE, "See [a][b] and a link [x](y.md#reg-0x6212).\n") == []
    assert r2_addresses(APP, "See `a <b.md#reg-0x6212>`__ and https://x.example/0x6212.\n") == []


def test_r3_dates():
    assert msgs(r3_dates(GUIDE, "Measured on 2026-10-14 at home.\n")) == ["date 2026-10-14"]
    assert r3_dates(GUIDE, "Measured on 2026-13-14 or 1999-01-01.\n") == []
    assert r3_dates(LOG, "Measured on 2026-10-14.\n") == []
    assert r3_dates(GUIDE, "```\n2026-10-14\n```\n") == []
    assert len(r3_dates(GUIDE, ":::{dropdown} x\n2026-10-14\n:::\n")) == 1


def test_r5_sentences():
    assert "32 words" in msgs(r5_sentences(GUIDE, "word " * 31 + "end.\n"))[0]
    assert r5_sentences(GUIDE, "word " * 29 + "end.\n") == []
    assert "2 parentheses" in msgs(r5_sentences(GUIDE, "One (a) and two (b) here.\n"))[0]
    assert r5_sentences(GUIDE, "One (a) here.\n") == []
    assert "4 code spans" in msgs(r5_sentences(GUIDE, "Use `a`, `b`, `c` and `d` now.\n"))[0]
    assert r5_sentences(GUIDE, "Use `a`, `b` and `c` now.\n") == []
    assert r5_sentences(GUIDE, "| a very " + "long " * 40 + "| table |\n") == []
    assert r5_sentences(GUIDE, "## " + "long " * 40 + "\n") == []
    assert r5_sentences(LOG, "word " * 40 + "end.\n") == []


def test_r5_splitting():
    # e.g., i.e., vs., etc., decimals and code spans do not end a sentence; a full stop does
    # capitalized words and code spans after the abbreviations must not start a sentence
    head = "Use it, e.g. ESP32 boards, i.e. MS/s rates, vs. USB, e.g. `rate`, etc. The "
    assert len(r5_sentences(GUIDE, head + "word " * 19 + "end.\n")) == 1     # 32 words in one sentence
    assert r5_sentences(GUIDE, head + "word " * 15 + "end.\n") == []
    two = "word " * 20 + "end. " + "Next " + "word " * 20 + "end.\n"
    assert r5_sentences(GUIDE, two) == []
    code = "Call `f(a). b` and `g(c)` now with " + "word " * 26 + "end.\n"
    assert len(r5_sentences(GUIDE, code)) == 1
    assert r5_sentences(GUIDE, "See [a (x)](https://x.example/a(b).md) and `p(q)`.\n") == []
    joined = "word " * 20 + "\n" + "more " * 12 + "end.\n"                  # one paragraph
    assert len(r5_sentences(GUIDE, joined)) == 1


def test_r6_blocks():
    assert "paragraph of 91 words" in msgs(r6_blocks(GUIDE, "a. " * 91 + "\n"))[0]
    assert r6_blocks(GUIDE, "a. " * 90 + "\n") == []
    assert "list item of 61 words" in msgs(r6_blocks(GUIDE, "- " + "a. " * 61 + "\n"))[0]
    assert r6_blocks(GUIDE, "- " + "a. " * 60 + "\n- " + "a. " * 60 + "\n") == []
    long = "| k | " + "word " * 25 + "|\n"
    assert "table cell of" in msgs(r6_blocks(GUIDE, "| a | b |\n|---|---|\n" + long))[0]
    assert r6_blocks(GUIDE, "| a | `" + "x" * 150 + "` |\n") == []
    assert r6_blocks(GUIDE, "| a | [" + "t" * 20 + "](" + "u" * 150 + ".md) |\n") == []
    assert r6_blocks(LOG, "a. " * 200 + "\n") == []


def test_r8_markdown():
    fr = lambda text, path=GUIDE: msgs(r8_further_reading(path, text))  # noqa: E731
    assert fr(GOOD) == []
    assert fr("# T\n\n" + NAV + "\nText.\n\n" + NAV) == ["no last 'Further reading' section"]
    assert fr(GOOD.replace("\n\n" + NAV, "\n\n## More\n\nx\n\n" + NAV)) == [
        "'Further reading' is not the last section"]
    assert "bullet does not start with a bold group label" in fr(GOOD.replace("**Use it:** ", ""))
    assert any("unknown group label" in m for m in fr(GOOD.replace("Use it", "Read")))
    assert any("out of order" in m for m in fr(GOOD.replace("Use it", "Look up")))
    assert any("repeats a Previous" in m for m in fr(GOOD.replace("gain.md", "n.md")))
    assert any("clause of 13 words" in m for m in fr(GOOD.replace("set the gain", "w " * 13)))
    assert not any("clause" in m for m in fr(GOOD.replace("set the gain", "w " * 12)))
    many = "".join(f"- **Use it:** [A{i}](a{i}.md): x\n" for i in range(7))
    assert any("8 bullets" in m for m in fr(GOOD.replace(
        "- **Use it:** [Gain](gain.md): set the gain\n", many)))


def test_r8_route_and_app():
    fr = lambda text, path: msgs(r8_further_reading(path, text))  # noqa: E731
    assert fr(GOOD, ROUTE) == ["route page has a 'Further reading' section"]
    assert fr("# T\n\n" + NAV + "\n## Parts\n\nx\n", ROUTE) == []
    rst = "####\nT\n####\n\nx\n\nSee also\n********\n\n" + "".join(f"- `a <a{i}.rst>`__\n" for i in range(7))
    assert fr(rst, APP) == ["'See also' has 7 links (limit 6)"]
    assert fr("####\nT\n####\n\nx\n\nOverview\n********\n\ny\n", APP) == ["no last 'See also' section"]
    ok = "####\nT\n####\n\nx\n\nSee also\n********\n\n- `a <a.rst>`__\n\nLicense\n*******\n\nGPL\n"
    assert fr(ok, APP) == []
    assert fr(ok.replace("See also", "Overview"), ROUTE) == []
    assert fr(ok, REPO / "README.rst") == ["route page has a 'See also' section"]
    assert fr(ok.replace("See also\n********", "Further reading\n***************"), REPO / "README.rst") == [
        "route page has a 'Further reading' section"]


def test_r10_dropdowns():
    assert msgs(r10_dropdowns(GUIDE, ":::{dropdown} A\n## Inner\n\n(label)=\n:::\n")) == [
        "heading inside a dropdown", "link target inside a dropdown"]
    assert r10_dropdowns(GUIDE, "## Out\n\n(label)=\n\n:::{dropdown} A\ntext\n:::\n") == []
    assert r10_dropdowns(GUIDE, ":::{dropdown} A\n```\n# comment\n```\n:::\n") == []
    assert msgs(r10_dropdowns(APP, ".. dropdown:: A\n\n   text\n")) == ["dropdown in an RST file"]
    assert r10_dropdowns(APP, "Plain text.\n") == []


def test_r1_opener():
    head = "# T\n\n" + NAV + "\n"
    assert "opener has 61 words" in msgs(r1_opener(GUIDE, head + "word " * 61 + "\n\n## First\n"))[0]
    assert r1_opener(GUIDE, head + "word " * 60 + "\n\n## First\n") == []
    assert r1_opener(GUIDE, head + "word " * 60 + "\n```\n" + "w " * 90 + "\n```\n## F\n") == []
    assert r1_opener(GLOSSARY, head + "word " * 61 + "\n## F\n") == []
    assert len(r1_opener(APP, "####\nT\n####\n\n" + "word " * 61 + "\n\nFirst\n*****\n")) == 1
    assert r1_opener(APP, "####\nT\n####\n\n" + "word " * 20 + "\n\nFirst\n*****\n\n" + "w " * 90) == []


def test_classify_zones():
    text = ("# T\n\n<!-- nav-start -->\nPrevious: [a](b.md)\n<!-- nav-end -->\n\nText <!-- hex-ok -->\n"
            "<!-- a comment -->\n| a | b |\n:::{dropdown} Title\nIn it\n:::\n```c\ncode\n```\n")
    got = [(ln.zone, ln.hex_ok) for ln in classify(text, True)]
    assert got == [("heading", False), ("main", False), ("skip", False), ("skip", False),
                   ("skip", False), ("main", False), ("main", True), ("skip", False),
                   ("table", False), ("skip", False), ("collapsed", False), ("skip", False),
                   ("code", False), ("code", False), ("code", False)]


def test_em_dash(monkeypatch, tmp_path):
    f = tmp_path / "a.md"
    monkeypatch.setattr(sys.modules[__name__], "rel_of", lambda p: p.name)
    f.write_text("fine\na " + EM_DASH + " b\n")
    assert em_dash(f) == [("a.md", 2, "em dash U+2014")]
    f.write_text("fine\nno dash\n")
    assert em_dash(f) == []


def test_r2_register_notations():
    assert msgs(r2_addresses(GUIDE, "The I 9:0, Q 19:10 and bits 27:20 fields.\n")) == [
        "bit range I 9:0", "bit range Q 19:10", "bit range bits 27:20"]
    assert msgs(r2_addresses(GUIDE, "| Bits | x |\n|---|---|\n| 27:20 | y |\n")) == ["bit range 27:20"]
    assert msgs(r2_addresses(GUIDE, "On analog block 0x63 and (block 0x6a).\n")) == [
        "analog block number analog block 0x63", "analog block number block 0x6a"]
    assert r2_addresses(GUIDE, "Meet at 10:30, At 12:30 or a ratio 16:9.\n") == []
    assert r2_addresses(GUIDE, "The element phy_param[81] of the array.\n") == []
    assert r2_addresses(LOG, "bits 27:20 on analog block 0x63\n") == []


def test_r6_rst_tables():
    long = "w" * 30 + " " + "x" * 80
    simple = f"====  =====\nA     B\n====  =====\nrow   {long}\n====  =====\n"
    assert msgs(r6_blocks(APP, simple)) == ["table cell of 111 characters (limit 100)"]
    assert r6_blocks(APP, "====  =====\nA     B\n====  =====\nrow   short\n====  =====\n") == []
    lt = f".. list-table::\n   :header-rows: 1\n\n   * - a\n     - {long}\n\nText.\n"
    assert msgs(r6_blocks(APP, lt)) == ["table cell of 111 characters (limit 100)"]
    # a table is not a paragraph or a sentence
    assert r5_sentences(APP, "====  ====\nA     B\n====  ====\n" + "word  " * 40 + "x\n====  ====\n") == []
    assert r5_sentences(APP, ".. list-table::\n\n   * - " + "word " * 40 + "\n") == []


def test_clean_roles_are_not_code():
    four = "A {term}`ring`, a {term}`bank`, a {term}`stream` and a {term}`snapshot` differ.\n"
    assert r5_sentences(GUIDE, four) == []
    assert r5_sentences(APP, "See `A`_, `B`_, `C`_ and `D`_ here.\n") == []


def test_r3_comment():
    assert r3_dates(GUIDE, "Text. <!-- measured 2026-11-03 -->\n") == []


def test_rules_tolerate_a_page_without_kind(monkeypatch):
    def none(path):
        raise LookupError(path)
    monkeypatch.setattr(sys.modules[__name__], "page_kind", none)
    assert r2_addresses(GUIDE, "At 0x3ff4a000.\n") == []
    assert r8_further_reading(GUIDE, "# T\n") == []


# ---- the report -------------------------------------------------------------------------------

def main(argv):
    if len(argv) >= 3 and argv[1] == "--page":
        target = Path(argv[2]).resolve()
        page = page_of(target) if is_fragment(target) else target
        mine = [p for p in sources() if p == page or (is_fragment(p) and page_of(p) == page)]
        for name, fn in RULES.items():
            for path in mine:
                for p, ln, msg in fn(path):
                    print(f"{name} {p}:{ln}: {msg}")
        for path in mine:
            for p, ln, msg in em_dash(path):
                print(f"em-dash {p}:{ln}: {msg}")
        return 0
    base = known()
    for name, hits in all_hits().items():
        print(f"{name:4} hits {len(hits):5}  pages {len(counts(hits)):4}  "
              f"recorded {sum(base.get(name, {}).values())}")
    kinds = Counter(page_kind(p) for p in doc_sources())
    print("kinds: " + ", ".join(f"{k} {v}" for k, v in sorted(kinds.items())))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
