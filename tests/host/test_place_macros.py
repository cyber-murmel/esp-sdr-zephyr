# SPDX-License-Identifier: GPL-3.0-or-later
"""include/zsdr/zsdr_place.h under the host preprocessor: categories, rules, pins, scopes,
file pins, flag checks, the assembler form and the builds that place nothing. Stub headers stand
for the Espressif attributes, so that each region's expansion shows by name."""

import shutil
import subprocess
import textwrap

import pytest

from conftest import REPO

CC = shutil.which("cc") or shutil.which("gcc")
pytestmark = pytest.mark.skipif(CC is None, reason="no host C compiler")

STUBS = {
    "esp_attr.h": """
        #define IRAM_ATTR IRAM(__COUNTER__)
        #define DRAM_ATTR DRAM(__COUNTER__)
        #define EXT_RAM_BSS_ATTR EXTBSS(__COUNTER__)
        #define EXT_RAM_NOINIT_ATTR EXTNOINIT(__COUNTER__)
        """,
    "zephyr/kernel.h": """
        #define __aligned(x) ALIGNED(x)
        """,
    "zephyr/linker/section_tags.h": """
        #define __noinit NOINIT(__COUNTER__)
        """,
    "zsdr/zsdr.h": """
        #define ZSDR_HIGH_RAM HIGHSEC
        #define ZSDR_HIGH_BUF_DEFINE(t, n, d, a) HIGHBUF(t, n, d, a)
        #define ZSDR_PSRAM_BUF_DEFINE(t, n, d, a) PSRAMBUF(t, n, d, a)
        #define ZSDR_HIGH_STACK_DEFINE(n, s) HIGHSTACK(n, s)
        """,
}

RULES = """
    #define ZSDR_PLACE_PACED_SAMPLE ZSDR_IRAM
    #define ZSDR_PLACE_PACED_CHUNK ZSDR_IRAM
    #define ZSDR_PLACE_PACED_EVENT ZSDR_FLASH
    #define ZSDR_PLACE_SAMPLE ZSDR_FLASH
    #define ZSDR_PLACE_CHUNK ZSDR_IRAM
    #define ZSDR_PLACE_EVENT ZSDR_HOTBLOCK
    #define ZSDR_PLACE_STATE ZSDR_HIGH
    #define ZSDR_PLACE_BULK ZSDR_PSRAM
    #define ZSDR_PLACE_TABLE ZSDR_DRAM
    #define ZSDR_PLACE_STACK ZSDR_HIGH
    #define ZSDR_PIN_CODE_le_feed ZSDR_IRAM
    #define ZSDR_PIN_CODE_unpinned ZSDR_RULE
    #define ZSDR_PIN_DATA_lut ZSDR_DEFAULT
    #define ZSDR_PIN_DATA_stage ZSDR_DRAM
    #define ZSDR_PIN_DATA_tx_dac_stage ZSDR_DEFAULT
    #define ZSDR_PIN_DATA_heap ZSDR_PSRAM_NOINIT
    #define ZSDR_PIN_DATA_raw ZSDR_PSRAM_FILE
    #define ZSDR_PLACE_link_SAMPLE ZSDR_IRAM
    #define ZSDR_PIN_CODE_link_emit16 ZSDR_FLASH
    #define ZSDR_PIN_CODE_bad_code ZSDR_DEFAULT
    #define ZSDR_PIN_DATA_bad_data ZSDR_IRAM
    """


def expand(tmp_path, src, defines=("CONFIG_SOC_FAMILY_ESPRESSIF_ESP32",), rules=RULES, asm=False):
    """{label: expansion} of the lines `label: text` of src, or the failure's stderr."""
    for name, text in STUBS.items():
        p = tmp_path / "stubs" / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(textwrap.dedent(text))
    (tmp_path / "zsdr_place_rules.h").write_text(textwrap.dedent(rules))
    f = tmp_path / ("t.S" if asm else "t.c")
    f.write_text("#include <zsdr/zsdr_place.h>\n" + textwrap.dedent(src))
    cmd = [CC, "-E", "-P", "-I", str(tmp_path / "stubs"), "-I", str(REPO / "include"),
           "-I", str(tmp_path), *[f"-D{d}" for d in defines]]
    if asm:
        cmd += ["-x", "assembler-with-cpp"]
    r = subprocess.run(cmd + [str(f)], capture_output=True, text=True)
    if r.returncode:
        return r.stderr
    out = {}
    for line in r.stdout.splitlines():
        if ":" in line:
            label, _, text = line.partition(":")
            out[label.strip()] = " ".join(text.split())
    return out


def test_rules_pins_and_fixed_categories(tmp_path):
    got = expand(tmp_path, """
        A: ZSDR_CODE(PACED_SAMPLE, ring_loop)
        B: ZSDR_CODE(SAMPLE, demod)
        C: ZSDR_CODE(SAMPLE, le_feed)
        D: ZSDR_CODE(SAMPLE, unpinned)
        E: ZSDR_CODE(NOCACHE, park)
        F: ZSDR_CODE(COLD, init)
        G: ZSDR_CODE(EVENT, acquire)
        H: ZSDR_CODE(CHUNK, poll)
        """)
    assert got["A"].startswith("IRAM(")       # the category's rule
    assert got["B"] == ""                      # flash: no attribute
    assert got["C"].startswith("IRAM(")       # a pin beats the rule
    assert got["D"] == ""                      # ZSDR_RULE: no pin
    assert got["E"].startswith("IRAM(")       # NOCACHE: always IRAM
    assert got["F"] == ""                      # COLD: always flash
    assert got["G"] == ""                      # the hot block without CONFIG_ZSDR_HOT_TEXT
    assert got["H"].startswith("IRAM(")


def test_hot_block_with_the_block_built(tmp_path):
    got = expand(tmp_path, "G: ZSDR_CODE(EVENT, acquire)\n",
                 defines=("CONFIG_SOC_FAMILY_ESPRESSIF_ESP32", "CONFIG_ZSDR_HOT_TEXT"))
    assert got["G"].startswith('__attribute__((section(".text.zsdr_hot."')


def test_data_regions_buffers_and_stacks(tmp_path):
    got = expand(tmp_path, """
        G: ZSDR_DATA_F(STATE, rs, NOINIT)
        H: ZSDR_DATA(BULK, cap)
        I: ZSDR_DATA(TABLE, lut)
        J: ZSDR_DATA(TABLE, other)
        K: ZSDR_BUF_DEFINE(BULK, int16_t, buf, [64], 16, NONE)
        L: ZSDR_STACK_DEFINE(ring_stack, 1536)
        M: ZSDR_DATA_F(BULK, heap, NOINIT)
        N: ZSDR_BUF_DEFINE(STATE, uint8_t, area, [32], 4, NOINIT)
        O: ZSDR_DATA(BULK, raw)
        """)
    assert got["G"] == "HIGHSEC"
    assert got["H"].startswith("EXTBSS(")
    assert got["I"] == ""
    assert got["J"].startswith("DRAM(")
    assert got["K"] == "PSRAMBUF(int16_t, buf, [64], 16)"
    assert got["L"] == "HIGHSTACK(ring_stack, 1536)"
    assert got["M"].startswith("EXTNOINIT(")
    assert got["N"] == "HIGHBUF(uint8_t, area, [32], 4)"
    assert got["O"] == '__attribute__((section(".ext_ram.bss")))'


def test_tokens_that_are_macros_stay_tokens(tmp_path):
    got = expand(tmp_path, """
        #define CHUNK 64
        #define STATE 3
        #define NOINIT 7
        #define ring 9
        #define SAMPLE 1
        #define le_feed 2
        C1: ZSDR_CODE(CHUNK, f)
        C2: ZSDR_DATA_F(STATE, ring, NOINIT)
        C3: ZSDR_CODE(SAMPLE, le_feed)
        """)
    assert got["C1"].startswith("IRAM(")
    assert got["C2"] == "HIGHSEC"
    assert got["C3"].startswith("IRAM(")


def test_file_pins_and_scopes(tmp_path):
    got = expand(tmp_path, """
        #define ZSDR_PLACE_FILE tx_dac
        Q1: ZSDR_DATA_F(STATE, stage, NOINIT)
        Q2: ZSDR_DATA_F(STATE, rs, NOINIT)
        """)
    assert got == {"Q1": "", "Q2": "HIGHSEC"}  # the file's pin beats the plain one
    got = expand(tmp_path, "Q3: ZSDR_DATA_F(STATE, stage, NOINIT)\n")
    assert got["Q3"].startswith("DRAM(")
    src = "S1: ZSDR_CODE(SAMPLE, fft)\nS2: ZSDR_CODE(SAMPLE, emit16)\n"
    got = expand(tmp_path, src, defines=("CONFIG_SOC_FAMILY_ESPRESSIF_ESP32",
                                         "ZSDR_PLACE_SCOPE=link"))
    assert got["S1"].startswith("IRAM(")      # the scope's rule
    assert got["S2"] == ""                     # the scope's pin
    assert expand(tmp_path, src) == {"S1": "", "S2": ""}  # another scope: the SoC's rule


HDX = ("CONFIG_SOC_FAMILY_ESPRESSIF_ESP32", "CONFIG_ZSDR_S31_HDX")


def test_receive_mode_category_in_the_half_duplex_layout(tmp_path):
    src = """
        R1: ZSDR_DATA_F(RXMODE, cells, NOINIT)
        R2: ZSDR_DATA_F2(RXMODE, rthread, NOINIT, ATOMIC)
        R3: ZSDR_DATA_F2(RXMODE, descs, NOINIT, DMA)
        R4: ZSDR_BUF_DEFINE(RXMODE, uint8_t, hdr_pool, [64], 64, NOINIT)
        R5: ZSDR_STACK_DEFINE_C(RXMODE, radio_stack, 4096)
        R6: ZSDR_STACK_DEFINE(ring_stack, 1536)
        R7: ZSDR_DATA(BULK, cap)
        """
    got = expand(tmp_path, src, defines=HDX)
    sec = '__attribute__((section(".zsdr_hdx_rx."'
    assert got["R1"].startswith(sec)
    assert got["R2"].startswith(sec) and got["R3"].startswith(sec)
    assert got["R4"].startswith("static uint8_t hdr_pool [64] ALIGNED(64) " + sec)
    assert got["R5"].startswith("static Z_KERNEL_STACK_DEFINE_IN(radio_stack, 4096, " + sec)
    # the other categories are where their rules put them
    assert got["R6"] == "HIGHSTACK(ring_stack, 1536)"
    assert got["R7"].startswith("EXTBSS(")
    # one input section per object, named by the counter
    assert got["R1"] != got["R2"]


def test_the_first_object_of_the_receive_mode_data_has_the_exact_section_name(tmp_path):
    # RXMODE_FIRST: the unnumbered input section zsdr_txmem_s31.ld takes before the numbered ones
    got = expand(tmp_path, """
        F1: ZSDR_DATA_F(RXMODE_FIRST, w4, NOINIT)
        F2: ZSDR_BUF_DEFINE(RXMODE_FIRST, uint8_t, w4b, [64], 64, NOINIT)
        F3: ZSDR_DATA_F2(RXMODE_FIRST, w4c, NOINIT, DMA)
        N1: ZSDR_DATA_F(RXMODE, cells, NOINIT)
        """, defines=HDX)
    assert got["F1"] == '__attribute__((section(".zsdr_hdx_rx")))'
    assert got["F2"] == 'static uint8_t w4b [64] ALIGNED(64) __attribute__((section(".zsdr_hdx_rx")))'
    assert got["F3"] == got["F1"]
    assert got["N1"].startswith('__attribute__((section(".zsdr_hdx_rx."'), "the numbered ones stay numbered"
    # elsewhere it is ordinary memory, as RXMODE is
    got = expand(tmp_path, "F1: ZSDR_DATA_F(RXMODE_FIRST, w4, NOINIT)\nF2: ZSDR_BUF_DEFINE(RXMODE_FIRST, uint8_t, w4b, [64], 64, NOINIT)\n")
    assert got["F1"] == "" and got["F2"] == "static uint8_t w4b [64] ALIGNED(64)"


@pytest.mark.parametrize("line, message", [
    ("X: ZSDR_DATA(RXMODE_FIRST, x)", "needs NOINIT"),
    ("X: ZSDR_DATA_F(RXMODE_FIRST, x, DMA)", "needs NOINIT"),
    ("X: ZSDR_STACK_DEFINE_C(RXMODE_FIRST, x, 1024)", "a data region for code"),
    ("X: ZSDR_CODE(SAMPLE, rx_code)", "a data region for code"),
])
def test_the_first_object_category_has_the_receive_mode_checks(tmp_path, line, message):
    got = expand(tmp_path, line + "\n", defines=HDX, rules=RULES + "#define ZSDR_PIN_CODE_rx_code ZSDR_RXMODE_FIRST\n")
    assert isinstance(got, str) and message in got


def test_the_first_object_region_without_the_layout_is_refused(tmp_path):
    rules = RULES + "#define ZSDR_PLACE_RXMODE_FIRST ZSDR_RXMODE_FIRST\n"
    got = expand(tmp_path, "X: ZSDR_DATA_F(RXMODE_FIRST, x, NOINIT)\n", rules=rules)
    assert isinstance(got, str) and "without CONFIG_ZSDR_S31_HDX" in got


def test_receive_mode_category_elsewhere_is_ordinary_memory(tmp_path):
    got = expand(tmp_path, """
        R1: ZSDR_DATA_F(RXMODE, cells, NOINIT)
        R2: ZSDR_DATA_F2(RXMODE, rthread, NOINIT, ATOMIC)
        R4: ZSDR_BUF_DEFINE(RXMODE, uint8_t, hdr_pool, [64], 64, NOINIT)
        R5: ZSDR_STACK_DEFINE_C(RXMODE, radio_stack, 4096)
        """)
    assert got["R1"] == got["R2"] == ""
    assert got["R4"] == "static uint8_t hdr_pool [64] ALIGNED(64)"
    assert got["R5"] == "static K_KERNEL_STACK_DEFINE(radio_stack, 4096)"


def test_receive_mode_rule_pin_and_override(tmp_path):
    # an app can say otherwise: a rule for the category, a pin for one object, in either layout
    rules = RULES + """
    #define ZSDR_PIN_DATA_ring_stack ZSDR_RXMODE
    """
    got = expand(tmp_path, "P1: ZSDR_STACK_DEFINE(ring_stack, 1536)\nP2: ZSDR_DATA_F(RXMODE, x, NOINIT)\n",
                 defines=HDX, rules=rules)
    assert got["P1"].startswith("static Z_KERNEL_STACK_DEFINE_IN(ring_stack, 1536, __attribute__((section(")
    assert got["P2"].startswith('__attribute__((section(".zsdr_hdx_rx."')
    got = expand(tmp_path, "P2: ZSDR_DATA_F(RXMODE, x, NOINIT)\n", defines=HDX,
                 rules=RULES + "#define ZSDR_PLACE_RXMODE ZSDR_DEFAULT\n")
    assert got["P2"] == ""
    got = expand(tmp_path, "P2: ZSDR_DATA_F(RXMODE, x, NOINIT)\n", defines=HDX,
                 rules=RULES + "#define ZSDR_PLACE_RXMODE ZSDR_DEFAULT\n#define ZSDR_PIN_DATA_x ZSDR_RXMODE\n")
    assert got["P2"].startswith('__attribute__((section(".zsdr_hdx_rx."'), "a pin beats the rule"


@pytest.mark.parametrize("line", [
    "X: ZSDR_DATA_F(RXMODE, x, NOINIT)",
    "X: ZSDR_DATA_F2(RXMODE, x, NOINIT, ATOMIC)",
    "X: ZSDR_BUF_DEFINE(RXMODE, uint8_t, x, [4], 4, NOINIT)",
    "X: ZSDR_STACK_DEFINE_C(RXMODE, x, 1024)",
    "X: ZSDR_DATA_F(STATE, x, NOINIT)",
    "X: ZSDR_STACK_DEFINE(x, 1024)",
])
def test_the_receive_mode_region_without_the_layout_is_refused(tmp_path, line):
    # a rule or a pin that names the region in an image that does not have it would leave orphan sections
    rules = RULES + """
    #define ZSDR_PLACE_RXMODE ZSDR_RXMODE
    #define ZSDR_PLACE_STATE ZSDR_RXMODE
    #define ZSDR_PLACE_STACK ZSDR_RXMODE
    """
    got = expand(tmp_path, line + "\n", rules=rules)
    assert isinstance(got, str) and "without CONFIG_ZSDR_S31_HDX" in got, line
    # with the layout it is placed
    got = expand(tmp_path, line + "\n", defines=HDX, rules=rules)
    assert isinstance(got, dict) and ".zsdr_hdx_rx." in got["X"]


@pytest.mark.parametrize("line, message", [
    ("X: ZSDR_DATA(RXMODE, x)", "needs NOINIT"),
    ("X: ZSDR_DATA_F(RXMODE, x, DMA)", "needs NOINIT"),
    ("X: ZSDR_DATA_F(RXMODE, x, ATOMIC)", "needs NOINIT"),
    ("X: ZSDR_BUF_DEFINE(RXMODE, int, x, [4], 4, NONE)", "needs NOINIT"),
    ("X: ZSDR_CODE(SAMPLE, rx_code)", "a data region for code"),
])
def test_receive_mode_clashes_stop_the_build(tmp_path, line, message):
    got = expand(tmp_path, line + "\n", defines=HDX, rules=RULES + "#define ZSDR_PIN_CODE_rx_code ZSDR_RXMODE\n")
    assert isinstance(got, str) and message in got


@pytest.mark.parametrize("line, message", [
    ("X: ZSDR_DATA(SCRATCH, x)", "no ZSDR_PLACE_ rule"),
    ("X: ZSDR_DATA(STATE, x)", "needs NOINIT"),
    ("X: ZSDR_DATA_F(BULK, x, DMA)", "DMA data outside internal RAM"),
    ("X: ZSDR_DATA_F(BULK, x, ATOMIC)", "ATOMIC data in PSRAM"),
    ("X: ZSDR_DATA_F2(BULK, x, NOINIT, DMA)", "DMA data outside internal RAM"),
    ("X: ZSDR_DATA_F2(STATE, x, DMA, NOINIT)", "needs NOINIT"),
    ("X: ZSDR_CODE(SAMPLE, bad_code)", "a data region for code"),
    ("X: ZSDR_DATA(TABLE, bad_data)", "a data region for code"),
    ("X: ZSDR_BUF_DEFINE(STATE, int, x, [4], 4, NONE)", "needs NOINIT"),
])
def test_clashes_stop_the_build(tmp_path, line, message):
    got = expand(tmp_path, line + "\n")
    assert isinstance(got, str) and message in got


def test_assembler_sections(tmp_path):
    got = expand(tmp_path, """
        A1: ZSDR_ASM_SECTION(PACED_SAMPLE, ubt_pack8)
        A2: ZSDR_ASM_SECTION(SAMPLE, chancap_pie)
        A3: ZSDR_ASM_SECTION(NOCACHE, crash_dx)
        A4: ZSDR_ASM_SECTION(SAMPLE, le_feed)
        """, asm=True)
    assert got["A1"] == '.section ".iram1.ubt_pack8", "ax"'
    assert got["A2"] == '.section ".text.chancap_pie", "ax"'
    assert got["A3"] == '.section ".iram1.crash_dx", "ax"'
    assert got["A4"] == '.section ".iram1.le_feed", "ax"'


def test_other_targets_place_nothing(tmp_path):
    got = expand(tmp_path, """
        A: ZSDR_CODE(PACED_SAMPLE, ring_loop)
        B: ZSDR_DATA_F(STATE, rs, NOINIT)
        C: ZSDR_BUF_DEFINE(BULK, int16_t, buf, [64], 16, NONE)
        D: ZSDR_STACK_DEFINE(ring_stack, 1536)
        E: ZSDR_DATA(SCRATCH, no_rule_needed)
        """, defines=())
    assert got["A"] == got["B"] == got["E"] == ""
    # The source's own includes define __aligned and the stack macro there.
    assert got["C"] == "static int16_t buf [64] __aligned(16)"
    assert got["D"] == "static K_KERNEL_STACK_DEFINE(ring_stack, 1536)"


def test_region_probe_for_tools(tmp_path):
    got = expand(tmp_path, """
        R1: ZSDR_REGION_CODE(SAMPLE, le_feed)
        R2: ZSDR_REGION_CODE(SAMPLE, demod)
        R3: ZSDR_REGION_CODE(NOCACHE, park)
        R4: ZSDR_REGION_CODE(COLD, init)
        R5: ZSDR_REGION_CODE(EVENT, acquire)
        """)
    assert got == {"R1": "ZSDR_IRAM", "R2": "ZSDR_FLASH", "R3": "ZSDR_IRAM",
                   "R4": "ZSDR_FLASH", "R5": "ZSDR_HOTBLOCK"}
