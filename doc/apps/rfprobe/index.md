# rfprobe reference

<!-- nav-start -->
Previous: [rfprobe](../../../tests/bench/rfprobe/README.rst) · Up: [Apps](../index.md) · Next: [Shell benches](benches.md)
<!-- nav-end -->

The reference sections of the [rfprobe](../../../tests/bench/rfprobe/README.rst) README, one page per topic. Read the README first for the shell and the probes; come here for the command details of the bench shell.

## Pages

- [Shell benches](benches.md): the I2S divider, DMA, crystal calibration and ring commands of `probe`.
- [Shell command details](commands.md): the arguments, limits and side effects of the `probe` commands.

## The ESP32-S31 image

- The image boots through MCUboot, built by sysbuild (`Kconfig.sysbuild`, `sysbuild.cmake`). `sample.esp_sdr.rfprobe.s31` has `sysbuild: true`; the S3 image's MCUboot is its own. `west flash` writes MCUboot and the signed image into slot 0 at the offsets in the [flash layout](../../dev/flash-layout.md). The release's `merged.bin` holds both, to write at 0x0.
- The flash layout and MCUboot's trimmed configuration are `apps/multiapp`'s (`socs/esp32s31_hpcore.overlay` includes the layout too): Espressif's 8 MB table, two 3840 KiB slots, MCUboot in 56 KB, ED25519. The image is signed with MCUboot's public development key unless `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` names another.
- The storage partition holds the calibration of `probe cal`. On v0.4.0-rc1 it was at another offset: run `probe cal` again.
- The image has no software reset: no `CONFIG_REBOOT`, so the kernel shell has no `kernel reboot`, and a fatal error halts. The ring's and the DAC reader's DMA, which a CPU reset does not stop, would meet MCUboot's second stage in TCM groups 1 to 3 after a reset. `CMakeLists.txt` includes `lib/app_common/reboot_s31.cmake`. It wraps `sys_arch_reboot()` to stop them (`lib/app_common/src/reboot_s31.c`) as soon as `CONFIG_REBOOT` is on.

```{toctree}
:maxdepth: 1
:hidden:

benches
commands
```

<!-- nav-start -->
Previous: [rfprobe](../../../tests/bench/rfprobe/README.rst) · Up: [Apps](../index.md) · Next: [Shell benches](benches.md)
<!-- nav-end -->
