#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The per-board part of the release notes, for .github/workflows/release.yml.

    release_notes.py ASSETS_DIR TAG

ASSETS_DIR holds firmware-<board>.json and images-<board>.json as nix/release.py writes them.
Prints markdown to stdout: a <details> section per physical board (the MCH2022 badge's ESP32 and
RP2040 share one) with the command line of each front runner, then what the board's zip holds.
"""

import json
import sys
from pathlib import Path

# The physical boards: (name as in the web flasher, doc/_extra/flasher/flasher.js BOARDS, the
# release's boards that make it up). A release board without an entry here stops the notes.
BOARDS = [
    ("Seeed XIAO ESP32S3", ("xiao_esp32s3",)),
    ("Hackaday Communicator badge (ESP32-S3)", ("communicator_badge",)),
    ("Seeed XIAO ESP32C6", ("xiao_esp32c6",)),
    ("Waveshare ESP32-C5-Zero", ("waveshare_esp32c5_zero",)),
    ("WHY2025 badge (ESP32-P4 and ESP32-C6)", ("why2025_badge",)),
    ("ESP32-P4-Function-EV-Board", ("esp32p4_function_ev_board",)),
    ("ESP32-S31 Function CoreBoard", ("esp32s31_function_coreboard",)),
    ("VIEWE UES31S043H800V480C-U (ESP32-S31, 4.3\" display)", ("ues31s043h800v480c_u",)),
    ("MCH2022 badge (ESP32 and RP2040)", ("mch2022", "mch2022_rp2040")),
    ("LILYGO T3-S3 SX1280 PA", ("t3_s3_sx1280pa",)),
    ("Espressif ESP32-S3-DevKitC", ("esp32s3_devkitc",)),
]


def load(assets, prefix, board):
    return json.loads((assets / f"{prefix}-{board}.json").read_text())


def section(title, boards, assets, tag):
    out = [f"<details><summary>{title}</summary>", ""]
    for board in boards:
        firmware = load(assets, "firmware", board)
        every = load(assets, "images", board)
        out.append(f"`{board}`:")
        out.append("")
        for e in firmware:
            bench = " (bench only: MCUboot development key)" if e["devKey"] else ""
            out.append(f"- `{e['name']}` ({e['chip']}){bench}: {e['description']}")
            out.append("")
            if e.get("note"):
                out.append(f"  {e['note']}")
                out.append("")
            out.append("  ```")
            out.append(f"  {e['flash']}")
            out.append("  ```")
        names = ", ".join(f"`{i['name']}`" for i in every)
        out.append("")
        boot = [i["name"] for i in every if i.get("bootloader")]
        extra = (f" The images with a bootloader (`mcuboot.bin`, its offset in `flash_args`): "
                 + ", ".join(f"`{n}`" for n in boot) + ".") if boot else ""
        out.append(f"`esp-sdr-{tag}-{board}.zip` holds every image of the board with its ELF, map and "
                   f"RAM and ROM report files: {names}.{extra}")
        out.append("")
    out.append("</details>")
    out.append("")
    return out


def notes(assets, tag):
    known = {b for _, boards in BOARDS for b in boards}
    found = {p.name[len("firmware-"):-len(".json")] for p in assets.glob("firmware-*.json")}
    if found - known:
        sys.exit(f"release_notes.py: no BOARDS entry for {', '.join(sorted(found - known))}")
    out = ["## Images per board", "",
           "One image per chip is a release file, named `esp-sdr-<name>-" + tag + "-<board>-<chip>.bin` (`.uf2` for the RP2040). "
           "Each board's zip has all of its images with their map and report files, "
           "and for the images that have an MCUboot its `mcuboot.bin` and `flash_args`.", ""]
    for title, boards in BOARDS:
        present = [b for b in boards if b in found]
        if present:
            out += section(title, present, assets, tag)
    return "\n".join(out)


def main():
    print(notes(Path(sys.argv[1]), sys.argv[2]))


if __name__ == "__main__":
    main()
