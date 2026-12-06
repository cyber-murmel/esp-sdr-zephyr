# multiapp internals: boards with a display, measurements

<!-- nav-start -->
Previous: [multiapp internals: MicroPython, measurements](multiapp-internals-micropython-measurements.md) · Up: [multiapp internals: measurements](multiapp-internals-measurements.md) · Next: [multiapp internals: other chips, bugs, Zephyr changes and risks](multiapp-internals-chips-bugs.md)
<!-- nav-end -->

Bench logs of multiapp on the two boards with a display: the XIAO ESP32S3 with its panel, and the Hackaday Communicator. Read it for the start time, ring, drive and stack figures behind [MicroPython and the memory budget](multiapp-internals-micropython.md). Every value is {term}`measured` (M) unless it says otherwise.

## Summary

Only the XIAO's autostart carries a date (2026-11-10). The percentages are {term}`derived` (D) from two measured values.

| Quantity | Value | Board | Entry |
| --- | --- | --- | --- |
| REPL answers after the reset | 1.95 s (M); 1.31 s standalone | XIAO ESP32S3 | [Starting it](#starting-it-on-the-xiao) |
| REPL answers after the reset | 2.35 s (M); 1.64 s standalone | Communicator | [Starting it](#starting-it-on-the-communicator) |
| Ring cycles per pair with the display | 12.99 to 13.02 (M); standalone 13.00 to 13.02 | XIAO ESP32S3 | [The display and the ring](#the-display-and-the-ring-on-the-xiao) |
| `spectrum` at 1 MS/s, 40 s | 2 gaps in 1 of 4 runs (M); 0 gaps in 3 standalone runs | XIAO ESP32S3 | [The display and the ring](#the-display-and-the-ring-on-the-xiao) |
| Drive write from the host, 256 KiB | 87 kB/s (M) | XIAO ESP32S3 | [The USB drive](#the-usb-drive-on-the-xiao) |
| Drive write from the host, 256 KiB | 101 kB/s (M) | Communicator | [The USB drive](#the-usb-drive-on-the-communicator) |
| Largest stack use, `mp_stack` | 13680 of 16384 bytes (M), 83 % (D, 13680 / 16384) | Communicator | [Stacks](#stacks) |

## XIAO with display

**Setup.** A XIAO ESP32S3 with the ST7789V panel (320x240), knob and SD slot, panel and card on one SPI bus, against the standalone app built from the same tree. That standalone image is byte for byte the one built before this work moved its overlay and source lists. Panel, colours, launcher and knob were checked by eye.

### Starting it on the XIAO

- `multiapp run micropython` takes 87 to 95 ms for `phy` and `sdr` and 781 ms for the app.
- The REPL answers 1.95 s after the reset, against 1.31 s standalone.
- Since 2026-11-10 it boots to the launcher by itself (`CONFIG_MULTIAPP_AUTOSTART`, as the Communicator).
- That was checked after `west dfu` with `--storage`, after `machine.reset()` and after a soft reset; Scan started from it (`launcher.run("scan")`) and ended by Ctrl-C back to it.
- `esdr.shell("multiapp run <name>")` starts another app.

### Python speed on the XIAO

Slower as on the S3 board of the MicroPython log, because the interpreter runs from PSRAM and position independent. Strings are faster here. Three rounds of the same script, in milliseconds:

| | Loop | Calls | Float | List | String | Dict | Bytes | Allocate |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Standalone | 179 | 115 | 129 | 105 | 179 | 64 | 218 | 500 |
| As an app | 203 | 127 | 141 | 117 | 150 | 70 | 247 | 520 |
| Change (D) | +13 % | +10 % | +9 % | +11 % | -16 % | +9 % | +13 % | +4 % |

### The display and the ring on the XIAO

The eggs ran from the launcher, in their own interpreter. The sink running from PSRAM costs nothing measurable here: 12.99 to 13.02 cycles per pair, against 13.00 to 13.02, so it stays there.

| Run | As an app | Standalone |
| --- | --- | --- |
| `spectrum`, `waterfall`, `constellation` at 250 kS/s, `receiver` at 125 kS/s, 30 s each | 0 gaps, 1 run each | the same |
| `spectrum`, 120 s, an event on a control every 250 ms, gc and poison every 1 s | 0 gaps, 954 frames per sink, loop 78 % busy | 0 gaps, 945, 86 % |
| The same for 600 s with a retune every 2 s | 296 retunes, 0 gaps at every reading (twice a second), 4731 frames, 79 % | 292, 0 gaps, 4671, 87 % |
| Heap in those 600 s, 10th reading to the last | -4032 B | -3840 B |
| `spectrum` at 500 kS/s and 2 MS/s, 40 s | 0 gaps | 0 gaps |
| `spectrum` at 1 MS/s, 40 s | 2 gaps (2 samples, 17 pairs lost) in 1 of 4 runs | 0 gaps in 3 runs |

- The 1 MS/s gaps are one event, not explained; there are too few runs to tell it from chance.
- About half of the heap's fall is the test's own list of readings. The rest is on both images, so in the shared Python.

### LVGL and the heap

- LVGL: six cycles of 24 objects sharing a style, each with an event callback and an animation, and a timer that ends itself, with Python holding no reference and the heap filled with poison and collected in between.
- Every event, tick and animation still fires, and the heap ends 16 B lower.
- Python's free heap in an egg: 4.53 MB against 4.87 MB.

### The USB drive on the XIAO

- The volume's drive in a MicroPython boot: 256 KiB from the host at 87 kB/s (59 kB/s with `spectrum` running), read back at 670 kB/s after a remount, identical on the host and on the board.
- 1 MiB from the board, identical on the host.
- A drive boot shows the volume and a second drive with no medium.

### The other apps on the XIAO

- `capture`, `rfprobe` and `link` run; `vrt_49_2` 780 kB/s.
- `osmosdr`: `test-in` 890 kB/s with 0 gaps at 250 kS/s 8 bit and 125 kS/s 16 bit, and none dropped on transmit.
- 28 app switches, and both desk checks pass.
- This USB port gives standalone `osmosdr` 893 kB/s as well, so the 1154 kB/s of [Radio in the loader, older design](multiapp-internals-modules-measurements.md#radio-in-the-loader-older-design) was another port. 250 kS/s 16 bit overflows here for that reason.
- `wpan` boots, but has not met the C6 on this image, which was not on the desk.
- Open from the board, not repeated here: file reads restarting the ring more often than standalone ([File reads with the ring on](multiapp-internals-micropython-measurements.md#file-reads-with-the-ring-on)).

### Later changes

- After these runs the drivers' list in `micropython.cmake` changed for the Communicator, and the layout gained `fit()`.
- The XIAO's loader stayed byte for byte the same through the first, and its eggs have the same plots as before through the second.
- That final build runs `waterfall` and `spectrum` with 0 gaps.

### SD writes untested

- The only card to hand keeps nothing it is given ([SD cards](multiapp-internals-chips-bugs.md#sd-cards)), so no file written to an SD card has been read back on this image.
- What has run: the card mounts, the files list, raw reads at 903 kB/s at 12 MHz.
- The path from USB to the card: 16 MiB at 217 kB/s, and 4 MiB at 126 kB/s with `spectrum` drawing on the same bus, with 0 gaps and 1 run.
- A boot with no card comes up normally, though the port's message is "FS is invalid".

## Communicator with display

**Setup.** The Hackaday Communicator: NV3007 panel (428x142) on SPI, TCA8418 keyboard on I2C, no SD card and no knob, against the standalone app from the same tree. Panel, colours, keys, starting an app from the keyboard and Esc back to the launcher were checked by hand. This board is on a port without a hub.

### Starting it on the Communicator

- 95 ms for `phy` and `sdr`, 947 ms for the app, in a 1267392-byte file.
- The REPL answers 2.35 s after the reset, against 1.64 s standalone.
- The loader's image ends 11888 bytes below bank 0.
- It boots to the launcher by itself (`CONFIG_MULTIAPP_AUTOSTART`): from a power-on, after `machine.reset()`, after another app and a reset, after `west dfu` and `--storage`.
- The runs here were before that, with a loader otherwise the same; both desk checks' autostarts override it.

### Python speed on the Communicator

A fresh interpreter against standalone, in milliseconds:

| | Calls | Float | List | String | Dict | Bytes |
| --- | --- | --- | --- | --- | --- | --- |
| Standalone | 115 | 128 | 105 | 148 | 63 | 218 |
| As an app | 128 | 141 | 117 | 156 | 68 | 247 |

### The display and the ring on the Communicator

| Run | As an app | Standalone |
| --- | --- | --- |
| `spectrum`, `constellation` at 250 kS/s, `receiver` at 125 kS/s, 30 s each | 0 gaps, 1 run each | the same |
| `spectrum`, 120 s, an event on a control every 250 ms, gc and poison every 1 s | 0 gaps, 961 frames per sink, loop 51 % busy | 0 gaps, 955, 59 % |
| `spectrum` at 500 kS/s, 1 MS/s and 2 MS/s, 40 s each | 0 gaps | 0 gaps |
| The stress for 600 s with a retune every 2 s | 299 retunes, 0 gaps at every reading | not run |

- Those runs had `spectrum` before the layout's `fit()`, with its plots stacked.
- With it, `spectrum`'s plots are 171x41 instead of 428x15 and `waterfall`'s 171x124, and each ran for 20 s with 0 gaps and 1 run.
- The plots beside the rows, the keys reaching every control and retuning from the slider were checked by hand.
- LVGL's stress as on the XIAO: everything still fires, and the heap ends 16 B lower.

### The USB drive on the Communicator

- 256 KiB from the host at 101 kB/s (96 kB/s with `spectrum` running), read back at 760 kB/s after a remount, identical on the host and on the board.
- 1 MiB from the board, identical on the host.
- Writing with the ring on restarts the ring, as on the XIAO.

### Radio on the Communicator

- Over the air, from Python, against the WHY2025 badge's radio: the badge hears the tone at -49 to -50 dB, and the Communicator hears the badge's at -46 to -52 dB.
- `wpan` against the badge's C6, 200 frames each way on channels 11, 15, 20 and 25: the S3 received 799 of 799 sent, and the C6 784 of 799, 12 of the losses on channel 25.
- 194 of 200 ACKs came back to the S3, and the S3's own ACKs reached the C6 for 1599 of 1600 frames.

### The other apps on the Communicator

- `capture`, `rfprobe` and `link` run.
- `vrt_49_2` 1027 kB/s.
- 28 app switches, and both desk checks pass.

`osmosdr`:

- `test-in` 1173 kB/s.
- Receive at 250 kS/s 8 and 16 bit and 125 kS/s 16 bit with 0 gaps and 0 overflows.
- 1254692 samples transmitted with none dropped.

### Stacks

At their peak over all of that, keys pressed included, in bytes:

| Stack | Peak |
| --- | --- |
| `mp_stack` | 13680 of 16384 (83 %, `receiver`; 13664 standalone) |
| drive thread | 944 of 1152 (81 %) |
| main | 1808 of 2432 |
| `sysworkq` | 896 of 1152 (77 %, in `vrt_49_2`; 752 with the keyboard) |
| `IRQ 01` | 512 of 768 |
| kernel heap | 2392 of 3072 |

## See also

- [Measurements summary](multiapp-internals-measurements.md): all three logs in one table.
- [MicroPython and the memory budget](multiapp-internals-micropython.md): the design these runs check.
- [SD cards](multiapp-internals-chips-bugs.md#sd-cards): why no SD write was read back.

<!-- nav-start -->
Previous: [multiapp internals: MicroPython, measurements](multiapp-internals-micropython-measurements.md) · Up: [multiapp internals: measurements](multiapp-internals-measurements.md) · Next: [multiapp internals: other chips, bugs, Zephyr changes and risks](multiapp-internals-chips-bugs.md)
<!-- nav-end -->
