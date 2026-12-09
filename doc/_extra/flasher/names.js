// SPDX-License-Identifier: GPL-3.0-or-later
//
// The release asset names the flasher understands, as pure functions so that node can test them
// (tests/host/test_flasher_names.py) without a DOM. The format is in doc/apps/flasher.md, "Release
// format": <name>-<tag>-<board>-<chip>.bin, or .uf2 for the RP2040.

export const CHIP_IDS = [
  "esp32", "esp32s2", "esp32s3", "esp32c2", "esp32c3", "esp32c5", "esp32c6", "esp32c61",
  "esp32h2", "esp32p4", "esp32s31", "rp2040",
];

const TAG = String.raw`v\d+\.\d+\.\d+(?:-[0-9A-Za-z.]+)?`;
const WITH_TAG = new RegExp(`^(.+)-(${TAG})$`);
const EXT = /^(.+)\.(bin|uf2)$/;
const BOARD = /^[a-z0-9_]+$/;

function result(rest, board, chip, ext) {
  const m = WITH_TAG.exec(rest);
  if (!m || !BOARD.test(board)) return null;
  if ((ext === "uf2") !== (chip === "rp2040")) return null;
  return { name: m[1], tag: m[2], board, chip, ext };
}

// <name>-<tag>-<board>-<chip>.<ext> to {name, tag, board, chip, ext}, or null for any other file.
export function parseAssetName(file) {
  const e = EXT.exec(file);
  if (!e) return null;
  const fields = e[1].split("-");
  if (fields.length < 4) return null;
  const chip = fields.pop();
  const board = fields.pop();
  if (!CHIP_IDS.includes(chip)) return null;
  return result(fields.join("-"), board, chip, e[2]);
}

// The names from before the chip was part of the name: <name>-<tag>-<board>.<ext>, accepted when
// the board is one the page knows (a key of knownBoards, whose entry's "chip" is its primary chip).
export function parseLegacyName(file, knownBoards) {
  const e = EXT.exec(file);
  if (!e) return null;
  const fields = e[1].split("-");
  if (fields.length < 3) return null;
  const board = fields.pop();
  const entry = Object.hasOwn(knownBoards, board) ? knownBoards[board] : undefined;
  if (!entry || !entry.chip) return null;
  return result(fields.join("-"), board, entry.chip, e[2]);
}

// The release a ?release= value names: {owner, repo, tag}, tag null for the latest release. Forms:
// https://github.com/O/R/releases/tag/TAG, .../releases/latest, .../releases, and O/R@TAG, O/R.
// Anything else (another host, odd characters) throws an Error whose message the page shows.
const SAFE = /^[A-Za-z0-9_.-]+$/;

export function parseReleaseSpec(text) {
  let owner, repo, tag = null;
  const value = text.trim();
  if (/^[a-z][a-z0-9+.-]*:/i.test(value)) {
    let url;
    try {
      url = new URL(value);
    } catch {
      throw new Error("That is not a valid URL.");
    }
    if (url.protocol !== "https:" || !["github.com", "www.github.com"].includes(url.hostname)) {
      throw new Error("Only releases on https://github.com are supported.");
    }
    const parts = url.pathname.split("/").filter((x) => x);
    [owner, repo] = parts;
    if (parts[2] !== "releases" || (parts.length > 3 && !(parts[3] === "latest" && parts.length === 4) &&
        !(parts[3] === "tag" && parts.length === 5))) {
      throw new Error("Use a release page: https://github.com/OWNER/REPO/releases/tag/TAG or .../releases/latest.");
    }
    if (parts[3] === "tag") {
      try {
        tag = decodeURIComponent(parts[4]);
      } catch {
        throw new Error("The tag is not valid.");
      }
    }
  } else {
    const m = /^([^/@\s]+)\/([^/@\s]+)(?:@(\S+))?$/.exec(value);
    if (!m) throw new Error("Use OWNER/REPO, OWNER/REPO@TAG or a github.com release URL.");
    [, owner, repo, tag] = m;
    tag = tag ?? null;
  }
  for (const part of [owner, repo, tag ?? "x"]) {
    if (!SAFE.test(part ?? "") || part === "." || part === "..") throw new Error("Owner, repository and tag may only have letters, digits, . _ and -.");
  }
  return { owner, repo, tag };
}

// ESP image header chip ids (IMAGE_CHIP_ID of esptool-js 0.7.1's bundle; the S31's is 32).
const IMAGE_IDS = {
  esp32: 0, esp32s2: 2, esp32c3: 5, esp32s3: 9, esp32c2: 12, esp32c6: 13, esp32h2: 16,
  esp32p4: 18, esp32c61: 20, esp32c5: 23, esp32s31: 32,
};

// Where the second stage bootloader sits in flash (esptool's BOOTLOADER_FLASH_OFFSET); 0 if absent.
const BOOTLOADER_OFFSET = { esp32: 0x1000, esp32s2: 0x1000, esp32p4: 0x2000, esp32c5: 0x2000, esp32s31: 0x2000 };

// null when data starts with an ESP image header (magic 0xE9, chip id u16 LE at offset 12) of the
// chip, else the reason. On chips whose bootloader is not at 0x0 a whole flash image has the header
// at the bootloader offset, behind 0xFF padding.
export function checkImageHeader(data, chip) {
  const want = IMAGE_IDS[chip];
  if (want === undefined) return null; // Not an ESP chip with a known id: nothing to compare.
  // A merged image written at 0x0 starts with 0xFF padding up to the chip's bootloader offset.
  const base = data[0] !== 0xe9 && data[BOOTLOADER_OFFSET[chip] ?? 0] === 0xe9 ? BOOTLOADER_OFFSET[chip] ?? 0 : 0;
  if (data.length < base + 14 || data[base] !== 0xe9) return "not an ESP image (no 0xE9 magic byte)";
  const id = data[base + 12] | (data[base + 13] << 8);
  if (id !== want) return `the image header is for chip id ${id}, not for the ${chip} (id ${want})`;
  return null;
}
