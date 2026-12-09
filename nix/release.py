#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turn nix-built images into release assets, for .github/workflows/release.yml.

    release.py RESULT_DIR APPS_DIR TAG OUT_DIR

RESULT_DIR holds <board>/<name>/ per image as default.nix's firmware (nix/collect.py) writes
them, for one board (firmwareByBoard.<board>) or several. Every board needs an entry in
FRONT_RUNNERS (one image per chip), and every image it names has to be built: the release
publishes only these, so a new board or a missing image stops here. Per board, OUT_DIR gets:

- esp-sdr-<name>-<tag>-<board>-<chip>.bin per front runner: the image's merged.bin, written at 0x0
  with esptool or the web flasher; for the RP2040 esp-sdr-<name>-<tag>-<board>-rp2040.uf2 instead.
  The chip is the last field so that a file name alone says what to write it to (parse_asset_name).
- esp-sdr-<tag>-<board>.zip: everything collect.py wrote for all of the board's images: ELF
  files, map files, RAM and ROM reports, the signed USB DFU images, MCUboot (mcuboot.bin, its
  offset in flash_args), configs and multiapp's llext files.
- firmware-<board>.json: one entry per front runner for the web flasher (doc/_extra/flasher) and
  the release notes (nix/release_notes.py): board, chip, app, name, description, file, size,
  sha256, "flash" (the command, or what to do instead), "note" (a hint to show beside it, or null), rank
  (0 for the board's primary MCU, the first in FRONT_RUNNERS, 1 for the others: the flasher
  preselects rank 0 and calls both recommended), inMultiapp false and "devKey". "devKey"
  is set for an image whose app opts into the project's own signing key (nix/images.py) and is
  built here without that key, so MCUboot's public development key signs it: anybody can sign
  what its bootloader boots, so it is marked for the bench only. An app that does not opt in
  (apps/vrt_49_2: the development key by decision) is signed with the same key and is not marked.
- images-<board>.json: every image of the board (name, chip, app, description, devKey,
  whether it has an mcuboot.bin as "bootloader", the zip's directory of it), for the release notes.
  Not an asset.
"""

import hashlib
import json
import os
import re
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from images import list_images  # noqa: E402

# The images a release publishes loose, per board: one per chip (user decision, 2026-12-09). The rest
# of a board's images are in its zip only. A board of two MCUs has one per MCU.
FRONT_RUNNERS = {
    "xiao_esp32s3": ("multiapp",),
    "communicator_badge": ("multiapp",),
    "esp32s31_function_coreboard": ("vrt_49_2",),
    "ues31s043h800v480c_u": ("micropython",),
    "why2025_badge": ("micropython", "osmosdr-serial"),
    "mch2022": ("micropython",),
    "mch2022_rp2040": ("mch2022_coproc",),
    "esp32p4_function_ev_board": ("osmosdr", "osmosdr-serial"),
    "waveshare_esp32c5_zero": ("osmosdr-serial",),
    "xiao_esp32c6": ("osmosdr-serial",),
    "t3_s3_sx1280pa": ("lora",),
    "esp32s3_devkitc": ("lora",),
}


CHIPS = ("esp32", "esp32s2", "esp32s3", "esp32c2", "esp32c3", "esp32c5", "esp32c6", "esp32c61",
         "esp32h2", "esp32p4", "esp32s31", "rp2040")
_TAG = re.compile(r"v\d+\.\d+\.\d+(-[0-9A-Za-z.]+)?")


def parse_asset_name(name):
    """dict(name, tag, board, chip, ext) of a loose image file name, or None for any other file.

    Parsed from the right: the last field is the chip, the one before the board (no dashes), the
    last -vX.Y.Z[-pre] before that the tag, and what is left of it the name (may hold dashes).
    The extension is bin, or uf2 for the rp2040 only."""
    stem, dot, ext = name.rpartition(".")
    if not dot or ext not in ("bin", "uf2"):
        return None
    head, _, chip = stem.rpartition("-")
    if chip not in CHIPS or (ext == "uf2") != (chip == "rp2040"):
        return None
    head, _, board = head.rpartition("-")
    if not re.fullmatch(r"[a-z0-9_]+", board):
        return None
    for found in range(len(head) - 1, -1, -1):
        if head[found] == "-" and _TAG.fullmatch(head[found + 1:]):
            break
    else:
        return None
    base = head[:found]
    if not base:
        return None
    return {"name": base, "tag": head[found + 1:], "board": board, "chip": chip, "ext": ext}


def flash_text(board, img, file):
    """How to install a front runner: the command line, or what to do where esptool does not reach."""
    chip = img["chip"]
    if chip == "rp2040":
        return (f"Hold SELECT while plugging the badge in, then copy {file} onto the RPI-RP2 drive.")
    if board == "esp32p4_function_ev_board" and chip == "esp32c6":
        return ("The C6 has no USB port of its own: build apps/c6_bootstrap for the P4 with "
                f"-DC6_IMAGE=<{img['name']}/{img['app']}.bin from the board's zip (the app image, not "
                "merged.bin)> and flash that to the P4; "
                "it installs the C6 image through esp-hosted-mcu over SDIO.")
    return f"esptool --chip {chip} write-flash 0x0 {file}"


def note_text(board, img):
    """What to know before the command, as prose (the command stays alone to paste), or None."""
    if board == "why2025_badge" and img["chip"] == "esp32c6":
        return "Connect to USB-C port J8 after running esdr.usb_to_c6() in the P4's MicroPython."
    return None


def sha256(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def write_zip(board_dir, root, out):
    """The board's result tree under ROOT/, the same bytes for the same input."""
    # A store tree of symlinks: walked following them.
    files = sorted(Path(d) / f for d, _, names in os.walk(board_dir, followlinks=True)
                   for f in names)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for path in files:
            info = zipfile.ZipInfo(f"{root}/{path.relative_to(board_dir).as_posix()}")
            info.compress_type = zipfile.ZIP_DEFLATED
            mode = 0o755 if path.suffix == ".elf" else 0o644
            info.external_attr = (0o100000 | mode) << 16
            z.writestr(info, path.read_bytes())


def release_board(board_dir, images, tag, out):
    board = board_dir.name
    by_name = {img["name"]: img for img in images}
    built = sorted(d.name for d in board_dir.iterdir() if d.is_dir())
    unknown = [name for name in built if name not in by_name]
    if unknown:
        sys.exit(f"{board}: no sample.yaml test for {', '.join(unknown)}")
    if board not in FRONT_RUNNERS:
        sys.exit(f"{board}: not in FRONT_RUNNERS (nix/release.py): decide which image to publish")
    missing = [name for name in FRONT_RUNNERS[board] if name not in built]
    if missing:
        sys.exit(f"{board}: front runner {', '.join(missing)} was not built")

    entries = []
    for place, name in enumerate(FRONT_RUNNERS[board]):
        img, src = by_name[name], board_dir / name
        if img["chip"] == "rp2040":
            image, ext = next(src.glob("*.uf2")), "uf2"
        else:
            image, ext = src / "merged.bin", "bin"
        asset = out / f"esp-sdr-{name}-{tag}-{board}-{img['chip']}.{ext}"
        asset.write_bytes(image.read_bytes())
        entries.append({
            "board": board,
            "chip": img["chip"],
            "app": img["app"],
            "name": name,
            "description": img["description"],
            "file": asset.name,
            "size": asset.stat().st_size,
            "sha256": sha256(asset),
            "flash": flash_text(board, img, asset.name),
            "note": note_text(board, img),
            # The first of a board is its primary MCU: the flasher preselects rank 0.
            "rank": min(place, 1),
            "inMultiapp": False,
            "devKey": img["devKey"],
        })
    entries.sort(key=lambda e: (e["chip"], e["name"]))

    zip_root = f"esp-sdr-{tag}-{board}"
    write_zip(board_dir, zip_root, out / f"{zip_root}.zip")
    (out / f"firmware-{board}.json").write_text(json.dumps(entries, indent=1) + "\n")
    every = [{"name": name, "chip": by_name[name]["chip"], "app": by_name[name]["app"],
              "description": by_name[name]["description"], "devKey": by_name[name]["devKey"],
              "bootloader": (board_dir / name / "mcuboot.bin").exists(),
              "path": f"{zip_root}/{name}"} for name in built]
    (out / f"images-{board}.json").write_text(json.dumps(every, indent=1) + "\n")
    return entries


def main():
    result, apps, tag, out = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], Path(sys.argv[4])
    out.mkdir(parents=True, exist_ok=True)
    images = list_images(apps)
    for board_dir in sorted(d for d in result.iterdir() if d.is_dir()):
        board_images = [img for img in images if img["board"] == board_dir.name]
        if not board_images:
            continue
        for e in release_board(board_dir, board_images, tag, out):
            print(e["file"])


if __name__ == "__main__":
    main()
