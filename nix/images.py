#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""List the firmware images of apps/*/sample.yaml as JSON, for default.nix.

    images.py APPS_DIR [EXCLUDED_APP ...]

One image per test and allowed platform, as twister builds them. The name is the app directory
plus the test id's components after the one that equals the directory, without chip tags, joined
by "-" (image_name: sample.esp_sdr.osmosdr.s31.loadlog is osmosdr-loadlog); pytest harness tests
need a desk fixture and are left out.

An image's description (firmware-<board>.json, the web flasher) is the sample.description of its
sample.yaml, unless the app has a descriptions.yaml next to it: a mapping from scenario id to text,
and the image takes the entry whose key is the longest dot-component prefix of its scenario id
(sample.esp_sdr.osmosdr.s31 covers .s31.loadlog too). Twister's schema has no per-scenario
description, which is why those live in their own file.

devKey marks an image that is for the bench only: its app opts into the project's own signing
key (lib/app_common/sysbuild/Kconfig.signing, sourced by its Kconfig.sysbuild, which defaults on per
board), and a release build has no such key (no ESDR_SIGNING_KEY), so MCUboot's public
development key signs the image. An app that does not opt in is not marked, whatever key it is
signed with (apps/vrt_49_2 gets ED25519 from lib/app_common/sysbuild/Kconfig.s31 and leaves the key at MCUboot's
default, its public development key: by decision).
"""

import json
import re
import shlex
import sys
from pathlib import Path

import yaml


def as_list(value):
    if value is None:
        return []
    # As a shell reads it: EXTRA_CONF_FILE="a.conf;b.conf" is one argument without the quotes.
    return shlex.split(value) if isinstance(value, str) else list(value)


SIGNING_KCONFIG = "../lib/app_common/sysbuild/Kconfig.signing"  # relative to apps/


# What the defaults of ESDR_SIGNING may be: "default y", "default n" and "default y if BOARD = "a" ||
# BOARD = "b"". Anything else (a != or a negation, an earlier "default n if", a condition on
# something but the board) would be misread, so it stops the build of the image list.
BOARD_CONDITION = re.compile(r'BOARD\s*=\s*"[^"]+"(?:\s*\|\|\s*BOARD\s*=\s*"[^"]+")*')


def signing_boards(apps):
    """The boards ESDR_SIGNING defaults to y for in Kconfig.signing: a set of names, or {"*"}."""
    path = Path(apps) / SIGNING_KCONFIG
    if not path.exists():
        return set()
    # The config's own block: up to the next unindented line.
    block = re.search(r"^config ESDR_SIGNING\n((?:[ \t].*\n|\n)*)", path.read_text(), re.M)
    if not block:
        sys.exit(f"{path}: no config ESDR_SIGNING, which nix/images.py reads")
    first = path.read_text()[:block.start(1)].count("\n")
    boards = set()
    for number, line in enumerate(block.group(1).splitlines(), first + 1):
        text = re.sub(r"\s+#.*$", "", line.strip())
        if text in ("help", "---help---"):
            break  # the help text runs to the end of the block
        if not re.match(r"default\b", text):
            continue
        m = re.fullmatch(r"default\s+([yn])(?:\s+if\s+(.+))?", text)
        if m and m.group(2) is None:
            if m.group(1) == "y":
                boards.add("*")
        elif m and m.group(1) == "y" and BOARD_CONDITION.fullmatch(m.group(2)):
            boards.update(re.findall(r'"([^"]+)"', m.group(2)))
        else:
            sys.exit(f"{path}:{number}: cannot read `{text}`: nix/images.py takes `default y`, "
                     '`default n` and `default y if BOARD = "a" || BOARD = "b"` of ESDR_SIGNING')
    return boards


def opts_into_signing(apps, app):
    """Whether the app's Kconfig.sysbuild sources the project's signing Kconfig."""
    kconfig = Path(apps) / app / "Kconfig.sysbuild"
    return kconfig.exists() and re.search(
        r'^\s*r?source\s+"[^"]*Kconfig\.signing"', kconfig.read_text(), re.M) is not None


CHIP_TAGS = {"s3", "s31", "c5", "c6", "p4", "mch2022"}


def image_name(app, test, sample):
    """The image name of scenario TEST of app directory APP: APP, then the id components after
    the one that equals APP, minus the chip tags, each joined with "-" (SAMPLE is for errors)."""
    parts = test.split(".")
    if app not in parts:
        sys.exit(f"{sample}: scenario id {test} does not contain the app directory name {app}")
    rest = [p for p in parts[parts.index(app) + 1:] if p not in CHIP_TAGS]
    return "-".join([app] + rest)


def pick_description(descriptions, test, default):
    """The text of the DESCRIPTIONS key that is the longest dot-component prefix of scenario id
    TEST, else DEFAULT."""
    parts = test.split(".")
    for n in range(len(parts), 0, -1):
        text = descriptions.get(".".join(parts[:n]))
        if text is not None:
            return " ".join(str(text).split())
    return default


def list_images(apps, exclude=()):
    """The images of APPS_DIR's sample.yaml files, as dicts (main() prints them)."""
    images = {}
    signing = signing_boards(apps)
    for sample in sorted(Path(apps).glob("*/sample.yaml")):
        app = sample.parent.name
        if app in exclude:
            continue
        doc = yaml.safe_load(sample.read_text())
        common = doc.get("common") or {}
        description = " ".join(((doc.get("sample") or {}).get("description") or "").split())
        extra = sample.with_name("descriptions.yaml")
        descriptions = (yaml.safe_load(extra.read_text()) or {}) if extra.exists() else {}
        for test, conf in doc["tests"].items():
            conf = {**common, **(conf or {})}
            if conf.get("harness") == "pytest":
                continue
            extra_args = as_list(conf.get("extra_args"))
            name = image_name(app, test, sample)
            sysbuild = bool(conf.get("sysbuild", False))
            for platform in as_list(conf.get("platform_allow")):
                board, soc = platform.split("/")[:2]
                key = f"{board}/{name}"
                if key in images:
                    sys.exit(f"{sample}: {key} comes from two tests")
                images[key] = {
                    "app": app,
                    "name": name,
                    "board": board,
                    "chip": soc,
                    "platform": platform,
                    "sysbuild": sysbuild,
                    "devKey": sysbuild and bool(signing & {board, "*"})
                    and opts_into_signing(apps, app),
                    "extraArgs": extra_args,
                    "description": pick_description(descriptions, test, description),
                }
    return list(images.values())


def main():
    json.dump(list_images(sys.argv[1], set(sys.argv[2:])), sys.stdout, indent=1)


if __name__ == "__main__":
    main()
