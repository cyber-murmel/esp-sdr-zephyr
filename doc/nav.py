#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write the Previous, Up and Next links of every page.

The reading order is the nested toctrees: doc/index.rst lists the overview (README.rst), the part
pages and the glossary; each part page lists its own pages in a toctree (MyST ```{toctree}```, RST
.. toctree::), which may list further pages in turn. The order is depth first. Each page gets one line of links under its title and the same line at its end, between
markers (<!-- nav-start --> / <!-- nav-end --> in Markdown, .. nav-start / .. nav-end in RST):

- Previous and Next: the neighbours in the reading order (depth first), across parts.
- Up: the page whose toctree lists the page; for the pages of doc/index.rst's toctree, the landing
  page doc/index.rst (the overview has none).

README.rst, the overview, carries no links in the file: it is the repository's front page on
GitHub. doc/conf.py adds them to the overview page of the docs (overview()).

Links are relative paths, so they work on GitHub; doc/conf.py turns them into page links. The link
text is the target's title. App pages are their READMEs (apps/<app>/README.rst, samples/<app>/README.rst, tests/bench/<app>/README.rst), the overview is
README.rst.

Run: python3 doc/nav.py rewrites the links. --check: exit 1 if a page's links are out of date.
"""

import os
import re
import sys
from pathlib import Path

DOC = Path(__file__).resolve().parent
REPO = DOC.parent
INDEX = DOC / "index.rst"
ADORN = re.compile(r"^([#*=\-~^\"'`])\1{2,}\s*$")
ENTRY = re.compile(r"^\s+(?:[^<>]*<)?([\w/.-]+)>?\s*$")
MD_TOCTREE = re.compile(r"^```\{toctree\}[^\n]*\n(.*?)^```", re.M | re.S)
MD_BLOCK = re.compile(r"\n*<!-- nav-start -->.*?<!-- nav-end -->\n*", re.S)
RST_BLOCK = re.compile(r"\n*\.\. nav-start\n.*?\.\. nav-end\n*", re.S)


def children(docname):
    """The docnames the toctrees of a page list, in order (names relative to the page's directory
    become docnames)."""
    path = source(docname)
    if docname == "overview":
        return []
    text = path.read_text()
    if path.suffix == ".md":
        bodies = [m.group(1).splitlines() for m in MD_TOCTREE.finditer(text)]
    else:
        bodies, inside = [], False
        for line in text.splitlines():
            if line.startswith(".. toctree::"):
                inside = True
                bodies.append([])
            elif inside and line and not line.startswith(" "):
                inside = False
            elif inside:
                bodies[-1].append(line)
    names = []
    for body in bodies:
        for line in body:
            if line.strip().startswith(":") or not line.strip():
                continue
            m = ENTRY.match(line if line.startswith(" ") else " " + line)
            if m:
                entry = m.group(1)
                names.append(entry[1:] if entry.startswith("/") else
                             os.path.normpath(os.path.join(os.path.dirname(docname), entry)))
    return names


def tree():
    """(docnames in reading order, {docname: parent docname}); the landing page is "index"."""
    names, parents = [], {}

    def visit(name, parent):
        names.append(name)
        parents[name] = parent
        for child in children(name):
            visit(child, name)

    for name in children("index"):
        visit(name, "index")
    return names, parents


def order():
    """The docnames of the nested toctrees, in reading order."""
    return tree()[0]


def source(docname):
    """The repository file a docname shows."""
    if docname == "overview":
        return REPO / "README.rst"
    if docname.startswith("apps/"):
        for base in ("apps", "samples", "tests/bench"):
            readme = REPO / base / docname[len("apps/"):] / "README.rst"
            if readme.is_file():
                return readme
        app, _, page = docname[len("apps/"):].partition("/")
        if page and (REPO / "apps" / app / "doc" / f"{page}.rst").is_file():
            return REPO / "apps" / app / "doc" / f"{page}.rst"
    for suffix in (".md", ".rst"):
        if (DOC / (docname + suffix)).is_file():
            return DOC / (docname + suffix)
    sys.exit(f"doc/nav.py: no source for {docname}")


def title_line(lines, path):
    """The index of the line that ends the page title."""
    if path.suffix == ".md":
        return next(i for i, line in enumerate(lines) if line.startswith("# "))
    for i in range(len(lines) - 1):
        text, under = lines[i], lines[i + 1]
        if text.strip() and not ADORN.match(text) and not text.startswith("..") \
                and ADORN.match(under):
            return i + 1
    sys.exit(f"doc/nav.py: no title in {path}")


def title(path):
    lines = path.read_text().splitlines()
    i = title_line(lines, path)
    return lines[i][2:].strip() if path.suffix == ".md" else lines[i - 1].strip()


def link(page, target):
    rel = os.path.relpath(target, page.parent)
    if page.suffix == ".md":
        return f"[{title(target)}]({rel})"
    return f"`{title(target)} <{rel}>`__"


def nav_line(page, prev, up, nxt):
    parts = []
    if prev:
        parts.append("Previous: " + link(page, prev))
    if up:
        parts.append("Up: " + link(page, up))
    if nxt:
        parts.append("Next: " + link(page, nxt))
    return " · ".join(parts)


def with_block(text, page, line):
    """text without its nav blocks, then with line under the title and at the end (line None:
    without)."""
    md = page.suffix == ".md"
    text = (MD_BLOCK if md else RST_BLOCK).sub("\n\n", text).rstrip("\n") + "\n"
    if line is None:
        return text
    block = (f"<!-- nav-start -->\n{line}\n<!-- nav-end -->" if md else
             f".. nav-start\n\n{line}\n\n.. nav-end")
    lines = text.split("\n")
    i = title_line(lines, page)
    head, rest = "\n".join(lines[:i + 1]), "\n".join(lines[i + 1:]).lstrip("\n")
    return f"{head}\n\n{block}\n\n{rest.rstrip()}\n\n{block}\n"


def lines():
    """(docname, page, nav line) for every page in the reading order."""
    names, parents = tree()
    pages = [source(n) for n in names]
    for k, (name, page) in enumerate(zip(names, pages)):
        prev = pages[k - 1] if k > 0 else None
        nxt = pages[k + 1] if k + 1 < len(pages) else None
        up = None if name == "overview" else source(parents[name])
        yield name, page, nav_line(page, prev, up, nxt)


def overview(text):
    """README.rst's text with its nav block, as the docs show it (doc/conf.py)."""
    line = next(l for n, _, l in lines() if n == "overview")
    return with_block(text, REPO / "README.rst", line)


def main():
    check = "--check" in sys.argv[1:]
    stale = []
    for name, page, line in lines():
        # README.rst is also the repository's front page on GitHub, which shows the docs link
        # already: it carries no nav block; doc/conf.py adds it to the overview page.
        new = with_block(page.read_text(), page, None if name == "overview" else line)
        if new != page.read_text():
            stale.append(str(page.relative_to(REPO)))
            if not check:
                page.write_text(new)
    if check and stale:
        sys.exit("out of date, run doc/nav.py: " + ", ".join(stale))
    return 0


if __name__ == "__main__":
    sys.exit(main())
