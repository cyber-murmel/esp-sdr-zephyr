# SPDX-License-Identifier: GPL-3.0-or-later
"""nix/release_notes.py: the per-board sections of the release notes."""

import json

import pytest

from conftest import load

notes = load("nix/release_notes.py")
release = load("nix/release.py")


def write(assets, board, front, every):
    (assets / f"firmware-{board}.json").write_text(json.dumps(front))
    (assets / f"images-{board}.json").write_text(json.dumps(every))


def image(name, chip="esp32s3", dev=False):
    return {"name": name, "chip": chip, "app": name, "description": f"the {name}", "devKey": dev,
            "path": f"zip/{name}"}


def front(name, flash, chip="esp32s3"):
    return {**image(name, chip), "flash": flash}


def test_a_section_per_physical_board_with_the_commands(tmp_path):
    write(tmp_path, "xiao_esp32s3", [front("multiapp", "esptool --chip esp32s3 write-flash 0x0 a.bin")],
          [image("multiapp"), image("osmosdr")])
    write(tmp_path, "mch2022", [front("micropython", "esptool --chip esp32 write-flash 0x0 b.bin", "esp32")],
          [image("micropython", "esp32")])
    write(tmp_path, "mch2022_rp2040", [front("mch2022_coproc", "Hold SELECT", "rp2040")],
          [image("mch2022_coproc", "rp2040")])
    text = notes.notes(tmp_path, "v1")

    assert text.count("<details>") == text.count("</details>") == 2
    assert "<summary>Seeed XIAO ESP32S3</summary>" in text
    assert "esptool --chip esp32s3 write-flash 0x0 a.bin" in text
    assert "`esp-sdr-v1-xiao_esp32s3.zip`" in text and "`multiapp`, `osmosdr`" in text
    # The MCH2022's two targets share one section.
    mch = text.split("<summary>MCH2022")[1].split("</details>")[0]
    assert "esptool --chip esp32 write-flash 0x0 b.bin" in mch and "Hold SELECT" in mch
    assert "esp-sdr-v1-mch2022.zip" in mch and "esp-sdr-v1-mch2022_rp2040.zip" in mch


def test_a_board_without_a_name_stops(tmp_path):
    write(tmp_path, "new_board", [front("x", "cmd")], [image("x")])
    with pytest.raises(SystemExit) as stop:
        notes.notes(tmp_path, "v1")
    assert "new_board" in str(stop.value)


def test_every_release_board_has_a_name():
    named = {b for _, boards in notes.BOARDS for b in boards}
    assert named == set(release.FRONT_RUNNERS)
