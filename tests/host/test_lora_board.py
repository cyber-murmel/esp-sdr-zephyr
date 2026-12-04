# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks of the soft LoRa receiver on a board (apps/lora, the XIAO ESP32S3), skipped without one.

Set LORA_RX_PORT to the receiver's shell port (the CDC-ACM port of the app, for example
/dev/serial/by-id/usb-Zephyr_Project_ESP-SDR_LoRa_*-if00). The app must be flashed with the
receiver (CONFIG_APP_LORA_RX) and idle. The vector kernels of lib/lora/lora_pie.S are compared with
their C models there (`slora pietest`): every difference counts 0 and the verdict is PASS.
"""

import glob
import os
import re

import pytest

from conftest import load

lc = load("apps/lora/tools/lora_cap.py", "lora_cap")
serial = pytest.importorskip("serial")


def port():
    p = os.environ.get("LORA_RX_PORT")
    if p:
        hits = glob.glob(p)
        return hits[0] if hits else None
    return None


@pytest.fixture
def shell():
    p = port()
    if p is None:
        pytest.skip("LORA_RX_PORT not set (or no such port): no board")
    try:
        ser = serial.Serial(p, 115200, timeout=0.3)
    except (serial.SerialException, OSError) as e:
        pytest.skip(f"port {p} is busy or not openable: {e}")
    try:
        sh = lc.Shell(ser)
        try:
            sh.sync()
        except Exception as e:  # no shell answers: busy with another user, or not the app
            pytest.skip(f"no shell on {p}: {e}")
        yield sh
    finally:
        ser.close()


def test_pietest_passes(shell):
    try:
        lines = shell.command("slora pietest", timeout=60.0)
    except lc.ToolError as e:
        pytest.skip(f"`slora pietest` did not run (the image lacks it, or the board is busy): {e}")
    text = "\n".join(lines)
    if re.search(r"(?i)(unknown|not found|wrong parameter count|help)", text) and "pietest:" not in text:
        pytest.skip("this image has no `slora pietest` (CONFIG_APP_LORA_BENCH off)")
    diffs = dict(re.findall(r"(\w+_diff)=(\d+)", text))
    assert set(diffs) >= {"rs_diff", "rs_g_diff", "wdot_diff", "dechirp_diff", "fe_diff",
                          "powsum_diff", "pkscan_diff"}, text
    assert all(int(v) == 0 for v in diffs.values()), text
    assert "pietest: PASS" in text, text
