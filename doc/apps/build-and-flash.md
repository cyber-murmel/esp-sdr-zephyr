# Building and flashing

<!-- nav-start -->
Previous: [Apps](index.md) · Up: [Apps](index.md) · Next: [Web flasher](flasher.md)
<!-- nav-end -->

Build an app with west, flash it once and update it later over USB. This page covers what every app shares: sysbuild and MCUboot, the configuration layers, the badges' quirks, host access and recovery. Each app's README has its own build commands.

## Goal

A board runs your build, takes updates without a replug and can be recovered when it stops answering.

## Before you start

- A released image needs no build: the [Web flasher](flasher.md) writes it from the browser.

### USB IDs and host access

- The apps share the USB ID 2fe3:0005, and `west dfu` finds only that ID in the app and 2fe3:ffff in DFU mode. The sample `samples/usb_bulk_iq` has its own ID, 2fe3:0006, which `west dfu` does not find. The udev rules below match the vendor ID, so they cover it.
- [ubertooth](../../apps/ubertooth/README.rst) presents the Ubertooth's IDs by default, and `dfu.py` also knows its Ubertooth ID 1d50:6002. That page lists the IDs and their udev rule.
- Host udev rules match USB product IDs. A build with a new PID cannot be opened (or DFU-detached) until a rule covers it.
- A shell port serves one process. A host tool holding it (such as a running `link_perf.py run`) makes another tool's open of the same board fail.

Without root, the host needs udev rules for the board (USB vendor 2fe3), for example in `/etc/udev/rules.d/70-esp-sdr.rules`:

```
SUBSYSTEM=="usb", ATTRS{idVendor}=="2fe3", MODE="660", GROUP="plugdev", TAG+="uaccess"
SUBSYSTEM=="tty", ATTRS{idVendor}=="2fe3", MODE="660", GROUP="dialout", TAG+="uaccess"
ATTRS{idVendor}=="2fe3", ENV{ID_MM_DEVICE_IGNORE}="1"
ATTRS{idVendor}=="303a", ATTRS{idProduct}=="1001", ENV{ID_MM_DEVICE_IGNORE}="1"
```

The last line keeps ModemManager off the USB-Serial-JTAG (303a:1001). ModemManager probes a new port by opening it, and a change of DTR and RTS there resets the chip. An S3 handed over with `usj` can then restart into its app, which takes the port back.

On NixOS the same lines go into `services.udev.extraRules = '' ... '';`. [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst) has the network settings for its CDC-NCM link.

## Steps

Steps for a XIAO ESP32S3 with [multiapp](../../apps/multiapp/README.rst); the README of each app has its own build directory and board target:

1. Enter the dev shell: `nix-shell esp-sdr-zephyr/shell.nix`.
2. Build with sysbuild: `west build -d build/multiapp --sysbuild -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/apps/multiapp`.
3. Flash the first install over USB-Serial-JTAG: `west flash -d build/multiapp`.
4. Put the apps' files on the board with `west dfu --storage -d build/multiapp`.
5. Update later over USB DFU: `west dfu -d build/multiapp` ([DFU updates](#dfu-updates)).

### Sysbuild and MCUboot

:::{dropdown} Sysbuild and MCUboot per chip
- Every ESP32-S3 app needs `west build --sysbuild` (MCUboot, USB DFU). The samples do not: `samples/capture`, `samples/tx_tone` and `samples/usb_bulk_iq`.
- Every ESP32-S31 app (the CoreBoard's and the VIEWE board's) is built with `west build --sysbuild` too. Only `samples/tx_tone` is a plain build there; `samples/capture` is sysbuild, as its `sample.yaml` says.
- On the ESP32-S31, MCUboot verifies ED25519 signatures. The image is signed with MCUboot's public development key (`root-ed25519.pem` in its tree). `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` names another key.
- On the ESP32-S31, `west flash` writes MCUboot and the signed image to the offsets in [Flash layout](../dev/flash-layout.md#esp32-s31).
- The release's ESP32-S31 `merged.bin` holds both and is written at the start of flash. The one of `apps/multiapp` also holds the FAT volume. It is padded with 0xFF over the two calibration locations, so it erases the crystal calibration: calibrate again after it.
- `osmosdr` (ESP32-S31) and `rfprobe` keep the calibration in `storage_partition`. The offsets are in [Flash layout](../dev/flash-layout.md#esp32-s31).
- Most ESP32-S31 apps share one MCUboot image and the flash layout of `apps/multiapp`. Its files are `lib/app_common/sysbuild/mcuboot_s31.cmake`, `Kconfig.s31` and `lib/app_common/dts/partitions_s31.dtsi`.
- That layout is Espressif's 8 MB table with two slots. It adds a `calibration` partition and the FAT volume; sizes and offsets are in [Flash layout](../dev/flash-layout.md#esp32-s31).
- Two apps do not include `mcuboot_s31.cmake`. Their own `sysbuild.cmake` sets MCUboot up: `apps/multiapp` and `apps/micropython`.
- `apps/multiapp` has its own signing key option (`lib/app_common/sysbuild/Kconfig.signing`).
- `apps/micropython` on the VIEWE board uses `sysbuild/mcuboot_p4.overlay` and `lib/app_common/dts/partitions_p4.dtsi`. That is the same 8 MB table without the `calibration` partition, so its MCUboot image differs from the others'.
- A software reset of the ESP32-S31 resets the CPUs only (`lib/app_common/src/reboot_s31.c`).
:::

### Chip and board configuration

Zephyr applies two layers of an app's configuration:

| Files | Holds | Example |
| --- | --- | --- |
| `socs/<soc>_<cpu cluster>.conf` and `.overlay` | what the app needs on every board with that chip | `socs/esp32s3_procpu.conf` for the XIAO ESP32S3 and the Communicator |
| `boards/<board>.conf` and `.overlay` | what one board adds | |

The ESP32-S3 apps put their shell on a USB CDC-ACM port with `lib/app_common/dts/s3_cdc_shell.dtsi`.

```{include} _build-and-flash/01-dfu-updates.md
```

## Check

The apps' shells follow one pattern:

- `status`
- `set <key> <value> ...`
- `clear`
- verbs for actions.

The S3 apps' shell is on a USB CDC-ACM port ([Chip and board configuration](#chip-and-board-configuration)). `usj` from `lib/app_common` hands the USB port to the USB-Serial-JTAG ([Recovery with esptool](#recovery-with-esptool)). [wpan](../../tests/bench/wpan/README.rst) shows the pattern in full.

After an update, `west dfu` confirms the image only once the shell keeps answering ([DFU updates](#dfu-updates)).

## Troubleshooting

- A plain build in a directory built with `--sysbuild` fails with a cached-source mismatch.
- Kconfig values passed with `-D` stay in the CMake cache. An old override (for example `-Dlink_CONFIG_APP_SPS=8`) persists until you set it again.

```{include} _build-and-flash/02-recovery.md
```

### Badges

#### Hackaday Communicator

- The badge has a reset button but no boot button.
- When no app answers `usj` any more, ROM download mode needs test pad TP1 (IO0) shorted to ground while pressing reset.
- A sysbuild `west flash` over its USB-Serial-JTAG does work for the first install, before an app owns OTG.

#### WHY2025 badge's ESP32-C6

- From the stock image to MicroPython with the release images, with backups of both chips and the way back: [WHY2025 badge](why2025.md).
- The ESP32-C6 (`why2025_badge/esp32c6/hpcore`) reaches USB-C port J8 only while the ESP32-P4 drives its GPIO2 high.
- With `apps/micropython` on the P4, `west dfu --c6` hands the port over for a while (`esdr.usb_to_c6()`) and flashes the C6.
- Otherwise run a P4 image built with `CONFIG_WHY2025_BADGE_USB_TO_C6=y` and without esp-hosted (which resets the C6). Then flash the C6 over J8 with `west flash`.
- The badge's other quirks (the P4's flash, the backlights, the LoRa module) are in [Chip notes](../dev/chips.md).

```{include} _build-and-flash/03-debugging.md
```

## Further reading

- **Use it:** [WHY2025 badge](why2025.md): from the stock image to MicroPython and back.
- **Look up:** [Flash layout](../dev/flash-layout.md): offsets and partitions per chip.
- **Look up:** [Chip notes](../dev/chips.md): the badges' other quirks.

<!-- nav-start -->
Previous: [Apps](index.md) · Up: [Apps](index.md) · Next: [Web flasher](flasher.md)
<!-- nav-end -->
