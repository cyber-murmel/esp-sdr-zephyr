# Capture sample internals

<!-- nav-start -->
Previous: [capture](../../samples/capture/README.rst) · Up: [Apps](index.md) · Next: [rfprobe](../../tests/bench/rfprobe/README.rst)
<!-- nav-end -->

The image details behind the [capture](../../samples/capture/README.rst) sample's ESP32-S31 builds: sysbuild, the signing key and why the sample needs no software reset. Read it to change the layout or to add a reset. The sample's output is described in its README.

## Image and layout

The S31 images use sysbuild (`Kconfig.sysbuild`, `sysbuild.cmake`). The `sample.yaml` entry `sample.esp_sdr.capture.s31` has `sysbuild: true`. `west flash` writes MCUboot and the signed image into slot 0 at the offsets in the [flash layout](../dev/flash-layout.md). The build's `merged.bin` holds both, to write at 0x0.

The flash layout and MCUboot's trimmed configuration are `apps/multiapp`'s (`socs/esp32s31_hpcore.overlay` includes the layout too): Espressif's 8 MB table, two 3840 KiB slots, MCUboot in 56 KB, ED25519. The image is signed with MCUboot's public development key (`root-ed25519.pem` in its tree) unless `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` names another. The steps all apps share are in [Build and flash](build-and-flash.md).

## No software reset

The app has no software reset: no `CONFIG_REBOOT`, no shell, no watchdog. A fatal error halts. So nothing has to stop the dump engine before a CPU reset, which does not reset it. The bank is TCM group 3, where MCUboot's second stage is loaded.

## See also

- [capture README](../../samples/capture/README.rst): build, survey and output.
- [Flash layout](../dev/flash-layout.md): the S31 partition table.

<!-- nav-start -->
Previous: [capture](../../samples/capture/README.rst) · Up: [Apps](index.md) · Next: [rfprobe](../../tests/bench/rfprobe/README.rst)
<!-- nav-end -->
