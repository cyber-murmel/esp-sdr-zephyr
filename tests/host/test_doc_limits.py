# SPDX-License-Identifier: GPL-3.0-or-later
"""The documentation's size limits: a source file has at most MAX_FILE lines, a rendered page
(a page file with its MyST {include} / RST `.. include::` fragments expanded, recursively) at most
MAX_PAGE lines. Long pages split into fragments (doc/<part>/_<page>/NN-slug.md) that the page
includes.

The register pages (doc/dev/registers-*.md) are exempt from the page limit only.
KNOWN_OVER lists today's offenders with their line counts: the test tolerates them as long as they
do not grow, and reminds to remove an entry once the file is within the limit (or shorter)."""

import re
import warnings

from conftest import REPO, doc_sources

MAX_FILE = 300
MAX_PAGE = 600

# ("file" | "page", path relative to the repository) -> lines when it was recorded
KNOWN_OVER = {
    ('file', 'apps/vrt_49_2/README.rst'): 377,
    ('file', 'apps/vrt_49_2/doc/receive.rst'): 336,
    ('file', 'doc/dev/testing.md'): 1089,
    ('page', 'doc/dev/testing.md'): 1089,
}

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


def count(text):
    return len(text.splitlines())


def measurements():
    """[(kind, relative path, lines)] of every file and rendered page."""
    out = []
    for path in doc_sources():
        rel = str(path.relative_to(REPO))
        out.append(("file", rel, count(path.read_text())))
        if not is_fragment(path) and not is_generated(path):
            out.append(("page", rel, count(rendered(path))))
    return out


def test_limits():
    limit = {"file": MAX_FILE, "page": MAX_PAGE}
    failures, stale = [], []
    for kind, rel, lines in measurements():
        known = KNOWN_OVER.get((kind, rel))
        if lines <= limit[kind]:
            if known is not None:
                stale.append(f"{kind} {rel} is within {limit[kind]} lines now: remove it from KNOWN_OVER")
        elif known is None:
            failures.append(f"{kind} {rel}: {lines} lines, over {limit[kind]}")
        elif lines > known:
            failures.append(f"{kind} {rel}: grew from {known} to {lines} lines (known over)")
        elif lines < known:
            stale.append(f"{kind} {rel}: shrank to {lines} lines: update KNOWN_OVER ({known})")
    seen = {(k, r) for k, r, _ in measurements()}
    stale += [f"{k} {r} is gone: remove it from KNOWN_OVER" for k, r in KNOWN_OVER if (k, r) not in seen]
    if stale:
        warnings.warn("KNOWN_OVER: " + "; ".join(stale))
    assert not failures, "\n".join(failures)


def test_include_expansion(tmp_path):
    (tmp_path / "frag.md").write_text("one\ntwo\n")
    page = tmp_path / "page.md"
    page.write_text("# t\n\n```{include} frag.md\n:relative-docs: x\n```\nend\n")
    assert count(rendered(page)) == 5
    rst = tmp_path / "page.rst"
    (tmp_path / "frag.rst").write_text("a\nb\nc\n")
    rst.write_text("T\n=\n\n.. include:: frag.rst\n   :start-line: 1\n\nend\n")
    assert count(rendered(rst)) == 8
