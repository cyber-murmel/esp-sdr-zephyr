# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/west_commands/dfu.py: west dfu --esptool is the ESP32-S3's and refuses a build of another chip."""

import argparse

import pytest

from conftest import load

pytest.importorskip("west.commands")
dfu = load("scripts/west_commands/dfu.py")


def build(tmp_path, series, mcuboot=True):
    """A sysbuild directory with MCUboot's configuration of the chip."""
    zephyr = tmp_path / "mcuboot" / "zephyr"
    zephyr.mkdir(parents=True)
    (zephyr / ".config").write_text(f'CONFIG_SOC="{series}"\nCONFIG_SOC_SERIES="{series}"\n' if series else "")
    if mcuboot:
        (zephyr / "zephyr.bin").write_bytes(b"mcuboot")
    return tmp_path


def args(path, **kw):
    return argparse.Namespace(build_dir=str(path), image=None, storage=None, **kw)


@pytest.mark.parametrize("series, expected", [("esp32s3", "esp32s3"), ("esp32s31", "esp32s31"), (None, None)])
def test_soc_series_is_read_from_mcuboot_config(tmp_path, series, expected):
    assert dfu.soc_series(build(tmp_path, series)) == expected


def test_no_config_is_no_series(tmp_path):
    assert dfu.soc_series(tmp_path) is None


class Died(Exception):
    """What self.die() says, as an exception (west's die() prints and exits)."""


@pytest.fixture
def cmd(monkeypatch):
    def die(self, *message):
        raise Died(" ".join(map(str, message)))

    monkeypatch.setattr(dfu.Dfu, "die", die)
    return dfu.Dfu()


def run_args(path):
    return args(path, c6=False, c6_run=None, esptool=True, serial=None, dfu_board=False)


@pytest.fixture
def no_board(monkeypatch):
    monkeypatch.setattr(dfu, "usb_boards", dict)


@pytest.mark.parametrize("series", ["esp32s31", "esp32p4", None])
def test_esptool_refuses_another_chip(tmp_path, cmd, no_board, series):
    """On the ESP32-S31 MCUboot is at 0x2000 and the volume at 0x800000: the offsets here (0x0, 0x20000, 0x400000)
    would put MCUboot at the wrong place and the volume into the update slot. The refusal comes before the
    search for a board: with none on USB it is still what the command says."""
    with pytest.raises(Died, match="--esptool is the ESP32-S3's") as died:
        cmd.do_run(run_args(build(tmp_path, series)), [])
    assert f"this build is {series or 'of an unknown chip'}" in str(died.value)


def test_refusal_describes_the_esp32s31_for_its_build(tmp_path, cmd):
    with pytest.raises(Died) as died:
        cmd.check_esptool_chip(args(build(tmp_path, "esp32s31")))
    assert "ESP32-S31 has MCUboot at 0x2000" in str(died.value) and "0x800000" in str(died.value)
    assert "west dfu --storage" in str(died.value)
    assert "erases the crystal calibration" in str(died.value)


@pytest.mark.parametrize("series", ["esp32p4", "esp32c6", None])
def test_refusal_of_another_chip_does_not_describe_the_esp32s31(tmp_path, cmd, series):
    with pytest.raises(Died) as died:
        cmd.check_esptool_chip(args(build(tmp_path, series)))
    assert str(died.value).endswith(". Write it with west flash.")
    assert "ESP32-S31" not in str(died.value) and "0x800000" not in str(died.value)


def test_mcuboot_without_a_config_is_refused(tmp_path, cmd):
    """A binary of MCUboot alone does not say which chip it is for: no S3 offsets for it."""
    (tmp_path / "mcuboot" / "zephyr").mkdir(parents=True)
    (tmp_path / "mcuboot" / "zephyr" / "zephyr.bin").write_bytes(b"mcuboot")
    with pytest.raises(Died, match="of an unknown chip"):
        cmd.check_esptool_chip(args(tmp_path))


def test_esptool_goes_on_for_the_esp32s3(tmp_path, cmd, monkeypatch):
    """An ESP32-S3 build is past the check: it takes the board and stops at the next thing it needs, the
    signed image."""
    monkeypatch.setattr(dfu, "usb_boards", lambda: {"A4CB8FD1D880": ("1-1", "2fe3:0005")})
    with pytest.raises(Died, match="no zephyr.signed.bin"):
        cmd.do_run(run_args(build(tmp_path, "esp32s3")), [])


@pytest.mark.parametrize("series", ["esp32s3", None])
def test_esptool_looks_for_the_board_next(tmp_path, cmd, no_board, series):
    """An ESP32-S3 build, and a directory without MCUboot, with no board on USB: "no board", as before."""
    path = build(tmp_path, series) if series else tmp_path
    with pytest.raises(Died, match="0 zsdr boards on USB"):
        cmd.do_run(run_args(path), [])


def test_esptool_needs_mcuboot_first(tmp_path, cmd):
    with pytest.raises(Died, match="--esptool needs a sysbuild with MCUboot"):
        cmd.esptool_flash(args(build(tmp_path, "esp32s3", mcuboot=False)), "A4CB8FD1D880")


@pytest.mark.parametrize("old", [False, True])
def test_repl_line_imports_the_module_of_old_or_new_firmware(monkeypatch, old):
    """The REPL line reaches the shell through zsdr, or through esdr on firmware from before the rename."""
    import sys
    import types

    mod = types.SimpleNamespace(shell=lambda c: "reply " + c)
    monkeypatch.setitem(sys.modules, "esdr" if old else "zsdr", mod)
    monkeypatch.setitem(sys.modules, "zsdr" if old else "esdr", None)  # None: import fails
    written = []
    sh = dfu.Shell.__new__(dfu.Shell)
    sh.repl = True
    sh.s = types.SimpleNamespace(write=written.append)
    sh.read = lambda wait: ""
    sh.cmd("multiapp list")
    out = []
    exec(written[0].decode().strip().replace("print(", "out.append("), {"out": out})
    assert out == ["reply multiapp list"]
