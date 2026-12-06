"""Links in a page fragment (doc/<part>/_<page>/NN-slug.md) are relative to the fragment's own file,
as on GitHub; doc/conf.py rewrite_include relies on that. A link written relative to the including page
resolves to nothing and comes out as a dead GitHub URL. Images stay relative to the page."""

import re
from pathlib import Path

DOC = Path(__file__).resolve().parents[2] / "doc"
LINK = re.compile(r"(?<!!)\[[^\]]*\]\(([^)\s]+)\)")


def test_fragment_links_resolve_from_the_fragment():
    bad = []
    for frag in sorted(DOC.glob("*/_*/*.md")):
        for n, line in enumerate(frag.read_text().splitlines(), 1):
            for target in LINK.findall(line):
                path = target.split("#")[0]
                if not path or "://" in path or path.startswith("mailto:"):
                    continue
                if not (frag.parent / path).exists():
                    bad.append(f"{frag.relative_to(DOC.parent)}:{n}: {target}")
    assert not bad, "fragment links must be relative to the fragment file:\n" + "\n".join(bad)
