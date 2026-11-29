# SPDX-License-Identifier: GPL-3.0-or-later
"""nix/images.py: the release image names (golden list) and the rule that derives them.

The release asset name of an image is its `name`, so a renamed scenario renames a download.
tests/host/image_names.golden pins every image as one line, sorted:

    board name app sysbuild extraArgs(JSON)

When a change to apps/*/sample.yaml or to the naming rule alters the list on purpose, the failure
message shows the added and removed lines; copy them into the golden file (or regenerate it with
`python3 tests/host/test_image_names.py`).
"""

import difflib
import json

import pytest

from conftest import REPO, load

images = load("nix/images.py")

GOLDEN = REPO / "tests/host/image_names.golden"


def current_lines():
    rows = [f"{i['board']} {i['name']} {i['app']} {str(i['sysbuild']).lower()} "
            f"{json.dumps(i['extraArgs'])}" for i in images.list_images(REPO / "apps")]
    return sorted(rows)


def test_image_list_matches_golden():
    golden = GOLDEN.read_text().splitlines()
    now = current_lines()
    if golden == now:
        return
    diff = [line for line in difflib.unified_diff(golden, now, "golden", "current", n=0, lineterm="")
            if line[:1] in "+-" and line[:3] not in ("+++", "---")]
    pytest.fail("the release image list changed (update tests/host/image_names.golden on purpose):\n"
                + "\n".join(diff))


@pytest.mark.parametrize("app,test,expected", [
    ("osmosdr", "sample.esp_sdr.osmosdr.s31", "osmosdr"),
    ("osmosdr", "sample.esp_sdr.osmosdr.s31.loadlog", "osmosdr-loadlog"),
    ("osmosdr", "sample.esp_sdr.osmosdr.serial.diag", "osmosdr-serial-diag"),
    ("vrt_49_2", "sample.esp_sdr.vrt_49_2.s3", "vrt_49_2"),
    ("why2025_badge", "sample.esp_sdr.why2025_badge.p4", "why2025_badge"),
    ("capture", "sample.esp_sdr.capture", "capture"),
])
def test_image_name_rule(app, test, expected):
    assert images.image_name(app, test, "apps/x/sample.yaml") == expected


def test_image_name_needs_app_in_id():
    with pytest.raises(SystemExit, match=r"apps/x/sample.yaml: .*osmosdr"):
        images.image_name("osmosdr", "sample.esp_sdr.other.s3", "apps/x/sample.yaml")


if __name__ == "__main__":
    GOLDEN.write_text("\n".join(current_lines()) + "\n")
