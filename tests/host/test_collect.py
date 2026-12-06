# SPDX-License-Identifier: GPL-3.0-or-later
"""nix/collect.py: where a release image puts multiapp's FAT volume, and what an S31 image may load."""

import re
import struct
import subprocess

import pytest

from conftest import REPO, load

collect = load("nix/collect.py")

# What dtc writes into the build's zephyr.dts for the partition (comments after the statements, as it does).
DTS = """\
	fat_partition: partition@{unit} {{
		compatible = "zephyr,mapped-partition"; /* in partitions.dtsi:20 */
		label = "fat";                          /* in partitions.dtsi:21 */
		reg = < {offset} {size} >;            /* in partitions.dtsi:22 */
	}};
"""
RUNNERS = """\
args:
  esp32:
  - --esp-app-address={address}
  - --esp-flash-mode=dio
  - --esp-flash-freq=80m
  - --esp-flash-size=16MB
"""


PADDR = 0x42000000


def elf(*segments):
    """A 32-bit little-endian ELF file with these PT_LOAD segments: (address, file size, memory size)."""
    header = b"\x7fELF\x01\x01\x01" + bytes(9) + struct.pack("<HHIIIIIHHHHHH", 2, 243, 1, 0, 52, 0, 0, 52, 32,
                                                                len(segments) + 1, 0, 0, 0)
    # A PT_RISCV_ATTRIBUTES first, as in the real files. The physical address is not the virtual one (the
    # load address of .data is in the flash image), so that a check which reads the wrong one fails.
    ph = struct.pack("<8I", 0x70000003, 0, 0, 0, 0x65, 0, 4, 1)
    return header + ph + b"".join(struct.pack("<8I", 1, 0, a, PADDR + a, f, m, 6, 4) for a, f, m in segments)


# MCUboot's second stage in the ESP32-S31's SRAM, as build/mcuboot/zephyr/zephyr.elf of every S31 image has it:
# data (with .noinit and .bss) from 0x2f03f250, code from 0x2f05ab00, the loader up to 0x2f0785b0
MCUBOOT = elf((0x2F03F250, 0x162C, 0x98D4), (0x2F05AB00, 0xA642, 0xA642), (0x2F0763B0, 0, 0x40),
              (0x2F0763F0, 0x6A0, 0x6A0), (0x2F076FB0, 0x1600, 0x1600))
# An image: code and data at the start of the SRAM, its bss, and the receive ring and the DAC banks over
# MCUboot's place (they are not loaded: the image owns the SRAM when it runs)
APP = elf((0x2F000000, 0xE844, 0xE880), (0x2F011100, 0, 0x5000), (0x2F040000, 0, 0x20000), (0x2F060000, 0, 0x1A010))


@pytest.fixture(autouse=True)
def no_cmake(monkeypatch):
    """The reports need a real build (cmake, size_report): the tests that are not about them skip it."""
    monkeypatch.setattr(collect, "size_reports", lambda *a: None)


def sysbuild(tmp_path, dts, mcuboot_address, app_address, app_elf=APP, mcuboot_elf=MCUBOOT):
    """A sysbuild directory of multiapp as west builds it: MCUboot, the app, its FAT volume."""
    build = tmp_path / "build"
    for name, address in (("mcuboot", mcuboot_address), ("multiapp", app_address)):
        zephyr = build / name / "zephyr"
        zephyr.mkdir(parents=True)
        (zephyr / "zephyr.elf").write_bytes(mcuboot_elf if name == "mcuboot" else app_elf)
        for f in ("zephyr.bin", ".config", "zephyr.map"):
            (zephyr / f).write_bytes(name.encode())
        (zephyr / "runners.yaml").write_text(RUNNERS.format(address=address))
    (build / "multiapp/zephyr/zephyr.dts").write_text(dts)
    (build / "multiapp/multiapp_fat.img").write_bytes(b"fat")
    (build / "domains.yaml").write_text("default: multiapp\nflash_order:\n  - mcuboot\n  - multiapp\n")
    return build


def flash_args(tmp_path, monkeypatch, dts, mcuboot_address, app_address, chip, app_elf=APP, mcuboot_elf=MCUBOOT):
    monkeypatch.setattr(subprocess, "run", lambda *a, **k: None)  # esptool merge-bin
    monkeypatch.setattr("sys.argv", ["collect.py", str(sysbuild(tmp_path, dts, mcuboot_address, app_address, app_elf, mcuboot_elf)),
                                     "multiapp", chip, str(tmp_path / "out")])
    collect.main()
    lines = (tmp_path / "out/flash_args").read_text().splitlines()[1:]
    return dict(reversed(line.split()) for line in lines)  # file -> offset


def test_fat_volume_follows_the_partition_of_the_board(tmp_path, monkeypatch):
    """The ESP32-S31's table (lib/app_common/dts/partitions_s31.dtsi) has it at 0x800000: 0x400000 is in
    the update slot there, and the image written at 0x400000 covers the slot and the real partition."""
    offsets = flash_args(tmp_path, monkeypatch, DTS.format(unit="800000", offset="0x800000", size="0x800000"),
                         "0x2000", "0x10000", "esp32s31")
    assert offsets == {"mcuboot.bin": "0x2000", "multiapp.bin": "0x10000", "multiapp_fat.img": "0x800000"}


def test_fat_volume_on_the_esp32s3(tmp_path, monkeypatch):
    offsets = flash_args(tmp_path, monkeypatch, DTS.format(unit="400000", offset="0x400000", size="0x400000"),
                         "0x0", "0x20000", "esp32s3")
    assert offsets["multiapp_fat.img"] == "0x400000"


def test_no_fat_partition_stops(tmp_path):
    (tmp_path / "zephyr.dts").write_text("/ { };\n")
    with pytest.raises(SystemExit, match="no fat_partition"):
        collect.fat_offset(tmp_path)


@pytest.mark.parametrize("dtsi", ["partitions.dtsi", "partitions_s31.dtsi"])
def test_fat_offset_reads_what_the_dtsi_says(tmp_path, dtsi):
    """The dtsi that multiapp's boards include and the offset collect.py takes from the devicetree it
    produces agree (here the node as the dtsi has it, which dtc copies into zephyr.dts)."""
    text = (REPO / ("lib/app_common/dts" if dtsi == "partitions_s31.dtsi" else "apps/multiapp/boards") / dtsi).read_text()
    node = re.search(r"fat_partition: partition@(\w+) \{.*?reg = <(0x\w+) (DT_SIZE_M\(\d+\)|0x\w+)>", text, re.S)
    assert node and node.group(1) == node.group(2).removeprefix("0x")
    (tmp_path / "zephyr.dts").write_text(DTS.format(unit=node.group(1), offset=node.group(2), size="0x400000"))
    assert collect.fat_offset(tmp_path) == node.group(2)


S31_DTS = DTS.format(unit="800000", offset="0x800000", size="0x800000")
CODE = (0x2F000000, 0xE844, 0xE880)


@pytest.mark.parametrize("segment, fits", [
    ((0x2F03E000, 0x1250, 0x1250), True),    # ends where MCUboot's data starts
    ((0x2F03E000, 0x1251, 0x1251), False),   # one byte into it
    ((0x2F050000, 0x10, 0x10), False),       # between its data and its code: the span counts, as a whole
    ((0x2F05AB00, 0x10, 0x10), False),       # over its code
    ((0x2F0785B0, 0x100, 0x100), False),     # after its loader: the stack margin that the bootloader keeps
    ((0x2F07B000, 0x10, 0x10), False),       # the ROM's boot stack
    ((0x2F07D000, 0x10, 0x10), False),       # the second CPU's boot stack, the ROM's .bss and .data
    ((0x2F07FFF0, 0x10, 0x10), False),       # the last bytes of the SRAM
    ((0x2F080000, 0x10, 0x10), True),        # not the SRAM
    ((0x40000000, 0x1000, 0x1000), True),    # the flash's address space
    ((0x2F040000, 0, 0x3A010), True),        # the receive ring: nothing loaded
    ((0x2F07A000, 0, 0x6000), True),         # a bss up to the end of the SRAM: nothing loaded
])
def test_loaded_content_over_mcuboot_stops_an_s31_image(tmp_path, monkeypatch, segment, fits):
    """While the ROM and MCUboot load the image, MCUboot's second stage (from 0x2f03f250), the ROM's stacks, .bss
    and .data (to 0x2f080000) are in the SRAM: a segment with file content there stops the build, though
    upstream only keeps the loader segments intact (the linker's region ends at the loader)."""
    app = elf(CODE, segment)
    if fits:
        offsets = flash_args(tmp_path, monkeypatch, S31_DTS, "0x2000", "0x20000", "esp32s31", app)
        assert offsets["multiapp_fat.img"] == "0x800000"
    else:
        with pytest.raises(SystemExit, match=r"loaded content at 0x2f\w+\+0x\w+ is in the SRAM of MCUboot and the ROM, "
                                             r"0x2f03f250\.\.0x2f080000"):
            flash_args(tmp_path, monkeypatch, S31_DTS, "0x2000", "0x20000", "esp32s31", app)


@pytest.mark.parametrize("mcuboot", [
    elf((0x40000000, 0x1000, 0x1000)),                                   # not in the SRAM
    elf((0x2F080000, 0x1000, 0x1000)),                                   # above it
    elf(),                                                               # no segment at all
])
def test_no_mcuboot_in_the_sram_stops(tmp_path, monkeypatch, mcuboot):
    """Without an MCUboot segment in the SRAM there is nothing to check against: the build stops, it does not pass."""
    with pytest.raises(SystemExit, match=r"no segment in the SRAM \(0x2f000000\.\.0x2f080000\)"):
        flash_args(tmp_path, monkeypatch, S31_DTS, "0x2000", "0x20000", "esp32s31", APP, mcuboot)


@pytest.mark.parametrize("domains", [None, "default: multiapp\nflash_order:\n  - multiapp\n"])
def test_an_s31_build_without_mcuboot_stops(tmp_path, monkeypatch, domains):
    """A plain build, or a sysbuild of the app alone: there is no MCUboot to check against, and every S31
    image boots through it."""
    build = sysbuild(tmp_path, S31_DTS, "0x2000", "0x20000")
    if domains:
        (build / "domains.yaml").write_text(domains)
    else:
        (build / "domains.yaml").unlink()
        (build / "multiapp/zephyr").rename(build / "zephyr")
    monkeypatch.setattr(subprocess, "run", lambda *a, **k: pytest.fail("merged an image without MCUboot"))
    monkeypatch.setattr("sys.argv", ["collect.py", str(build), "multiapp", "esp32s31", str(tmp_path / "out")])
    with pytest.raises(SystemExit, match="an ESP32-S31 build without MCUboot"):
        collect.main()


def test_every_s31_image_of_the_release_is_a_sysbuild():
    """What the refusal above relies on: nix builds each S31 image of apps/*/sample.yaml with --sysbuild."""
    s31 = [i for i in load("nix/images.py").list_images(REPO / "apps") if i["chip"] == "esp32s31"]
    assert s31 and [f"{i['board']}/{i['name']}" for i in s31 if not i["sysbuild"]] == []


def test_the_check_is_for_the_s31(tmp_path, monkeypatch):
    """The ESP32-S3 has other places: an image there is not read against MCUboot's ELF file."""
    app = elf(CODE, (0x2F040000, 0x100, 0x100))
    dts = DTS.format(unit="400000", offset="0x400000", size="0x400000")
    assert flash_args(tmp_path, monkeypatch, dts, "0x0", "0x20000", "esp32s3", app)["multiapp_fat.img"] == "0x400000"


def test_no_elf_stops(tmp_path):
    (tmp_path / "x.elf").write_bytes(b"not an elf file at all")
    with pytest.raises(SystemExit, match="not a 32-bit little-endian ELF"):
        collect.load_segments(tmp_path / "x.elf")


def test_the_map_and_the_reports_land_in_the_output(tmp_path, monkeypatch):
    """Every domain's map file, and the app's two reports (colours stripped) with their json."""
    calls = []

    def cmake(cmd, **kwargs):
        if cmd[0] == "esptool":
            return None
        assert cmd[:3] == ["cmake", "--build", str(build / "multiapp")]
        kind = cmd[-1].removesuffix("_report")
        calls.append(kind)
        (build / "multiapp" / f"{kind}.json").write_text("{}")
        return subprocess.CompletedProcess(cmd, 0, f"\x1b[1;31m{kind} tree\x1b[0m\n", "")

    build = sysbuild(tmp_path, S31_DTS, "0x2000", "0x20000")
    monkeypatch.undo()
    monkeypatch.setattr(subprocess, "run", cmake)
    monkeypatch.setattr("sys.argv", ["collect.py", str(build), "multiapp", "esp32s3", str(tmp_path / "out")])
    collect.main()
    out = tmp_path / "out"
    assert calls == ["ram", "rom"]
    assert (out / "multiapp.map").read_bytes() == b"multiapp"
    assert (out / "mcuboot.map").exists()
    assert (out / "multiapp.ram_report.txt").read_text() == "ram tree\n"
    assert (out / "multiapp.rom_report.txt").read_text() == "rom tree\n"
    assert (out / "multiapp.ram.json").exists() and (out / "multiapp.rom.json").exists()
