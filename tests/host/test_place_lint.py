# SPDX-License-Identifier: GPL-3.0-or-later
"""Placement goes through usage categories (include/esp_sdr/esp_sdr_place.h,
doc/dev/code-placement.md): no source names a region's attribute or section itself, apart from the
files that define the regions and the exceptions listed here."""

import re

import pytest

from conftest import REPO

DIRS = ("apps", "samples", "lib", "include", "tests", "drivers", "modules", "subsys")
SUFFIXES = (".c", ".h", ".S", ".cpp")

# The regions' own definitions, and what may name them directly.
EXEMPT = {
    # The macros and the attributes the regions expand to.
    "include/esp_sdr/esp_sdr_place.h",
    "include/esp_sdr/esp_sdr.h",
    # An extension's definitions of those attributes for its loader.
    "apps/multiapp/include/multiapp/ext.h",
    # They try the loader with IRAM_ATTR code itself.
    "apps/multiapp/ext/hello.c",
    "apps/multiapp/ext/hellofast.c",
}
# Unit tests build for the host (native_sim), where no region exists.
EXEMPT_DIRS = ("tests/unit/",)

RAW = re.compile(
    r"\b(IRAM_ATTR|DRAM_ATTR|EXT_RAM_BSS_ATTR|EXT_RAM_NOINIT_ATTR|ESP_SDR_HIGH_RAM"
    r"|ESP_SDR_HIGH_BUF_DEFINE|ESP_SDR_HIGH_STACK_DEFINE|ESP_SDR_PSRAM_BUF_DEFINE|__noinit"
    r"|ESP_SDR_RXMODE_ATTR|ESP_SDR_RXMODE_FIRST_ATTR)\b"
    r"|section\s*\(\s*\"\.(iram|dram|ext_ram|esp_sdr_high|esp_sdr_hdx|hdx_|noinit|text)"
    # the other ways to name a section: Zephyr's _SECTION_ATTR_IMPL(".name", n) and Z_GENERIC_SECTION(.name)
    r"|\b(_SECTION_ATTR_IMPL|Z_GENERIC_SECTION)\s*\(\s*\"?\.(iram|dram|ext_ram|esp_sdr_high|esp_sdr_hdx|hdx_|noinit|text)"
    r"|^\s*\.section\s+\"?\.(iram|text)"
)
# Placements of memory the loader does not initialize (the high region, the receive mode's group 1: NOLOAD output
# sections): an initializer on such an object is dropped without a sign.
NOLOAD_PLACEMENT = re.compile(
    r"\bESP_SDR_(RXMODE_ATTR|RXMODE_FIRST_ATTR|HIGH_RAM)\b"
    r"|\bESP_SDR_(DATA|DATA_F|DATA_F2|BUF_DEFINE|STACK_DEFINE_C)\s*\(\s*RXMODE(_FIRST)?\b"
    r"|\bESP_SDR_HIGH_(BUF|STACK)_DEFINE\b"
)
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)


def sources():
    for top in DIRS:
        base = REPO / top
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            rel = path.relative_to(REPO).as_posix()
            if path.suffix in SUFFIXES and path.is_file() and "/build" not in rel:
                yield rel, path


def raw_sites(text):
    """(line, text) of every raw placement in a source, comments left out."""
    code = COMMENT.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)
    for n, line in enumerate(code.splitlines(), 1):
        if RAW.search(line):
            yield n, line.strip()


def initializer_sites(text):
    """(line, text) of every object that has an initializer after a placement in a not initialized region."""
    code = COMMENT.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)
    for m in NOLOAD_PLACEMENT.finditer(code):
        # the category forms end inside the macro's arguments, the others before them
        depth = 1 if "(" in m.group(0) else 0
        for j in range(m.end(), len(code)):
            ch = code[j]
            if ch in "({[":
                depth += 1
            elif ch in ")}]":
                depth -= 1
                if depth < 0:
                    break
            elif depth == 0 and ch == ";":
                break
            elif depth == 0 and ch == "=" and code[j + 1:j + 2] != "=" and code[j - 1:j] not in "=!<>":
                n = code.count("\n", 0, m.start()) + 1
                yield n, code[m.start():j + 1].strip().splitlines()[0]
                break


def test_raw_sites_match_their_own_pattern():
    assert list(raw_sites("static IRAM_ATTR void f(void);")) != []
    assert list(raw_sites('int x __attribute__((section(".ext_ram.bss")));')) != []
    assert list(raw_sites('\t.section .iram1.f, "ax"')) != []
    assert list(raw_sites("/* IRAM_ATTR in a comment */ int y;")) == []
    assert list(raw_sites("static ESP_SDR_DATA(BULK, z) int z[4];")) == []


def test_other_spellings_of_a_section_are_raw_too():
    assert list(raw_sites('static char c[8] _SECTION_ATTR_IMPL(".esp_sdr_hdx_rx", 3);')) != []
    assert list(raw_sites('static char c[8] Z_GENERIC_SECTION(.esp_sdr_hdx_rx);')) != []
    assert list(raw_sites('static char c[8] Z_GENERIC_SECTION(.esp_sdr_high) ;')) != []
    assert list(raw_sites("static char c[8] ESP_SDR_RXMODE_ATTR;")) != []
    # a section of the application's own is none of this
    assert list(raw_sites('static char c[8] Z_GENERIC_SECTION(.my_section);')) == []


@pytest.mark.parametrize("src, flagged", [
    ("static uint8_t x[4] ESP_SDR_DATA_F(RXMODE, x, NOINIT) = {1};", True),
    ("static uint8_t x[4] ESP_SDR_DATA_F(RXMODE, x, NOINIT);", False),
    ("static ESP_SDR_DATA_F2(RXMODE, sk, NOINIT, ATOMIC) struct { int a; } sk;", False),
    ("static ESP_SDR_DATA_F2(RXMODE, sk, NOINIT, ATOMIC) struct { int a; } sk = {.a = 1};", True),
    ("ESP_SDR_BUF_DEFINE(RXMODE, uint8_t, b, [4], 4, NOINIT) = {0};", True),
    ("ESP_SDR_BUF_DEFINE(RXMODE, uint8_t, b, [4], 4, NOINIT);", False),
    ("static int x ESP_SDR_DATA_F(RXMODE, x, NOINIT), y = 2;", True),
    ("static int x ESP_SDR_HIGH_RAM = 5;", True),
    ("static int x ESP_SDR_HIGH_RAM;", False),
    ("ESP_SDR_HIGH_BUF_DEFINE(uint8_t, b, [4], 4) = {1};", True),
    # other categories and what follows the statement are not this rule's
    ("static int x ESP_SDR_DATA_F(STATE, x, NOINIT) = 3;", False),
    ("static uint8_t x[4] ESP_SDR_DATA_F(RXMODE_FIRST, x, NOINIT) = {1};", True),
    ("static uint8_t x[4] ESP_SDR_DATA_F(RXMODE_FIRST, x, NOINIT);", False),
    ("static int x ESP_SDR_DATA_F(RXMODE, x, NOINIT); static int y = 3;", False),
    ("static int x ESP_SDR_DATA_F(RXMODE, x, NOINIT); void f(void) { x = 3; if (x == 3) {} }", False),
    ("static int x ESP_SDR_DATA_F(RXMODE, x, NOINIT) /* = 3 */;", False),
])
def test_an_initializer_after_a_not_initialized_placement_is_found(src, flagged):
    assert (list(initializer_sites(src)) != []) == flagged, src


def test_no_initializer_on_memory_the_loader_does_not_initialize():
    found = []
    for rel, path in sources():
        if rel in EXEMPT or rel.startswith(EXEMPT_DIRS):
            continue
        for n, line in initializer_sites(path.read_text(errors="replace")):
            found.append(f"{rel}:{n}: {line}")
    assert found == [], "an initializer on an object in a NOLOAD region is dropped; set it in code:\n" + "\n".join(found)


def test_the_receive_mode_region_is_reached_by_its_category_only():
    # the half duplex layout's group 1 (esp_sdr_txmem_s31.ld): a raw section name is a raw placement ...
    assert list(raw_sites('static char c[8] __attribute__((section(".esp_sdr_hdx_rx.4")));')) != []
    assert list(raw_sites('#define HDX_RX __attribute__((section(".hdx_rx")))')) != []
    assert list(raw_sites('static char c[8] __attribute__((section(".esp_sdr_hdx_rx")));')) != []
    assert list(raw_sites("static char c[8] ESP_SDR_RXMODE_FIRST_ATTR;")) != []
    # ... and the category, the buffer and the stack forms are the rule
    assert list(raw_sites("static uint8_t cell_mem[8] ESP_SDR_DATA_F(RXMODE, cell_mem, NOINIT);")) == []
    assert list(raw_sites("static uint8_t first[8] ESP_SDR_DATA_F(RXMODE_FIRST, first, NOINIT);")) == []
    assert list(raw_sites("ESP_SDR_STACK_DEFINE_C(RXMODE, radio_stack, 4096);")) == []
    assert list(raw_sites("ESP_SDR_BUF_DEFINE(RXMODE, uint8_t, hdr_pool, [8], 64, NOINIT);")) == []


def test_no_raw_placement_outside_the_regions():
    found = []
    for rel, path in sources():
        if rel in EXEMPT or rel.startswith(EXEMPT_DIRS):
            continue
        for n, line in raw_sites(path.read_text(errors="replace")):
            found.append(f"{rel}:{n}: {line}")
    assert found == [], "raw placement, use ESP_SDR_CODE()/ESP_SDR_DATA():\n" + "\n".join(found)
