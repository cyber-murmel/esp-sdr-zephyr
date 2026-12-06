# SPDX-License-Identifier: GPL-3.0-or-later
"""doc/facts.py: the ledger of the documentation's facts, on a tiny fake tree."""

import json
from pathlib import Path

import pytest

from conftest import REPO, doc_sources, load

facts = load("doc/facts.py")

NAV = "<!-- nav-start -->\nPrevious: [A](a.md)\n<!-- nav-end -->\n"


@pytest.fixture
def tree(tmp_path):
    """A fake tree with a page that states a number, a linked page, an unlinked page and a
    wrapper page with a fragment; record() writes the ledger."""
    def write(rel, text):
        path = tmp_path / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    class Tree:
        root = tmp_path
        put = staticmethod(write)

        @staticmethod
        def record(*units):
            assert facts.main(["--root", str(tmp_path), "--record", *units]) == 0

        @staticmethod
        def check():
            return facts.main(["--root", str(tmp_path), "--check"])

    write("doc/a.md", f"# A\n\n{NAV}\nThe LO is at 2793 MHz, `foo_bar`, see [B](b.md#x).\n"
                      "Plain 0x63 and 2026-01-02.\n")
    write("doc/b.md", "# B\n\nHome of 12 kHz.\n")
    write("doc/c.md", "# C\n\nNothing here.\n")
    write("doc/w.md", "# W\n\n```{include} _w/01.md\n```\n")
    write("doc/_w/01.md", "Fragment with 5 ms.\n")
    write("tests/host/doc_facts_moves.txt", "")
    return Tree


def test_sources_agree_with_conftest():
    assert facts.sources(REPO) == doc_sources()


def test_clean_tree_passes(tree, capsys):
    tree.record()
    assert tree.check() == 0
    assert "facts ok" in capsys.readouterr().out


def test_changed_number_is_caught(tree, capsys):
    tree.record()
    tree.put("doc/a.md", "# A\n\nThe LO is at 2795 MHz, `foo_bar`, [B](b.md). 0x63 2026-01-02\n")
    assert tree.check() == 1
    out = capsys.readouterr().out
    assert "A doc/a.md: number '2793 MHz'" in out      # rule A
    assert "B doc/a.md: new number '2795 MHz'" in out  # rule B


def test_move_to_linked_page_passes(tree):
    tree.record()
    tree.put("doc/a.md", "# A\n\nSee [B](b.md). `foo_bar` 0x63 2026-01-02\n")
    tree.put("doc/b.md", "# B\n\nHome of 12 kHz and 2793 MHz.\n")
    assert tree.check() == 0


def test_move_to_unlinked_page_fails(tree, capsys):
    tree.record()
    tree.put("doc/a.md", "# A\n\nSee [B](b.md). `foo_bar` 0x63 2026-01-02\n")
    tree.put("doc/c.md", "# C\n\n2793 MHz\n")
    assert tree.check() == 1
    out = capsys.readouterr().out
    assert "number '2793 MHz' vanished" in out and "doc/c.md" in out


def test_moves_entry_excuses(tree, capsys):
    tree.record()
    tree.put("doc/a.md", "# A\n\nSee [B](b.md). `foo_bar` 0x63 2026-01-02\n")
    tree.put("doc/c.md", "# C\n\n2793 MHz\n")
    tree.put("tests/host/doc_facts_moves.txt",
             "# note\nmoved\tnumber\t2793 MHz\tdoc/a.md\tnow on C\n")
    assert tree.check() == 0
    assert "stale" not in capsys.readouterr().err


def test_added_entry_excuses_new_number(tree):
    tree.record()
    tree.put("doc/c.md", "# C\n\n77 dB\n")
    assert tree.check() == 1
    tree.put("tests/host/doc_facts_moves.txt", "added\tnumber\t77 dB\t*\tnew finding\n")
    assert tree.check() == 0


def test_lower_count_is_fine_for_a_unit_but_needs_an_entry_in_total(tree, capsys):
    tree.put("doc/c.md", "# C\n\n3 ms and 3 ms.\n")
    tree.record()
    tree.put("doc/c.md", "# C\n\n3 ms.\n")
    assert tree.check() == 1
    out = capsys.readouterr().out
    assert "F number '3 ms': fell from 2 to 1" in out and "A doc/c.md" not in out
    tree.put("tests/host/doc_facts_moves.txt", "dropped\tnumber\t3 ms\t*\tduplicate\n")
    assert tree.check() == 0


def test_substitution_by_an_existing_value_is_caught(tree, capsys):
    tree.put("doc/c.md", "# C\n\nFrom 2180 to 2793 MHz, again 2793 MHz, and 2781 MHz.\n")
    tree.record()
    tree.put("doc/c.md", "# C\n\nFrom 2180 to 2781 MHz, again 2793 MHz, and 2781 MHz.\n")
    assert tree.check() == 1       # rules A and B stay quiet, the totals do not
    out = capsys.readouterr().out
    assert "F number '2793 MHz': fell from 3 to 2" in out
    assert "F number '2781 MHz': rose from 1 to 2" in out


def test_deleted_table_row_is_caught(tree, capsys):
    tree.put("doc/c.md", "# C\n\n| Rate (MS/s) | N |\n|---|---|\n| 4 | a |\n| 5 | b |\n")
    tree.record()
    tree.put("doc/c.md", "# C\n\n| Rate (MS/s) | N |\n|---|---|\n| 4 | a |\n")
    assert tree.check() == 1
    assert "F number '5 MS/s': fell from 1 to 0" in capsys.readouterr().out


def test_route_page_rise_needs_a_page_below(tree, capsys):
    tree.put("doc/p/index.md", "# P\n\n```{toctree}\n:hidden:\n\nchild\n```\n")
    tree.put("doc/p/child.md", "# Child\n\n80 MS/s\n")
    tree.record()
    tree.put("doc/p/index.md", "# P\n\nHeadline 80 MS/s, 9 V.\n\n```{toctree}\n:hidden:\n\nchild\n```\n")
    assert tree.check() == 1       # 9 V is new nowhere (B) and not below (E); 80 MS/s is fine
    out = capsys.readouterr().out
    assert "E doc/p/index.md: number '9 V'" in out and "80 MS/s" not in out
    assert "F number '80 MS/s'" not in out


def test_split_into_fragments_keeps_unit(tree):
    tree.put("doc/c.md", "# C\n\n3 ms and 9 MHz.\n")
    tree.record()
    tree.put("doc/c.md", "# C\n\n```{include} _c/01.md\n```\n")
    tree.put("doc/_c/01.md", "3 ms\n")
    tree.put("doc/_c/02.md", "9 MHz\n")
    assert tree.check() == 0
    assert set(json.loads((tree.root / facts.BASE).read_text())["units"]) >= {"doc/c.md"}


def test_deleted_unit_needs_a_home(tree, capsys):
    tree.record()
    (tree.root / "doc/_w/01.md").unlink()
    (tree.root / "doc/w.md").unlink()
    assert tree.check() == 1
    assert "C doc/w.md: deleted unit, number '5 ms'" in capsys.readouterr().out
    tree.put("doc/c.md", "# C\n\n5 ms\n")
    assert tree.check() == 0


def test_new_unit_checked_by_b_only(tree):
    tree.record()
    tree.put("doc/d.md", "# D\n\nOnly 12 kHz here, `new_code` and [x](https://example.org/x).\n")
    assert tree.check() == 1       # only the total (F) of the number rises
    tree.put("tests/host/doc_facts_moves.txt", "added\tnumber\t12 kHz\t*\tcopied\n")
    assert tree.check() == 0
    tree.put("doc/d.md", "# D\n\n13 kHz\n")
    assert tree.check() == 1


def test_ranges_lists_and_table_headers():
    t = facts.numeric_tokens(
        "From 2 to 5 MHz, 3-4 ms, 1 / 2 / 4 kHz, -10 dB, 0xFF, 2026-03-04, 40MHz,\n"
        "10\nms.\n\n"
        "| Chip | Rate (MS/s) | LO [MHz] | kHz | Note |\n|---|---|---|---|---|\n"
        "| S3 | 1.50 to 2 | 2400 | 7 | 9 |\n", md=True)
    assert set(t["number"]) == {
        "2 MHz", "5 MHz", "3 ms", "4 ms", "1 kHz", "2 kHz", "4 kHz", "-10 dB", "40 MHz", "10 ms",
        "1.5 MS/s", "2 MS/s", "2400 MHz", "7 kHz"}
    assert set(t["hex"]) == {"0xff"} and set(t["date"]) == {"2026-03-04"}


def test_code_and_links(tmp_path):
    (tmp_path / "doc").mkdir()
    page = tmp_path / "doc/p.md"
    page.write_text("# P\n\nUse `a_b` and ``c `d` ``, [x](q.md#h), [y](https://e.org/z).\n\n"
                    "```\n`not_a_span` [n](no.md)\n```\n")
    (tmp_path / "doc/q.md").write_text("# Q\n")
    unit = facts.scan(tmp_path)["doc/p.md"]
    assert unit["code"] == {"a_b", "c `d`"}
    assert unit["link"] == {"doc/q.md", "https://e.org/z"}
    assert "doc/q.md" in unit["links"]


def test_deleted_code_span_is_caught(tree, capsys):
    tree.record()
    tree.put("doc/a.md", "# A\n\nThe LO is at 2793 MHz, [B](b.md). 0x63 2026-01-02\n")
    assert tree.check() == 1
    assert "D doc/a.md: code 'foo_bar'" in capsys.readouterr().out
    tree.put("tests/host/doc_facts_moves.txt", "dropped\tcode\tfoo_bar\t*\tgone\n")
    assert tree.check() == 0


def test_deleted_link_is_caught(tree, capsys):
    tree.record()
    tree.put("doc/a.md", "# A\n\n2793 MHz `foo_bar` 0x63 2026-01-02\n")
    assert tree.check() == 1
    assert "D doc/a.md: link 'doc/b.md'" in capsys.readouterr().out


def test_stale_entry_warns(tree, capsys):
    tree.record()
    tree.put("tests/host/doc_facts_moves.txt", "dropped\tnumber\t99 V\tdoc/a.md\tnever there\n")
    assert tree.check() == 0
    assert "stale entry" in capsys.readouterr().err


def test_excluded_units_count_as_places(tree):
    tree.put("apps/vrt_49_2/README.rst", "Title\n=====\n\n1 GHz\n")
    tree.record()
    assert "apps/vrt_49_2/README.rst" not in json.loads((tree.root / facts.BASE).read_text())["units"]
    tree.put("apps/vrt_49_2/README.rst", "Title\n=====\n\n2 GHz\n")
    assert tree.check() == 0
    tree.put("doc/c.md", "# C\n\n2793 MHz\n")
    tree.put("doc/a.md", "# A\n\n`foo_bar` 0x63 2026-01-02 [B](b.md)\n")
    tree.put("apps/vrt_49_2/README.rst", "Title\n=====\n\n2793 MHz\n")
    tree.put("doc/c.md", "# C\n")
    tree.put("doc/a.md", "# A\n\n`foo_bar` 0x63 2026-01-02 [B](b.md) [V](../apps/vrt_49_2/README.rst)\n")
    tree.put("tests/host/doc_facts_moves.txt", "moved\tnumber\t2793 MHz\t*\tnow in the VRT app\n")
    assert tree.check() == 0


def test_value_of_an_excluded_unit_is_not_new(tree):
    tree.put("apps/vrt_49_2/README.rst", "Title\n=====\n\n44 GHz\n")
    tree.record()
    tree.put("doc/c.md", "# C\n\n44 GHz\n")
    assert tree.check() == 1       # rule B accepts it; the total (F) still rises
    tree.put("tests/host/doc_facts_moves.txt", "added\tnumber\t44 GHz\t*\tcited\n")
    assert tree.check() == 0


def test_partial_record_takes_only_named_units(tree):
    tree.record()
    tree.put("doc/b.md", "# B\n\nHome of 13 kHz.\n")
    tree.put("doc/c.md", "# C\n\n8 V\n")
    tree.record("doc/b.md")
    base = json.loads((tree.root / facts.BASE).read_text())["units"]
    assert "13 kHz" in base["doc/b.md"]["number"] and "8 V" not in base["doc/c.md"].get("number", {})


def test_more_number_forms():
    def nums(text):
        return set(facts.numeric_tokens(text, md=True)["number"])

    assert nums("80, 40 or 16 MS/s") == {"80 MS/s", "40 MS/s", "16 MS/s"}
    assert nums("676, 419, 238 and 65 kS/s") == {"676 kS/s", "419 kS/s", "238 kS/s", "65 kS/s"}
    assert nums("2128 to at least 2856 MHz") == {"2128 MHz", "2856 MHz"}
    assert nums("below 1774 or above 2200 MHz") == {"1774 MHz", "2200 MHz"}
    assert nums("from 3 to some 9 dB") == {"3 dB", "9 dB"}
    assert nums("8 or 4-bit, 12-bit") == {"8 bit", "4 bit", "12 bit"}
    assert nums("10+10 bit, 8+8 bits") == {"10 bit", "8 bit"}
    assert nums("-4370 to -4585 ppb and 10 parts per million") == {
        "-4370 ppb", "-4585 ppb", "10 ppm"}
    assert nums("4 byte, 4 bytes, 4 bytes/s, 2 minutes") == {"4 bytes", "4 bytes/s", "2 min"}


def test_header_units_in_words_and_corner_cells():
    t = facts.numeric_tokens(
        "| PLL MHz | Code | Note |\n|---|---|---|\n| 2170 to 2192 | 383 | 5 |\n\n"
        "| dBFS, gain 48 | Snap | Blank |\n|---|---|---|\n| 2400 MHz | -48 to -56 | -54.0 |\n\n"
        "| SNR dB | PER at 0 Hz |\n|---|---|\n| 2 | 0.337 |\n", md=True)
    assert set(t["number"]) == {"2170 MHz", "2192 MHz", "2400 MHz", "-48 dBFS", "-56 dBFS",
                                "-54 dBFS", "2 dB", "0 Hz"}


def test_rst_page(tmp_path):
    (tmp_path / "doc").mkdir()
    (tmp_path / "README.rst").write_text(
        "Title\n=====\n\nUse ``foo`` and :kconfig:`CONFIG_X`, see `doc <doc/q.md#h>`_ and "
        ":doc:`doc/q`, 3 ms.\n\n.. nav-start\n\nSee `n <doc/zz.md>`_ 99 ms\n\n.. nav-end\n")
    (tmp_path / "doc/q.md").write_text("# Q\n")
    unit = facts.scan(tmp_path)["README.rst"]
    assert unit["code"] == {"foo", "CONFIG_X"}
    assert unit["link"] == {"doc/q.md"}
    assert set(unit["number"]) == {"3 ms"}          # the nav block is left out


def test_nav_block_is_ignored(tree):
    tree.put("doc/c.md", f"# C\n\n{NAV.replace('Previous', '9 ms, [Z](z.md) `nav_code`')}\nBody.\n")
    unit = facts.scan(tree.root)["doc/c.md"]
    assert not unit["number"] and not unit["code"] and not unit["link"]


def test_unindented_markdown_toctree_links(tree, capsys):
    tree.put("doc/p/hub.md", "# P\n\n```{toctree}\n:hidden:\n\nchild\nOther <other>\n```\n"
                            "80 MS/s\n")
    tree.put("doc/p/child.md", "# Child\n")
    tree.put("doc/p/other.md", "# Other\n")
    tree.record()
    assert facts.scan(tree.root)["doc/p/hub.md"]["links"] == {"doc/p/child.md", "doc/p/other.md"}
    tree.put("doc/p/hub.md", "# P\n\n```{toctree}\n:hidden:\n\nchild\nOther <other>\n```\n")
    tree.put("doc/p/child.md", "# Child\n\n80 MS/s\n")
    assert tree.check() == 0


def test_rule_c_entry_excuses_deleted_unit(tree):
    tree.record()
    (tree.root / "doc/_w/01.md").unlink()
    (tree.root / "doc/w.md").unlink()
    assert tree.check() == 1
    tree.put("tests/host/doc_facts_moves.txt", "dropped\tnumber\t5 ms\tdoc/w.md\tretired\n")
    assert tree.check() == 0


def test_entry_for_another_unit_does_not_excuse(tree):
    tree.record()
    tree.put("doc/a.md", "# A\n\nSee [B](b.md). `foo_bar` 0x63 2026-01-02\n")
    tree.put("doc/c.md", "# C\n\n2793 MHz\n")
    tree.put("tests/host/doc_facts_moves.txt", "moved\tnumber\t2793 MHz\tdoc/b.md\tnot this unit\n")
    assert tree.check() == 1


def test_rule_d_entry_may_name_any_holder(tree, capsys):
    tree.put("doc/a.md", "# A\n\n`foo` 0x63\n")
    tree.put("doc/b.md", "# B\n\n`foo`\n")
    tree.record()
    tree.put("doc/a.md", "# A\n\n0x63\n")
    tree.put("doc/b.md", "# B\n")
    assert tree.check() == 1
    tree.put("tests/host/doc_facts_moves.txt", "dropped\tcode\tfoo\tdoc/b.md\tgone\n")
    assert tree.check() == 0
    assert "stale" not in capsys.readouterr().err


def test_moves_entry_needs_a_reason(tree):
    tree.record()
    tree.put("tests/host/doc_facts_moves.txt", "dropped\tcode\tfoo\tdoc/b.md\n")
    with pytest.raises(SystemExit):
        tree.check()
