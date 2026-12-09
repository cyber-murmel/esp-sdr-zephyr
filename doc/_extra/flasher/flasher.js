// SPDX-License-Identifier: GPL-3.0-or-later
//
// The web flasher: writes one image of a release at 0x0 with esptool-js over Web Serial. Each
// image is a whole flash image (bootloader or MCUboot, the app, multiapp's FAT volume), so one
// write at 0x0 is all. Where the images come from is a source: the SiteSource is this project's
// latest release (firmware/firmware.json, copied into the site by .github/workflows/docs.yml
// from the assets nix/release.py made), the GitHubSource is any release on GitHub that follows
// the format of doc/apps/flasher.md (?release=). The asset names are read by names.js.

import { checkImageHeader, parseAssetName, parseLegacyName, parseReleaseSpec } from "./names.js";

const ESPTOOL_JS = "https://cdn.jsdelivr.net/npm/esptool-js@0.7.1/bundle.js";
const PROJECT = "cyber-murmel/esp-sdr-zephyr";
const RELEASES = `https://github.com/${PROJECT}/releases`;
const API = "https://api.github.com/repos";
// raw.githubusercontent.com sends CORS headers, unlike the release downloads. The branch
// flasher-images holds <tag>/<file> and <tag>/firmware.json of each release (flasher-images.yml).
const RAW = "https://raw.githubusercontent.com";
const IMAGE_BRANCH = "flasher-images";
// The esp-sdr apps' USB vendor ID (doc/apps/build-and-flash.md, USB IDs and host access).
const ESP_SDR_VID = 0x2fe3;
// The USB-Serial-JTAG of the S3, C5, C6, P4 and S31.
const ESPRESSIF_VID = 0x303a;
const USJ_PID = 0x1001;

// esptool-js's CHIP_NAME per chip of firmware.json.
// esptool-js 0.7.1 knows all of them (checked in its bundle). The RP2040 is download only.
const CHIPS = {
  esp32: "ESP32",
  esp32s2: "ESP32-S2",
  esp32s3: "ESP32-S3",
  esp32c2: "ESP32-C2",
  esp32c3: "ESP32-C3",
  esp32c5: "ESP32-C5",
  esp32c6: "ESP32-C6",
  esp32c61: "ESP32-C61",
  esp32h2: "ESP32-H2",
  esp32p4: "ESP32-P4",
  esp32s31: "ESP32-S31",
  rp2040: "RP2040",
};

// How the page reaches the ROM bootloader, on its own: an S3 esp-sdr app's port (USB vendor 2fe3)
// restarts into the ROM's download mode on the USB-Serial-JTAG (shell "download", or that through
// esdr.shell() from MicroPython; "usj" on older firmware); the app ports of the other chips do not
// flash, and the page says so; any other port is first tried as it is,
// for a board already in download mode, then reset by esptool (RTS and DTR, or the USB-Serial-JTAG's own sequence). The hints say what
// to do when none of that reaches the chip.
// The hints start with download mode by hand: a reset by the page makes some boards leave the bus
// and come back as a new port (the S31's USB-Serial-JTAG), which Web Serial cannot follow.
const byHand = (how) => `<p>Put the board into download mode first: ${how}. Then pick its port.</p>`;
const BOOT_RST = byHand("hold BOOT, press and release RST, then release BOOT");
const BOOT_PLUG = byHand("hold BOOT while plugging the board in (or hold BOOT and press RESET)");
// What the page does when the board is not in download mode yet.
const AUTO = "<p>Without that, the page tries to get the board there itself (an esp-sdr app, " +
  "MicroPython or a reset through the port). That works on most boards; when it fails, use the " +
  "buttons.</p>";
// For a board the page does not know (another project's).
const GENERIC = byHand("hold BOOT and press RESET, or hold BOOT while plugging the board in") + AUTO;

// Display names and hints (doc/apps/build-and-flash.md, Building and flashing; doc/dev/chips.md), per chip
// where a board has two. "chip" is the board's primary chip: the chip of an old asset name that has none.
const BOARDS = {
  xiao_esp32s3: {
    chip: "esp32s3",
    name: "Seeed XIAO ESP32S3",
    hint: BOOT_PLUG + AUTO + "<p>A running esp-sdr app restarts into download mode, which comes " +
      "up as a new port (\"USB JTAG/serial debug unit\"): the first time, the browser asks for it " +
      "once more.</p>",
  },
  communicator_badge: {
    chip: "esp32s3",
    name: "Hackaday Communicator badge (ESP32-S3)",
    hint: "<p>The badge has no boot button: an esp-sdr app or MicroPython on it restarts into " +
      "download mode when the page asks. When no app answers, short test pad TP1 (IO0) to ground " +
      "while pressing reset, then pick the port.</p>",
  },
  xiao_esp32c6: {
    chip: "esp32c6",
    name: "Seeed XIAO ESP32C6",
    hint: BOOT_PLUG + AUTO,
  },
  waveshare_esp32c5_zero: {
    chip: "esp32c5",
    name: "Waveshare ESP32-C5-Zero",
    hint: BOOT_PLUG + AUTO,
  },
  why2025_badge: {
    chip: "esp32p4",
    name: "WHY2025 badge (ESP32-P4 and ESP32-C6)",
    hint: "<p>The page gets the chip into download mode through the port.</p>",
    chips: {
      esp32p4: "<p>Connect to the P4's USB port.</p>",
      esp32c6: "<p>The C6 reaches USB-C port J8 only while the P4 drives its GPIO2 high: run " +
        "<code>esdr.usb_to_c6()</code> in the P4's MicroPython, or a P4 image built with " +
        "<code>CONFIG_WHY2025_BADGE_USB_TO_C6=y</code>, then connect to J8.</p>",
    },
  },
  esp32p4_function_ev_board: {
    chip: "esp32p4",
    name: "ESP32-P4-Function-EV-Board",
    hint: "",
    chips: {
      esp32p4: BOOT_RST + "<p>Connect to the board's USB-UART port.</p>" + AUTO,
      esp32c6: "<p>The on-board ESP32-C6 has no USB port of its own: <code>c6_bootstrap</code> on " +
        "the P4 installs C6 images. Download them from here.</p>",
    },
  },
  esp32s31_function_coreboard: {
    chip: "esp32s31",
    name: "ESP32-S31 Function CoreBoard",
    hint: BOOT_RST + "<p>Pick USB-C port J1, the chip's USB-Serial-JTAG. The UART bridge's " +
      "port J3 (a CP2102N) did not flash in a test. The apps' own USB port is the USB-A socket J4 " +
      "(high speed): it does not flash, and neither does the RJ45 the Ethernet apps send samples " +
      "over.</p>",
  },
  ues31s043h800v480c_u: {
    chip: "esp32s31",
    name: "VIEWE UES31S043H800V480C-U (ESP32-S31, 4.3\" display)",
    hint: BOOT_RST + "<p>The USB-C socket is a CH340C.</p>" + AUTO,
  },
  mch2022: {
    chip: "esp32",
    name: "MCH2022 badge (ESP32)",
    hint: "<p>The RP2040 bridges the ESP32's UART to USB and resets it into download mode from " +
      "RTS and DTR, as esptool expects.</p>",
  },
  mch2022_rp2040: {
    chip: "rp2040",
    name: "MCH2022 badge (RP2040)",
    hint: "<p>The RP2040 takes a <code>.uf2</code>: start its USB bootloader (hold SELECT while " +
      "plugging the badge in) and copy the file onto the RPI-RP2 drive. See " +
      "<a href=\"../apps/mch2022_coproc.html\">mch2022_coproc</a>.</p>",
  },
  t3_s3_sx1280pa: {
    chip: "esp32s3",
    name: "LilyGO T3-S3 SX1280PA (ESP32-S3)",
    hint: GENERIC,
  },
  esp32s3_devkitc: {
    chip: "esp32s3",
    name: "Espressif ESP32-S3-DevKitC",
    hint: GENERIC,
  },
};

// What an image signed with MCUboot's public development key (firmware.json "devKey", from
// nix/images.py) means: the release has no private key for the images whose sysbuild signs with
// the project's own.
const DEV_KEY_WARNING = "Bench only: signed with MCUboot's public development key. Anybody can " +
  "sign images this board's bootloader boots; do not use it where that matters.";

const $ = (id) => document.getElementById(id);
const state = {
  release: null, source: null, board: null, image: null, busy: false, wantUsj: false, pick: 0,
};

function store(key, value) {
  try {
    if (value === undefined) return localStorage.getItem(key);
    localStorage.setItem(key, value);
  } catch {
    return null;
  }
  return null;
}

function el(tag, attrs = {}, ...children) {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (k === "class") e.className = v;
    else if (k === "html") e.innerHTML = v;
    else e.setAttribute(k, v);
  }
  e.append(...children.filter((c) => c !== null && c !== undefined));
  return e;
}

function size(bytes) {
  return bytes >= 1 << 20 ? `${(bytes / (1 << 20)).toFixed(1)} MiB` : `${Math.ceil(bytes / 1024)} KiB`;
}

function log(line) {
  const pre = $("log");
  pre.textContent += line + "\n";
  pre.scrollTop = pre.scrollHeight;
}

function status(text, kind = "") {
  $("status").textContent = text;
  $("status").className = kind;
}

// An image without a checksum is download only: nothing it could be checked against.
const flashable = (img) => img && img.chip !== "rp2040" && CHIPS[img.chip] !== undefined && !!img.sha256;

// Board and image lists

function boardImages(board) {
  return state.release.images.filter((i) => i.board === board);
}

// The display name of a board; an own property only, so "constructor" is just a name.
function boardName(b) {
  return (Object.hasOwn(BOARDS, b) ? BOARDS[b].name : undefined) ?? b;
}

function renderBoards() {
  const boards = [...new Set(state.release.images.map((i) => i.board))];
  boards.sort((a, b) => boardName(a).localeCompare(boardName(b)));
  const select = $("board");
  select.replaceChildren(...boards.map((b) => el("option", { value: b }, boardName(b))));
  const saved = store("esp-sdr-flasher-board");
  select.value = boards.includes(saved) ? saved : boards.includes("xiao_esp32s3") ? "xiao_esp32s3" : boards[0];
  select.addEventListener("change", () => selectBoard(select.value));
  selectBoard(select.value);
}

function selectBoard(board) {
  state.board = board;
  store("esp-sdr-flasher-board", board);
  const info = Object.hasOwn(BOARDS, board) ? BOARDS[board] : {};
  const hint = $("hint");
  hint.innerHTML = info.hint ?? GENERIC;
  for (const [chip, text] of Object.entries(info.chips ?? {})) {
    hint.append(el("h3", {}, CHIPS[chip]), el("div", { html: text }));
  }
  renderImages();
}

function imageRow(img) {
  const input = el("input", { type: "radio", name: "image", value: img.file });
  input.addEventListener("change", () => selectImage(img));
  const tags = [];
  if (img.rank < 2) tags.push(el("span", { class: "tag" }, "recommended"));
  if (img.inMultiapp) tags.push(el("span", { class: "tag" }, "also in multiapp"));
  if (img.devKey) tags.push(el("span", { class: "tag warn" }, "bench only"));
  if (!flashable(img)) tags.push(el("span", { class: "tag" }, img.sha256 ? "download only" : "no checksum"));
  const download = el("a", { href: img.url, download: img.file }, "download");
  return el("label", { class: "image" },
    input,
    el("span", { class: "name" }, img.name, ...tags),
    el("span", { class: "meta" }, `${size(img.size)} · `, download),
    img.description ? el("span", { class: "desc" }, img.description) : null,
    img.devKey ? el("span", { class: "desc warning" }, DEV_KEY_WARNING) : null);
}

function renderImages() {
  const images = boardImages(state.board);
  const chips = [...new Set(images.map((i) => i.chip))].sort();
  const box = $("images");
  box.replaceChildren();
  for (const chip of chips) {
    const list = images.filter((i) => i.chip === chip)
      .sort((a, b) => a.rank - b.rank || a.name.localeCompare(b.name));
    if (chips.length > 1) box.append(el("h3", {}, CHIPS[chip] ?? chip));
    const recommended = list.filter((i) => i.rank < 2);
    const others = list.filter((i) => i.rank >= 2);
    box.append(...recommended.map(imageRow));
    if (others.length) {
      box.append(el("h3", {}, recommended.length ? "Other apps" : "Apps"), ...others.map(imageRow));
    }
  }
  // Not a bench only image, unless the board has nothing else.
  const flashables = images.filter(flashable).sort((a, b) => a.rank - b.rank);
  const first = flashables.find((i) => !i.devKey) ?? flashables[0] ?? images[0];
  const input = box.querySelector(`input[value="${CSS.escape(first.file)}"]`);
  input.checked = true;
  selectImage(first);
}

function selectImage(img) {
  state.image = img;
  state.wantUsj = false; // a pick for the S3's handover is for that image only
  prepare(img);
  // Shown beside the flash button, where the user is about to write it.
  const warning = $("devkey");
  warning.textContent = img.devKey ? DEV_KEY_WARNING : "";
  warning.hidden = !img.devKey;
  updateButton();
}

// A GitHubSource image is fetched and checked as soon as it is picked, because the flash button
// has to work within the click that opens the port chooser. The bytes stay in img.data.
const ready = (img) => !state.source.prefetch || !!img.data;

function updateButton() {
  const ok = "serial" in navigator && flashable(state.image) && ready(state.image) && !state.busy;
  $("flash").disabled = !ok;
  if (!flashable(state.image) && !state.busy) {
    status(state.image.sha256 ? "This image is download only." :
      "This release lists no checksum for this image, so the page does not flash it.");
  } else if (!state.busy && ["This image is download only."].includes($("status").textContent)) {
    status("");
  }
}

async function prepare(img) {
  const pick = ++state.pick;
  $("drop").hidden = true;
  if (!state.source.prefetch || !flashable(img) || img.data) return;
  status("Fetching the image...");
  try {
    img.data = await state.source.fetch(img);
    if (pick === state.pick) status(`${img.file}: sha256 ok.`, "ok");
  } catch (e) {
    if (pick !== state.pick) return;
    if (e instanceof FileDropNeeded) {
      showDrop(img, e.message);
    } else {
      status(`Failed: ${e?.message ?? e}`, "err");
    }
  }
  if (pick === state.pick) updateButton();
}

// The image is not on the image branch (or differs from the release's checksum): the user takes it
// from the release and gives it to the page, which checks it against the same checksum.
function showDrop(img, why) {
  $("drop-why").textContent = `${why}. `;
  const link = $("drop-link");
  link.href = img.url;
  link.textContent = img.file;
  $("drop-file").value = "";
  $("drop").hidden = false;
  status("Download the image from the release and choose it below.");
}

async function accept(file) {
  const img = state.image;
  if (!file || !img) return;
  try {
    img.data = await state.source.accept(img, new Uint8Array(await file.arrayBuffer()));
    $("drop").hidden = true;
    status(`${file.name}: sha256 ok.`, "ok");
  } catch (e) {
    status(`Refused: ${e?.message ?? e}`, "err");
  }
  updateButton();
}

// Flashing

async function sha256(data) {
  const digest = await crypto.subtle.digest("SHA-256", data);
  return [...new Uint8Array(digest)].map((b) => b.toString(16).padStart(2, "0")).join("");
}

// Sources: { label, repo, tag, url (the release page), prefetch, images, fetch(img) }. The images
// are { file, name, board, chip, size, sha256, url, description, rank, devKey, inMultiapp }.
// fetch(img) gives the image's bytes, checked against its sha256.

// Thrown by a GitHubSource's fetch when the page has to be given the file.
class FileDropNeeded extends Error {}

const SiteSource = {
  label: "latest release",
  repo: PROJECT,
  prefetch: false,
  async load() {
    const response = await fetch("firmware/firmware.json");
    if (!response.ok) throw new Error(`HTTP ${response.status}`);
    const release = await response.json();
    this.tag = release.tag;
    this.url = `${RELEASES}/tag/${release.tag}`;
    this.images = release.images.map((i) => ({ ...i, url: `firmware/${i.file}` }));
    return this;
  },
  async fetch(img) {
    const response = await fetch(`firmware/${img.file}`);
    if (!response.ok) throw new Error(`${img.file}: HTTP ${response.status}`);
    const data = new Uint8Array(await response.arrayBuffer());
    if ((await sha256(data)) !== img.sha256) throw new Error(`${img.file}: checksum mismatch`);
    return data;
  },
};

// The prefix all the distinct names share, up to and including a "-" (so "esp-sdr-" goes away),
// unless that would leave nothing or there is only one distinct name.
function commonPrefix(names) {
  const distinct = [...new Set(names)];
  if (distinct.length < 2) return "";
  let p = distinct[0];
  for (const n of distinct) while (!n.startsWith(p)) p = p.slice(0, -1);
  const cut = p.lastIndexOf("-") + 1;
  return distinct.every((n) => n.length > cut) ? p.slice(0, cut) : "";
}

function rateLimitMessage(response) {
  const reset = Number(response.headers.get("x-ratelimit-reset"));
  const when = reset ? ` It resets at ${new Date(reset * 1000).toLocaleTimeString()}.` : "";
  return "GitHub's limit of 60 requests per hour for this address is used up." + when;
}

class GitHubSource {
  constructor(spec) {
    this.owner = spec.owner;
    this.repo = `${spec.owner}/${spec.repo}`;
    this.prefetch = true;
    this.spec = spec;
  }

  async load() {
    const { owner, repo, tag } = this.spec;
    const o = encodeURIComponent(owner);
    const r = encodeURIComponent(repo);
    const api = `${API}/${o}/${r}/releases/${tag ? `tags/${encodeURIComponent(tag)}` : "latest"}`;
    let response;
    try {
      response = await fetch(api);
    } catch {
      throw new Error("Could not reach api.github.com.");
    }
    if (response.status === 404) {
      throw new Error(`There is no release ${tag ?? "(latest)"} of ${this.repo}.`);
    }
    if ((response.status === 403 || response.status === 429) &&
        response.headers.get("x-ratelimit-remaining") === "0") {
      throw new Error(rateLimitMessage(response));
    }
    if (response.status === 403) throw new Error("GitHub refused the request (HTTP 403).");
    if (!response.ok) throw new Error(`api.github.com answered HTTP ${response.status}.`);
    const release = await response.json();
    this.tag = release.tag_name;
    this.url = release.html_url ?? `https://github.com/${this.repo}/releases/tag/${this.tag}`;
    this.rawDir = `${RAW}/${o}/${r}/${IMAGE_BRANCH}/${encodeURIComponent(this.tag)}`;

    const images = [];
    for (const a of release.assets ?? []) {
      const named = parseAssetName(a.name);
      const p = named ?? parseLegacyName(a.name, BOARDS);
      if (!p) continue;
      const digest = /^sha256:([0-9a-f]{64})$/.exec(a.digest ?? "");
      images.push({
        file: a.name, name: p.name, board: p.board, chip: p.chip, size: a.size,
        sha256: digest ? digest[1] : null, url: a.browser_download_url,
        description: "", rank: 2, devKey: false, inMultiapp: false,
        // A name without a chip got the board's main chip: a guess, which firmware.json can correct.
        chipGuessed: !named,
      });
    }
    images.sort((a, b) => a.name.localeCompare(b.name) || a.file.localeCompare(b.file));

    // Names, descriptions and ranks of the release's own firmware.json, from the branch. The
    // branch is unsigned: use it only when its sha256 is the API digest of the release's asset.
    let meta = null;
    const asset = (release.assets ?? []).find((a) => a.name === "firmware.json");
    const want = /^sha256:([0-9a-f]{64})$/.exec(asset?.digest ?? "");
    if (!want) {
      console.warn("firmware.json of the release has no digest: names and ranks are derived from the file names.");
    } else {
      try {
        const m = await fetch(`${this.rawDir}/firmware.json`);
        if (m.ok) {
          const bytes = new Uint8Array(await m.arrayBuffer());
          if ((await sha256(bytes)) === want[1]) {
            meta = JSON.parse(new TextDecoder().decode(bytes));
          } else {
            console.warn("firmware.json of the branch does not match the release's digest: ignored.");
          }
        }
      } catch {
        // Not there: the rest is derived from the names.
      }
    }
    if (meta) {
      const byFile = new Map((meta.images ?? []).map((i) => [i.file, i]));
      for (const img of images) {
        const m = byFile.get(img.file);
        if (!m) continue;
        for (const key of ["description", "rank", "devKey", "inMultiapp", "name"]) {
          if (m[key] !== undefined) img[key] = m[key];
        }
        // A board with two chips (the WHY2025 badge) has images for both under one board name.
        if (img.chipGuessed && Object.hasOwn(CHIPS, m.chip ?? "")) img.chip = m.chip;
      }
    } else {
      const cut = commonPrefix(images.map((i) => i.name)).length;
      for (const img of images) img.name = img.name.slice(cut);
      const seen = new Set();
      for (const img of images) {
        const key = `${img.board} ${img.chip}`;
        if (!seen.has(key)) img.rank = 0;
        seen.add(key);
      }
    }
    this.images = images;
    return this;
  }

  // The bytes must match the API's checksum and be an image for the chip.
  async accept(img, data) {
    if ((await sha256(data)) !== img.sha256) {
      throw new Error(`${img.file}: checksum mismatch, not the file of this release`);
    }
    const bad = checkImageHeader(data, img.chip);
    if (bad) throw new Error(`${img.file}: ${bad}`);
    return data;
  }

  async fetch(img) {
    let why;
    try {
      const response = await fetch(`${this.rawDir}/${encodeURIComponent(img.file)}`);
      if (response.ok) {
        const data = new Uint8Array(await response.arrayBuffer());
        if ((await sha256(data)) === img.sha256) return await this.accept(img, data);
        why = "the copy on the image branch does not match the release's checksum";
      } else {
        why = `there is no copy on the image branch (HTTP ${response.status})`;
      }
    } catch (e) {
      if (!(e instanceof TypeError)) throw e;
      why = "the image branch could not be reached";
    }
    throw new FileDropNeeded(why[0].toUpperCase() + why.slice(1));
  }
}

// What the port says within ms milliseconds.
async function readFor(port, ms) {
  const reader = port.readable.getReader();
  const decoder = new TextDecoder();
  let text = "";
  const timer = setTimeout(() => reader.cancel(), ms);
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) break;
      text += decoder.decode(value, { stream: true });
    }
  } finally {
    clearTimeout(timer);
    reader.releaseLock();
  }
  return text;
}

// An esp-sdr app's shell (USB CDC-ACM) restarts the S3 into the ROM's download mode on the
// USB-Serial-JTAG on "download", as BOOT held during a reset does. Firmware from before that
// command gets "usj", which only hands the port to the USB-Serial-JTAG while the app runs on (a
// reset then brings the app back). Where MicroPython runs (multiapp's autostart on the Communicator) the port is its REPL, whose esdr.shell() runs the shell's commands: as west
// dfu does, Ctrl-C stops the running Python app and a ">>>" tells the REPL from the shell.
// The apps of the other chips have neither command: null when the app answers "not found" to both,
// else the command that was taken ("download" or "usj").
async function handOver(port) {
  let taken = "download";
  await port.open({ baudRate: 115200 });
  try {
    await port.setSignals({ dataTerminalReady: true });
    const writer = port.writable.getWriter();
    const send = (text) => writer.write(new TextEncoder().encode(text));
    const command = (repl, cmd) => send(repl ? `import esdr; esdr.shell("${cmd}")\r\n` : `${cmd}\r\n`);
    await send("\x03\r\n");
    const repl = (await readFor(port, 700)).includes(">>>");
    log(repl ? "MicroPython REPL: esdr.shell(\"download\")" : "shell: download");
    await command(repl, "download");
    const reply = await readFor(port, 800);
    if (/not found/i.test(reply)) {
      log("No download command (older firmware): usj");
      await command(repl, "usj");
      taken = "usj";
      // An S3 that takes it leaves the bus before it can answer.
      if (/not found/i.test(await readFor(port, 800))) taken = null;
    }
    writer.releaseLock();
    await sleep(500);
  } catch {
    // The app leaves the bus as it answers.
  }
  try {
    await port.close();
  } catch {
    // Already gone.
  }
  return taken;
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const isUsj = (port) => {
  const info = port.getInfo();
  return info.usbVendorId === ESPRESSIF_VID && info.usbProductId === USJ_PID;
};

// The USB-Serial-JTAG that comes up after a handover, if the browser may use it already (it was
// picked before); null when it needs the user's permission first.
// "back" when the app's port leaves and comes again instead: the chip restarted into its app,
// which takes the USB port back. "stayed" when it never leaves: the app did not act on the command.
async function waitForUsj(before, ms) {
  let left = false;
  for (const end = Date.now() + ms; Date.now() < end;) {
    await sleep(300);
    const ports = await navigator.serial.getPorts();
    const port = ports.find((p) => isUsj(p) && !before.includes(p));
    if (port) return port;
    const app = ports.some((p) => p.getInfo().usbVendorId === ESP_SDR_VID);
    if (!app) left = true;
    else if (left) return "back";
  }
  return left ? null : "stayed";
}

// esptool-js on the port in the ROM bootloader: first as it is, with one short attempt, for a
// board already in download mode (the buttons, or an app's "download"); then with esptool's reset
// into download mode, RTS and DTR or the USB-Serial-JTAG's sequence. The first attempt matters
// most: a reset of the USB-Serial-JTAG makes some chips (the S31) leave the bus and come back as a
// new port, which Web Serial cannot follow.
async function connect({ ESPLoader, Transport }, port, { appRuns = false } = {}) {
  const terminal = { clean() {}, writeLine: log, write: (s) => log(s) };
  const attempt = async (mode, attempts) => {
    const transport = new Transport(port, false);
    const loader = new ESPLoader({
      transport,
      baudrate: Number($("baud").value),
      romBaudrate: 115200,
      terminal,
    });
    if (attempts) {
      // main() takes no attempt count: one try is enough to see a waiting bootloader.
      const detect = loader.detectChip.bind(loader);
      loader.detectChip = (mode) => detect(mode, attempts);
    }
    try {
      await loader.main(mode);
      return { transport, loader };
    } catch (e) {
      try {
        await transport.disconnect();
      } catch {
        // Closed already.
      }
      throw e;
    }
  };

  // After "usj" the app still runs and only lent the USB-Serial-JTAG: a plain open and close of it
  // may restart the chip into that app, which takes the port away. Only its own reset helps there.
  if (!appRuns) {
    status("Connecting: is the bootloader waiting already?");
    try {
      return await attempt("no_reset", 1);
    } catch (e) {
      log(`No bootloader without a reset (${e?.message ?? e}): resetting into download mode.`);
    }
  }
  status("Connecting: resetting into download mode. If this fails, put the board into download " +
    "mode with its buttons (the board's hint) and try again.");
  return attempt("default_reset");
}

async function flash() {
  const img = state.image;
  let port;
  try {
    // After a handover the new port is the USB-Serial-JTAG: only Espressif's are offered.
    port = await navigator.serial.requestPort(
      state.wantUsj ? { filters: [{ usbVendorId: ESPRESSIF_VID }] } : {});
  } catch {
    return; // Chooser closed.
  }
  state.wantUsj = false;
  const hex = (n) => (n ?? 0).toString(16).padStart(4, "0");
  const info = port.getInfo();

  state.busy = true;
  updateButton();
  $("log").textContent = "";
  log(`Port ${hex(info.usbVendorId)}:${hex(info.usbProductId)}`);
  const progress = $("progress");
  progress.hidden = true;
  let transport;
  let handedOver = null;
  try {
    if (port.getInfo().usbVendorId === ESP_SDR_VID) {
      // Only the S3 apps restart into download mode on the USB-Serial-JTAG ("download", "usj"). The
      // other chips' app ports (the S31's osmosdr on J4) do not flash: their boards have a UART
      // bridge or a boot button, which the board's hint says.
      if (img.chip !== "esp32s3") {
        status(`This is an esp-sdr app's USB port, which does not flash the ${CHIPS[img.chip]}. ` +
          "Pick the port the board's hint names.", "err");
        log("An esp-sdr app's port: only the ESP32-S3's apps can restart into download mode.");
        return;
      }
      status("An esp-sdr app has the port: asking it to restart into download mode...");
      const before = (await navigator.serial.getPorts()).filter(isUsj);
      handedOver = await handOver(port);
      if (!handedOver) {
        status("This app has no download or usj command. Put the board into download mode by " +
          "hand (the board's hint) and pick the port that appears.", "err");
        log("The app answered \"not found\" to download and to usj.");
        return;
      }
      status("Waiting for the USB-Serial-JTAG...");
      port = await waitForUsj(before, 8000);
      if (port === "stayed") {
        status("The app did not restart into download mode. Put the board into download mode " +
          "by hand (the board's hint) and pick the port that appears.", "err");
        log("The app's port never left.");
        return;
      }
      if (port === "back") {
        status("The board restarted into its app, which took the USB port back. Press Connect " +
          "and flash to try again.", "err");
        log("The app's port came back instead of the USB-Serial-JTAG.");
        return;
      }
      if (!port) {
        state.wantUsj = true;
        status("The board left its app. Press Connect and flash again and pick \"USB " +
          "JTAG/serial debug unit\": the browser asks once for the new port.", "ok");
        return;
      }
      log("USB-Serial-JTAG is up.");
    }

    status("Downloading the image...");
    const data = img.data ?? await state.source.fetch(img);
    log(`${img.file}: ${data.length} bytes, sha256 ok`);

    const esptool = await import(ESPTOOL_JS);
    let loader;
    ({ transport, loader } = await connect(esptool, port, { appRuns: handedOver === "usj" }));
    const found = loader.chip.CHIP_NAME;
    if (found !== CHIPS[img.chip]) {
      throw new Error(`this is an ${found}, the image is for the ${CHIPS[img.chip]}`);
    }

    status("Writing...");
    progress.hidden = false;
    progress.value = 0;
    await loader.writeFlash({
      fileArray: [{ data, address: 0 }],
      flashMode: "keep",
      flashFreq: "keep",
      flashSize: "keep",
      eraseAll: $("erase").checked,
      compress: true,
      reportProgress: (_, written, total) => { progress.value = written / total; },
      calculateMD5Hash: md5,
    });
    progress.value = 1;

    await loader.after("hard_reset");
    status(`Done: ${img.name} written and verified. Press reset if the board does not start.`, "ok");
  } catch (e) {
    log(String(e?.stack ?? e));
    status(`Failed: ${e?.message ?? e}`, "err");
    $("log-box").open = true;
  } finally {
    if (transport) {
      try {
        await transport.disconnect();
      } catch {
        // The port went with the reset.
      }
    }
    state.busy = false;
    updateButton();
  }
}

// MD5 for esptool-js's check of the written flash (WebCrypto has none).
function md5(bytes) {
  const s = [7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21];
  const k = new Uint32Array(64);
  for (let i = 0; i < 64; i++) k[i] = Math.floor(Math.abs(Math.sin(i + 1)) * 2 ** 32);
  const n = bytes.length;
  const padded = new Uint8Array(((n + 8) >> 6) * 64 + 64);
  padded.set(bytes);
  padded[n] = 0x80;
  const view = new DataView(padded.buffer);
  view.setUint32(padded.length - 8, (n * 8) >>> 0, true);
  view.setUint32(padded.length - 4, Math.floor(n / 2 ** 29), true);
  let a0 = 0x67452301, b0 = 0xefcdab89, c0 = 0x98badcfe, d0 = 0x10325476;
  const m = new Uint32Array(16);
  for (let off = 0; off < padded.length; off += 64) {
    for (let i = 0; i < 16; i++) m[i] = view.getUint32(off + 4 * i, true);
    let a = a0, b = b0, c = c0, d = d0;
    for (let i = 0; i < 64; i++) {
      let f, g;
      if (i < 16) { f = (b & c) | (~b & d); g = i; }
      else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
      else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
      else { f = c ^ (b | ~d); g = (7 * i) & 15; }
      const t = d;
      d = c;
      c = b;
      const x = (a + f + k[i] + m[g]) >>> 0;
      const r = s[(i >> 4) * 4 + (i & 3)];
      b = (b + ((x << r) | (x >>> (32 - r)))) >>> 0;
      a = t;
    }
    a0 = (a0 + a) >>> 0; b0 = (b0 + b) >>> 0; c0 = (c0 + c) >>> 0; d0 = (d0 + d) >>> 0;
  }
  const out = new DataView(new ArrayBuffer(16));
  [a0, b0, c0, d0].forEach((v, i) => out.setUint32(4 * i, v, true));
  return [...new Uint8Array(out.buffer)].map((x) => x.toString(16).padStart(2, "0")).join("");
}

// Start

// The source the page's address names: this site's latest release without ?release=.
async function chooseSource() {
  const value = (new URLSearchParams(location.search).get("release") ?? "").trim();
  $("release-input").value = value;
  if (!value) return SiteSource.load();
  return new GitHubSource(parseReleaseSpec(value)).load();
}

function missing(text) {
  $("missing").replaceChildren(text);
  $("missing").hidden = false;
}

async function start() {
  if (!("serial" in navigator)) $("unsupported").hidden = false;
  let source;
  try {
    source = await chooseSource();
  } catch (e) {
    $("release-link").href = RELEASES;
    missing(new URLSearchParams(location.search).get("release") ?
      (e?.message ?? String(e)) : "The latest release has no images for this flasher yet: take them from the releases.");
    return;
  }
  $("release-link").href = source.url;
  const tag = el("a", { href: source.url }, source.tag);
  $("release").replaceChildren(
    source === SiteSource ? "Images of release " : `Images of ${source.repo}, release `,
    tag, `: ${source.images.length} images.`);
  if (source.repo.toLowerCase() !== PROJECT) {
    const foreign = $("foreign");
    foreign.textContent = `Images from ${source.repo}, not from this project: flash them only ` +
      "if you trust that repository.";
    foreign.hidden = false;
  }
  if (!source.images.length) {
    missing(`${source.repo} ${source.tag} has no images this flasher can read (see the release format in the documentation).`);
    return;
  }
  state.source = source;
  state.release = source;
  for (const id of ["step-board", "step-image", "step-flash"]) $(id).hidden = false;
  $("flash").addEventListener("click", flash);
  $("drop-file").addEventListener("change", (e) => accept(e.target.files[0]));
  const zone = $("drop-zone");
  zone.addEventListener("dragover", (e) => { e.preventDefault(); zone.classList.add("over"); });
  zone.addEventListener("dragleave", () => zone.classList.remove("over"));
  zone.addEventListener("drop", (e) => {
    e.preventDefault();
    zone.classList.remove("over");
    accept(e.dataTransfer.files[0]);
  });
  renderBoards();
}

start();
