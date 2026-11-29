# Web flasher

<!-- nav-start -->
Previous: [Apps](index.md) · Up: [Apps](index.md) · Next: [capture](../../samples/capture/README.rst)
<!-- nav-end -->

The [web flasher](https://software.defined.rodeo/flasher/) writes an image of the
latest release onto a board from the browser, over Web Serial. It needs Chrome, Edge or Opera on
a desktop; elsewhere, download the image and use esptool.

## What it offers

- Every image the release has: every app on every board its `sample.yaml` allows, as
  `default.nix` builds them (`nix/release.py` turns them into release assets).
- Per board, `multiapp` first, then the board's osmosdr image (`osmosdr` on the ESP32-S3,
  ESP32-S31 and ESP32-P4 boards, `osmosdr-serial` on the others) unless that board's multiapp
  carries it already, then the other apps. A multiapp marked bench only (below) is one of the
  other apps and carries nothing for this purpose.
- A board with two chips (the WHY2025 badge, the ESP32-P4-Function-EV-Board) lists each chip's
  images apart.
- An image that the release signs with MCUboot's public development key because the project's own
  key stays with the maintainer is marked **bench only**, in the list and again beside the flash
  button. That is the ESP32-S31 CoreBoard's `multiapp`: its sysbuild signs
  with the project's own key (`lib/app_common/sysbuild/Kconfig.signing`), which stays with the
  maintainer, so the release builds it without `ESDR_SIGNING_KEY`, with MCUboot's development key,
  and anybody can sign an image that its MCUboot boots. Such an image is never recommended or
  preselected, and the release apps it carries are listed as images of their own. For a board that needs
  trust, build with your own key.
- The other ESP32-S31 images (`vrt_49_2` and its variants, `osmosdr` and its variants (`osmosdr-loadlog`, `osmosdr-selftest`),
  the VIEWE board's `micropython`) boot through MCUboot too and are signed
  with the same public development key, as the release v0.4.0-rc2 has decided; their sysbuild does
  not use the project's own key, so they are not marked.
- The MCH2022 badge's RP2040 image is a `.uf2`, download only.

## How it writes

- Each image is a whole flash image: the bootloader or MCUboot, the app and multiapp's FAT
  volume, written at 0x0. MCUboot images carry the padded, confirmed app, so it is not on trial
  ([Test boot and revert](index.md#test-boot-and-revert)).
- The page checks the file's SHA-256 against `firmware.json`, the chip against the image's, and
  the written flash against the file's MD5.
- "Erase the whole flash first" also clears what the image does not cover, such as settings.
  The ESP32-S31 `multiapp` image erases the crystal calibration in any case (it is padded with 0xFF over
  0x7b0000 and 0x7e0000): run the calibration again.
- At the end it resets the board through RTS (or the USB-Serial-JTAG); press reset where that
  does not reach the chip.
- The release also has the MCUboot of the sysbuild images on its own, `esp-sdr-mcuboot-<tag>-<board>.bin`
  (a file per variant, `esp-sdr-mcuboot-<app>-<tag>-<board>.bin`, where a board's images differ in
  their MCUboot). Its offset is the image's `bootloader` entry in `firmware.json` and in the release
  notes. The page does not write it: `esptool --chip <chip> write-flash <offset> <file>` repairs a
  bootloader, with the MCUboot of the image on the board (the slot layout is part of it).

## Download mode

The ROM bootloader takes the image. The page finds out what answers on the picked port and gets
the board there by itself, in this order:

1. An esp-sdr app (USB vendor 2fe3): the apps own the S3's USB port, where no reset reaches the
   bootloader. The page sends Ctrl-C; a `>>>` means MicroPython (multiapp's autostart on the
   XIAO ESP32S3 and the Communicator), which gets `esdr.shell("download")`, else the shell gets
   `download` (the shell and the REPL as `west dfu` tells them apart). Both restart the S3 into
   the ROM's download mode on the USB-Serial-JTAG
   ([Handing the port over](index.md#handing-the-port-over)), which comes up as a new port;
   image without the command gets `usj` instead. The page goes on with the new port when the
   browser may use it already; the first time it asks for one more pick. Only the S3's apps do
   this: for an image of another chip an esp-sdr app's port is refused with a note to use the
   port the board's hint names (the ESP32-S31 flashes through its UART bridge, not through J4),
   and so is an app that answers neither command or does not leave its port.
2. One short attempt without a reset, for a bootloader that waits already (BOOT held while
   plugging in or while pressing reset).
3. esptool's reset into download mode: the USB-Serial-JTAG's sequence on chips that have one,
   else RTS and DTR on the UART bridge. Opening the port may reset the chip out of download mode
   before step 2; this step brings it back.

When nothing answers, the page's hints for the board say what to do by hand; the boards' own
ways are in [Badges](index.md#badges).

## Where the images come from

GitHub's release downloads cannot be fetched from a page, so the documentation build
(`.github/workflows/docs.yml`) copies the latest release's images and its `firmware.json` into the
site, at `flasher/firmware/`. `release.yml` deploys the documentation again after each release.
The page is `doc/_extra/flasher/`; esptool-js comes from jsDelivr at a pinned version.

<!-- nav-start -->
Previous: [Apps](index.md) · Up: [Apps](index.md) · Next: [capture](../../samples/capture/README.rst)
<!-- nav-end -->
