# Receive bench internals

<!-- nav-start -->
Previous: [ESP-SDR receive bench](../../tests/bench/rxbench/README.rst) · Up: [Apps](index.md) · Next: [multiapp](../../apps/multiapp/README.rst)
<!-- nav-end -->

The buffer sizing, the SMP setting and the transmit memory layout of the [receive bench](../../tests/bench/rxbench/README.rst). Read it to change the buffer counts or to run the bench in the memory layout of an S31 transmit image. The measured rates are in the [receive bench measurements](../dev/rxbench-measurements.md).

## Buffer sizing

`CONFIG_NET_BUF_RX_COUNT` (128) must cover three things, and the build checks the sum:

- the DMA ring (`CONFIG_DWMAC_NB_RX_DESCS` 64, of which 63 buffers are always with the MAC);
- the app's ring (`CONFIG_APP_RXB_RING`, 32);
- 16 buffers for the stack.

A buffer is 1536 bytes of data plus 128 of `net_buf`, 1664 bytes. So 64 buffers are 104 KB, 96 are 156 KB and 128 are 208 KB. The image without them uses about 144 KB of the 492 KB of internal RAM, and the whole image with 128 buffers 352 KB. A pool of 96 needs `CONFIG_DWMAC_NB_RX_DESCS=48` or a smaller ring.

## SMP and one core

The app runs with SMP (the default): the receive interrupt, the network threads and the consumer share two cores, with the consumer pinned to CPU 1. `onecore.conf` (`EXTRA_CONF_FILE`) builds it for one core: `CONFIG_SMP=n`, and the pin is guarded by `CONFIG_SMP && CONFIG_SCHED_CPU_MASK`. That build compiles; it has not been run on the board.

## Reset and the MAC

The image has no software reset: it has no `CONFIG_REBOOT`, so no `kernel reboot`, and a fatal error halts. A CPU reset does not reset the MAC, and the MAC's descriptors and buffers are in the TCM groups that MCUboot's second stage is loaded into. Without a software reset, nothing has to stop the MAC's DMA before one.

With `CONFIG_REBOOT=y` nothing else is needed. `CMakeLists.txt` includes `lib/app_common/reboot_s31.cmake`, which then wraps `sys_arch_reboot()`. The wrapper (`lib/app_common/src/reboot_s31.c`) stops the MAC.

The flash layout and MCUboot's trimmed configuration are `apps/multiapp`'s, and `boards/` includes the layout too: Espressif's 8 MB table, two 3840 KiB slots, MCUboot in 56 KB, ED25519. The key is MCUboot's public development key (`root-ed25519.pem` in its tree). The release's `merged.bin` holds MCUboot and the image, to write at 0x0. The offsets are in the [flash layout](../dev/flash-layout.md).

## Transmit memory layout

`txmem.conf` (`-DEXTRA_CONF_FILE=txmem.conf`) builds the bench in the layout of an S31 transmit image (`CONFIG_ESP_SDR_S31_TXMEM`, `lib/esp_sdr/esp_sdr_txmem_s31.ld`):

- TCM groups 1 and 2 (0x2F020000 to 0x2F060000) are left to the DAC banks.
- Text, data, bss and the libc heap are in group 0 (below 0x2F020000).
- Everything `.noinit` is in group 3, from 0x2F060000 up to the ROM boot stack at 0x2F07AFB0. That is the 34 receive buffers of 1664 bytes, the stacks, the kernel heaps and the MAC's descriptors.

The linker asserts all three. `scripts/tcm_groups.py <build dir> --tx` lists the sections per group and fails if one lies in groups 1 or 2. Nothing is dropped from `prj.conf`.

The 34 buffers are the MAC's 15 (16 descriptors), the app's ring (16) and 3 for the stack (`CONFIG_APP_RXB_STACK_HEADROOM=2` is what the build's conservative sum needs). With a shallower ring, use `CONFIG_APP_RXB_RING=8` and `CONFIG_APP_RXB_STACK_HEADROOM=10`.

`canary fill [seed]` writes a pattern over groups 1 and 2 (256 KiB), and `canary check` counts the words that differ. Run `canary fill`, `rxb start`, the stream, `rxb stop`, `canary check`: it must print `PASS` (0 words changed). The command exists only in this layout, because in the normal one the image lives in those groups.

## See also

- [Receive bench README](../../tests/bench/rxbench/README.rst): build, shell and safety rules.
- [Flash layout](../dev/flash-layout.md): the partition table of the same S31 image.

<!-- nav-start -->
Previous: [ESP-SDR receive bench](../../tests/bench/rxbench/README.rst) · Up: [Apps](index.md) · Next: [multiapp](../../apps/multiapp/README.rst)
<!-- nav-end -->
