# Boards: VIEWE ESP32-S31

<!-- nav-start -->
Previous: [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md) · Up: [micropython reference](index.md) · Next: [WHY2025 badge: MicroPython from the release](../why2025.md)
<!-- nav-end -->

Build, flash and run the MicroPython image on the VIEWE ESP32-S31 board, a touch-screen board with its own radio. You need the toolchain and the board's USB-C socket; the [micropython](../../../apps/micropython/README.rst) README has the general setup.

## Goal

The standalone image runs the launcher on the board's 800x480 panel. You flash it, receive and transmit with its apps, and drive the screen from the host.

## Before you start

The target is `ues31s043h800v480c_u/esp32s31/hpcore`, the VIEWE PLCM-UES31S043H800V480C-U. The app has:

- the 800x480 panel and its touch screen;
- an 8 MiB Python heap in PSRAM and `/FLASH:` in the upper 8 MB of the flash;
- the REPL on the console UART, the board's USB-C socket (a CH340, which also flashes it).

This is the standalone image. On the ESP32-S31-Function-CoreBoard MicroPython runs as an app of [multiapp](../../../apps/multiapp/README.rst) (`multiapp run micropython`). That build has no display and no `/FLASH:` of its own (the loader owns the volume). Its REPL is on the CDC-ACM port or over SSH: see [MicroPython on the S31](../../../apps/multiapp/README.rst) and [Network services](../../dev/network-services.md), "Phase 4".

## Steps

### Build and flash

```console
west build -b ues31s043h800v480c_u/esp32s31/hpcore --sysbuild esp-sdr-zephyr/apps/micropython
west flash --esp-device /dev/serial/by-id/usb-1a86_USB_Serial-if00-port0
```

The image boots through MCUboot. `west flash` writes MCUboot and the signed image into slot 0. The release's `merged.bin` holds both, to write at the start of the flash. [Flash layout](../../dev/flash-layout.md) has the offsets.

The image is signed with MCUboot's public development key (`root-ed25519.pem` in its tree) unless `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` names another.

:::{dropdown} Flash layout and MCUboot configuration
The build files are `sysbuild.cmake` and `Kconfig.sysbuild`, and `sample.esp_sdr.micropython.s31` has `sysbuild: true`.

The layout is the P4 boards' (`lib/app_common/dts/partitions_p4.dtsi`): Espressif's 8 MB table with two 3840 KiB slots. `/FLASH:` is above them.

MCUboot's trimmed configuration is `apps/multiapp`'s (`lib/app_common/sysbuild/mcuboot_s31.conf`): ED25519 in its 56 KB.
:::

### Use the launcher

The launcher's list and the GUI's rows are tall enough for a finger, and a slider follows it. A frequency's slider covers what the radio tunes at every rate (2205 to 2900 MHz), with buttons beside it for one step. Holding the screen's top left corner or the BOOT button for 1.5 s goes home.

### Look at the screen from the host

`CONFIG_APP_CONSOLE_REMOTE` (on here) lets a script see the screen and touch it over the console UART while the REPL or an app runs. The script is `tools/screen.py`:

| Command | Does |
| --- | --- |
| `shot out.png` | saves the screen in a second or several (a waterfall has little to compress) |
| `tap`, `hold`, `drag` | play a finger |
| `key` | a key |
| `count` | tells the panel's frames and underruns |

The port must open with both reset lines asserted, as the tool does, or the board restarts.

## How the S31 receives

The radio is the chip's own, as on the MCH2022 badge, and it transmits too (Tone and Data link are in its list).

- The native rates 80, 40 and 20 MS/s come as snapshots.
- A display's stream (`esdr.RATES`) is 20 MS/s snapshots, 0.8 ms each. They are taken back to back with gaps between them, each finished while the next is captured. At 2 MS/s the snapshots are 42 % of the stream, from 1.25 MS/s down some 49 % (no grade recorded).
- `esdr.RATES` holds every rate 10 MHz / m that reaches exactly from 5 MS/s to 125 kS/s (`cmod/esdr_rates.h`).
- A stream into a buffer at 312.5 kS/s and below runs through the dump ring (`esp_sdr_dumpring.h`). At 250 kS/s and below it has no gaps (30 to 60 s, M, [log](../../dev/ring-measurements.md#s31-dump-ring-turns)).
- At 312.5 kS/s the ring restarts some 1.3 times a second, a gap each (M, same log). The snapshots' share is 44 % (no grade recorded).
- A stream into a buffer at 2 MS/s goes through the dump ring too, gapless while CPU 0 idles.
- A request that needs the radio (a gain, a tuning) pauses the run for its few milliseconds, a gap in `rx_stats()`.

[Gapless receive](../../samples/rings.md) describes the dump ring, its 2 MS/s filter and the PSRAM stalls that break it.

### Front end and panel

- For the snapshots the LO sits 5 MHz below the center ([Tuning](../../radio/tuning.md)). The analog filter stands at 13 MHz unless the app sets a bandwidth ([Filters](../../radio/filters.md)). A snapshot is as wide as its rate.
- A signal exactly at the center goes with the snapshot's mean.
- A snapshot near a line of the PSRAM's clock waits for the panel's vertical blanking, one a frame, unless `esdr.panel_quiet(False)`. [Impairments](../../radio/impairments.md) has the panel's and the PSRAM's lines.
- Two framebuffers keep LVGL's frames whole, so a waterfall scrolls without tearing.
- The diagnostic bus's gapless ring would need the pads and the LCD signals the panel uses. [osmosdr](../../../apps/osmosdr/doc/s31.rst) has it, without the display.

## How the S31 transmits

`esdr.tx_start()` transmits in one of three ways:

- `gen`: a carrier from the PHY's tone generator, at the frequency or a tone's offset from it, in 16 power steps of about 1.5 dB.
- `buf` (int16 I, Q, full scale 32767): the buffer once, through the CPU-paced TX DC path as the C5 does. The path is `esp_sdr_paced.h`. It plays inside the call and `tx_busy()` is False on return. The buffer holds at most 26628 pairs, 106 ms at 250 kS/s.
- `buf` with `repeat=True`: the Dump engine loops the buffer instead while the CPU runs on (`esp_sdr_replay.h`). It stops at `tx_stop()` or after `count` samples. The buffer holds at most 409 pairs at 250 kS/s. `tx_scale()` refills it, a pause of some milliseconds.

Other facts:

- For buffers the power steps scale the samples, 1.4 dB a step.
- A snapshot locks interrupts for its length. The panel keeps its picture, with no underrun, but its frame counter misses the frames meanwhile. LVGL, touch and the console wait.
- `tx_stats()` adds the last snapshot's `late` and `late_max` (CPU cycles). It adds `missing` and `starved` too: blocks the other core's fill did not have ready, 0 without `CONFIG_ESP_SDR_PACED_TX_BLOCK`.
- A call costs some 36 ms beyond its samples: three retunes and the chain's start and stop (no grade recorded).

[Transmit](../../samples/transmit.md) describes loop transmit, its interpolation and which rates it takes. [Paced streams](../../samples/paced.md) describes the CPU-paced path.

## Check

`west flash` ends with the launcher on the panel, and `tools/screen.py shot out.png` saves its picture.

## Troubleshooting

- **The board restarts when the remote screen tool connects.** The port was not opened with both reset lines asserted. Open it as `tools/screen.py` does.
- **A software reset leaves the radio running.** Resets by software (`machine.reset()`, the BOOT button or the screen's corner held twice, or a fatal error with `CONFIG_RESET_ON_FATAL_ERROR`) reset the two CPUs only. The dump engine and the DAC reader of the radio go on.
- **The engines then write over MCUboot.** The ROM loads MCUboot's second stage into TCM groups 1 to 3, where they own and write memory.

:::{dropdown} The reboot fix
`lib/app_common/src/reboot_s31.c` stops the engines first. It wraps `sys_arch_reboot()` at link time (`lib/app_common/reboot_s31.cmake`) and calls `esp_sdr_s31_halt()`, which also stalls the other core.

The panel's DMA only reads (its descriptors and the framebuffers in PSRAM, no write-back), so it is not stopped. A watchdog or hardware reset runs no software.
:::

## Further reading

- **Go deeper:** [Gapless receive](../../samples/rings.md): the dump ring and its limits.
- **Go deeper:** [Transmit](../../samples/transmit.md): loop transmit and its rates.
- **Evidence:** [Ring measurements](../../dev/ring-measurements.md): the logs behind the stream values.
- **Look up:** [Flash layout](../../dev/flash-layout.md): the flash offsets of the S31 image.

<!-- nav-start -->
Previous: [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md) · Up: [micropython reference](index.md) · Next: [WHY2025 badge: MicroPython from the release](../why2025.md)
<!-- nav-end -->
