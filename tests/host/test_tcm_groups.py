# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/tcm_groups.py: the half duplex layout check (--hdx) on synthetic readelf output, the file-aware symbol
parsing it relies on, and the command line with a stand-in readelf."""

import stat
import textwrap

import pytest

from conftest import REPO, load

tg = load("scripts/tcm_groups.py")

G0, G1, G2, G3 = 0x2F000000, 0x2F020000, 0x2F040000, 0x2F060000


def sections(*rows):
    """readelf -SW text of (name, addr, size, flags) rows, in the format of binutils."""
    out = ["There are N section headers, starting at offset 0x0:", "", "Section Headers:",
           "  [Nr] Name              Type            Addr     Off    Size   ES Flg Lk Inf Al"]
    for n, (name, addr, size, flg) in enumerate(rows):
        out.append(f"  [{n:2d}] {name:<17} PROGBITS        {addr:08x} 000100 {size:06x} 00 {flg:>3}  0   0  4")
    return "\n".join(out) + "\n"


def syms(*rows):
    """readelf -sW text of (type, bind, name, addr, size) rows."""
    out = ["Symbol table '.symtab' contains N entries:", "   Num:    Value  Size Type    Bind   Vis      Ndx Name"]
    for n, (kind, bind, name, addr, size) in enumerate(rows):
        out.append(f"{n:6d}: {addr:08x} {size:5d} {kind:<7} {bind:<6} DEFAULT   10 {name}")
    return "\n".join(out) + "\n"


GOOD_SECTIONS = (
    (".iram0.text", G0, 0x17514, "AX"),
    (".dram0.bss", G0 + 0x17E00, 0x4800, "WA"),
    (".esp_sdr_hdx_rx", G1, 0xE800, "WA"),
    (".esp_sdr_ring", G2, 0x20000, "WA"),
    (".esp_sdr_grp3", G3, 0x1AED0, "WA"),
)
GOOD_SYMS = (
    ("NOTYPE", "GLOBAL", "_end", G0 + 0x1FE50, 0),
    ("NOTYPE", "GLOBAL", "_heap_sentry", G1, 0),
    ("NOTYPE", "GLOBAL", "__esp_sdr_hdx_start", G1, 0),
    ("NOTYPE", "GLOBAL", "__esp_sdr_hdx_end", G1 + 0xE800, 0),
    ("NOTYPE", "GLOBAL", "__esp_sdr_hdx_guard3", G3, 0),
    ("NOTYPE", "GLOBAL", "__esp_sdr_hdx_guard3_end", G3 + 64, 0),
    ("NOTYPE", "GLOBAL", "__esp_sdr_grp3_start", G3, 0),
    ("NOTYPE", "GLOBAL", "__esp_sdr_grp3_end", G3 + 0x1AED0, 0),
    # another file's `st` (a flip thread's state in group 3) must not be taken for the library's
    ("FILE", "LOCAL", "tx_stream.c.obj", 0, 0),
    ("OBJECT", "LOCAL", "st", G3 + 0x15DE0, 2024),
    ("FILE", "LOCAL", "esp_sdr_diag16.c.obj", 0, 0),
    ("OBJECT", "LOCAL", "w4_mem_buf", G1, 14400),
    ("OBJECT", "LOCAL", "desc", G1 + 0x3840, 1024),
    ("OBJECT", "LOCAL", "pool", G1 + 0x3C40, 200),
    ("OBJECT", "LOCAL", "st", G0 + 0x18000, 96),
    ("OBJECT", "LOCAL", "pool_ready", G0 + 0x18060, 1),
    ("OBJECT", "LOCAL", "ring_sem", G0 + 0xFE00, 16),
    ("FILE", "LOCAL", "esp_sdr.c.obj", 0, 0),
    ("OBJECT", "GLOBAL", "esp_sdr_lock", G0 + 0xFE40, 20),
    ("FILE", "LOCAL", "radio.c.obj", 0, 0),
    ("OBJECT", "LOCAL", "cell_mem", G1 + 0x1000, 47104),
    ("OBJECT", "LOCAL", "radio_thread", G1 + 0xF000 - 0x1000, 200),
)


def run_check(sec=GOOD_SECTIONS, sym=GOOD_SYMS, in_rx=()):
    text = syms(*sym)
    s = tg.parse_sections(sections(*sec))
    return tg.check_hdx(s, tg.parse_symbols(text), tg.parse_linker_symbols(text, tg.HDX_LINKER_SYMS),
                        tg.parse_file_symbols(text), tg.parse_all_symbols(text), in_rx)


def without(rows, name):
    return tuple(r for r in rows if r[0] != name and r[2] != name)


def replaced(rows, name, new):
    return tuple(new if r[0] == name or r[2] == name else r for r in rows)


def test_a_good_half_duplex_image_passes():
    assert run_check() == []
    assert run_check(in_rx=("cell_mem", "radio_thread")) == []


def test_symbols_are_taken_per_file():
    fs = tg.parse_file_symbols(syms(*GOOD_SYMS))
    assert [a for a, _ in fs["tx_stream.c.obj"]["st"]] == [G3 + 0x15DE0]
    assert [a for a, _ in fs["esp_sdr_diag16.c.obj"]["st"]] == [G0 + 0x18000]
    assert set(fs["esp_sdr_diag16.c.obj"]) == {"w4_mem_buf", "desc", "pool", "st", "pool_ready", "ring_sem"}
    assert [a for a, _ in fs[""]["esp_sdr_lock"]] == [G0 + 0xFE40]
    # the linker's own symbols have no type to speak of
    ls = tg.parse_linker_symbols(syms(*GOOD_SYMS), tg.HDX_LINKER_SYMS)
    assert ls["__esp_sdr_hdx_guard3"] == G3 and ls["__esp_sdr_hdx_end"] == G1 + 0xE800


@pytest.mark.parametrize("what, sec, sym, message", [
    ("another section in group 1", GOOD_SECTIONS + ((".dram0.noinit", G1 + 0xF000, 64, "WA"),), GOOD_SYMS,
     "is in group 1"),
    ("the receive data reach the ring", replaced(GOOD_SECTIONS, ".esp_sdr_hdx_rx", (".esp_sdr_hdx_rx", G1, 0x20040, "WA")),
     GOOD_SYMS, "reaches group 2"),
    ("the receive data do not start at group 1",
     replaced(GOOD_SECTIONS, ".esp_sdr_hdx_rx", (".esp_sdr_hdx_rx", G1 + 0x100, 0x1000, "WA")), GOOD_SYMS,
     "not at group 1"),
    ("another section in group 2", GOOD_SECTIONS + ((".dram0.noinit", G2 + 0x100, 64, "WA"),), GOOD_SYMS,
     "is in group 2"),
    ("the ring is short", replaced(GOOD_SECTIONS, ".esp_sdr_ring", (".esp_sdr_ring", G2, 0x10000, "WA")), GOOD_SYMS,
     "not exactly group 2"),
    ("no ring", without(GOOD_SECTIONS, ".esp_sdr_ring"), GOOD_SYMS, "no .esp_sdr_ring"),
    ("group 3 reaches the ROM boot stack", replaced(GOOD_SECTIONS, ".esp_sdr_grp3", (".esp_sdr_grp3", G3, 0x1B000, "WA")),
     GOOD_SYMS, "reaches the ROM boot stack"),
    ("another section in group 3", GOOD_SECTIONS + ((".noinit_x", G3 + 0x1B00, 64, "WA"),), GOOD_SYMS, "is in group 3"),
    ("an image section across the group 0 end", GOOD_SECTIONS + ((".late", G1 - 16, 64, "WA"),), GOOD_SYMS,
     "reaches group 1"),
    ("no guard", GOOD_SECTIONS, without(without(GOOD_SYMS, "__esp_sdr_hdx_guard3"), "__esp_sdr_hdx_guard3_end"),
     "guard"),
    ("a guard of 4 bytes", GOOD_SECTIONS, replaced(GOOD_SYMS, "__esp_sdr_hdx_guard3_end",
     ("NOTYPE", "GLOBAL", "__esp_sdr_hdx_guard3_end", G3 + 4, 0)), "guard"),
    ("a guard not at the foot", GOOD_SECTIONS, replaced(replaced(GOOD_SYMS, "__esp_sdr_hdx_guard3",
     ("NOTYPE", "GLOBAL", "__esp_sdr_hdx_guard3", G3 + 64, 0)), "__esp_sdr_hdx_guard3_end",
     ("NOTYPE", "GLOBAL", "__esp_sdr_hdx_guard3_end", G3 + 128, 0)), "guard"),
    ("the libc arena in group 1", GOOD_SECTIONS, replaced(GOOD_SYMS, "_heap_sentry",
     ("NOTYPE", "GLOBAL", "_heap_sentry", G1 + 0x1000, 0)), "libc arena"),
])
def test_a_broken_layout_is_reported(what, sec, sym, message):
    bad = run_check(sec, sym)
    assert bad, what
    assert any(message in b for b in bad), (what, bad)


def test_the_start_up_buffer_must_be_at_the_start_of_group_1():
    # esp_sdr_diag16_ring_burst() lands there: anything else at the start of group 1 would be overwritten
    moved = replaced(GOOD_SYMS, "w4_mem_buf", ("OBJECT", "LOCAL", "w4_mem_buf", G1 + 0x40, 14400))
    assert any("w4_mem_buf" in b and "start of group 1" in b for b in run_check(sym=moved))
    # an image without the 80 MS/s mode has no such buffer
    assert run_check(sym=without(GOOD_SYMS, "w4_mem_buf")) == []


def test_the_libraries_own_objects_are_checked():
    # the ring's descriptors outside the receive mode's section: group 0 would keep them over a transmit run, but
    # the layout then has no room for them and the next group 0 build would not tell
    moved = tuple(("OBJECT", "LOCAL", "desc", G0 + 0x100, 1024) if r[2] == "desc" and r[0] == "OBJECT" else r
                  for r in GOOD_SYMS)
    assert any("desc" in b and "not in .esp_sdr_hdx_rx" in b for b in run_check(sym=moved))
    # the state in group 1, or anywhere but group 0: a transmit run overwrites groups 1 and 2, and the mode switch
    # and a stop from another core read and write it while they are not the receive mode's
    for name in ("st", "pool_ready", "ring_sem"):
        for where in (G1 + 0x200, G2 + 0x200, G3 + 0x200):
            bad_sym = tuple(("OBJECT", "LOCAL", name, where, 96) if r[2] == name else r for r in GOOD_SYMS)
            assert any(name in b and "not in group 0" in b for b in run_check(sym=bad_sym)), (name, hex(where))
    lock_away = tuple(("OBJECT", "GLOBAL", "esp_sdr_lock", G3 + 0x200, 20) if r[2] == "esp_sdr_lock" else r
                      for r in GOOD_SYMS)
    assert any("esp_sdr_lock" in b and "not in group 0" in b for b in run_check(sym=lock_away))
    gone = tuple(r for r in GOOD_SYMS if r[2] != "ring_sem")
    assert any("ring_sem not found" in b for b in run_check(sym=gone))
    # no diag16 in the image (the linker dropped it: an app that never starts the ring): nothing of it to misplace
    nolib = tuple(r for r in GOOD_SYMS if r[2] not in ("desc", "pool", "pool_ready", "ring_sem")
                  and not (r[2] == "st" and r[3] == G0 + 0x18000) and r[2] != "esp_sdr_diag16.c.obj")
    assert run_check(sym=nolib) == []
    # but the library's code with no such file name is a rename this check must learn
    assert any("esp_sdr_diag16.c" in b for b in run_check(sym=nolib + (("FUNC", "GLOBAL", "esp_sdr_diag16_run", 0x4002e000, 900),)))


def test_in_rx_names_of_the_application():
    stray = replaced(GOOD_SYMS, "cell_mem", ("OBJECT", "LOCAL", "cell_mem", G0 + 0x2000, 47104))
    assert any("cell_mem" in b and "not in .esp_sdr_hdx_rx" in b for b in run_check(sym=stray, in_rx=("cell_mem",)))
    assert any("nothing_here not found" in b for b in run_check(in_rx=("nothing_here",)))


def test_tx_check_is_as_before():
    # the transmit layout's check does not know the half duplex sections: groups 1 and 2 must be empty there
    s = tg.parse_sections(sections(*GOOD_SECTIONS))
    assert tg.check(s, {"_end": G0 + 0x1FE50, "_heap_sentry": G1})
    only_tx = tg.parse_sections(sections((".iram0.text", G0, 0x17514, "AX"), (".esp_sdr_grp3", G3, 0x1AED0, "WA")))
    assert tg.check(only_tx, {"_end": G0 + 0x1FE50, "_heap_sentry": G1}) == []


def fake_readelf(tmp_path, sec_text, sym_text):
    (tmp_path / "sec.txt").write_text(sec_text)
    (tmp_path / "sym.txt").write_text(sym_text)
    script = tmp_path / "readelf"
    script.write_text(textwrap.dedent(f"""\
        #!/bin/sh
        case "$1" in
        -SW) cat {tmp_path}/sec.txt;;
        -sW) cat {tmp_path}/sym.txt;;
        esac
        """))
    script.chmod(script.stat().st_mode | stat.S_IEXEC)
    return script


def test_command_line_pass_and_fail(tmp_path, monkeypatch, run_main, capsys):
    monkeypatch.setenv("READELF", str(fake_readelf(tmp_path, sections(*GOOD_SECTIONS), syms(*GOOD_SYMS))))
    assert run_main(tg, "zephyr.elf", "--hdx") == 0
    out = capsys.readouterr().out
    assert "PASS: group 1 holds the receive mode's data only (59392 B)" in out
    assert f"group 2 ({G2:#010x}): 131072 B of 131072" in out
    assert run_main(tg, "zephyr.elf", "--hdx", "--in-rx", "cell_mem", "--in-rx", "radio_thread") == 0
    assert run_main(tg, "zephyr.elf", "--hdx", "--in-rx", "missing") == 1
    assert "FAIL: missing not found" in capsys.readouterr().out
    # the transmit layout's check refuses what the half duplex layout is made of
    assert run_main(tg, "zephyr.elf", "--tx") == 1
    broken = replaced(GOOD_SECTIONS, ".esp_sdr_ring", (".esp_sdr_ring", G2, 0x10000, "WA"))
    monkeypatch.setenv("READELF", str(fake_readelf(tmp_path, sections(*broken), syms(*GOOD_SYMS))))
    assert run_main(tg, "zephyr.elf", "--hdx") == 1
    assert "not exactly group 2" in capsys.readouterr().out


def test_selftest(capsys):
    assert tg.selftest() == 0
    assert "selftest: ok" in capsys.readouterr().out


def test_the_script_runs_as_a_program(tmp_path):
    import subprocess
    import sys
    r = subprocess.run([sys.executable, str(REPO / "scripts/tcm_groups.py"), "--selftest"], capture_output=True, text=True)
    assert r.returncode == 0 and "ok" in r.stdout
