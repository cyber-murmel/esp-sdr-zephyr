### DFU updates

On the ESP32-S3 the first flash goes over USB-Serial-JTAG. From then on the app owns the USB port, so RTS and DTR can no longer reset the chip into the ROM bootloader. Later updates go over USB DFU into MCUboot.

#### west dfu

```console
west dfu -s <usb serial>
west dfu -d <build dir> [-s <usb serial>]
```

- `west dfu` is `scripts/west_commands/dfu.py`.
- Its build directory is `build` unless `-d` names another.
- `-s` is needed with several boards.
- It detaches the app into DFU and downloads the image. It waits for MCUboot to test-boot it and checks that its shell keeps answering. Only then does it confirm the image (`mcuboot confirm`).
- The signed image grows in steps of 64 KiB (flash MMU page alignment), so its size is no evidence of a new build.
- Gate an update on the build's exit status (a pipe into `grep` hides it), else `west dfu` flashes the previous image.

#### Test boot and revert

- A watchdog resets an image that is never confirmed, after `APP_TRIAL_TIMEOUT_S`. The default is 60 s, and 120 s on the S31 multiapp; it is the same real time on every chip. MCUboot then reverts to the previous image, so a broken update never needs a replug.
- An S3 image put on by DFU must start USB OTG (`app_usb_init()` in `lib/app_common`, which also arms the trial watchdog). Or it must clear the two PHY select bits early in boot.
- Otherwise it stays off USB until a power cycle: the OTG driver sets both bits and a software reset keeps them.

:::{dropdown} PHY select bits
The two bits are `RTC_CNTL_SW_HW_USB_PHY_SEL` and `RTC_CNTL_SW_USB_PHY_SEL` in the USB configuration register ([ESP32-S3 registers](../../dev/registers-esp32s3.md#register-rtc_cntl_usb_conf_reg-0x60008120)).
:::
