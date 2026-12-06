#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A ledger of the documentation's facts: a rewrite may move or drop a fact only on purpose.

The ledger (tests/host/doc_facts_base.json) records, per unit, the numeric tokens (hex literals,
numbers with their unit, ISO dates) and the code spans and link targets. A unit is a page: a
file, plus, for a wrapper page doc/<part>/<page>.md, all fragments under doc/<part>/_<page>/.
Tokens come from the raw text without the nav blocks; code blocks and tables are included.

- hex: 0x literals, lower-cased.
- number: "<number> <unit>". A range "A to B unit", "A-B unit" and a list "A / B unit" give every
  number the unit; in a Markdown table a column whose header names a unit ("Rate (MS/s)", "MHz")
  gives each bare number of its cells that unit.
- date: ISO dates.
- code: the content of every inline code span.
- link: every link target; internal ones as repository-relative file path (anchor dropped),
  external ones whole.

--check (exit 1 on a violation):

- A. A numeric token that was in a unit at record time and has vanished from it must occur in a
  unit this unit links to today (links and toctree entries, not the nav block), or be listed in
  tests/host/doc_facts_moves.txt as moved or dropped.
- B. A numeric token that is new in a unit must have existed anywhere in the ledger, or be listed
  as added.
- C. A unit that did not exist at record time is checked by B only. For a deleted unit, every
  numeric token must occur in some unit today or be listed.
- D. Every code and link token of the ledger must still occur somewhere, or be listed.
- E. A numeric token that is new on a route page (README.rst, doc/index.rst, doc/<part>/index.md)
  must occur on a page it links to (two hops for the README and doc/index.rst, one for a part
  index), or be listed as added.
- F. The total of a numeric token over all non-route units may rise only with an "added" entry
  and fall only with a "moved" or "dropped" entry (any unit). Moves between pages keep the total.
  This catches a value changed to another that exists, and a deleted or deduplicated value.

apps/vrt_49_2/**, doc/apps/vrt_49_2/** and the generated register pages doc/dev/registers-*.md
(with their fragments) are not checked (A to C) and not recorded, but they count as places where
a token occurs and as link targets.

doc_facts_moves.txt: one entry per line, tab separated: kind (moved, dropped, added), token class
(hex, number, date, code, link), token, unit path or "*", reason. Lines starting with # are
comments. An entry that excuses nothing is reported as stale (a warning).

--record [UNIT ...] rewrites the ledger, for all units or only the named ones (a file or fragment
path names its unit; a named unit that is gone is removed from the ledger). --stats prints the
token counts per class. --root points at another tree (the tests use it).
"""

import argparse
import json
import re
import sys
from collections import Counter
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
BASE = "tests/host/doc_facts_base.json"
MOVES = "tests/host/doc_facts_moves.txt"
EXCLUDED = ("apps/vrt_49_2/", "doc/apps/vrt_49_2/")
NUMERIC = ("hex", "number", "date")
CLASSES = NUMERIC + ("code", "link")

MD_NAV = re.compile(r"\n*<!-- nav-start -->.*?<!-- nav-end -->\n*", re.S)
RST_NAV = re.compile(r"\n*\.\. nav-start\n.*?\.\. nav-end\n*", re.S)

UNITS = [
    "Hz", "kHz", "MHz", "GHz", "S/s", "kS/s", "MS/s", "s", "ms", "us", "µs", "μs", "ns", "min",
    "minutes", "dB", "dBm", "dBFS", "dBc", "bit", "bits", "kbit", "Mbit", "Gbit", "kb", "Mb", "Gb",
    "baud", "kbaud", "Mbaud", "B", "kB", "KB", "KiB", "MB", "MiB", "GB", "GiB", "ppm", "ppb",
    "parts per million", "%", "V", "mV", "mA", "µA", "μA", "uA", "ohm", "cycles", "samples", "bytes", "byte", "words", "frames", "packets",
    "channels", "bursts", "symbols", "points", "steps", "degC", "Ohm", "LSB", "rad",
]
CANON = {"µs": "us", "μs": "us", "µA": "uA", "μA": "uA", "bits": "bit", "byte": "bytes",
         "minutes": "min", "parts per million": "ppm", "Ohm": "ohm"}
# header words that name a unit when they end a header cell ("PLL MHz"); short or ambiguous units
# (B, s, V, %, bit) count only in the forms "(unit)", "[unit]", "/unit" or alone
WORD_UNITS = {"Hz", "kHz", "MHz", "GHz", "kS/s", "MS/s", "ms", "us", "µs", "ns", "dB", "dBm",
              "dBFS", "dBc", "ppm", "ppb", "mV", "mA"}
UNIT = "(?:" + "|".join(re.escape(u) for u in sorted(UNITS, key=len, reverse=True)) + \
    ")(?:/[A-Za-z]+)?(?![A-Za-z0-9_µμ])"
UNIT_PLAIN = re.compile(UNIT)
NUM = r"(?:[-−+](?=\d))?\d+(?:,\d{3})*(?:\.\d+)?(?:[eE][-+]?\d+)?"
FILL = r"(?:(?:at least|at most|up to|about|some|above|below|roughly|around)\s+)?"
SEP = (r"(?:[ \u00a0\u202f]*(?:-|–|/|\+)[ \u00a0\u202f]*"
       r"|[ \t]*,[ \t]*(?:(?:and|or)\s+)?" + FILL +
       r"|\s+(?:to|and|or)\s+" + FILL + ")")
CHAIN = re.compile(rf"(?<![\w.])({NUM}(?:{SEP}{NUM})*)(?:[ \u00a0\u202f-]|\n[ \t>]*)?({UNIT})")
NUM_AT = re.compile(NUM)
SEP_AT = re.compile(SEP)
BARE = re.compile(rf"(?<![\w.])({NUM})(?![\w])")
HEX = re.compile(r"(?<![0-9A-Za-z_])0[xX][0-9a-fA-F]+(?:_[0-9a-fA-F]+)*(?![0-9A-Za-z_])")
DATE = re.compile(r"(?<![\w-])(\d{4}-(?:0[1-9]|1[0-2])-(?:0[1-9]|[12]\d|3[01]))(?![\w])")
HEADER_UNIT = re.compile(rf"(?:\(\s*|\[\s*|/\s*|^\s*)({UNIT})(?:\s*[)\]])?\s*$")
HEADER_WORD = re.compile(rf"\s({UNIT})\s*$")
HEADER_CORNER = re.compile(rf"^\s*({UNIT})\s*,")

MD_CODE = re.compile(r"(?<!`)(`+)(?!`)(.+?)(?<!`)\1(?!`)", re.S)
RST_CODE = re.compile(r"``(.+?)``", re.S)
RST_ROLE = re.compile(r":(?!doc:|ref:|numref:)[\w:+-]+:`([^`]+)`")
MD_LINK = re.compile(r"(?<!\\)\[(?:[^\[\]]|\[[^\]]*\])*\]\(\s*<?([^)\s>]+)>?(?:\s+\"[^\"]*\")?\s*\)")
MD_REF = re.compile(r"^\s{0,3}\[[^\]]+\]:\s*<?(\S+?)>?(?:\s+.*)?$", re.M)
MD_AUTO = re.compile(r"<((?:https?|mailto):[^>\s]+)>")
RST_LINK = re.compile(r"`[^`<]*<([^>`]+)>`_{1,2}")
RST_TARGET = re.compile(r"^\.\. _[^:]+:\s*(\S+)\s*$", re.M)
RST_DOC = re.compile(r":(?:doc|download):`(?:[^`<]*<)?([^>`]+)>?`")
RST_FILE = re.compile(r"^\s*\.\. (?:image|figure|include|literalinclude)::\s*(\S+)", re.M)
URL = re.compile(r"https?://[^\s<>)\]`\"']+")
MD_FENCE = re.compile(r"^( {0,3})(```+|~~~+).*?^\1\2[`~]*[ \t]*$", re.M | re.S)
TOCTREE_MD = re.compile(r"^```\{toctree\}[^\n]*\n(.*?)^```", re.M | re.S)
SCHEME = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*:")


def sources(root):
    """The documentation's source files (the same list as doc_sources() in tests/host/conftest.py):
    README.rst, the apps' READMEs and doc/*.rst, the hw/ READMEs and everything under doc/ except
    the build outputs, Doxygen's inputs and the web flasher. Fragments are included."""
    root = Path(root)
    files = [root / "README.rst"] if (root / "README.rst").is_file() else []
    for pattern in ("apps/*/README.rst", "apps/*/doc/*.rst", "samples/*/README.rst",
                    "samples/*/doc/*.rst", "tests/bench/*/README.rst",
                    "tests/bench/*/doc/*.rst", "hw/*/README.md"):
        files += sorted(root.glob(pattern))
    for path in sorted((root / "doc").rglob("*")):
        rel = path.relative_to(root / "doc").parts
        if path.suffix in (".md", ".rst") and path.is_file() \
                and not rel[0].startswith(("_build", "_doxygen", "_extra")):
            files.append(path)
    return files


def unit_map(root, files):
    """{repository-relative file: unit path}. A file under doc/**/_<page>/ belongs to the page
    doc/**/<page>.md (or .rst) if that exists; every other file is its own unit."""
    root = Path(root)
    rels = {f.relative_to(root).as_posix() for f in files}
    units = {}
    for rel in rels:
        unit = rel
        parts = rel.split("/")
        if parts[0] == "doc":
            for i in range(1, len(parts) - 1):
                if parts[i].startswith("_"):
                    base = "/".join(parts[:i] + [parts[i][1:]])
                    for ext in (".md", ".rst"):
                        if base + ext in rels:
                            unit = base + ext
                    break
        units[rel] = unit
    return units


def excluded(unit):
    name = unit.rsplit("/", 1)[-1]
    return unit.startswith(EXCLUDED) or \
        (unit.startswith("doc/dev/") and name.startswith("registers-") and name.endswith(".md"))


def blank(m):
    return " " * len(m.group(0))


def norm_number(text):
    text = text.replace(",", "").replace("−", "-").lstrip("+")
    mant, exp = re.match(r"([^eE]*)(.*)", text).groups()
    if "." in mant:
        mant = mant.rstrip("0").rstrip(".")
    return mant + exp


def norm_unit(unit):
    stem, slash, rest = unit.partition("/")
    return CANON.get(stem, stem) + slash + rest


def cells(line):
    parts = re.split(r"(?<!\\)\|", line.strip())
    if parts and parts[0] == "":
        parts = parts[1:]
    if parts and parts[-1].strip() == "":
        parts = parts[:-1]
    return parts


def table_units(masked):
    """Bare numbers in the cells of a Markdown table column whose header names a unit."""
    out = []
    lines = masked.split("\n")
    i = 0
    while i < len(lines):
        if not lines[i].lstrip().startswith("|"):
            i += 1
            continue
        j = i
        while j < len(lines) and lines[j].lstrip().startswith("|"):
            j += 1
        block = lines[i:j]
        i = j
        if len(block) < 3 or not re.fullmatch(r"[\s|:\-]+", block[1]):
            continue
        header = [re.sub(r"[`*_]", "", c).strip() for c in cells(block[0])]
        units = {}
        corner = None
        for col, h in enumerate(header):
            m = HEADER_UNIT.search(h)
            w = HEADER_WORD.search(h)
            if m:
                units[col] = norm_unit(m.group(1))
            elif w and w.group(1) in WORD_UNITS:
                units[col] = norm_unit(w.group(1))
            elif col == 0 and HEADER_CORNER.match(h):
                corner = norm_unit(HEADER_CORNER.match(h).group(1))
        if corner:
            # "dBFS, gain 48": the corner cell gives its unit to every column that names none
            if units:
                units.setdefault(0, corner)
            else:
                units = {col: corner for col in range(len(header))}
        for row in block[2:]:
            for col, cell in enumerate(cells(row)):
                if col in units:
                    for m in BARE.finditer(cell):
                        out.append(f"{norm_number(m.group(1))} {units[col]}")
    return out


def numeric_tokens(text, md):
    """The hex, number and date tokens of a text (link targets and URLs do not count)."""
    toks = {"hex": Counter(), "number": Counter(), "date": Counter()}
    text = URL.sub(blank, text)
    if md:
        text = re.sub(r"(?<=\])\([^)\s]*\)", blank, text)
        text = re.sub(r"^(\s{0,3}\[[^\]]+\]:)\s*\S+", lambda m: m.group(1), text, flags=re.M)

    def sub(counter, key=None):
        def f(m):
            counter[key(m) if key else m.group(0)] += 1
            return " " * len(m.group(0))
        return f

    text = DATE.sub(sub(toks["date"], lambda m: m.group(1)), text)
    text = HEX.sub(sub(toks["hex"], lambda m: m.group(0).lower()), text)

    def chain(m):
        unit = norm_unit(m.group(2))
        nums, pos = m.group(1), 0
        while True:
            n = NUM_AT.match(nums, pos)
            toks["number"][f"{norm_number(n.group(0))} {unit}"] += 1
            s = SEP_AT.match(nums, n.end())
            if not s:
                break
            pos = s.end()
        return " " * len(m.group(0))

    text = CHAIN.sub(chain, text)
    if md:
        for token in table_units(text):
            toks["number"][token] += 1
    return toks


def resolve(rel, target, root, doc_style=False):
    """The repository-relative file for an internal link target of the file rel, or None."""
    target = target.split("#", 1)[0].split("?", 1)[0]
    if not target:
        return None
    if target.startswith("/"):
        path = "doc/" + target.lstrip("/")
    else:
        path = (Path(rel).parent / target).as_posix()
    parts = []
    for part in path.split("/"):
        if part == "..":
            if parts:
                parts.pop()
        elif part not in ("", "."):
            parts.append(part)
    path = "/".join(parts)
    if doc_style and not (Path(root) / path).is_file():
        for ext in (".md", ".rst"):
            if (Path(root) / (path + ext)).is_file():
                return path + ext
    return path


def link_tokens(text, rel, root, md):
    """(link tokens, toctree targets) of a text; fenced code and code spans are skipped."""
    raw = []
    if md:
        text = MD_FENCE.sub(blank, text)
        text = MD_CODE.sub(blank, text)
        raw += [(t, False) for t in MD_LINK.findall(text) + MD_REF.findall(text)
                + MD_AUTO.findall(text)]
    else:
        text = RST_CODE.sub(blank, text)
        raw += [(t, False) for t in RST_LINK.findall(text) + RST_TARGET.findall(text)]
        raw += [(t, True) for t in RST_DOC.findall(text) + RST_FILE.findall(text)]
    tokens = set()
    for target, doc_style in raw:
        target = target.strip()
        if SCHEME.match(target):
            tokens.add(target)
        else:
            path = resolve(rel, target, root, doc_style)
            if path:
                tokens.add(path)
    for url in URL.findall(text):
        tokens.add(url.rstrip(".,;:"))
    return tokens


def toctree_targets(text, rel, root, md):
    names = []
    if md:
        for m in TOCTREE_MD.finditer(text):
            names += m.group(1).splitlines()
    else:
        inside = False
        for line in text.splitlines():
            if line.startswith(".. toctree::"):
                inside = True
            elif inside and line and not line.startswith(" "):
                inside = False
            elif inside:
                names.append(line)
    out = set()
    for line in names:
        m = re.match(r"^\s*(?:[^<>]*<)?([\w/.-]+)>?\s*$", line)
        if m and not line.strip().startswith(":"):
            path = resolve(rel, m.group(1), root, True)
            if path:
                out.add(path)
    return out


def code_tokens(text, md):
    if md:
        text = MD_FENCE.sub(blank, text)
        spans = [m.group(2) for m in MD_CODE.finditer(text)]
    else:
        spans = RST_CODE.findall(text) + RST_ROLE.findall(text)
    return {re.sub(r"\s+", " ", s).strip() for s in spans if s.strip()}


def scan(root):
    """{unit: facts} for every unit of the tree. facts: hex, number, date (Counters), code, link
    (sets) and links (the units it links to or lists in a toctree)."""
    root = Path(root)
    files = sources(root)
    umap = unit_map(root, files)
    units = {}
    targets = {}
    for path in files:
        rel = path.relative_to(root).as_posix()
        md = path.suffix == ".md"
        text = (MD_NAV if md else RST_NAV).sub("\n", path.read_text(encoding="utf-8"))
        facts = units.setdefault(umap[rel], {
            "hex": Counter(), "number": Counter(), "date": Counter(), "code": set(), "link": set()})
        for key, counter in numeric_tokens(text, md).items():
            facts[key].update(counter)
        facts["code"] |= code_tokens(text, md)
        links = link_tokens(text, rel, root, md)
        facts["link"] |= links
        targets.setdefault(umap[rel], set()).update(links | toctree_targets(text, rel, root, md))
    for unit, facts in units.items():
        facts["links"] = {umap.get(t, t) for t in targets[unit]} - {unit}
    return units


# ledger

def to_base(units):
    return {unit: {
        **{c: dict(sorted(facts[c].items())) for c in NUMERIC if facts[c]},
        **{c: sorted(facts[c]) for c in ("code", "link") if facts[c]},
    } for unit, facts in sorted(units.items()) if not excluded(unit)}


def read_base(path):
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    return data["units"]


def write_base(path, units):
    text = json.dumps({"version": 1, "units": units}, ensure_ascii=False, sort_keys=True,
                      separators=(",", ":"))
    Path(path).write_text(text + "\n", encoding="utf-8")


def read_moves(path):
    entries = []
    if not Path(path).is_file():
        return entries
    for n, line in enumerate(Path(path).read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        f = line.split("\t")
        if len(f) < 5 or not f[4].strip() or f[0] not in ("moved", "dropped", "added") \
                or f[1] not in CLASSES:
            raise SystemExit(f"{path}:{n}: expected kind<TAB>class<TAB>token<TAB>unit<TAB>reason")
        entries.append({"kind": f[0], "class": f[1], "token": f[2], "unit": f[3], "line": n,
                        "used": False})
    return entries


def excuse(entries, kinds, cls, token, unit=None):
    """True if an entry excuses the token in the unit (any unit if unit is None)."""
    hit = False
    for e in entries:
        if e["kind"] in kinds and e["class"] == cls and e["token"] == token \
                and (unit is None or e["unit"] in ("*", unit)):
            e["used"] = hit = True
    return hit


def where(index, cls, token, skip=None):
    units = sorted(u for u in index[cls].get(token, ()) if u != skip)
    if not units:
        return "nowhere"
    return ", ".join(units[:5]) + (f" and {len(units) - 5} more" if len(units) > 5 else "")


def occurrences(units):
    index = {c: {} for c in CLASSES}
    for unit, facts in units.items():
        for c in CLASSES:
            for token in facts[c]:
                index[c].setdefault(token, set()).add(unit)
    return index


def route(unit):
    """A route page: the README, the documentation's index or a part's index."""
    return unit in ("README.rst", "doc/index.rst") or re.fullmatch(r"doc/[^/]+/index\.md", unit)


def reach(units, start, depth):
    """The units reachable from a unit through at most depth links (the unit itself excluded)."""
    seen, front = {start}, {start}
    for _ in range(depth):
        front = {t for u in front for t in units[u]["links"] if t in units} - seen
        seen |= front
    return seen - {start}


def check(root, base, moves):
    """(violations, stale entries) of the tree against the ledger."""
    units = scan(root)
    index = occurrences(units)
    entries = read_moves(moves)
    out = []
    seen = {c: set() for c in NUMERIC}
    for facts in base.values():
        for c in NUMERIC:
            seen[c].update(facts.get(c, ()))
    for unit, facts in units.items():
        if excluded(unit):
            for c in NUMERIC:
                seen[c].update(facts[c])
    for unit, old in sorted(base.items()):
        if unit not in units:
            for c in NUMERIC:
                for token in old.get(c, ()):
                    if token not in index[c] and not excuse(entries, ("moved", "dropped"), c,
                                                            token, unit):
                        out.append(f"C {unit}: deleted unit, {c} '{token}' occurs nowhere and is "
                                   "not listed")
            continue
        if excluded(unit):
            continue
        now = units[unit]
        for c in NUMERIC:
            for token in old.get(c, ()):
                if token in now[c]:
                    continue
                if any(token in units[u][c] for u in now["links"] if u in units):
                    continue
                if excuse(entries, ("moved", "dropped"), c, token, unit):
                    continue
                out.append(f"A {unit}: {c} '{token}' vanished (was {old[c][token]}x), not in a "
                           f"linked unit and not listed; occurs today in: "
                           f"{where(index, c, token, unit)}")
    for unit, now in sorted(units.items()):
        if excluded(unit):
            continue
        old = base.get(unit, {})
        for c in NUMERIC:
            for token in sorted(now[c]):
                if token in old.get(c, {}) or token in seen[c]:
                    continue
                if excuse(entries, ("added",), c, token, unit):
                    continue
                out.append(f"B {unit}: new {c} '{token}' ({now[c][token]}x) exists nowhere in the "
                           "ledger and is not listed as added")
    # F: the total of a token over the non-route units may rise only with an "added" entry and
    # fall only with a "moved" or "dropped" entry (a move between pages keeps the total)
    for c in NUMERIC:
        before, after = Counter(), Counter()
        for unit, old in base.items():
            if not route(unit):
                before.update(old.get(c, {}))
        for unit, now in units.items():
            if not excluded(unit) and not route(unit):
                after.update(now[c])
        for token in sorted(set(before) | set(after)):
            b, n = before[token], after[token]
            if b == n:
                continue
            kinds = ("added",) if n > b else ("moved", "dropped")
            if excuse(entries, kinds, c, token):
                continue
            changed = sorted(u for u in set(base) | set(units) if not route(u) and not excluded(u)
                             and base.get(u, {}).get(c, {}).get(token, 0)
                             != units.get(u, {}).get(c, {}).get(token, 0))
            out.append(f"F {c} '{token}': {'rose' if n > b else 'fell'} from {b} to {n} in all "
                       f"pages ({', '.join(changed[:5])}), not listed as "
                       f"{'added' if n > b else 'moved or dropped'}")
    # E: a number of a route page that is new there must occur on a page below it
    for unit, now in sorted(units.items()):
        if not route(unit) or excluded(unit):
            continue
        below = reach(units, unit, 1 if unit.startswith("doc/") and unit != "doc/index.rst" else 2)
        for c in NUMERIC:
            for token in sorted(now[c]):
                if token in base.get(unit, {}).get(c, {}):
                    continue
                if any(token in units[u][c] for u in below) or excuse(entries, ("added",), c,
                                                                      token, unit):
                    continue
                out.append(f"E {unit}: {c} '{token}' is new on this route page and occurs on "
                           "no page below it")
    reported = set()
    for unit, old in sorted(base.items()):
        for c in ("code", "link"):
            for token in old.get(c, ()):
                if token in index[c] or (c, token) in reported:
                    continue
                reported.add((c, token))
                holders = sorted(u for u, o in base.items() if token in o.get(c, ()))
                hit = False
                for holder in holders:
                    hit |= excuse(entries, ("moved", "dropped"), c, token, holder)
                if not hit:
                    out.append(f"D {unit}: {c} '{token}' occurs nowhere any more and is not listed")
    stale = [e for e in entries if not e["used"]]
    return out, stale


def stats(units):
    rows = []
    for c in CLASSES:
        distinct = set()
        total = 0
        for unit, facts in units.items():
            if excluded(unit):
                continue
            distinct.update(facts[c])
            total += sum(facts[c].values()) if c in NUMERIC else len(facts[c])
        rows.append((c, total, len(distinct)))
    return rows


def unit_of(root, name, units):
    path = Path(name)
    rel = (path.resolve().relative_to(Path(root).resolve()) if path.is_absolute()
           else Path(name)).as_posix()
    files = sources(root)
    return unit_map(root, files).get(rel, rel)


def main(argv=None):
    ap = argparse.ArgumentParser(description="Ledger of the documentation's facts")
    ap.add_argument("--root", default=str(REPO), help="the tree to scan (default: this repository)")
    ap.add_argument("--base", help=f"the ledger (default: <root>/{BASE})")
    ap.add_argument("--moves", help=f"the moves file (default: <root>/{MOVES})")
    ap.add_argument("--check", action="store_true", help="exit 1 if a fact vanished or appeared")
    ap.add_argument("--record", nargs="*", metavar="UNIT",
                    help="rewrite the ledger, for all units or only the named ones")
    ap.add_argument("--stats", action="store_true", help="print the token counts per class")
    args = ap.parse_args(argv)
    root = Path(args.root)
    base_path = Path(args.base) if args.base else root / BASE
    moves = Path(args.moves) if args.moves else root / MOVES
    if not (args.check or args.stats or args.record is not None):
        ap.error("give --check, --record or --stats")
    if args.stats:
        for c, total, distinct in stats(scan(root)):
            print(f"{c:7} {total:7} tokens {distinct:7} distinct")
    if args.record is not None:
        units = scan(root)
        new = to_base(units)
        if args.record:
            old = read_base(base_path) if base_path.is_file() else {}
            for name in args.record:
                unit = unit_of(root, name, units)
                if unit in new:
                    old[unit] = new[unit]
                else:
                    old.pop(unit, None)
            new = old
        write_base(base_path, new)
        print(f"recorded {len(new)} units in {base_path}")
    if args.check:
        if not base_path.is_file():
            print(f"no ledger at {base_path}: run --record", file=sys.stderr)
            return 1
        violations, stale = check(root, read_base(base_path), moves)
        for e in stale:
            print(f"warning: {moves}:{e['line']}: stale entry ({e['kind']} {e['class']} "
                  f"'{e['token']}' {e['unit']}) excuses nothing", file=sys.stderr)
        if violations:
            print("\n".join(violations))
            print(f"\n{len(violations)} fact violation(s); fix the page or list the token in "
                  f"{MOVES}", file=sys.stderr)
            return 1
        print("facts ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
