# Web flasher

<!-- nav-start -->
Previous: [Building and flashing](build-and-flash.md) · Up: [Apps](index.md) · Next: [capture](../../samples/capture/README.rst)
<!-- nav-end -->

The [web flasher](https://zsdr.computer-in.love/flasher/) writes an image of the latest release (or of another GitHub release, see [Flashing another release](#flashing-another-release)) onto a board from the browser, over Web Serial. It needs Chrome, Edge or Opera on a desktop. Elsewhere, download the image and use esptool.

## Goal

A board runs a released image, with no build on your side.

## Before you start

- Use Chrome, Edge or Opera on a desktop, and plug the board in over USB.
- The images come from the latest release of this project by default, or from the release given with `?release=`.

:::{dropdown} How the page gets its images
The page reads two things from GitHub, and they come from different places because of CORS. The releases API (`api.github.com/repos/<owner>/<repo>/releases/...`) sends CORS headers, so the page reads the list of assets and each one's SHA-256 (`digest`) from it. The asset downloads (`github.com/.../releases/download/...`) do not, so the page cannot read their bytes. `raw.githubusercontent.com` does, so CI copies the images of the recent releases to the branch `flasher-images` (`flasher-images.yml`), and the page takes the bytes from there and checks them against the API's SHA-256.

The default page (no `?release=`) needs neither: the documentation build (`.github/workflows/docs.yml`) copies the latest release's images and `firmware.json` into the site, at `flasher/firmware/`, and `release.yml` deploys the documentation again after each release. The page is `doc/_extra/flasher/`, and esptool-js comes from jsDelivr at a pinned version. `nix/release.py` turns the images into release assets.
:::

## Steps

### Pick the image

The page offers the release's front runners: one image per board and chip, the one most people want.
The other images (every app on every board its `sample.yaml` allows) are in the board's zip.
The zip has their ELF, map and RAM and ROM report files, and for the sysbuild images `mcuboot.bin` and `flash_args`.

- The front runner is `multiapp` on the XIAO ESP32S3 and the Communicator, and `vrt_49_2` on the ESP32-S31 CoreBoard.
- It is `micropython` on the VIEWE board, the WHY2025 badge's P4 and the MCH2022's ESP32, and `osmosdr` on the ESP32-P4-Function-EV-Board.
- It is `osmosdr-serial` on the XIAO ESP32C6, the ESP32-C5 and the C6 of the WHY2025 badge and the EV board, and `lora` on the two LoRa boards.
- A board with two chips (the WHY2025 badge, the ESP32-P4-Function-EV-Board) lists each chip's front runner apart, the P4's first and preselected.
- The MCH2022 badge's RP2040 image is a `.uf2`, download only.

An image marked **bench only** is signed with MCUboot's public development key, because the project's own key stays with the maintainer. The mark shows in the list and again beside the flash button. No front runner of this release has it (the ESP32-S31 CoreBoard's `multiapp`, which does, is in its zip only). Such an image is never preselected. For a board that needs trust, build with your own key.

:::{dropdown} Which images are signed with the development key
- The CoreBoard's `multiapp` sysbuild signs with the project's own key (`lib/app_common/sysbuild/Kconfig.signing`), which stays with the maintainer. So the release builds it without `ESDR_SIGNING_KEY`, with MCUboot's development key, and anybody can sign an image that its MCUboot boots.
- The other ESP32-S31 images boot through MCUboot too and are signed with the same public development key, as decided for release v0.4.0-rc2. They are `vrt_49_2` and its variants, `osmosdr` and its variants, and the VIEWE board's `micropython`. The `osmosdr` variants include `osmosdr-loadlog` and `osmosdr-selftest`.
- Their sysbuild does not use the project's own key, so they are not marked.
:::

### Write it

Each image is a whole flash image: the bootloader or MCUboot, the app and multiapp's FAT volume. It is written at the start of flash ([Flash layout](../dev/flash-layout.md)).

- MCUboot images carry the padded, confirmed app, so it is not on trial ([Test boot and revert](build-and-flash.md#test-boot-and-revert)).
- "Erase the whole flash first" also clears what the image does not cover, such as settings.
- At the end the page resets the board through RTS (or the USB-Serial-JTAG). Press reset where that does not reach the chip.

### Flashing another release

`?release=` after the page's address names the release, and the form at the top of the page sets it. It takes:

- a release page, `https://github.com/<owner>/<repo>/releases/tag/<tag>`,
- `https://github.com/<owner>/<repo>/releases/latest` or `.../releases`, both the latest release,
- the shorthand `<owner>/<repo>@<tag>`, or `<owner>/<repo>` for the latest release.

Any other host is refused, and owner, repository and tag may only have letters, digits, `.`, `_` and `-`. This works for pre-releases and older tags, and for any repository whose releases follow the [release format](#release-format).

- The page lists the release's assets that have a name of that format, with the SHA-256 the API gives. An asset without one (very old releases) is download only: no checksum, no flashing.
- The API allows 60 requests an hour per address. When it is used up the page says so and when it resets.
- Without a copy on the `flasher-images` branch, or with one that differs from the checksum, the page switches to file drop. The release may be older than the branch keeps, or the repository may not run the workflow.
- File drop shows a download link, a file chooser and a drop zone. A file you give it is flashed only if its SHA-256 is the release's. Otherwise it is refused.
- For an image from a GitHub release the page also checks the image header against the chip (magic byte and chip id) before it writes. Names from before the chip was part of the name get their chip from the board.
- For a repository other than this project the page warns: flash the images only if you trust that repository. Nothing but the checksum ties them to the release page.
- The esp-sdr app handover only runs for a port with the esp-sdr USB vendor ID. For other boards the page tries the port as it is. Then it resets the chip with RTS and DTR (or the USB-Serial-JTAG).
- The hint for a board the page does not know says to put it into download mode with its buttons first.

### Release format

A repository is flashable with this page when its releases follow these rules.

1. Flash images are release assets named `<name>-<tag>-<board>-<chip>.bin`, or `.uf2` for the RP2040 (download only). Other assets are ignored. For example `esp-sdr-osmosdr-serial-v0.4.0-why2025_badge-esp32c6.bin`.
   - Each one is a whole image, written at 0x0.
   - `<chip>` is one of: esp32, esp32s2, esp32s3, esp32c2, esp32c3, esp32c5, esp32c6, esp32c61, esp32h2, esp32p4, esp32s31, rp2040.
   - `<board>` has no dash. It is lower case letters, digits and underscores.
   - `<tag>` is the release's tag: `v` and a semantic version, optionally with a suffix such as `-rc1`.
   - `<name>` may contain dashes.
2. Optional: `firmware.json`, `{"tag": ..., "images": [{"file", "name", "description", "rank", "devKey", "inMultiapp"}]}`. It gives descriptions, and which image is recommended (rank 0 or 1). Without it the first image per board and chip is recommended. The display name is `<name>` with the prefix that all the release's images share removed (`esp-sdr-`, or `myproj-`).
3. Optional, needed to flash straight from the page: the branch `flasher-images`, which holds `<tag>/<file>` for each image and `<tag>/firmware.json`. Without it the page offers file drop.

CI keeps the branch. A repository adopts the format with one call of the reusable workflow, which rebuilds the branch from its recent releases (`keep` of them, 8 by default) as a single commit:

```yaml
jobs:
  flasher-images:
    permissions:
      contents: write
    uses: cyber-murmel/esp-sdr-zephyr/.github/workflows/flasher-images.yml@main
    with:
      keep: 8
```

The reusable workflow uses the concurrency group `flasher-images`, so the caller must not use a group of that name. Assets whose name has an unknown chip are skipped: the page does not list them.

Run it after the release is created, and on `release` events for releases made by hand.

## Check

- The page checks the file's SHA-256 against `firmware.json` on the default page and against the releases API's digest with `?release=`.
- It checks the chip against the image's, and the written flash against the file's MD5.
- The ESP32-S31 `multiapp` image erases the crystal calibration in any case. It is padded with 0xFF over the calibration locations ([Flash layout](../dev/flash-layout.md#esp32-s31)). Run the calibration again.

## Troubleshooting

### The board does not enter download mode

The ROM bootloader takes the image. Every board hint starts with the safe way: put the board into download mode with its buttons, then pick the port. That is BOOT held while pressing reset, or while plugging the board in.

A reset by the page is not safe on every board. On the ESP32-S31 CoreBoard the USB-Serial-JTAG's reset makes the chip leave the bus and come back as a new port, which Web Serial cannot follow. Its UART bridge, J3, did not flash in a test either. Its USB-Serial-JTAG, J1, did, with the buttons.

Without the buttons the page finds out what answers on the picked port and gets the board there by itself, in this order:

1. An esp-sdr app answers (USB vendor 2fe3). The apps own the S3's USB port, where no reset reaches the bootloader, so the page asks the app.
2. One short attempt without a reset, on every port, for a bootloader that waits already. The only exception is the port that an older app lends with `usj`: the app still runs there.
3. esptool's reset into download mode. It uses the USB-Serial-JTAG's sequence on chips that have one, else RTS and DTR on the UART bridge. Opening the port may reset the chip out of download mode before step 2, and this step brings it back.

For step 1 the page sends Ctrl-C.

- A `>>>` means MicroPython (multiapp's autostart on the Communicator, or after `multiapp run micropython` on the XIAO ESP32S3). It gets `esdr.shell("download")`.
- Otherwise the shell gets `download`. The shell and the REPL are told apart as `west dfu` tells them.
- Both restart the S3 into the ROM's download mode on the USB-Serial-JTAG ([Handing the port over](build-and-flash.md#handing-the-port-over)). The chip comes up as a new port.
- An image without the command gets `usj` instead.
- The page goes on with the new port when the browser may use it already. The first time, it asks for one more pick.
- Only the S3's apps do this. For an image of another chip an esp-sdr app's port is refused, with a note. The note names the port the board's hint gives (the ESP32-S31 flashes through its USB-Serial-JTAG J1, not through J4).
- An app that answers neither command or does not leave its port is refused too.

When nothing answers, the page's hints for the board say what to do by hand. The boards' own ways are in [Badges](build-and-flash.md#badges).

### Repair a bootloader

The MCUboot of each sysbuild image is in the board's zip as `<image>/mcuboot.bin`, with its offset in `<image>/flash_args` ([Flash layout](../dev/flash-layout.md#release-bootloader-files)). The page does not write it. `esptool --chip <chip> write-flash <offset> mcuboot.bin` repairs a bootloader, with the MCUboot of the image on the board (the slot layout is part of it).

## Further reading

- **Use it:** [WHY2025 badge](why2025.md): from the stock image to MicroPython and back.
- **Look up:** [Flash layout](../dev/flash-layout.md): offsets the page writes to.

<!-- nav-start -->
Previous: [Building and flashing](build-and-flash.md) · Up: [Apps](index.md) · Next: [capture](../../samples/capture/README.rst)
<!-- nav-end -->
