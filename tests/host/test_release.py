# SPDX-License-Identifier: GPL-3.0-or-later
"""nix/release.py: the release assets and the web flasher's list from a nix result tree."""

import hashlib
import json
import os
import re
import zipfile

import pytest

from conftest import REPO, load

release = load("nix/release.py")
images = load("nix/images.py")

# lib/app_common/sysbuild/Kconfig.signing as far as images.py reads it, and the Kconfig.sysbuild of
# an app that opts into it.
SIGNING = """# comment
config ESDR_SIGNING
\tbool "Sign with the project's own ED25519 key"
\tdefault y if BOARD = "esp32s31_function_coreboard" || BOARD = "other_board"
\thelp
\t  default y if BOARD = "not_this_one": help text, which is not a default

\tbool

choice BOOT_SIGNATURE_TYPE
\tdefault BOOT_SIGNATURE_TYPE_ED25519 if ESDR_SIGNING
endchoice
"""
OPTS_IN = """# The own signing key defaults.
rsource "../../lib/app_common/sysbuild/Kconfig.signing"

source "share/sysbuild/Kconfig"
"""

SAMPLES = {
    "multiapp": """
sample: {name: multiapp, description: "Runs the
  other apps"}
common: {sysbuild: true}
tests:
  sample.esp_sdr.multiapp:
    platform_allow: [xiao_esp32s3/esp32s3/procpu, ues31s043h800v480c_u/esp32s31/hpcore,
                     esp32s31_function_coreboard/esp32s31/hpcore]
""",
    "osmosdr": """
sample: {name: osmosdr, description: USB SDR}
tests:
  sample.esp_sdr.osmosdr:
    platform_allow: [xiao_esp32s3/esp32s3/procpu]
""",
    "osmosdr_hs": """
sample: {name: osmosdr_hs, description: High speed}
tests:
  esp_sdr.osmosdr_hs:
    platform_allow: [ues31s043h800v480c_u/esp32s31/hpcore,
                     esp32s31_function_coreboard/esp32s31/hpcore]
  esp_sdr.osmosdr_hs.loadlog:
    platform_allow: [ues31s043h800v480c_u/esp32s31/hpcore]
    extra_args: EXTRA_CONF_FILE=loadlog.conf
""",
    "vrt_49_2": """
sample: {name: vrt_49_2, description: Half duplex VITA 49.2 over gigabit Ethernet}
tests:
  sample.esp_sdr.vrt_49_2:
    platform_allow: [esp32s31_function_coreboard/esp32s31/hpcore]
  sample.esp_sdr.vrt_49_2.onecore:
    platform_allow: [esp32s31_function_coreboard/esp32s31/hpcore]
    extra_args: EXTRA_CONF_FILE=onecore.conf
  sample.esp_sdr.vrt_49_2.product:
    platform_allow: [esp32s31_function_coreboard/esp32s31/hpcore]
    extra_args: EXTRA_CONF_FILE="onecore.conf;product.conf" CONFIG_X=y
  sample.esp_sdr.vrt_49_2.injector:
    platform_allow: [esp32s31_function_coreboard/esp32s31/hpcore]
    extra_args: EXTRA_CONF_FILE=injector.conf
""",
    "capture": """
sample: {name: capture, description: Bursts}
tests:
  sample.esp_sdr.capture:
    platform_allow: [xiao_esp32s3/esp32s3/procpu, ues31s043h800v480c_u/esp32s31/hpcore]
""",
    "osmosdr_serial": """
sample: {name: osmosdr_serial, description: Serial SDR}
tests:
  sample.esp_sdr.osmosdr_serial:
    platform_allow: [why2025_badge/esp32c6/hpcore]
""",
    "osmosdr_bridge": """
sample: {name: osmosdr_bridge, description: Bridge}
tests:
  esp_sdr.osmosdr_bridge:
    platform_allow: [why2025_badge/esp32p4/hpcore]
""",
    "mch2022_coproc": """
sample: {name: coproc, description: RP2040}
tests:
  esp_sdr.mch2022_coproc:
    platform_allow: [mch2022_rp2040/rp2040]
""",
}


def tree(tmp_path, built, llext, mcuboot=None):
    """apps/<app>/sample.yaml and result/<board>/<name>/ as collect.py writes them. MCUBOOT maps
    (board, name) to the (bytes, offset) of the image's mcuboot.bin."""
    apps, result = tmp_path / "apps", tmp_path / "result"
    for app, text in SAMPLES.items():
        (apps / app).mkdir(parents=True)
        (apps / app / "sample.yaml").write_text(text)
    (apps.parent / "lib/app_common/sysbuild").mkdir(parents=True)
    (apps.parent / "lib/app_common/sysbuild/Kconfig.signing").write_text(SIGNING)
    (apps / "multiapp/Kconfig.sysbuild").write_text(OPTS_IN)
    for board, names in built.items():
        for name in names:
            d = result / board / name
            d.mkdir(parents=True)
            if board == "mch2022_rp2040":
                (d / "mch2022_coproc.uf2").write_bytes(b"uf2")
            else:
                (d / "merged.bin").write_bytes(name.encode())
                (d / f"{name}.elf").write_bytes(b"\x7fELF")
            if mcuboot and (board, name) in mcuboot:
                data, offset = mcuboot[board, name]
                (d / "mcuboot.bin").write_bytes(data)
                (d / "flash_args").write_text(
                    "--flash-mode dio --flash-freq 80m --flash-size 8MB\n"
                    f"{offset} mcuboot.bin\n0x10000 {name}.signed.confirmed.bin\n")
            if name == "multiapp":
                (d / "llext").mkdir()
                for app in llext.get(board, ()):
                    (d / "llext" / f"{app}.llext").write_bytes(b"")
    (result / "bin").mkdir(parents=True)
    return apps, result


def entries(out, board):
    return {e["name"]: e for e in json.loads((out / f"firmware-{board}.json").read_text())}


def test_multiapp_first_and_its_osmosdr_stays_down(tmp_path, run_main):
    apps, result = tree(tmp_path, {"xiao_esp32s3": ["multiapp", "osmosdr", "capture"]},
                        {"xiao_esp32s3": ["osmosdr", "capture", "hello"]})
    out = tmp_path / "out"
    run_main(release, result, apps, "v1.2.3", out)

    got = entries(out, "xiao_esp32s3")
    assert {n: (e["rank"], e["inMultiapp"]) for n, e in got.items()} == {
        "multiapp": (0, False), "osmosdr": (2, True), "capture": (2, True)}
    listed = json.loads((out / "firmware-xiao_esp32s3.json").read_text())
    assert [e["name"] for e in listed][0] == "multiapp"
    assert got["multiapp"]["description"] == "Runs the other apps"
    assert got["osmosdr"]["file"] == "esp-sdr-osmosdr-v1.2.3-xiao_esp32s3.bin"
    assert (out / got["osmosdr"]["file"]).read_bytes() == b"osmosdr"
    assert got["osmosdr"]["size"] == 7
    assert len(got["osmosdr"]["sha256"]) == 64

    with zipfile.ZipFile(out / "esp-sdr-v1.2.3-xiao_esp32s3.zip") as z:
        names = set(z.namelist())
    assert "esp-sdr-v1.2.3-xiao_esp32s3/multiapp/llext/hello.llext" in names
    assert "esp-sdr-v1.2.3-xiao_esp32s3/osmosdr/osmosdr.elf" in names


def test_one_mcuboot_is_one_bootloader_asset(tmp_path, run_main):
    mcuboot = {("xiao_esp32s3", n): (b"mcuboot A", "0x0") for n in ("multiapp", "osmosdr")}
    apps, result = tree(tmp_path, {"xiao_esp32s3": ["multiapp", "osmosdr", "capture"]},
                        {"xiao_esp32s3": ["osmosdr"]}, mcuboot)
    out = tmp_path / "out"
    run_main(release, result, apps, "v1.2.3", out)

    got = entries(out, "xiao_esp32s3")
    boot = got["multiapp"]["bootloader"]
    assert boot == got["osmosdr"]["bootloader"]
    assert boot["file"] == "esp-sdr-mcuboot-v1.2.3-xiao_esp32s3.bin"
    assert boot["offset"] == "0x0"
    assert (out / boot["file"]).read_bytes() == b"mcuboot A"
    assert boot["sha256"] == hashlib.sha256(b"mcuboot A").hexdigest()
    # An image without sysbuild has none.
    assert got["capture"]["bootloader"] is None


def test_mcuboots_that_differ_are_named_after_their_first_image(tmp_path, run_main):
    mcuboot = {("xiao_esp32s3", "multiapp"): (b"mcuboot A", "0x0"),
               ("xiao_esp32s3", "osmosdr"): (b"mcuboot B", "0x0"),
               ("xiao_esp32s3", "capture"): (b"mcuboot A", "0x0"),
               # The same bytes at another offset are another bootloader to write.
               ("why2025_badge", "osmosdr_serial"): (b"mcuboot A", "0x0"),
               ("why2025_badge", "osmosdr_bridge"): (b"mcuboot A", "0x2000")}
    apps, result = tree(tmp_path, {"xiao_esp32s3": ["multiapp", "osmosdr", "capture"],
                                   "why2025_badge": ["osmosdr_serial", "osmosdr_bridge"]},
                        {}, mcuboot)
    out = tmp_path / "out"
    run_main(release, result, apps, "v1.2.3", out)

    got = entries(out, "xiao_esp32s3")
    # Sorted, capture is the first image of the variant it shares with multiapp.
    assert got["multiapp"]["bootloader"]["file"] == "esp-sdr-mcuboot-capture-v1.2.3-xiao_esp32s3.bin"
    assert got["capture"]["bootloader"] == got["multiapp"]["bootloader"]
    assert got["osmosdr"]["bootloader"]["file"] == (
        "esp-sdr-mcuboot-osmosdr-v1.2.3-xiao_esp32s3.bin")
    assert (out / got["osmosdr"]["bootloader"]["file"]).read_bytes() == b"mcuboot B"
    assert not (out / "esp-sdr-mcuboot-v1.2.3-xiao_esp32s3.bin").exists()

    badge = entries(out, "why2025_badge")
    assert {n: (e["bootloader"]["file"], e["bootloader"]["offset"]) for n, e in badge.items()} == {
        "osmosdr_bridge": ("esp-sdr-mcuboot-osmosdr_bridge-v1.2.3-why2025_badge.bin", "0x2000"),
        "osmosdr_serial": ("esp-sdr-mcuboot-osmosdr_serial-v1.2.3-why2025_badge.bin", "0x0")}


def test_a_dev_key_image_keeps_its_bootloader_and_flag(tmp_path, run_main):
    apps, result = tree(tmp_path, {"esp32s31_function_coreboard": ["multiapp", "osmosdr_hs"]},
                        {}, {("esp32s31_function_coreboard", "multiapp"): (b"S31 MCUboot", "0x2000")})
    out = tmp_path / "out"
    run_main(release, result, apps, "v1.2.3", out)

    got = entries(out, "esp32s31_function_coreboard")
    assert got["multiapp"]["devKey"] is True
    assert got["multiapp"]["bootloader"]["offset"] == "0x2000"
    assert got["multiapp"]["bootloader"]["file"] == (
        "esp-sdr-mcuboot-v1.2.3-esp32s31_function_coreboard.bin")
    assert got["osmosdr_hs"]["bootloader"] is None


def test_a_flash_args_without_mcuboot_stops(tmp_path, run_main):
    apps, result = tree(tmp_path, {"xiao_esp32s3": ["osmosdr"]}, {},
                        {("xiao_esp32s3", "osmosdr"): (b"mcuboot A", "0x0")})
    (result / "xiao_esp32s3/osmosdr/flash_args").write_text("--flash-mode dio\n0x10000 osmosdr.bin\n")
    with pytest.raises(SystemExit) as stop:
        run_main(release, result, apps, "v1", tmp_path / "out")
    assert "mcuboot.bin" in str(stop.value)


def test_osmosdr_second_when_multiapp_lacks_it(tmp_path, run_main):
    apps, result = tree(tmp_path, {"ues31s043h800v480c_u": [
        "multiapp", "osmosdr_hs", "osmosdr_hs-loadlog", "capture"]},
        {"ues31s043h800v480c_u": ["capture"]})
    out = tmp_path / "out"
    run_main(release, result, apps, "v1.2.3", out)

    got = entries(out, "ues31s043h800v480c_u")
    assert {n: e["rank"] for n, e in got.items()} == {
        "multiapp": 0, "osmosdr_hs": 1, "osmosdr_hs-loadlog": 2, "capture": 2}
    assert not got["osmosdr_hs"]["inMultiapp"]
    assert got["capture"]["inMultiapp"]
    listed = json.loads((out / "firmware-ues31s043h800v480c_u.json").read_text())
    assert [e["name"] for e in listed] == ["multiapp", "osmosdr_hs", "capture",
                                           "osmosdr_hs-loadlog"]


def test_two_chips_rank_apart_and_rp2040_is_uf2(tmp_path, run_main):
    apps, result = tree(tmp_path, {"why2025_badge": ["osmosdr_serial", "osmosdr_bridge"],
                                   "mch2022_rp2040": ["mch2022_coproc"]}, {})
    out = tmp_path / "out"
    run_main(release, result, apps, "v1.2.3", out)

    got = entries(out, "why2025_badge")
    assert {n: (e["chip"], e["rank"]) for n, e in got.items()} == {
        "osmosdr_serial": ("esp32c6", 1), "osmosdr_bridge": ("esp32p4", 1)}
    rp = entries(out, "mch2022_rp2040")["mch2022_coproc"]
    assert rp["file"] == "esp-sdr-mch2022_coproc-v1.2.3-mch2022_rp2040.uf2"
    assert rp["chip"] == "rp2040"


def test_an_image_without_a_test_stops(tmp_path, run_main):
    apps, result = tree(tmp_path, {"xiao_esp32s3": ["osmosdr", "stray"]}, {})
    try:
        run_main(release, result, apps, "v1", tmp_path / "out")
    except SystemExit as e:
        assert "stray" in str(e)
    else:
        raise AssertionError("no exit")


def test_dev_key_multiapp_is_bench_only_and_never_recommended(tmp_path, run_main):
    apps, result = tree(tmp_path, {
        "esp32s31_function_coreboard": ["multiapp", "osmosdr_hs", "vrt_49_2",
                                        "vrt_49_2-onecore", "vrt_49_2-injector"],
        "xiao_esp32s3": ["multiapp", "osmosdr"]},
        {"esp32s31_function_coreboard": ["osmosdr_hs"], "xiao_esp32s3": ["osmosdr"]})
    out = tmp_path / "out"
    run_main(release, result, apps, "v1.2.3", out)

    got = entries(out, "esp32s31_function_coreboard")
    assert {n: e["devKey"] for n, e in got.items()} == {
        "multiapp": True, "osmosdr_hs": False, "vrt_49_2": False,
        "vrt_49_2-onecore": False, "vrt_49_2-injector": False}
    # The bench only multiapp is no recommendation, and what it carries stands on its own.
    assert {n: (e["rank"], e["inMultiapp"]) for n, e in got.items()} == {
        "multiapp": (2, False), "osmosdr_hs": (1, False), "vrt_49_2": (2, False),
        "vrt_49_2-onecore": (2, False), "vrt_49_2-injector": (2, False)}
    assert got["vrt_49_2"]["description"] == "Half duplex VITA 49.2 over gigabit Ethernet"
    assert got["vrt_49_2-onecore"]["file"] == (
        "esp-sdr-vrt_49_2-onecore-v1.2.3-esp32s31_function_coreboard.bin")
    listed = json.loads((out / "firmware-esp32s31_function_coreboard.json").read_text())
    assert [e["name"] for e in listed][0] == "osmosdr_hs"

    # The same app on a board whose sysbuild does not sign stays the board's first image.
    xiao = entries(out, "xiao_esp32s3")
    assert xiao["multiapp"]["devKey"] is False
    assert (xiao["multiapp"]["rank"], xiao["osmosdr"]["inMultiapp"]) == (0, True)


def test_extra_args_are_read_as_a_shell_does(tmp_path):
    apps, _ = tree(tmp_path, {}, {})
    got = {i["name"]: i["extraArgs"] for i in images.list_images(apps)
           if i["board"] == "esp32s31_function_coreboard" and i["app"] == "vrt_49_2"}
    assert got == {"vrt_49_2": [],
                   "vrt_49_2-onecore": ["EXTRA_CONF_FILE=onecore.conf"],
                   "vrt_49_2-product": ["EXTRA_CONF_FILE=onecore.conf;product.conf",
                                        "CONFIG_X=y"],
                   "vrt_49_2-injector": ["EXTRA_CONF_FILE=injector.conf"]}


def kconfig_tree(tmp_path, signing, sysbuild_kconfig):
    apps = tmp_path / "apps"
    for app in ("multiapp", "osmosdr"):
        (apps / app).mkdir(parents=True)
        (apps / app / "sample.yaml").write_text(SAMPLES[app])
    if signing is not None:
        (apps.parent / "lib/app_common/sysbuild").mkdir(parents=True)
        (apps.parent / "lib/app_common/sysbuild/Kconfig.signing").write_text(signing)
    if sysbuild_kconfig is not None:
        (apps / "multiapp/Kconfig.sysbuild").write_text(sysbuild_kconfig)
    return apps


def dev_keys(apps):
    return {f"{i['board']}/{i['name']}" for i in images.list_images(apps) if i["devKey"]}


def test_dev_key_follows_the_signing_kconfig(tmp_path):
    apps = kconfig_tree(tmp_path / "a", SIGNING, OPTS_IN)
    assert images.signing_boards(apps) == {"esp32s31_function_coreboard", "other_board"}
    assert dev_keys(apps) == {"esp32s31_function_coreboard/multiapp"}
    # The app has to opt in, as multiapp's Kconfig.sysbuild does.
    assert dev_keys(kconfig_tree(tmp_path / "b", SIGNING, 'source "share/sysbuild/Kconfig"\n')) == set()
    assert dev_keys(kconfig_tree(tmp_path / "c", SIGNING, None)) == set()
    # Without the signing file no image signs.
    assert dev_keys(kconfig_tree(tmp_path / "d", None, OPTS_IN)) == set()
    # A default for every board.
    everywhere = SIGNING.replace('default y if BOARD = "esp32s31_function_coreboard" || BOARD = '
                                 '"other_board"', "default y")
    apps = kconfig_tree(tmp_path / "e", everywhere, OPTS_IN)
    assert images.signing_boards(apps) == {"*"}
    assert dev_keys(apps) == {
        "esp32s31_function_coreboard/multiapp", "ues31s043h800v480c_u/multiapp",
        "xiao_esp32s3/multiapp"}


def test_a_default_it_cannot_read_stops_the_image_list(tmp_path):
    for k, bad in enumerate((
            'default y if BOARD != "esp32s31_function_coreboard"',
            'default y if !(BOARD = "esp32s31_function_coreboard")',
            'default n if BOARD = "xiao_esp32s3"',
            'default y if SOC_SERIES_ESP32S31',
            'default y if BOARD = "a" && SOC_SERIES_ESP32S31',
            'default y if y',
    )):
        text = SIGNING.replace(
            'default y if BOARD = "esp32s31_function_coreboard" || BOARD = "other_board"', bad)
        apps = kconfig_tree(tmp_path / str(k), text, OPTS_IN)
        with pytest.raises(SystemExit) as stop:
            images.list_images(apps)
        assert bad in str(stop.value)
        assert "Kconfig.signing:4:" in str(stop.value)
    # A comment after the condition, and "default n", are read.
    ok = SIGNING.replace('default y if BOARD = "esp32s31_function_coreboard" || BOARD = "other_board"',
                         'default n\n\tdefault y if BOARD = "a"  # the bench board')
    assert images.signing_boards(kconfig_tree(tmp_path / "ok", ok, OPTS_IN)) == {"a"}
    # A file without the config is not one this script knows.
    none = SIGNING.replace("config ESDR_SIGNING", "config OTHER")
    with pytest.raises(SystemExit):
        images.signing_boards(kconfig_tree(tmp_path / "none", none, OPTS_IN))


def test_the_repository_signs_one_image_with_the_dev_key():
    """The S31 CoreBoard's multiapp is the only image whose sysbuild signs with the own key:
    another one needs a decision on how the release builds it."""
    listed = images.list_images(REPO / "apps")
    assert {f"{i['board']}/{i['name']}" for i in listed if i["devKey"]} == {
        "esp32s31_function_coreboard/multiapp"}
    product = next(i for i in listed if i["name"] == "vrt_49_2-product")
    # Under sysbuild the app's options carry its name (apps/vrt_49_2/sample.yaml); not marked bench only
    assert product["extraArgs"] == ["vrt_49_2_EXTRA_CONF_FILE=product.conf"]
    assert not product["devKey"] and product["sysbuild"]
    names = {i["name"] for i in listed if i["board"] == "esp32s31_function_coreboard"}
    assert {"multiapp", "vrt_49_2", "vrt_49_2-onecore", "vrt_49_2-product", "vrt_49_2-injector"} <= names
    assert not names & {"rxbench", "ptp_chain", "rfprobe"}  # bench firmware, tests/bench: not a release image
    assert "link" in {i["name"] for i in listed if i["board"] == "xiao_esp32s3"}


S31_BOARDS = {"esp32s31_function_coreboard", "ues31s043h800v480c_u"}

# What the release has for the S31 boards (release v0.4.0-rc2, less the images that moved to tests/bench
# and samples): a new S31 image has to be listed here
# on purpose, with MCUboot (sysbuild: true in its sample.yaml) like the others.
S31_IMAGES = {
    "esp32s31_function_coreboard": {
        "multiapp", "vrt_49_2", "vrt_49_2-onecore", "vrt_49_2-product", "vrt_49_2-injector",
        "vrt_49_2-no_rx80", "vrt_49_2-no_verify", "osmosdr_hs", "osmosdr_hs-loadlog",
        "osmosdr_hs-selftest"},
    "ues31s043h800v480c_u": {
        "micropython", "osmosdr_hs", "osmosdr_hs-loadlog", "osmosdr_hs-selftest"},
}


def test_every_s31_image_boots_through_mcuboot():
    """v0.4.0-rc2: all S31 images are sysbuild images (MCUboot, merged.bin at 0), signed with MCUboot's
    development key; only multiapp, whose sysbuild opts into the project's own key, is marked bench only."""
    listed = [i for i in images.list_images(REPO / "apps") if i["board"] in S31_BOARDS]
    assert {b: {i["name"] for i in listed if i["board"] == b} for b in S31_BOARDS} == S31_IMAGES
    assert [f"{i['board']}/{i['name']}" for i in listed if not i["sysbuild"]] == []
    assert {f"{i['board']}/{i['name']}" for i in listed if i["devKey"]} == {
        "esp32s31_function_coreboard/multiapp"}
    # The variants' options carry their image's name under sysbuild (osmosdr_hs_EXTRA_CONF_FILE=...)
    for i in listed:
        for arg in i["extraArgs"]:
            assert arg.startswith(i["app"] + "_"), (i["name"], arg)
    # The sample samples/capture (not a release image) keeps MCUboot on the S31 boards only
    capture = images.list_images(REPO / "samples")
    capture = [i for i in capture if i["app"] == "capture"]
    assert {i["board"] for i in capture if not i["sysbuild"]} >= {"xiao_esp32s3", "xiao_esp32c6"}
    assert {i["board"] for i in capture if i["sysbuild"]} == S31_BOARDS
    # Other boards stay as they were: micropython has the
    # S3 boards' sysbuild images (its Kconfig.sysbuild, which now has the S31 default, is read there too) and
    # no other: micropython's C5, P4 and MCH2022 are not
    everything = images.list_images(REPO / "apps")
    assert {i["board"] for i in everything if i["app"] == "micropython" and i["sysbuild"]} == (
        {"xiao_esp32s3", "communicator_badge"} | {"ues31s043h800v480c_u"})
    assert {i["board"] for i in everything if i["app"] == "micropython" and not i["sysbuild"]} >= {
        "esp32p4_function_ev_board", "why2025_badge", "mch2022", "waveshare_esp32c5_zero"}


APPS = REPO / "apps"
BENCH = REPO / "tests/bench"
SAMPLES_DIR = REPO / "samples"
# The apps whose sysbuild.cmake sets MCUboot's overlay and configuration itself (their layout is another
# one's, or they hold the project's own key) instead of including lib/app_common/sysbuild/mcuboot_s31.cmake.
OWN_MCUBOOT = {"micropython", "multiapp"}


def s31_apps():
    """The S31 sysbuild apps of apps/, samples/ and tests/bench (no release images), by name."""
    listed = [i for root in (APPS, SAMPLES_DIR, BENCH) for i in images.list_images(root)
              if i["board"] in S31_BOARDS and i["sysbuild"]]
    return sorted({i["app"] for i in listed}), {(i["app"], i["board"]) for i in listed}


def app_dir(app):
    return next(root / app for root in (APPS, SAMPLES_DIR, BENCH) if (root / app).is_dir())


def code(path):
    """The file's text without its comment lines (# ...), which may name what they do not do."""
    return "".join(line for line in path.read_text().splitlines(True) if not line.lstrip().startswith("#"))


def resolved_includes(path):
    """The files the devicetree overlay or dtsi includes with quotes, as paths."""
    return {os.path.normpath(path.parent / name) for name in re.findall(r'^#include "([^"]+)"', path.read_text(), re.M)}


def mcuboot_overlay(app):
    """The devicetree overlay with which MCUboot of the app's S31 images is built."""
    cmake = code(app_dir(app) / "sysbuild.cmake")
    if app not in OWN_MCUBOOT:
        return REPO / "lib/app_common/sysbuild/mcuboot_s31.overlay"
    branch = cmake.split('MATCHES "esp32s31")', 1)[1]
    return app_dir(app) / re.search(r"mcuboot_DTC_OVERLAY_FILE \$\{CMAKE_CURRENT_LIST_DIR\}/(\S+)", branch).group(1)


def test_s31_apps_have_the_same_mcuboot_signature_and_layout():
    """What the app's files must say for its S31 images to boot through the one MCUboot: ED25519 (Kconfig.s31,
    ahead of sysbuild's Kconfig; or the app's own sysbuild.conf, or multiapp's own key), MCUboot's overlay and
    configuration (mcuboot_s31.cmake, or its own), and the application's partitions as MCUboot's overlay has them."""
    apps, pairs = s31_apps()
    assert apps == ["capture", "micropython", "multiapp", "osmosdr_hs", "ptp_chain", "rfprobe", "rxbench", "vrt_49_2"]
    assert [a for a in apps if (BENCH / a).is_dir()] == ["ptp_chain", "rfprobe", "rxbench"]
    assert [a for a in apps if (SAMPLES_DIR / a).is_dir()] == ["capture"]
    for app in apps:
        d = app_dir(app)
        up = "../.." + ("/.." if d.parent == BENCH else "")  # from the app dir to the repository root
        kconfig = code(d / "Kconfig.sysbuild") if (d / "Kconfig.sysbuild").exists() else ""
        conf = code(d / "sysbuild.conf") if (d / "sysbuild.conf").exists() else ""
        # The default of the choice has to come before sysbuild's own (share/sysbuild/images/bootloader/Kconfig)
        sourced = [m.group(1) for m in re.finditer(r'^r?source "(.*)"', kconfig, re.M)]
        own_key = f"{up}/lib/app_common/sysbuild/Kconfig.signing" in sourced and app == "multiapp"
        assert (sourced[:2] == [f"{up}/lib/app_common/sysbuild/Kconfig.s31", "share/sysbuild/Kconfig"] or own_key
                or "SB_CONFIG_BOOT_SIGNATURE_TYPE_ED25519=y" in conf), app

        cmake = code(d / "sysbuild.cmake")
        shared = f"include(${{CMAKE_CURRENT_LIST_DIR}}/{up}/lib/app_common/sysbuild/mcuboot_s31.cmake)" in cmake
        assert shared != (app in OWN_MCUBOOT), app
        if app in OWN_MCUBOOT:
            branch = cmake.split('MATCHES "esp32s31")', 1)[1]
            assert "mcuboot_DTC_OVERLAY_FILE" in branch and "mcuboot_s31.conf" in branch, app

        # The app's overlays for the boards (boards/ and socs/, Zephyr takes both) include the partitions of
        # MCUboot's overlay, and no other table.
        (partitions,) = {i for i in resolved_includes(mcuboot_overlay(app)) if "partitions" in i}
        for board in sorted(b for a, b in pairs if a == app):
            overlays = [f for f in (d / "boards" / f"{board}_esp32s31_hpcore.overlay", d / "socs/esp32s31_hpcore.overlay")
                        if f.exists()]
            tables = {i for f in overlays for i in resolved_includes(f) if "partitions" in os.path.basename(i)}
            assert tables == {partitions}, (app, board, overlays)

        # The reset path: the wrapper of sys_arch_reboot() (lib/app_common/reboot_s31.cmake; multiapp has its own)
        sources = [d / "CMakeLists.txt", *d.glob("*.cmake")]
        if app == "multiapp":
            text = code(d / "CMakeLists.txt")
            assert "src/reboot_s31.c" in text and "--wrap=sys_arch_reboot" in text
        else:
            assert any("include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/reboot_s31.cmake)" in code(f) for f in sources), app


def test_the_s31_defaults_are_for_the_s31_boards_only():
    """Kconfig.s31 and mcuboot_s31.cmake change MCUboot for the S31 boards alone: the apps that also build for
    the S3 (rfprobe's C6 and C5 images are no sysbuild images, micropython's S3 is) keep their signature type."""
    kconfig = code(REPO / "lib/app_common/sysbuild/Kconfig.s31")
    defaults = re.findall(r"^\s*default (\S+)(?: if (.*))?$", kconfig, re.M)
    assert [d for d, _ in defaults] == ["BOOT_SIGNATURE_TYPE_ED25519"]
    condition = defaults[0][1]
    assert set(re.findall(r'BOARD = "([^"]+)"', condition)) == S31_BOARDS
    assert re.fullmatch(r'BOARD = "[^"]+"( \|\| BOARD = "[^"]+")*', condition)
    cmake = code(REPO / "lib/app_common/sysbuild/mcuboot_s31.cmake")
    assert cmake.strip().startswith('if(BOARD_QUALIFIERS MATCHES "esp32s31")') and cmake.strip().endswith("endif()")
    assert len(re.findall(r"^\s*if\(", cmake, re.M)) == 1
    # micropython sets MCUboot for the S31 in its own branch, after the P4 one and ahead of the S3 default
    own = code(APPS / "micropython/sysbuild.cmake")
    assert own.index('MATCHES "esp32p4")') < own.index('MATCHES "esp32s31")') < own.index("else()")
    assert "mcuboot_s31.conf" not in own.split('MATCHES "esp32s31")')[0]
