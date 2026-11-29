## DFU updates

On the ESP32-S3 the first flash goes over USB-Serial-JTAG. From then on the app owns the USB port,
so RTS and DTR can no longer reset the chip into the ROM bootloader: later updates go over USB DFU
into MCUboot.

### west dfu

```console
west dfu -s <usb serial>
west dfu -d <build dir> [-s <usb serial>]
```

- `west dfu` is `scripts/west_commands/dfu.py`.
- Its build directory is `build` unless `-d` names another.
- `-s` is needed with several boards.
- It detaches the app into DFU, downloads the image, waits for MCUboot to test-boot it, checks
  that its shell keeps answering and only then confirms it (`mcuboot confirm`).
- The signed image grows in steps of 64 KiB (flash MMU page alignment), so its size is no evidence
  of a new build.
- Gate an update on the build's exit status (a pipe into `grep` hides it), else `west dfu` flashes
  the previous image.

### Test boot and revert

- An image that is never confirmed is reset by a watchdog after `APP_TRIAL_TIMEOUT_S` (60 s by default, 120 s
  on the S31 multiapp; the same real time on every chip) and MCUboot reverts to
  the previous one, so a broken update never needs a replug.
- An S3 image put on by DFU must start USB OTG (`app_usb_init()` in `lib/app_common`, which also arms
  the trial watchdog) or clear `RTC_CNTL_SW_HW_USB_PHY_SEL` and `RTC_CNTL_SW_USB_PHY_SEL` early in
  boot ([ESP32-S3 registers](../../dev/registers-esp32s3.md#register-rtc_cntl_usb_conf_reg-0x60008120)).
- Otherwise it stays off USB until a power cycle: the OTG driver sets both bits and a software
  reset keeps them.

### Recovery with esptool

Without DFU, esptool writes the images over the USB-Serial-JTAG.

#### Handing the port over

- esptool reaches an S3 whose app owns OTG once the app's shell command `usj` (`lib/app_common`) has
  handed the port to the USB-Serial-JTAG.
- esptool's reset at the end boots the app, which takes the port back.
- MicroPython on an S3 hands the port over with `esdr.shell("usj")`, as the shell apps' `usj`
  does.
- `usj` leaves the app running on the USB-Serial-JTAG, and a change of DTR and RTS there resets
  the chip back into the app. The shell command `download` (`lib/app_common`) instead restarts the
  S3 into the ROM's download mode on the USB-Serial-JTAG, as BOOT held during a reset does: it
  selects the USB-Serial-JTAG, sets `RTC_CNTL_FORCE_DOWNLOAD_BOOT` and restarts. The web flasher
  uses it.
- `CONFIG_APP_USB_START_DELAY_MS` keeps the USB-Serial-JTAG alive for a few seconds after reset,
  for recovery builds.

#### west dfu --esptool

- `west dfu --esptool` writes MCUboot, the image and multiapp's volume in one esptool run.
- One run matters: a sysbuild `west flash` runs esptool once per image, and the first one's reset
  leaves the second without a port.
- It needs a running esp-sdr app to hand the port over.
- It is the ESP32-S3's: it writes MCUboot at 0x0 and the volume at 0x400000, and refuses a build of another chip.
  The ESP32-S31 has MCUboot at 0x2000 and the volume at 0x800000: write MCUboot and the image with `west flash`
  and the volume with `west dfu --storage`, or the release's `.bin` at 0x0 with `esptool` (multiapp's erases the
  crystal calibration).

#### By hand

- On an ESP32-S3, write MCUboot at 0x0 and `zephyr.signed.confirmed.bin` at 0x20000 with `esptool`.
- That image is padded to its slot and ends in a confirmed trailer.
- `zephyr.signed.bin` written plain leaves an earlier image's trailer at the slot's end, which
  MCUboot reads as bad magic; `mcuboot confirm` then fails with -5.
- `mcuboot` reports -5 for the secondary slot's header too while that slot holds no image, which
  is harmless.
- A generic ESP32-S3 board's first install goes this way, followed by `mcuboot confirm` on the
  shell within 30 s ([rfprobe](../../../tests/bench/rfprobe/README.rst)).
