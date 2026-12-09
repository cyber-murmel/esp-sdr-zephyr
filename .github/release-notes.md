Every app for every board it runs on, built with Nix. The loose files are one front runner per
board and chip; the rest is in the board's zip. Flash a front runner from Chrome or Edge with the
[web flasher](https://zsdr.computer-in.love/flasher/), or with esptool:

- `esp-sdr-<app>-@TAG@-<board>-<chip>.bin`: the board's front runner, one app's whole flash image
  (bootloader or MCUboot, the app, multiapp's FAT volume), written at 0x0:
  `esptool --chip <chip> write-flash 0x0 esp-sdr-<app>-@TAG@-<board>-<chip>.bin`. A board has one per
  chip (the WHY2025 badge and the ESP32-P4-Function-EV-Board have an ESP32-P4 and an ESP32-C6;
  the MCH2022 badge's RP2040 gets a `-rp2040.uf2` instead). The sections at the end give each board's
  command.
- `esp-sdr-@TAG@-<board>.zip`: every image built for the board, one directory each: the ELF
  files, the linker's `.map` files, the RAM and ROM reports (`<app>.ram_report.txt`,
  `<app>.rom_report.txt` and their `.json`), the signed images for USB DFU (`west dfu`), the
  FAT volume and llext files of multiapp, and `flash_args`. The MCUboot of an image that has one
  is its `mcuboot.bin`, and its offset is in `flash_args`: write it with
  `esptool --chip <chip> write-flash <offset> mcuboot.bin` to repair a bootloader that no longer
  boots, or to bring a board that was updated over USB DFU (`west dfu` writes the app's slot
  only) to this release's bootloader. It must be the MCUboot of the image on the board: the slot
  layout and the public key are part of it.
- `firmware.json`: the list of front runners, as the web flasher reads it.
- `esp-sdr-tools-@TAG@-x86_64-linux.tar.gz`: the host tools for a Linux PC without Nix (glibc 2.38
  or newer, as Ubuntu 24.04): the C programs `esdr_usb`, `vrt_udp`, `vrt_tx`, `udp_tx` and the
  simulators, with libusb linked in, and the Python tools as files in their `apps/<app>/tools` and
  `tests/bench/<app>/tools` layout. Its `README.txt` lists what each needs.
- `esp-sdr-gateware-@TAG@-mch2022-top.bin` and `-link.bin`: the FPGA bitstreams of the MCH2022
  badge (raw iCE40 bitstreams, not flash images), the DSP chain (micropython) and the
  link (osmosdr-serial). The images of these apps carry them already; the files are for loading
  them by other means.

The boards and their commands are at the end. The rest of these notes is for the Seeed XIAO ESP32S3
(8 MB flash) and an x86_64 Linux PC:

- `esp-sdr-multiapp-@TAG@-xiao_esp32s3-esp32s3.bin`: multiapp, with MCUboot and every app on its FAT
  volume. It starts `osmosdr` at every boot.
- `@PLUGIN@`: the SoapySDR module for the board's osmosdr app (`driver=esdr`), built on
  Ubuntu 24.04 for SoapySDR ABI @ABI@ and libusb 1.0. Elsewhere, build it from
  `apps/osmosdr/soapy`.
- `esp32s3-esp-sdr-@TAG@.svd`, `esp32c6-esp-sdr-@TAG@.svd`: Espressif's SVDs with the radio
  registers this project documents
  ([ESP32-S3 registers](https://zsdr.computer-in.love/dev/registers-esp32s3.html),
  [ESP32-C6 registers](https://zsdr.computer-in.love/dev/registers-esp32c6.html)),
  for debuggers.

## Renamed and removed images in this release

Images are named after the app directory they come from. Release images come from `apps/` only;
what is bench apps or a code sample is built from `tests/bench/` or `samples/`.

| Image in the earlier releases | Board | In this release |
| --- | --- | --- |
| `osmosdr_hs`, `-loadlog`, `-selftest` | ESP32-S31 CoreBoard, VIEWE | `osmosdr`, `osmosdr-loadlog`, `osmosdr-selftest` |
| `osmosdr_bridge` | ESP32-P4-Function-EV-Board, WHY2025 badge | `osmosdr` |
| `osmosdr_serial` and `osmosdr_serial-<tail>` | XIAO ESP32C6, ESP32-C5, WHY2025 badge, MCH2022, ESP32-P4-Function-EV-Board | `osmosdr-serial` and `osmosdr-serial-<tail>` |
| `stream` | XIAO ESP32S3, Communicator badge | `vrt_49_2` |
| `coexbench` | XIAO ESP32S3 | removed: its commands are in multiapp's `coex` and `espnow` apps |
| `rfprobe` | XIAO ESP32S3, Communicator badge, XIAO ESP32C6, WHY2025 badge, ESP32-C5, both ESP32-S31 boards | removed: bench app in `tests/bench/` (still a multiapp app); its Python tool stays in the tools tarball under `tests/bench/rfprobe/tools/` |
| `rxbench` | ESP32-S31 CoreBoard | removed: bench app in `tests/bench/`; its sender is `bin/udp_tx` in the tools tarball |
| `ptp_chain` | ESP32-S31 CoreBoard | removed: bench app in `tests/bench/`, no host tool |
| `wpan` | XIAO ESP32C6, WHY2025 badge | removed: bench app in `tests/bench/`; its Python tools stay in the tools tarball under `tests/bench/wpan/tools/` |
| `capture` | XIAO ESP32S3, Communicator badge, XIAO ESP32C6, WHY2025 badge, ESP32-C5, MCH2022, both ESP32-S31 boards | removed: code sample in `samples/` |
| `fpga_demo`, `fpga_demo-radio` | MCH2022 | removed: code sample in `samples/` |

- multiapp's apps are renamed the same way: `osmosdr_hs` is `osmosdr`, `stream` is `vrt_49_2`
  (`multiapp run osmosdr`).
- `west dfu` without `--storage` writes the app slot only, so a board updated that way keeps its old
  FAT volume: it has no `osmosdr.llext` (ESP32-S31) or `vrt_49_2.llext` (ESP32-S3), and the autostart
  of `osmosdr` and `multiapp run osmosdr` fail. Write the new volume with
  `west dfu --storage multiapp_fat.img` (the file is in the board's release zip), or flash the whole
  `multiapp` image. The old `osmosdr_hs.llext` or `stream.llext` stays on the drive until you delete it;
  that is only tidying.
- Release assets: only one front runner per board and chip is a loose file now (the sections at the
  end list them), and the `esp-sdr-mcuboot-*` files are gone: every image's `mcuboot.bin` is in the
  board's zip with its offset in `flash_args`. The zip holds all of the board's images, with their
  `.map` files and RAM and ROM reports. The images that are not front runners (for example
  `osmosdr` on the XIAO ESP32S3, or `multiapp` on the ESP32-S31 CoreBoard) are in the zip only.
- The XIAO ESP32S3's multiapp starts `osmosdr` at every boot now, no longer MicroPython's
  launcher: `multiapp run micropython` starts it.

## Host setup

- On Ubuntu, `apt install gqrx-sdr soapysdr-tools` brings gqrx and SoapySDR.
- Without root, the PC needs udev rules for the board (USB vendor 2fe3):
  [USB IDs and host access](https://zsdr.computer-in.love/apps/build-and-flash.html#usb-ids-and-host-access)
  has them.

## gqrx

1. Flash with the web flasher, or with esptool and the board in download mode (hold BOOT while
   plugging it in, or run `download` on the shell of a running esp-sdr app,
   `esdr.shell("download")` in its MicroPython REPL):
   ```
   esptool --chip esp32s3 write-flash 0x0 esp-sdr-multiapp-@TAG@-xiao_esp32s3-esp32s3.bin
   ```
2. Load the plugin: SoapySDR loads the modules in the directories `SOAPY_SDR_PLUGIN_PATH` names.
   ```
   mkdir -p ~/.local/lib/esdr && cp @PLUGIN@ ~/.local/lib/esdr/
   export SOAPY_SDR_PLUGIN_PATH=~/.local/lib/esdr
   ```
3. multiapp boots into osmosdr (again after every power cycle), and
   `SoapySDRUtil --find=driver=esdr` lists it. `multiapp run micropython` on its shell starts
   MicroPython's launcher instead.
4. Run `gqrx` from the same shell. In its I/O device configuration: device string
   `driver=esdr,soapy=1`, input rate 250000 (the most USB full speed carries).

## Other apps

The other apps: `multiapp list` and `multiapp run <name>` on the board's USB shell
([multiapp](https://zsdr.computer-in.love/apps/multiapp.html)).

## ESP32-S31 Function CoreBoard

Flash through the UART bridge's USB-C port (a CP2102N, which esptool and the web flasher reset
into download mode over RTS and DTR; hold BOOT while pressing RST when nothing answers):
`esptool --chip esp32s31 write-flash 0x0 esp-sdr-vrt_49_2-@TAG@-esp32s31_function_coreboard-esp32s31.bin` (the front runner;
the other images are in the zip as `<image>/merged.bin`).
Its apps use the USB-A socket J4 (high speed) or the RJ45 for data.

- `osmosdr` (in the zip only): the board as an osmosdr SDR over USB high speed on the
  USB-A socket J4, receive only, 8 bit I and Q up to 20 MS/s. The SoapySDR module above and
  `esdr_usb` from the tools tarball work with it unchanged: after flashing it starts as an osmosdr
  device (there is no launcher), `SoapySDRUtil --find=driver=esdr` lists it, and in gqrx the device
  string is the one above (`driver=esdr,soapy=1`) with the input rate `20000000` in place of
  250000. J4's VBUS is always driven: use a cable with VBUS cut (a plain A-to-A cable ties the
  board's 5 V to the PC's) and power the board from a USB-C port
  ([osmosdr on the ESP32-S31](https://zsdr.computer-in.love/apps/osmosdr/s31.html)).
- `vrt_49_2`: the receive and the transmit side in one image (it replaces `stream_eth` and `txstream_eth` of
  the earlier releases), **one at a time** on one UDP port with one subscriber. Receive: the gapless I/Q, 8 bit I and Q
  up to 40 MS/s, as VITA 49.2 signal data over UDP on the gigabit Ethernet; transmit: 20 or 40 MS/s from the PC to the
  DAC. `vrt_49_2-onecore` (receive only, one core), `vrt_49_2-product` and `vrt_49_2-injector` (plays a tone made
  on the board) are the build variants. The board takes an address by DHCP or IPv6 autoconfiguration and logs it on
  its UART; a host subscribes with a short handshake, there is no authentication, so use it on a LAN
  only ([vrt_49_2](https://github.com/cyber-murmel/esp-sdr-zephyr/blob/main/apps/vrt_49_2/README.rst)). Receive with
  `vrt_udp <address> -f <Hz> -r <S/s> -o file.cs8` from the tools tarball, transmit with
  `vrt_tx --to <address> --rate 20 --fmt iq8 --source file:<file>`; the radio stays off unless the run asks for
  `--rf` and `tx arm` on the board's shell allows it. A host that holds the board (receiving or transmitting) makes
  every other one wait: the second gets "busy". With the SoapySDR module above one device has a receive and a
  transmit stream: `SoapySDRUtil --probe="driver=esdr,vrt=<address>"`, and in gqrx the device
  string `soapy=0,driver=esdr,vrt=fe80::1234%eth0` (the board's address, link-local with the
  PC's interface). From 20 MS/s on raise `net.core.rmem_max`, or the kernel drops datagrams.
- `rxbench` (UDP to port 4993) and `ptp_chain` (the IEEE 1588 clock offset of two boards on one
  cable) are bench apps, no longer images of the release: build them from `tests/bench/`.
  `udp_tx` for `rxbench` stays in the tools tarball.
- `multiapp` is **bench only**: its MCUboot is built with MCUboot's public development key, not
  the project's own signing key, which stays with the maintainer. Anybody can sign an image that
  this bootloader boots. It is in the board's zip only (the CoreBoard's front runner is `vrt_49_2`), and the web flasher
  would mark it and never preselect it; the apps it carries are also images of their own. For a board that others can reach, build
  `apps/multiapp` with your own key (`ESDR_SIGNING_KEY`, see
  [multiapp](https://zsdr.computer-in.love/apps/multiapp.html)).
- Every other image of this board, and of the VIEWE board, boots through MCUboot too and is signed with the
  same public development key, as decided for this release: the web flasher does not mark them. Anybody can
  sign an image that their bootloader boots. A build with another key names it with
  `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` (`ESDR_SIGNING_KEY` is multiapp's only).
- Upgrading from v0.4.0-rc1: `osmosdr` (then `osmosdr_hs`), on both boards, now uses multiapp's 8 MB flash layout
  (`lib/app_common/dts/partitions_s31.dtsi`), the one MCUboot needs. The settings volume, the
  `storage_partition`, moved from 0xfb0000 to 0x7b0000. A crystal calibration made on rc1 stays at the old
  offset and is not found: run the crystal calibration again after flashing, with `esdr_usb cal-set -p <ppb>` from the tools tarball against `osmosdr` (see
  [crystal calibration](https://github.com/cyber-murmel/esp-sdr-zephyr/blob/main/doc/radio/crystal-calibration.md)).
  There is no migration: until 1.0 calibration data is not kept across upgrades.
- v0.4.0-rc1's `esp-sdr-multiapp-v0.4.0-rc1-esp32s31_function_coreboard.bin` wrote multiapp's FAT volume (the llext
  apps) at 0x400000, inside the update slot, and not at 0x800000, where the partition is: multiapp did not find its apps.
  This is fixed in this release. If you flashed that file, flash this release's `multiapp` image.
  Written at 0x0, this release's `multiapp` image erases the crystal calibration: it is padded with 0xFF over
  0x7b0000, where the images above keep it, and over 0x7e0000, where `multiapp` keeps its own (the `calibration`
  partition of `lib/app_common/dts/partitions_s31.dtsi`). Run the crystal calibration again after flashing it: `esdr_usb cal-set -p <ppb>` against `osmosdr` writes
  0x7b0000, not multiapp's `calibration` partition (multiapp's own `rfprobe` writes that one).
