# multiapp internals: MicroPython, measurements

<!-- nav-start -->
Previous: [multiapp internals: radio in modules, measurements](multiapp-internals-modules-measurements.md) · Up: [multiapp internals: measurements](multiapp-internals-measurements.md) · Next: [multiapp internals: boards with a display, measurements](multiapp-internals-display-measurements.md)
<!-- nav-end -->

Bench logs of MicroPython as a multiapp app: on the ESP32-S31 CoreBoard, and on the ESP32-S3 board (N16R8) against the standalone app. Read it for the speed, stack, ring and file-read figures behind [MicroPython and the memory budget](multiapp-internals-micropython.md). Every value is {term}`measured` (M) unless it says otherwise.

## Summary

No entry records its date. The percentages are {term}`derived` (D) from two measured values.

| Quantity | Value | Board | Entry |
| --- | --- | --- | --- |
| REPL answers after `multiapp run` | about 1.5 s (M) | ESP32-S3 (N16R8) | [Start and resets](#start-and-resets) |
| `mp_stack` peak at the REPL | 4880 of 16384 bytes (M); 4912 standalone | ESP32-S3 (N16R8) | [Stack](#stack) |
| Python speed as an app, against standalone | +4 to +13 %, allocate -5 % (D) | ESP32-S3 (N16R8) | [Python speed](#python-speed) |
| Receive gaps, 500 kS/s down to 15.6 kS/s | 0 (M) | ESP32-S3 (N16R8) | [Receiving and transmitting](#receiving-and-transmitting) |
| DAC restarts, 500 kS/s transmit, 10 s sessions | 9 in 12 sessions (M); 3 in 4 standalone | ESP32-S3 (N16R8) | [Receiving and transmitting](#receiving-and-transmitting) |
| Ring restarts, 4 KiB read every 100 ms | 41 to 63 per 145 reads (M); 9 to 26 standalone | ESP32-S3 (N16R8) | [File reads with the ring on](#file-reads-with-the-ring-on) |
| Stack sizes | 32 KB Python stack, 2144 B worker (M) | ESP32-S31 CoreBoard | [MicroPython on the S31](#micropython-on-the-s31) |
| REPL, `zsdr.shell()`, flash guard | no figure: checked by the HIL suite (M) | ESP32-S31 CoreBoard | [MicroPython on the S31](#micropython-on-the-s31) |

## MicroPython on the S31

**Setup.** The ESP32-S31 CoreBoard. Built from `micropython.cmake` as on the S3 (`CONFIG_SOC_SERIES_ESP32S31` picks the parts); the console mux and the SSH REPL are in [Phase 4](../dev/network-services-repl.md#phase-4-the-micropython-repl-over-ssh). The summary:

- `micropython.llext`, a RISC-V relocatable object of 1.0 MB, file only, in the extension heap in PSRAM; the loader exports what it imports (0.9 KB of internal RAM).
- `micropython_placement` (`scripts/tcm_groups.py --mp-ext`) checks after the link that the extension holds no thread stack in PSRAM but the two that never touch the flash (the REPL thread's and the radio worker's), and that the libc arena holds the flash worker's stack.
- A console app on a USB profile of its own (0x4): `multiapp run micropython` is a reboot from every app, osmosdr included (its `BANK2` flag, TCM group 3, would force one as well: MicroPython's boot keeps the group as the dump engine's bank).
- The thread (`ext/mp/mp_repl_s31.c`) has priority 13 and its stack in PSRAM (32 KB, the extension's bss). Its flash accesses run on a worker with an internal stack, because `src/flashguard.c` refuses a flash operation from a PSRAM stack ([Phase 4](../dev/network-services-repl.md#phase-4-the-micropython-repl-over-ssh)). The port's stack check starts at that stack (`multiapp_mp_cstack_init()`).
- The port's `uart_core.c` has a hook (`CONFIG_MICROPY_STDIO_HOOK`, `ports/zephyr/stdio_hook.h`, in the fork); `mp_repl_s31.c` registers the REPL with `multiapp_console_register()` and sets the hook while an SSH session is the REPL's.
- The loader shell's log backend on UART0 is switched off when MicroPython takes a console that is on that UART (the UART variant).
- The loader owns the FAT volume, so MicroPython mounts no `/FLASH:` there; `zsdr.shell()` runs the loader's commands on the flash worker.
- The REPL, `zsdr.shell()`, the stack sizes (32 KB Python stack, 2144 B worker) and the flash guard are measured on the CoreBoard and covered by the HIL suite (`pytest/test_multiapp_s31.py`).

## MicroPython on the board

**Setup.** The ESP32-S3 board (N16R8) of [Radio in modules](multiapp-internals-modules-measurements.md#radio-in-modules), with `manifest_headless.py`, against a standalone `apps/micropython` built headless for this board. The XIAO is in [the display log](multiapp-internals-display-measurements.md#xiao-with-display). The Communicator builds this loader and has not run it; its runs are in [Communicator with display](multiapp-internals-display-measurements.md#communicator-with-display).

### Start and resets

- From the host's `multiapp run` the REPL answers within about 1.5 s. Its boot takes 84 ms for `phy` and `sdr` and 222 ms for the app (`multiapp info`).
- Three soft resets give the same heap each time, and files and `zsdr.shell()` keep working.
- A 4.69 MB buffer reaching within 11 KB of the top of PSRAM takes a pattern every 4 KiB and reads it back.
- `/FLASH:`: 128 KiB written, read back whole and from a seek, directories made and removed, files still there after soft resets, the apps' files still loading after that.
- Leaving: three times to `wpan` and back with `zsdr.shell("multiapp run wpan")`, and `machine.reset()`, all with reset reason 12 and no crash recorded.

### Image updates from the REPL

- `west dfu`, `west dfu --storage`, `west dfu --no-confirm` and `west dfu --esptool` all work from the REPL.
- A new image boots as a drive boot, so its check and confirm go through the shell. With an autostarted REPL the confirm goes through `zsdr.shell()`, which works (the Communicator).
- `--storage` hit "Cannot claim interface - LIBUSB_ERROR_BUSY" on its first try in 3 of 11 updates from the REPL and in 0 of 6 from a shell boot; the retry worked each time.
- Later three tries in one second all failed and left the board in DFU mode (`west dfu --dfu-board` recovers it).
- fwupd's DFU plugin logged a probe of the new device at that moment, so `west dfu` now waits 2 s between tries.

### Stack

- `mp_stack` peaks at 4880 of 16384 bytes at the REPL, against 4912 standalone.
- Deep recursion takes it to 15520, where Python's own stack check stops it, and the same applies standalone.

### Python speed

Python runs slower, because the interpreter runs from PSRAM and is built position independent. Three rounds of the same script, in milliseconds, each stable to 1 ms except one wrapped reading on the standalone image (a negative time, left out):

| | Loop | Calls | Float | List | String | Dict | Bytes | Allocate |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Standalone | 179 | 115 | 128 | 104 | 138 | 62 | 218 | 74 |
| As an app | 203 | 127 | 141 | 116 | 143 | 67 | 247 | 70 |
| Change (D) | +13 % | +10 % | +10 % | +12 % | +4 % | +8 % | +13 % | -5 % |

### Receiving and transmitting

- Receiving through `zsdr`: 0 gaps at every rate from 500 kS/s to 15.6 kS/s, and at 250 kS/s counting for 15 s, into a 4 MB PSRAM buffer, into a wrapping ring for 15 s, and with `rx_latest()` polled as a display does while Python allocates on the other CPU.
- Ring cycles per pair match standalone within 0.1 (12.63 counting, 13.12 to a buffer, 13.30 wrapping), and with the monitor they are lower (13.6, against 14.0).
- So the sink running from PSRAM has not cost anything yet; a display was still to come ([the display log](multiapp-internals-display-measurements.md#xiao-with-display)).
- Transmitting: 0 underruns at 500, 250 and 125 kS/s, generated or from a buffer.
- At 500 kS/s a 10 s session usually has one DAC restart, dropping about 550 samples: 9 restarts in 12 sessions over three runs here, 3 in 4 standalone. None at the lower rates.

### Over the air and GNU Radio

- From Python, against the WHY2025 badge's radio: the badge hears the S3's tone at -44 dB and the S3 hears the badge's at -50 to -52 dB, on this image and standalone alike.
- A flowgraph on the frozen GNU Radio shim (`soapy.source`, `head`, `null_sink`): 500000 samples, 0 gaps.
- Resets, leaving for another app and image updates with the ring or the transmitter on: all clean. A soft reset leaves the next capture at 0 gaps.

### File reads with the ring on

- File reads with the ring on return correct data. But the flash operation parks CPU 1, and a bank switch can come late (`RING_LATE`), which restarts the ring with about 3 ms lost.
- A 4 KiB read every 100 ms restarted it 41 to 63 times per 145 reads, against 9 to 26 standalone, losing about 1 % of the samples.
- That difference is not explained: reads are faster here (694 us against 908 us), and pinning `main` did not change it.
- A tight read loop breaks the ring on both images (750 to 1010 and 584 to 875 restarts in 15 s).
- Writing 2 MiB with the ring on took 12 s and read back correctly, with 285 restarts; not compared with standalone.
- Neither image is gapless while files are in use.

### The other apps on this image

On this image the other apps match the numbers above on this page and those of [Radio in modules](multiapp-internals-modules-measurements.md#radio-in-modules).

`wpan` against the C6:

- 799 of 799 received.
- 785 of 800 sent.
- 199 of 200 ACKs.
- 1586 of 1600 ACKs sent by the S3.
- The losses nearly all on channel 20, which is busy here.

The rest:

- `vrt_49_2` 779 kB/s.
- `osmosdr` with the same ring cycles and 0 gaps.
- `capture`, `rfprobe` and `link` as well.
- 28 app switches, all reset reason 12.

## See also

- [Measurements summary](multiapp-internals-measurements.md): all three logs in one table.
- [MicroPython and the memory budget](multiapp-internals-micropython.md): the design these runs check.
- [The MicroPython REPL over SSH](../dev/network-services-repl.md#phase-4-the-micropython-repl-over-ssh): the S31's REPL.

<!-- nav-start -->
Previous: [multiapp internals: radio in modules, measurements](multiapp-internals-modules-measurements.md) · Up: [multiapp internals: measurements](multiapp-internals-measurements.md) · Next: [multiapp internals: boards with a display, measurements](multiapp-internals-display-measurements.md)
<!-- nav-end -->
