# SPDX-License-Identifier: GPL-3.0-or-later
"""The C tests of the half duplex VITA 49.2 image's host tools (tests/host/vrt_49_2/): test_unpack (the sample layouts
the receive tools decode) and test_tx (the sender's protocol and pacing against a simulated board), built by that
directory's Makefile into a temporary directory and run under AddressSanitizer and UBSan (without them if the compiler
lacks the runtime). The loopback scripts (vrt_tx against tx_fake, vrt_udp against vrt_fake) take about a minute each
and run only with VRT_49_2_LOOPBACK=1 (the CI runs them with make; see .github/workflows/build.yml). The receive
loopback needs libvrt (west workspace, or LIBVRT=<directory>)."""

import os
import shutil
import subprocess

import pytest
from conftest import REPO

DIR = REPO / "tests/host/vrt_49_2"
CC = os.environ.get("CC") or "gcc"
SAN = "-fsanitize=address,undefined -fno-sanitize-recover=undefined"
LIBVRT = os.environ.get("LIBVRT") or str(REPO.parent / "modules/lib/libvrt")

pytestmark = pytest.mark.skipif(shutil.which(CC) is None or shutil.which("make") is None, reason="no gcc or make")


@pytest.fixture(scope="module")
def sanitizers(tmp_path_factory):
    """The flags for the Makefile's SAN: the sanitizers, or empty when a test program does not link with them."""
    src = tmp_path_factory.mktemp("san") / "t.c"
    src.write_text("int main(void) { return 0; }\n")
    run = subprocess.run([CC, *SAN.split(), "-o", str(src.with_suffix("")), str(src)], capture_output=True)
    if run.returncode == 0 and subprocess.run([str(src.with_suffix(""))], capture_output=True).returncode == 0:
        return SAN
    return ""


def make(target, out, san, **extra):
    cmd = ["make", "-C", str(DIR), f"OUT={out}", f"SAN={san}", f"CC={CC}", target] + [f"{k}={v}" for k, v in extra.items()]
    return subprocess.run(cmd, capture_output=True, text=True, timeout=600)


def test_unpack_and_tx_unit_tests(tmp_path, sanitizers):
    run = make("unit", tmp_path, sanitizers)
    assert run.returncode == 0, run.stdout[-3000:] + run.stderr[-3000:]


loopback = pytest.mark.skipif(os.environ.get("VRT_49_2_LOOPBACK") != "1", reason="slow: set VRT_49_2_LOOPBACK=1")


@loopback
def test_loopback_tx(tmp_path, sanitizers):
    run = make("test", tmp_path, sanitizers, MS40="info")
    assert run.returncode == 0, run.stdout[-3000:] + run.stderr[-3000:]


@loopback
def test_loopback_rx(tmp_path, sanitizers):
    if not os.path.isdir(LIBVRT):
        pytest.skip(f"no libvrt at {LIBVRT} (set LIBVRT)")
    run = make("rx-test", tmp_path, sanitizers, LIBVRT=os.path.abspath(LIBVRT))
    assert run.returncode == 0, run.stdout[-3000:] + run.stderr[-3000:]
