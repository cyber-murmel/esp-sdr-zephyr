# SPDX-License-Identifier: GPL-3.0-or-later
"""Host tests of the repository's Python tools (pytest, CPython): see doc/dev/testing.md."""

import ctypes
import importlib.util
import re
import shutil
import subprocess
import sys
from collections import namedtuple
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]


def load(relpath, name=None):
    """Import a tool by its path (the scripts are not packages; some names have dashes)."""
    path = REPO / relpath
    name = name or path.stem.replace("-", "_")
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def doc_sources():
    """The documentation's source files: README.rst, the apps' READMEs and doc/*.rst, the hw/
    READMEs and everything under doc/ except the build outputs, Doxygen's inputs and the web
    flasher (doc/_build*, doc/_doxygen, doc/_extra). Fragments (doc/<part>/_<page>/) are included."""
    files = [REPO / "README.rst"]
    files += sorted(REPO.glob("apps/*/README.rst"))
    files += sorted(REPO.glob("apps/*/doc/*.rst"))
    files += sorted(REPO.glob("samples/*/README.rst"))
    files += sorted(REPO.glob("samples/*/doc/*.rst"))
    files += sorted(REPO.glob("tests/bench/*/README.rst"))
    files += sorted(REPO.glob("tests/bench/*/doc/*.rst"))
    files += sorted(REPO.glob("hw/*/README.md"))
    for path in sorted((REPO / "doc").rglob("*")):
        rel = path.relative_to(REPO / "doc").parts
        if path.suffix in (".md", ".rst") and path.is_file() \
                and not rel[0].startswith(("_build", "_doxygen", "_extra")):
            files.append(path)
    return files


MD_INCLUDE = re.compile(r"^```\{include\}[ \t]+(\S+)[^\n]*\n(?::[^\n]*\n)*```[ \t]*\n?", re.M)
RST_INCLUDE = re.compile(r"^\.\. include::[ \t]+(\S+)[^\n]*\n(?:[ \t]+:[^\n]*\n)*", re.M)


def is_generated(path):
    return path.parent == REPO / "doc" / "dev" and path.name.startswith("registers-")


def is_fragment(path):
    """A file in a doc/<part>/_<page>/ directory: included by a page, not a page itself."""
    rel = path.relative_to(REPO)
    return rel.parts[0] == "doc" and any(p.startswith("_") for p in rel.parts[1:-1])


def rendered(path, seen=()):
    """The text of a page with its includes expanded."""
    text = path.read_text()
    pattern = MD_INCLUDE if path.suffix == ".md" else RST_INCLUDE

    def expand(m):
        target = (path.parent / m.group(1)).resolve()
        if not target.is_file() or target in seen:
            return m.group(0)
        body = rendered(target, seen + (path,))
        return body if body.endswith("\n") else body + "\n"

    return pattern.sub(expand, text)


# ---- page kinds -------------------------------------------------------------------------------

KINDS = ("route", "concept", "chip", "howto", "matrix", "app", "internals", "design", "roadmap",
         "log", "lookup", "glossary", "generated", "other")
MAIN_PATH_KINDS = ("route", "concept", "chip", "howto", "matrix", "app")

# Exceptions to the path rules below (repository-relative path -> kind).
KIND_TABLE = {
    "doc/radio/comparison.md": "matrix",
    "doc/samples/modes.md": "matrix",
    "doc/samples/rates.md": "matrix",
    "doc/apps/why2025.md": "howto",
    "doc/apps/flasher.md": "howto",
    "doc/apps/build-and-flash.md": "howto",
    "doc/apps/mch2022.md": "internals",
    "doc/apps/pcap/wireshark.md": "howto",
    "doc/apps/pcap/wideband.md": "howto",
    "doc/apps/micropython/launcher.md": "howto",
    "doc/apps/micropython/boards-s31.md": "howto",
    "doc/apps/multiapp/adding-an-app.md": "howto",
    "doc/apps/chancap/design-history.md": "log",
    "doc/apps/vrt_49_2/measurements.md": "log",
    "doc/apps/ubertooth-internals-bugs.md": "log",
    "doc/dev/txs-board-findings.md": "log",
    "doc/dev/code-style.md": "design",
    "doc/dev/code-placement.md": "design",
    "doc/dev/s31-rx80.md": "design",
    "doc/dev/chips.md": "lookup",
    "doc/dev/flash-layout.md": "lookup",
    "doc/dev/transceiver-registers.md": "lookup",
    "doc/dev/analog-i2c.md": "lookup",
    "doc/dev/vendor-phy.md": "lookup",
    "doc/dev/tuning-measurements.md": "log",
    "doc/dev/coexistence-measurements.md": "log",
    "doc/dev/crystal-calibration-measurements.md": "log",
    "doc/dev/coexistence-plan.md": "roadmap",
    "doc/dev/gain-measurements.md": "log",
    "doc/dev/rate-measurements.md": "log",
    "doc/dev/channelizer-measurements.md": "log",
    "doc/dev/qam-ofdm-measurements.md": "log",
    "doc/dev/ieee802154-measurements.md": "log",
    "doc/dev/ring-measurements.md": "log",
    "doc/dev/ptp-chain-measurements.md": "log",
    "doc/dev/rxbench-measurements.md": "log",
    "doc/dev/wpan-sniffer-measurements.md": "log",
    "doc/dev/sample-memory.md": "lookup",
    "doc/dev/transmit-registers.md": "lookup",
    "doc/dev/writing.md": "other",
    "doc/dev/hot-loops.md": "roadmap",
    "doc/dev/ideas-from-elsewhere.md": "roadmap",
    "doc/dev/zigbit.md": "roadmap",
    "doc/dev/grworld-tx.md": "roadmap",
    "doc/dev/s31-fpga-bridge.md": "roadmap",
    "doc/glossary.md": "glossary",
}
# doc/dev pages by name prefix (first match wins)
DEV_PREFIXES = (("dma-chains", "roadmap"), ("s31-link", "design"), ("txs", "design"),
                ("network-services", "design"), ("testing", "other"), ("registers-", "generated"))
PLACEHOLDER = re.compile(r"Placeholder: conf\.py replaces this page's source with (\S+?)\.?\s*$", re.M)


def placeholder_target(path):
    """The README a doc/apps/*.rst placeholder stands for (repository-relative), else None."""
    if path.suffix != ".rst":
        return None
    m = PLACEHOLDER.search(path.read_text())
    return m.group(1) if m else None


def page_of(path):
    """The page a fragment (doc/<part>/_<page>/NN-x.md) belongs to."""
    page = path.parent.parent / (path.parent.name[1:] + ".md")
    return page if page.is_file() else path.parent.parent / (path.parent.name[1:] + ".rst")


def page_kind(path):
    """One of KINDS for any file of doc_sources(); a fragment has the kind of its page. Raises
    LookupError when no rule covers the file: there is no default."""
    path = path.resolve() if not path.is_absolute() else path
    rel = path.relative_to(REPO).as_posix()
    parts = rel.split("/")
    if parts[0] == "doc" and is_fragment(path):
        return page_kind(page_of(path))
    if rel in KIND_TABLE:
        return KIND_TABLE[rel]
    if rel in ("README.rst", "doc/index.rst"):
        return "route"
    target = placeholder_target(path)
    if target:
        return page_kind(REPO / target)
    if parts[0] == "hw" and parts[-1] == "README.md":
        return "design"
    if parts[0] in ("apps", "samples", "tests") and parts[-1].endswith(".rst"):
        if parts[-1] == "README.rst" and len(parts) == (4 if parts[0] == "tests" else 3):
            return "app"
        if "doc" in parts[:-1]:
            # a variant README (App type line, Overview, See also) is an app page
            return "app" if re.search(r"^App type:", path.read_text(), re.M) else "internals"
    if parts[0] != "doc":
        raise LookupError(rel)
    name = parts[-1]
    if len(parts) == 2 and name.startswith("overview"):
        return "route"
    if len(parts) == 3 and name == "index.md":
        return "route"
    part = parts[1]
    if part == "apps":
        if re.search(r"-internals.*-(measurements|results)\.md$|-internals-measurements\.md$", name):
            return "log"
        if name.endswith(".md"):
            return "internals"
    elif part == "dev" and len(parts) == 3:
        for prefix, kind in DEV_PREFIXES:
            if name.startswith(prefix):
                return kind
    elif part in ("radio", "modem") and name.endswith(".md"):
        return "concept"
    elif part == "samples" and name.endswith(".md"):
        return "chip" if name.startswith("rings-") else "concept"
    raise LookupError(rel)


# ---- the prose extractor ----------------------------------------------------------------------

OPTION = re.compile(r"^\s*:[\w-]+:(\s|$)")
FENCE = re.compile(r"^\s*(```+|~~~+)(.*)$")
RST_DIRECTIVE = re.compile(r"^\s*\.\. [\w-]+::")
RST_CODE = re.compile(r"^\s*\.\. (?:code-block|code|sourcecode|parsed-literal|literalinclude)::")
INLINE_CODE = re.compile(r"(`+)(?!`).*?(?<!`)\1(?!`)")
MD_TARGET = re.compile(r"\]\([^)]*\)|\]\[[^\]]*\]|^\s*\[[^\]]+\]:\s*\S+|<(?:https?|mailto):[^>]*>")
BARE_URL = re.compile(r"https?://\S+")
RST_ROLE = re.compile(r":[\w:-]+:`[^`]*`")
RST_LINK = re.compile(r"`([^`<]*?)\s*<[^>]*>`_{1,2}")
HTML_TAG = re.compile(r"</?[A-Za-z][^>]*>")
COLON_OPEN = re.compile(r"^\s*(:{3,})\{([\w-]+)\}")
COLON_CLOSE = re.compile(r"^\s*(:{3,})\s*$")
MD_HEADING = re.compile(r"^#{1,6}\s")
RST_ADORN = re.compile(r"^([=\-~^\"#*+`'.:_])\1{2,}\s*$")
RST_SIMPLE_BORDER = re.compile(r"^\s*([=-])\1+(?:\s+\1+)+\s*$")
RST_TABLE_DIRECTIVE = re.compile(r"^(\s*)\.\. (?:list-table|csv-table)::")

# One line of a doc source. zone: main, collapsed (inside a :::{dropdown} block), table, heading,
# code (fenced or literal block), skip (nav block, comments, directive options, toctrees, directive
# and fence lines). prose: the text the term check looks at ("" when the line is exempt or has none).
Line = namedtuple("Line", "number zone raw prose hex_ok term_ok")


def rst_heading_map(lines):
    """{index: (style, part)} of the RST heading lines; style is (char, overlined), part is
    over, text or under."""
    found = {}
    n = len(lines)

    def adorn(i):
        return 0 <= i < n and RST_ADORN.match(lines[i]) is not None

    def text(i):
        return 0 <= i < n and lines[i].strip() and not adorn(i) and not lines[i].startswith((" ", "\t")) \
            and not lines[i].startswith(".. ")

    for i in range(n):
        if adorn(i) and text(i + 1) and adorn(i + 2) and lines[i].strip()[0] == lines[i + 2].strip()[0]:
            style = (lines[i].strip()[0], True)
            found[i], found[i + 1], found[i + 2] = (style, "over"), (style, "text"), (style, "under")
        elif adorn(i) and text(i - 1) and (i - 1) not in found \
                and len(lines[i].rstrip()) >= len(lines[i - 1].rstrip()):
            style = (lines[i].strip()[0], False)
            found[i - 1], found[i] = (style, "text"), (style, "under")
    return found


def classify(text, md):
    """Every line of a document as a Line (see above). The prose of a line is what prose_lines()
    gives the term check; the zone is what the style check looks at."""
    lines = text.splitlines()
    heads = {} if md else rst_heading_map(lines)
    in_fence = in_comment = in_literal = in_codeblock = in_nav = in_toctree = False
    cur_term = cur_hex = pend_term = pend_hex = False
    simple_borders = 0     # borders seen of the open simple table (0: none open)
    ltable_indent = None   # indent of the open list-table or csv-table directive
    fence, fence_zone = "", "code"
    colons = []  # open colon fences: (length, is_dropdown)
    for idx, raw in enumerate(lines):
        number = idx + 1
        line = raw
        if md:
            if in_fence:
                close = re.match(r"^\s*(" + re.escape(fence[0]) + r"+)\s*$", line)
                if close and len(close.group(1)) >= len(fence):
                    in_fence = False
                yield Line(number, fence_zone, raw, "", False, False)
                continue
            m = FENCE.match(line)
            if m:
                in_fence, fence = True, m.group(1)
                fence_zone = "skip" if m.group(2).strip().startswith("{") else "code"
                yield Line(number, fence_zone, raw, "", False, False)
                continue
            if in_comment:
                in_comment = "-->" not in line
                yield Line(number, "skip", raw, "", False, False)
                continue
            hex_ok = "<!-- hex-ok -->" in line
            nav_marker = "<!-- nav-start -->" in line or "<!-- nav-end -->" in line
            if "<!-- nav-start -->" in line:
                in_nav = True
            term_ok = "<!-- term-ok -->" in line
            if term_ok:
                prose = ""
            else:
                line = re.sub(r"<!--.*?-->", "", line)
                if "<!--" in line:
                    line, in_comment = line.split("<!--", 1)[0], True
                line = MD_TARGET.sub("]", line)
                line = HTML_TAG.sub("", line)
                prose = "" if OPTION.match(line) else BARE_URL.sub("", INLINE_CODE.sub("", line))
            stripped = re.sub(r"<!--.*?-->", "", raw).split("<!--", 1)[0]
            is_colon = False
            mo, mc = COLON_OPEN.match(raw), COLON_CLOSE.match(raw)
            if mo:
                colons.append((len(mo.group(1)), mo.group(2) == "dropdown"))
                is_colon = True
            elif mc and colons:
                colons.pop()
                is_colon = True
            if nav_marker or in_nav or is_colon or OPTION.match(stripped) \
                    or (not stripped.strip() and "<!--" in raw):
                zone = "skip"
            elif not stripped.strip():
                zone = "main"
            elif MD_HEADING.match(stripped):
                zone = "heading"
            elif stripped.lstrip().startswith("|"):
                zone = "table"
            else:
                zone = "main"
            if zone in ("main", "table", "heading") and any(d for _, d in colons):
                zone = "collapsed"
            if "<!-- nav-end -->" in raw:
                in_nav = False
            yield Line(number, zone, raw, prose.rstrip("\n") if prose.strip() else "",
                       hex_ok, term_ok)
            continue
        # reStructuredText
        blank = not line.strip()
        if blank and simple_borders:
            simple_borders = 0
        if ltable_indent is not None and not blank \
                and len(line) - len(line.lstrip()) <= ltable_indent:
            ltable_indent = None
        if in_literal or in_codeblock:
            if blank or line.startswith((" ", "\t")):
                yield Line(number, "main" if blank else "code", raw, "", cur_hex, cur_term)
                continue
            in_literal = in_codeblock = False
        if in_comment:
            if blank or line.startswith((" ", "\t")):
                yield Line(number, "skip", raw, "", False, False)
                continue
            in_comment = False
        if blank:
            cur_term, cur_hex, pend_term, pend_hex = pend_term, pend_hex, False, False
            yield Line(number, "main", raw, "", False, False)
            continue
        if in_toctree and not line.startswith((" ", "\t")):
            in_toctree = False
        m = re.match(r"^\.\. (term|hex)-ok\s*$", line)
        if m:
            if m.group(1) == "term":
                pend_term = True
            else:
                pend_hex = True
            yield Line(number, "skip", raw, "", False, False)
            continue
        if RST_CODE.match(line):
            in_codeblock = True
            yield Line(number, "skip", raw, "", cur_hex, cur_term)
            continue
        if RST_DIRECTIVE.match(line):
            in_toctree = re.match(r"^\.\. toctree::", line) is not None
            mt = RST_TABLE_DIRECTIVE.match(line)
            ltable_indent = len(mt.group(1)) if mt else None
            yield Line(number, "skip", raw, "", cur_hex, cur_term)
            continue
        if line.startswith(".. ") or line.rstrip() == "..":
            in_comment = True
            marker = line.strip()
            if marker == ".. nav-start":
                in_nav = True
            yield Line(number, "skip", raw, "", False, False)
            if marker == ".. nav-end":
                in_nav = False
            continue
        line = RST_LINK.sub(r"\1", line)
        line = RST_ROLE.sub("", line)
        if line.rstrip().endswith("::"):
            in_literal = True
        prose = "" if OPTION.match(line) else BARE_URL.sub("", INLINE_CODE.sub("", line))
        if cur_term:
            prose = ""
        in_simple = False
        if RST_SIMPLE_BORDER.match(line) and idx not in heads:
            simple_borders += 1
            in_simple = True
            if simple_borders == 3:
                simple_borders = 0
        elif simple_borders:
            in_simple = True
        if in_nav or in_toctree or OPTION.match(line):
            zone = "skip"
        elif idx in heads:
            zone = "heading"
        elif raw.lstrip().startswith(("|", "+-", "+=")) and not raw.startswith((" ", "\t")):
            zone = "table"
        elif in_simple or ltable_indent is not None:
            zone = "table"
        else:
            zone = "main"
        yield Line(number, zone, raw, prose if prose.strip() else "", cur_hex, cur_term)


def prose_lines(path):
    """(line number, prose text) of a file: the lines the terms are checked in."""
    for ln in classify(path.read_text(), path.suffix == ".md"):
        if ln.prose.strip():
            yield ln.number, ln.prose


def line_zones(path):
    """Every line of a file as a Line(number, zone, raw, prose, hex_ok, term_ok)."""
    return classify(path.read_text(), path.suffix == ".md")


@pytest.fixture
def run_main(monkeypatch):
    """Call a tool's main() with the given command line arguments."""
    def run(mod, *args):
        monkeypatch.setattr(sys, "argv", [mod.__name__, *map(str, args)])
        return mod.main()
    return run


@pytest.fixture(scope="session")
def wf_clib(tmp_path_factory):
    """The waterfall's picture as the board draws it (apps/micropython/cmod/zsdr_wf.c), built once
    with the host compiler; None without a compiler."""
    cc = shutil.which("cc") or shutil.which("gcc")
    if cc is None:
        return None
    out = tmp_path_factory.mktemp("wf") / "libzsdr_wf.so"
    src = REPO / "apps/micropython/cmod/zsdr_wf.c"
    subprocess.run([cc, "-O2", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC", "-o", str(out),
                    str(src)], check=True)
    lib = ctypes.CDLL(str(out))
    lib.zsdr_wf_compose.restype = None
    lib.zsdr_wf_compose.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p]
    return lib


@pytest.fixture(scope="session")
def hb_clib(tmp_path_factory):
    """A burst's half-band filter as the board runs it (apps/micropython/cmod/zsdr_hb.c), built
    once with the host compiler; None without a compiler."""
    cc = shutil.which("cc") or shutil.which("gcc")
    if cc is None:
        return None
    out = tmp_path_factory.mktemp("hb") / "libzsdr_hb.so"
    src = REPO / "apps/micropython/cmod/zsdr_hb.c"
    subprocess.run([cc, "-O2", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC", "-o", str(out),
                    str(src)], check=True)
    lib = ctypes.CDLL(str(out))
    lib.zsdr_hb_block.restype = ctypes.c_uint32
    lib.zsdr_hb_block.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_uint32,
                                  ctypes.c_bool, ctypes.c_void_p]
    return lib


@pytest.fixture(scope="session", params=["int32", "int16"])
def scan_clib(request, tmp_path_factory):
    """The Scan app's measurement as the boards run it (apps/micropython/cmod/zsdr_scan.c), built
    once each way with the host compiler: the int32 FFT (the P4, the S31), and the S3's 16-bit
    one with esp-dsp's kernel in C; None without a compiler. lib.kind tells which."""
    cc = shutil.which("cc") or shutil.which("gcc")
    if cc is None:
        return None
    out = tmp_path_factory.mktemp("scan") / "libzsdr_scan_{}.so".format(request.param)
    src = REPO / "apps/micropython/cmod/zsdr_scan.c"
    defs = ["-DZSDR_SCAN_FFT16", "-DZSDR_SCAN_FFT16_MODEL"] if request.param == "int16" else []
    subprocess.run([cc, "-O2", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC", *defs, "-o",
                    str(out), str(src), "-lm"], check=True)
    lib = ctypes.CDLL(str(out))
    lib.kind = request.param
    lib.zsdr_scan_init.restype = None
    lib.zsdr_scan_init.argtypes = [ctypes.c_void_p]
    lib.zsdr_scan_spectrum.restype = ctypes.c_uint32
    lib.zsdr_scan_spectrum.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32,
                                       ctypes.c_uint32, ctypes.c_void_p, ctypes.c_void_p,
                                       ctypes.c_void_p]
    lib.zsdr_scan_fold.restype = ctypes.c_int
    lib.zsdr_scan_fold.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                   ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p,
                                   ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                   ctypes.c_uint32, ctypes.c_float, ctypes.c_float,
                                   ctypes.c_void_p, ctypes.c_void_p]
    lib.zsdr_scan_q8.restype = None
    lib.zsdr_scan_q8.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32]
    return lib


class FskFrame(ctypes.Structure):
    """struct zsdr_fsk_frame of apps/micropython/cmod/zsdr_fsk.h."""
    _fields_ = [("len", ctypes.c_uint32), ("errors", ctypes.c_uint32), ("end", ctypes.c_uint32),
                ("phase", ctypes.c_uint32), ("dc", ctypes.c_double), ("amp", ctypes.c_double),
                ("var", ctypes.c_double), ("power", ctypes.c_double), ("floor", ctypes.c_uint32),
                ("data", ctypes.c_uint8 * 255)]


FSK_EMIT = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.POINTER(FskFrame))


@pytest.fixture(scope="session")
def fsk_clib(tmp_path_factory):
    """The C modem the board runs (apps/micropython/cmod/zsdr_fsk.c), built once with the host
    compiler, its prototypes set; None without a compiler."""
    cc = shutil.which("cc") or shutil.which("gcc")
    if cc is None:
        return None
    out = tmp_path_factory.mktemp("fsk") / "libzsdr_fsk.so"
    src = REPO / "apps/micropython/cmod/zsdr_fsk.c"
    subprocess.run([cc, "-O2", "-Wall", "-Werror", "-shared", "-fPIC", "-o", str(out), str(src),
                    "-lm"], check=True)
    lib = ctypes.CDLL(str(out))
    lib.zsdr_fsk_rx_size.restype = ctypes.c_size_t
    lib.zsdr_fsk_rx_size.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    lib.zsdr_fsk_rx_init.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32,
                                     ctypes.c_uint64, ctypes.c_uint32, ctypes.c_uint32,
                                     ctypes.c_uint32]
    lib.zsdr_fsk_rx_reset.argtypes = [ctypes.c_void_p]
    lib.zsdr_fsk_rx_process.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                        FSK_EMIT, ctypes.c_void_p]
    lib.zsdr_fsk_rx_state.restype = ctypes.c_uint32
    lib.zsdr_fsk_rx_state.argtypes = [ctypes.c_void_p]
    lib.zsdr_fsk_angle.argtypes = [ctypes.c_int32, ctypes.c_int32]
    lib.zsdr_fsk_angle.restype = ctypes.c_int32
    lib.zsdr_fsk_mod.restype = ctypes.c_size_t
    lib.zsdr_fsk_mod.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32,
                                 ctypes.POINTER(ctypes.c_float), ctypes.c_size_t, ctypes.c_float,
                                 ctypes.c_float, ctypes.c_void_p, ctypes.c_size_t,
                                 ctypes.POINTER(ctypes.c_float)]
    return lib
