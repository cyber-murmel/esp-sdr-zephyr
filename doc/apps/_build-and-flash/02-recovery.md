### Recovery with esptool

Without DFU, esptool writes the images over the USB-Serial-JTAG.

#### Handing the port over

- esptool reaches an S3 whose app owns OTG once the app's shell command `usj` (`lib/app_common`) has handed the port to the USB-Serial-JTAG.
- esptool's reset at the end boots the app, which takes the port back.
- MicroPython on an S3 hands the port over with `esdr.shell("usj")`, as the shell apps' `usj` does.
- `usj` leaves the app running on the USB-Serial-JTAG. A change of DTR and RTS there resets the chip back into the app.
- The shell command `download` (`lib/app_common`) instead restarts the S3 into the ROM's download mode on the USB-Serial-JTAG, as BOOT held during a reset does. It selects the USB-Serial-JTAG, sets the force-download field and restarts. The web flasher uses it.
- `CONFIG_APP_USB_START_DELAY_MS` keeps the USB-Serial-JTAG alive for a few seconds after reset, for recovery builds.

:::{dropdown} Force-download field
`download` sets `RTC_CNTL_FORCE_DOWNLOAD_BOOT` before it restarts the chip.
:::

#### west dfu --esptool

- `west dfu --esptool` writes MCUboot, the image and multiapp's volume in one esptool run.
- One run matters: a sysbuild `west flash` runs esptool once per image, and the first one's reset leaves the second without a port.
- It needs a running esp-sdr app to hand the port over.
- It is the ESP32-S3's: it writes MCUboot and the volume to the S3 offsets ([Flash layout](../../dev/flash-layout.md#esp32-s3)) and refuses a build of another chip.
- On the ESP32-S31, write MCUboot and the image with `west flash` and the volume with `west dfu --storage`. Or write the release's `.bin` from the start of flash with `esptool` (multiapp's erases the crystal calibration; offsets in [Flash layout](../../dev/flash-layout.md#esp32-s31)).

#### By hand

- On an ESP32-S3, write MCUboot and `zephyr.signed.confirmed.bin` with `esptool`, at the offsets in [Flash layout](../../dev/flash-layout.md#esp32-s3).
- That image is padded to its slot and ends in a confirmed trailer.
- `zephyr.signed.bin` written plain leaves an earlier image's trailer at the slot's end, which MCUboot reads as bad magic. `mcuboot confirm` then fails with -5.
- `mcuboot` reports -5 for the secondary slot's header too while that slot holds no image, which is harmless.
- A generic ESP32-S3 board's first install goes this way, followed by `mcuboot confirm` on the shell within 30 s ([rfprobe](../../../tests/bench/rfprobe/README.rst)).
