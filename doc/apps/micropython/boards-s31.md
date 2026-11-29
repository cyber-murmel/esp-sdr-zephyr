# Boards: VIEWE ESP32-S31

<!-- nav-start -->
Previous: [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md) · Up: [micropython reference](index.md) · Next: [WHY2025 badge: MicroPython from the release](../why2025.md)
<!-- nav-end -->

Part of the reference of [micropython](../../../apps/micropython/README.rst); the other pages are [Launcher and apps](launcher.md), [GRC blocks and packet flowgraphs](grc-blocks.md), [The esdr module and bench scripts](esdr-module.md), [Bundled apps: Data link and Pcap](apps-datalink-pcap.md), [Bundled apps: Scan](apps-scan.md), [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md).

## VIEWE ESP32-S31

On the VIEWE PLCM-UES31S043H800V480C-U (`ues31s043h800v480c_u/esp32s31/hpcore`) the app has:

- the 800x480 panel and its touch screen;
- a 8 MiB Python heap in PSRAM, `/FLASH:` in the upper 8 MB of the flash;
- the REPL on the console UART, the board's USB-C socket (a CH340, which also flashes it).

This is the standalone image. On the ESP32-S31-Function-CoreBoard MicroPython runs as an app of
[multiapp](../../../apps/multiapp/README.rst) (`multiapp run micropython`), with no display, no `/FLASH:`
of its own (the loader owns the volume) and its REPL on the CDC-ACM port or over SSH: see
[MicroPython on the S31](../../../apps/multiapp/README.rst) and
[Network services](../../dev/network-services.md), "Phase 4".

The launcher's list and the GUI's rows are tall enough for a finger, and a slider follows it. A
frequency's slider covers what the radio tunes at every rate (2205 to 2900 MHz), with buttons
beside it for one step. Holding the screen's top left corner or the BOOT button for 1.5 s goes
home.

### Receive on the S31

The radio is the chip's own, as on the MCH2022 badge, and transmits too (Tone and Data link are
in its list).

- The native rates 80, 40 and 20 MS/s come as snapshots.
- A display's stream (`esdr.RATES`: every rate 10 MHz / m reaches exactly from 5 MS/s to
  125 kS/s, `cmod/esdr_rates.h`) is 20 MS/s snapshots, 0.8 ms each, taken back to back with gaps
  between them, each finished while the next is captured: at 2 MS/s 42 % of the stream, from
  1.25 MS/s down some 49 %.
- A stream into a buffer at 312.5 kS/s and below runs through the dump ring
  (`esp_sdr_dumpring.h`). At 250 kS/s and below it has no gaps (30 to 60 s measured); at
  312.5 kS/s the ring restarts some 1.3 times a second, a gap each, against the snapshots' 44 %.
- A stream into a buffer at 2 MS/s goes through the dump ring too, gapless while CPU 0
  idles.
- A request that needs the radio (a gain, a tuning) pauses the run for its few milliseconds, a
  gap in `rx_stats()`.

[Gapless receive](../../samples/rings.md) describes the dump ring, its 2 MS/s filter and
the PSRAM stalls that break it.

### Front end and panel

- For the snapshots the LO sits 5 MHz below the center ([Tuning](../../radio/tuning.md)),
  and the analog filter stands at 13 MHz (a snapshot's as wide as its rate) unless the app sets a
  bandwidth ([Filters](../../radio/filters.md)).
- A signal exactly at the center goes with the snapshot's mean.
- A snapshot near a line of the PSRAM's clock waits for the panel's vertical blanking, one a frame,
  unless `esdr.panel_quiet(False)` ([Impairments](../../radio/impairments.md) has the
  panel's and the PSRAM's lines).
- Two framebuffers keep LVGL's frames whole, so a waterfall scrolls without tearing.
- The diagnostic bus's gapless ring would need the pads and the LCD signals the panel uses;
  [osmosdr_hs](../../../apps/osmosdr_hs/README.rst) has it, without the display.

### Transmit on the S31

`esdr.tx_start()` transmits in one of three ways:

| Argument | What plays |
| --- | --- |
| `gen` | a carrier from the PHY's tone generator, at the frequency or a tone's offset from it, in 16 power steps of about 1.5 dB |
| `buf` (int16 I, Q, full scale 32767) | the buffer, once, through the CPU-paced TX DC path (`esp_sdr_paced.h`) as the C5 does: inside the call, `tx_busy()` False on return, at most 26628 pairs (106 ms at 250 kS/s) |
| `buf` with `repeat=True` | the Dump engine loops the buffer instead (`esp_sdr_replay.h`) while the CPU runs on, until `tx_stop()` or `count` samples: at most 409 pairs at 250 kS/s. `tx_scale()` refills it, a pause of some milliseconds |

- For buffers the power steps scale the samples, 1.4 dB a step.
- A snapshot locks interrupts for its length: the panel keeps its picture (no underrun; its frame
  counter misses the frames meanwhile), LVGL, touch and the console wait.
- `tx_stats()` adds the last snapshot's `late`, `late_max` (CPU cycles), `missing` and `starved` (blocks the other core's fill did
  not have ready, 0 without `CONFIG_ESP_SDR_PACED_TX_BLOCK`).
- A call costs some 36 ms beyond its samples: three retunes and the chain's start and stop.

[Transmit](../../samples/transmit.md) describes loop transmit, its interpolation and
which rates it takes; [Paced streams](../../samples/paced.md) the CPU-paced path.

### Building and the remote screen

```console
west build -b ues31s043h800v480c_u/esp32s31/hpcore --sysbuild esp-sdr-zephyr/apps/micropython
west flash --esp-device /dev/serial/by-id/usb-1a86_USB_Serial-if00-port0
```

The image boots through MCUboot (`sysbuild.cmake`, `Kconfig.sysbuild`; `sample.esp_sdr.micropython.s31` has
`sysbuild: true`): `west flash` writes MCUboot at 0x2000 and the signed image into slot 0 at 0x20000 (the
release's `merged.bin` holds both, to write at 0x0). The flash layout is the P4 boards'
(`lib/app_common/dts/partitions_p4.dtsi`: Espressif's 8 MB table, two 3840 KiB slots, `/FLASH:` at 0x800000), MCUboot's
trimmed configuration is `apps/multiapp`'s (`lib/app_common/sysbuild/mcuboot_s31.conf`): ED25519 in its 56 KB. The image is
signed with MCUboot's public development key (`root-ed25519.pem` in its tree) unless
`-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` names another.

Resets by software (`machine.reset()`, the BOOT button or the screen's corner held twice, a fatal error:
`CONFIG_RESET_ON_FATAL_ERROR`) reset the two CPUs only: the dump engine and the DAC reader of the radio go on, and
MCUboot's second stage is loaded by the ROM into TCM groups 1 to 3, where they own and write memory.
`lib/app_common/src/reboot_s31.c` (`sys_arch_reboot()` wrapped at link time, `lib/app_common/reboot_s31.cmake`) stops
them first (`esp_sdr_s31_halt()`, which also stalls the other core). The panel's DMA only reads (its descriptors and
the framebuffers in PSRAM, no write-back): it is not stopped. A watchdog or hardware reset runs no software.

`CONFIG_APP_CONSOLE_REMOTE` (on here) lets a script see the screen and touch it over that UART
while the REPL or an app runs, from `tools/screen.py`:

| Command | Does |
| --- | --- |
| `shot out.png` | saves the screen in a second or several (a waterfall has little to compress) |
| `tap`, `hold`, `drag` | play a finger |
| `key` | a key |
| `count` | tells the panel's frames and underruns |

The port must open with both reset lines asserted, as the tool does, or the board restarts.

<!-- nav-start -->
Previous: [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md) · Up: [micropython reference](index.md) · Next: [WHY2025 badge: MicroPython from the release](../why2025.md)
<!-- nav-end -->
