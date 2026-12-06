# Flash layout

<!-- nav-start -->
Previous: [Chip notes](chips.md) · Up: [Reference](index.md) · Next: [Transceiver registers](transceiver-registers.md)
<!-- nav-end -->

This page lists the flash offsets and partitions the guide pages leave out: where the bootloader, the image, the volume and the calibration sit on each chip. A row names its source. The guides link here instead of quoting an address.

## ESP32-S31

| Item | Offset | Size or note | Source |
|---|---|---|---|
| MCUboot | 0x2000 | verifies ED25519 | `lib/app_common/sysbuild/mcuboot_s31.cmake` |
| Signed image, slot 0 | 0x20000 | `west flash` writes it here | `west flash` of a sysbuild build |
| Release `merged.bin` | 0x0 | holds MCUboot and the image | release assets |
| `storage_partition` (calibration of `osmosdr` and `rfprobe`) | 0x7b0000 | 0xfb0000 until v0.4.0-rc1 | `osmosdr` and `rfprobe` |
| `calibration` partition | 0x7e0000 | 16 KiB | `lib/app_common/dts/partitions_s31.dtsi` |
| FAT volume | 0x800000 | 8 MiB | `lib/app_common/dts/partitions_s31.dtsi` |

- The table is Espressif's 8 MB one with two slots of 3840 KiB. Most S31 apps share it with `apps/multiapp` (`Kconfig.s31`, `partitions_s31.dtsi`).
- `apps/multiapp`'s release `merged.bin` also holds the FAT volume. It is padded with 0xFF over 0x7b0000 and 0x7e0000, so it erases the crystal calibration: calibrate again after it.
- `apps/micropython` on the VIEWE board uses `sysbuild/mcuboot_p4.overlay` and `lib/app_common/dts/partitions_p4.dtsi`: the same 8 MB table without the `calibration` partition.
- To write an S31 by hand: MCUboot and the image with `west flash`, the volume with `west dfu --storage`, or the release's `.bin` at 0x0 with `esptool`.

## ESP32-S3

| Item | Offset | Note | Source |
|---|---|---|---|
| MCUboot | 0x0 | | `scripts/west_commands/dfu.py` |
| `zephyr.signed.confirmed.bin` | 0x20000 | padded to its slot, ends in a confirmed trailer | `scripts/west_commands/dfu.py` |
| multiapp volume | 0x400000 | written by `west dfu --esptool` | `scripts/west_commands/dfu.py` |
| Release image | 0x0 | the web flasher writes a whole flash image here | [Web flasher](../apps/flasher.md) |

## WHY2025 badge

| Item | Offset | Note | Source |
|---|---|---|---|
| P4 MicroPython release image | 0x0 | the P4's whole flash image, no MCUboot | run of 2026-11-29, release v0.3.1 |
| P4 stock file system (BadgeVMS) | 0x410000 to 0xfc0000 | | same run |
| P4 MicroPython `/FLASH:` volume | 0x800000 | lies inside the stock file system | same run |
| P4 sectors BadgeVMS rewrites | 0x413000 and 0x415000 | two 4 KiB sectors on the test badge | same run |
| C6 image | 0x0 | `esp-sdr-osmosdr-serial-*`, also the range the P4 checks at boot | same run |

The P4's flash is 16 MB and the C6's 8 MB. The rows above were read on one badge with its stock image, with esptool v5.6.0 (run of 2026-11-29, release v0.3.1). The durations of the steps are in [WHY2025 badge: MicroPython from the release](../apps/why2025.md).

## Release bootloader files

A release has the MCUboot of each sysbuild image apart, `esp-sdr-mcuboot-<tag>-<board>.bin`, and, where a board's images differ in their MCUboot, per variant `esp-sdr-mcuboot-<app>-<tag>-<board>.bin`. Its offset is the image's `bootloader` entry in `firmware.json` and in the release notes. `esptool --chip <chip> write-flash <offset> <file>` repairs a bootloader with the MCUboot of the image on the board.

## Taught in

- [Building and flashing](../apps/build-and-flash.md): the commands that write these offsets.
- [Web flasher](../apps/flasher.md): what it writes and where.
- [WHY2025 badge](../apps/why2025.md): both chips of the badge, with backups.

<!-- nav-start -->
Previous: [Chip notes](chips.md) · Up: [Reference](index.md) · Next: [Transceiver registers](transceiver-registers.md)
<!-- nav-end -->
