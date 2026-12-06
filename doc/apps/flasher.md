# Web flasher

<!-- nav-start -->
Previous: [Building and flashing](build-and-flash.md) · Up: [Apps](index.md) · Next: [capture](../../samples/capture/README.rst)
<!-- nav-end -->

The [web flasher](https://zsdr.computer-in.love/flasher/) writes an image of the latest release onto a board from the browser, over Web Serial. It needs Chrome, Edge or Opera on a desktop. Elsewhere, download the image and use esptool.

## Goal

A board runs a released image, with no build on your side.

## Before you start

- Use Chrome, Edge or Opera on a desktop, and plug the board in over USB.
- The images come from the latest release.

:::{dropdown} How the page gets its images
GitHub's release downloads cannot be fetched from a page, so the documentation build (`.github/workflows/docs.yml`) copies the images and `firmware.json` into the site, at `flasher/firmware/`. `release.yml` deploys the documentation again after each release. The page is `doc/_extra/flasher/`, and esptool-js comes from jsDelivr at a pinned version. `nix/release.py` turns the images into release assets.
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

## Check

- The page checks the file's SHA-256 against `firmware.json`, the chip against the image's, and the written flash against the file's MD5.
- The ESP32-S31 `multiapp` image erases the crystal calibration in any case. It is padded with 0xFF over the calibration locations ([Flash layout](../dev/flash-layout.md#esp32-s31)). Run the calibration again.

## Troubleshooting

### The board does not enter download mode

The ROM bootloader takes the image. The page finds out what answers on the picked port and gets the board there by itself, in this order:

1. An esp-sdr app answers (USB vendor 2fe3). The apps own the S3's USB port, where no reset reaches the bootloader, so the page asks the app.
2. One short attempt without a reset, for a bootloader that waits already (BOOT held while plugging in or while pressing reset).
3. esptool's reset into download mode. It uses the USB-Serial-JTAG's sequence on chips that have one, else RTS and DTR on the UART bridge. Opening the port may reset the chip out of download mode before step 2, and this step brings it back.

For step 1 the page sends Ctrl-C.

- A `>>>` means MicroPython (multiapp's autostart on the Communicator, or after `multiapp run micropython` on the XIAO ESP32S3). It gets `esdr.shell("download")`.
- Otherwise the shell gets `download`. The shell and the REPL are told apart as `west dfu` tells them.
- Both restart the S3 into the ROM's download mode on the USB-Serial-JTAG ([Handing the port over](build-and-flash.md#handing-the-port-over)). The chip comes up as a new port.
- An image without the command gets `usj` instead.
- The page goes on with the new port when the browser may use it already. The first time, it asks for one more pick.
- Only the S3's apps do this. For an image of another chip an esp-sdr app's port is refused, with a note. The note names the port the board's hint gives (the ESP32-S31 flashes through its UART bridge, not through J4).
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
