#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Copy one build's images into a result directory, for default.nix.

    collect.py BUILD_DIR APP CHIP OUT_DIR

Per image (MCUboot and the app with sysbuild, the app alone without):
<image>.elf, <image>.bin, <image>.signed.bin (the USB DFU image),
<image>.signed.confirmed.bin (padded, confirmed: what the merged image takes) and
<image>.config and <image>.map (the linker's map file). The app also gets <app>.ram_report.txt and
<app>.rom_report.txt (Zephyr's ram_report and rom_report targets, without colours) and their
<app>.ram.json and <app>.rom.json. multiapp adds its FAT volume and the llext files. All of them
at their flash offsets (from the runners' --esp-app-address) go into
flash_args, for "esptool --chip CHIP write-flash @flash_args" in OUT_DIR, and
are merged into merged.bin, to be written at 0x0. An ESP32-S31 image that loads content into the SRAM
of MCUboot's second stage stops the build (check_mcuboot_span), as does an ESP32-S31 build without MCUboot.
The RP2040 has no esptool: <image>.uf2 is its image, for the ROM's USB bootloader (apps/mch2022_coproc:
"west rp2040 flash <image>.uf2").
"""

import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import yaml


ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")


def size_reports(build_dir, app, out):
    """The app's RAM and ROM reports: Zephyr's size_report (anytree, pyelftools and colorama) prints a
    coloured tree, kept as <app>.<ram|rom>_report.txt, and writes <ram|rom>.json to the build directory."""
    for kind in ("ram", "rom"):
        run = subprocess.run(["cmake", "--build", str(build_dir), "--target", f"{kind}_report"],
                             capture_output=True, text=True)
        if run.returncode:
            sys.stderr.write(run.stdout + run.stderr)
            sys.exit(f"{build_dir}: {kind}_report failed ({run.returncode})")
        (out / f"{app}.{kind}_report.txt").write_text(ANSI.sub("", run.stdout))
        shutil.copy(build_dir / f"{kind}.json", out / f"{app}.{kind}.json")


def fat_offset(zephyr_dir):
    """Flash offset of multiapp's FAT volume: the devicetree's fat_partition (the one mkfat.py's size comes
    from), at 0x400000 on the ESP32-S3 (apps/multiapp/boards/partitions.dtsi) and 0x800000 on the ESP32-S31
    (partitions_s31.dtsi): the build's zephyr.dts says which."""
    dts = (zephyr_dir / "zephyr.dts").read_text()
    node = re.search(r"\bfat_partition:\s*partition@[0-9a-fA-F]+\s*\{[^}]*?\breg\s*=\s*<\s*(0x[0-9a-fA-F]+)\s", dts)
    if not node:
        sys.exit(f"{zephyr_dir}/zephyr.dts: no fat_partition")
    return hex(int(node.group(1), 16))


def load_segments(elf):
    """(address, file size, memory size) of the PT_LOAD segments of a 32-bit little-endian ELF file."""
    data = Path(elf).read_bytes()
    if data[:4] != b"\x7fELF" or data[4:6] != b"\x01\x01":
        sys.exit(f"{elf}: not a 32-bit little-endian ELF file")
    (phoff,) = struct.unpack_from("<I", data, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    headers = (struct.unpack_from("<6I", data, phoff + i * phentsize) for i in range(phnum))
    return [(vaddr, filesz, memsz) for kind, _, vaddr, _, filesz, memsz in headers if kind == 1]


S31_SRAM = 0x2F000000
# The end of the SRAM. Below it, above MCUboot's loader, lie the ROM's boot stack (from 0x2f07afb0), the second
# CPU's boot stack and the ROM's .bss and .data (to here): modules/zephyr/soc/espressif/esp32s31/memory.h:29-34.
S31_SRAM_END = 0x2F080000


def check_mcuboot_span(app_elf, mcuboot_elf):
    """Stops when the image loads file content into the SRAM from MCUboot's lowest segment to the end of the SRAM.

    That is the SRAM that the ROM, MCUboot's second stage and the ROM's stacks use while the image is loaded.
    What the image has there without file content (.bss, .noinit, the receive ring, the DAC banks) is fine: the
    image owns the SRAM once it runs.

    This is stricter than the SoC's own rule on purpose. Upstream (memory.h:50-53) lets MCUboot's iram and dram
    segments overlap the application image area and only needs the loader segments to stay intact while the
    image is loaded, and the linker's region ends at the loader (default.ld, user_sram_end). Here the whole
    span counts, the gap between MCUboot's segments included: a software reset of the ESP32-S31 resets the two
    CPUs only (lib/app_common/reboot_s31.cmake), the peripherals and the DMA go on, and every boot loads MCUboot into
    that SRAM again, so we keep it clear of the image's file content altogether."""
    boot = [a for a, _, m in load_segments(mcuboot_elf) if m and S31_SRAM <= a < S31_SRAM_END]
    if not boot:
        sys.exit(f"{mcuboot_elf}: no segment in the SRAM ({S31_SRAM:#x}..{S31_SRAM_END:#x}): not MCUboot of an ESP32-S31?")
    lo = min(boot)
    over = [(a, f) for a, f, _ in load_segments(app_elf) if f and a < S31_SRAM_END and a + f > lo]
    if over:
        sys.exit(f"{app_elf}: loaded content at " + ", ".join(f"{a:#x}+{f:#x}" for a, f in over)
                 + f" is in the SRAM of MCUboot and the ROM, {lo:#x}..{S31_SRAM_END:#x}")


def runner_args(zephyr_dir):
    runners = yaml.safe_load((zephyr_dir / "runners.yaml").read_text())
    args = (a.removeprefix("--").split("=", 1) for a in runners["args"]["esp32"])
    return {a[0]: a[1] for a in args if len(a) == 2}


def main():
    build, app, chip, out = Path(sys.argv[1]), sys.argv[2], sys.argv[3], Path(sys.argv[4])
    out.mkdir(parents=True)

    if chip == "rp2040":
        zephyr = build / "zephyr"
        for src, dst in (("zephyr.elf", "elf"), ("zephyr.bin", "bin"), (".config", "config"),
                         ("zephyr.uf2", "uf2")):
            shutil.copy(zephyr / src, out / f"{app}.{dst}")
        shutil.copy(zephyr / "zephyr.map", out / f"{app}.map")
        size_reports(build, app, out)
        return

    domains = build / "domains.yaml"
    if domains.exists():
        order = yaml.safe_load(domains.read_text())["flash_order"]
        dirs = {name: build / name for name in order}
    else:
        order, dirs = [app], {app: build}

    segments = []
    for name in order:
        zephyr = dirs[name] / "zephyr"
        shutil.copy(zephyr / "zephyr.elf", out / f"{name}.elf")
        shutil.copy(zephyr / "zephyr.bin", out / f"{name}.bin")
        shutil.copy(zephyr / ".config", out / f"{name}.config")
        shutil.copy(zephyr / "zephyr.map", out / f"{name}.map")
        image = f"{name}.bin"
        if (zephyr / "zephyr.signed.bin").exists():
            image = f"{name}.signed.bin"
            shutil.copy(zephyr / "zephyr.signed.bin", out / image)
        # The merged image takes the padded one with a confirmed trailer where there is one
        # (CONFIG_MCUBOOT_GENERATE_CONFIRMED_IMAGE): written that way the image is not on trial.
        if (zephyr / "zephyr.signed.confirmed.bin").exists():
            image = f"{name}.signed.confirmed.bin"
            shutil.copy(zephyr / "zephyr.signed.confirmed.bin", out / image)
        segments.append((runner_args(zephyr)["esp-app-address"], image))

    size_reports(dirs[app], app, out)

    if chip == "esp32s31":
        if "mcuboot" not in dirs:
            sys.exit(f"{build}: an ESP32-S31 build without MCUboot (not sysbuild?): every ESP32-S31 image boots "
                     "through MCUboot, and the check of what it loads needs its ELF file")
        check_mcuboot_span(dirs[app] / "zephyr/zephyr.elf", dirs["mcuboot"] / "zephyr/zephyr.elf")

    fat = dirs[app] / "multiapp_fat.img"
    if fat.exists():
        shutil.copy(fat, out / fat.name)
        segments.append((fat_offset(dirs[app] / "zephyr"), fat.name))
    llext = dirs[app] / "llext" / "files"
    if llext.is_dir():
        shutil.copytree(llext, out / "llext")

    args = runner_args(dirs[app] / "zephyr")
    flash = ["--flash-mode", args["esp-flash-mode"], "--flash-freq", args["esp-flash-freq"],
             "--flash-size", args["esp-flash-size"]]
    (out / "flash_args").write_text(
        " ".join(flash) + "\n" + "".join(f"{a} {f}\n" for a, f in segments))
    subprocess.run(["esptool", "--chip", chip, "merge-bin", "-o", "merged.bin", *flash,
                    *(x for s in segments for x in s)], cwd=out, check=True)


if __name__ == "__main__":
    main()
