# SPDX-License-Identifier: GPL-3.0-or-later
"""doc/_extra/flasher/names.js: the asset name parser of the web flasher.

tests/host/asset_names.json lists file names with the expected parse (or null). The same table
checks nix/release.py's names in test_release.py. Node runs the JavaScript, without a DOM.
"""

import json
import shutil
import subprocess

import pytest

from conftest import REPO

NAMES = REPO / "tests/host/asset_names.json"
MODULE = REPO / "doc/_extra/flasher/names.js"

SCRIPT = """
import { parseAssetName } from "%s";
import { readFileSync } from "node:fs";
const rows = JSON.parse(readFileSync(process.argv[2], "utf8"));
console.log(JSON.stringify(rows.map((r) => parseAssetName(r.file))));
"""

pytestmark = pytest.mark.skipif(shutil.which("node") is None, reason="node is not installed")


def test_parse_asset_names(tmp_path):
    script = tmp_path / "parse.mjs"
    script.write_text(SCRIPT % MODULE.as_uri())
    out = subprocess.run(["node", str(script), str(NAMES)], capture_output=True, text=True,
                         check=True).stdout
    got = json.loads(out)
    rows = json.loads(NAMES.read_text())
    assert len(got) == len(rows) > 0
    bad = [(r["file"], r["expect"], g) for r, g in zip(rows, got) if r["expect"] != g]
    assert not bad


def run_js(tmp_path, body):
    """Run body (JavaScript with names.js imported as `n`) in node and return its JSON output."""
    script = tmp_path / "case.mjs"
    script.write_text(f'import * as n from "{MODULE.as_uri()}";\n{body}\n')
    out = subprocess.run(["node", str(script)], capture_output=True, text=True, check=True).stdout
    return json.loads(out)


RELEASE_SPECS = [
    ("https://github.com/o/r/releases/tag/v1.0.0", {"owner": "o", "repo": "r", "tag": "v1.0.0"}),
    ("https://github.com/o/r/releases/latest", {"owner": "o", "repo": "r", "tag": None}),
    ("https://github.com/o/r/releases", {"owner": "o", "repo": "r", "tag": None}),
    ("o/r@v1.0.0", {"owner": "o", "repo": "r", "tag": "v1.0.0"}),
    ("o/r", {"owner": "o", "repo": "r", "tag": None}),
    ("https://example.com/o/r/releases/tag/v1.0.0", "error"),
    ("http://github.com/o/r/releases/tag/v1.0.0", "error"),
    ("https://github.com/o/r/releases/tag", "error"),
    ("https://github.com/o/r/releases/tag/v1%2F2", "error"),
    ("https://github.com/../r/releases/latest", "error"),
    ("../r@v1.0.0", "error"),
    ("o/r@..", "error"),
]


def test_parse_release_spec(tmp_path):
    body = f"""
const out = [];
for (const text of {json.dumps([t for t, _ in RELEASE_SPECS])}) {{
  try {{ out.push(n.parseReleaseSpec(text)); }} catch (e) {{ out.push("error"); }}
}}
console.log(JSON.stringify(out));
"""
    got = run_js(tmp_path, body)
    assert [(t, g) for (t, _), g in zip(RELEASE_SPECS, got)] == [(t, e) for t, e in RELEASE_SPECS]


def test_check_image_header(tmp_path):
    body = """
const img = (id, at = 0) => {
  const d = new Uint8Array(at + 32).fill(at ? 0xff : 0);
  d[at] = 0xe9; d[at + 12] = id & 0xff; d[at + 13] = id >> 8;
  return d;
};
console.log(JSON.stringify({
  s3: n.checkImageHeader(img(9), "esp32s3"),
  wrongChip: n.checkImageHeader(img(5), "esp32s3"),
  esp32At1000: n.checkImageHeader(img(0, 0x1000), "esp32"),
  p4At2000: n.checkImageHeader(img(18, 0x2000), "esp32p4"),
  c5At2000: n.checkImageHeader(img(23, 0x2000), "esp32c5"),
  s31At2000: n.checkImageHeader(img(32, 0x2000), "esp32s31"),
  s3At2000: n.checkImageHeader(img(9, 0x2000), "esp32s3"),
  noMagic: n.checkImageHeader(new Uint8Array(64), "esp32s3"),
}));
"""
    got = run_js(tmp_path, body)
    assert got["s3"] is None
    assert got["wrongChip"] and "chip id 5" in got["wrongChip"]
    assert got["esp32At1000"] is None
    # P4, C5 and S31 merged images have 0xFF up to the bootloader at 0x2000 (v0.4.0-rc4 images).
    assert got["p4At2000"] is None
    assert got["c5At2000"] is None
    assert got["s31At2000"] is None
    assert got["s3At2000"] and "0xE9" in got["s3At2000"]
    assert got["noMagic"] and "0xE9" in got["noMagic"]


def test_parse_legacy_name(tmp_path):
    body = """
const boards = { xiao_esp32s3: { chip: "esp32s3" } };
console.log(JSON.stringify([
  n.parseLegacyName("zsdr-multiapp-v0.3.1-xiao_esp32s3.bin", boards),
  n.parseLegacyName("zsdr-multiapp-v0.3.1-unknown_board.bin", boards),
]));
"""
    known, unknown = run_js(tmp_path, body)
    assert known == {"name": "zsdr-multiapp", "tag": "v0.3.1", "board": "xiao_esp32s3",
                     "chip": "esp32s3", "ext": "bin"}
    assert unknown is None


def test_old_release_names_still_parse(tmp_path):
    """Releases from before the rename name their assets esp-sdr-*: ?release= still accepts them."""
    body = """
const boards = { xiao_esp32s3: { chip: "esp32s3" } };
console.log(JSON.stringify([
  n.parseAssetName("esp-sdr-multiapp-v0.3.1-xiao_esp32s3-esp32s3.bin"),
  n.parseAssetName("zsdr-multiapp-v0.3.1-xiao_esp32s3-esp32s3.bin"),
  n.parseLegacyName("esp-sdr-multiapp-v0.3.1-xiao_esp32s3.bin", boards),
]));
"""
    old, new, legacy = run_js(tmp_path, body)
    assert old == {"name": "esp-sdr-multiapp", "tag": "v0.3.1", "board": "xiao_esp32s3",
                   "chip": "esp32s3", "ext": "bin"}
    assert new["name"] == "zsdr-multiapp"
    assert legacy["name"] == "esp-sdr-multiapp"


def test_flasher_old_firmware_fallbacks():
    """flasher.js falls back to esdr in the REPL and reads the old localStorage key."""
    js = (MODULE.parent / "flasher.js").read_text()
    assert "import esdr as m" in js and "import zsdr as m" in js
    assert '"esp-sdr-flasher-board"' in js
    # The REPL line prints the shell's reply: handOver() looks for "not found" in it.
    assert "print(m.shell(" in js
    # Releases of the old repository name are this project's too: no foreign warning.
    assert '"cyber-murmel/esp-sdr-zephyr"' in js and "[PROJECT, OLD_PROJECT].includes" in js
