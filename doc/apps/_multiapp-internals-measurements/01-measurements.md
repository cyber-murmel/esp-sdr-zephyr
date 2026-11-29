## Measurements

### Radio in modules

On an ESP32-S3 board (N16R8) behind a USB hub, which limits bulk transfers to about 890 kB/s, on
the production image. The right column is the same app built standalone with the Wi-Fi driver, on
the same bench. The XIAO has built this loader, not run it (its runs:
[XIAO with display](#xiao-with-display),
[Radio in the loader, older design](#radio-in-the-loader-older-design)).

| Test | Modules | Standalone with driver |
| --- | --- | --- |
| `vrt_49_2` over NCM (bytes on the host's interface) | 780, 796, 788 kB/s | 788 kB/s |
| `wpan` C6 to S3, 800 frames on channels 11, 15, 20, 25 | 799, 798, 799 | 799 |
| `wpan` S3 to C6, 800 frames | 794, 799, 800 | 799 |
| `wpan` S3 sends, ACK requested, 200 frames | 197, 196, 197 | 196 |
| `wpan` C6 sends, S3 ACKs, 1600 frames on channels 15, 20 | 1599, 1599 | not on this script |
| `link` QAM decode, qpsk to 4096qam | 10567 to 14657 us | 10414 to 14279 us |
| `link` QAM build, qpsk to 4096qam | 5661 to 9361 us | 5423 to 8883 us |

- The plain frames lost were on channels 20 and 25, which are busy here.
- With or without modules, a batch of 50 frames asking for an ACK usually misses one, as a missing
  ACK or a transmit error (-5). That has not been looked into.

#### osmosdr

`esdr_usb`, each test from a fresh boot:

- `test-in` 893 kB/s.
- Receive at 250 kS/s 8 bit and 125 kS/s 16 bit with 0 gaps and 0 overflows.
- 1.26 M samples transmitted with none dropped.
- 250 kS/s 16 bit overflows as it does with the driver: it exceeds this link.
- Ring 10.7 to 11.3 cycles per pair, and 11.3 to 12.3 at 32x, varying from run to run with or
  without modules.

#### capture and rfprobe

- `capture`'s survey: 0 failed.
- `rfprobe`: tune, gain, tone and receive work.
- `probe temp` returns -ENOTSUP, because the loader has no temperature sensor driver.

#### wifitest

The Wi-Fi module on its own PHY, on a WPA2 access point on channel 6 at -44 dBm:

- It joins and gets IPv4 by DHCP and IPv6 by router advertisement.
- The board's pings to the gateway: 100 of 100, the replies sampled taking 4 to 11 ms.
- A host's pings to the board: 160 of 160, at 56 and 1000 bytes, up to about 240 ms round trip (not
  looked into; Wi-Fi power save is a likely cause).
- Leaving and rejoining works, and so does a reboot with the link up (reset reason 12).
- 10 scans in a row found 13 to 16 access points.
- Updating the image and the volume with the link up and pings running: both confirmed, reset
  reason 12, 119 of 120 pings answered over about the first 6 s of each.
- `sample.esp_sdr.multiapp.wifi.hil` passes; it scans, since joining needs credentials.

After an abrupt reset the access point still has the board associated:

- The first join fails with status 1 in 1.2 s, and the next one works (4 of 4).
- After `wifi disconnect` the first join works (3 of 3).
- An app should try again. Not compared with a standalone image.

#### App switches and boot time

- 56 app switches on the image with Wi-Fi scanning, 28 more on the final one, each into the
  requested app, all with reset reason 12 (a software reset).
- DFU with the ring running.
- The liveness watchdog fires with its feeder suspended, and the next boot falls back to the drive.
- A drive boot loads no module and starts no radio thread.
- From the kernel's start to the app's `main()`, with its modules loaded and the PHY calibrated:
  177 ms (`capture`) to 238 ms (`link`), 386 ms for `wifitest`.
- `link bench`'s float loop and power sum are 1.4 and 1.9 times slower than standalone. This is the
  shell on CPU 0 ([Radio in the loader, older design](#radio-in-the-loader-older-design)).

### MicroPython on the S31

Built from `micropython.cmake` as on the S3 (`CONFIG_SOC_SERIES_ESP32S31` picks the parts); the console mux and the SSH REPL are in
[Phase 4](../../dev/network-services-repl.md#phase-4-the-micropython-repl-over-ssh). The summary:

- `micropython.llext`, a RISC-V relocatable object of 1.0 MB, file only, in the extension heap in PSRAM; the loader exports what it imports
  (0.9 KB of internal RAM), and `micropython_placement` (`scripts/tcm_groups.py --mp-ext`) checks after the link that it holds no thread
  stack in PSRAM but the two that never touch the flash (the REPL thread's and the radio worker's), and that the libc arena holds the flash
  worker's stack.
- A console app on a USB profile of its own (0x4): `multiapp run micropython` is a reboot from every app, osmosdr included (its
  `BANK2` flag, TCM group 3, would force one as well: MicroPython's boot keeps the group as the dump engine's bank).
- The thread (`ext/mp/mp_repl_s31.c`) has priority 13 and its stack in PSRAM (32 KB, the extension's bss; its flash accesses run on a worker with an internal stack, `src/flashguard.c` refuses a flash operation from a PSRAM stack: [Phase 4](../../dev/network-services-repl.md#phase-4-the-micropython-repl-over-ssh)). The port's stack check starts at that stack (`multiapp_mp_cstack_init()`).
- The port's `uart_core.c` has a hook (`CONFIG_MICROPY_STDIO_HOOK`, `ports/zephyr/stdio_hook.h`, in the fork); `mp_repl_s31.c` registers
  the REPL with `multiapp_console_register()` and sets the hook while an SSH session is the REPL's.
- The loader shell's log backend on UART0 is switched off when MicroPython takes a console that is on that UART (the UART variant).
- The loader owns the FAT volume, so MicroPython mounts no `/FLASH:` there; `esdr.shell()` runs the loader's commands on the flash worker.
  The REPL, `esdr.shell()`, the stack sizes (32 KB Python stack, 2144 B worker) and the flash guard are measured on the CoreBoard and
  covered by the HIL suite (`pytest/test_multiapp_s31.py`).

### MicroPython on the board

On the same board, with `manifest_headless.py`, against a standalone `apps/micropython` built
headless for this board. The XIAO is in [XIAO with display](#xiao-with-display). The
Communicator builds this loader and has not run it; its runs are in
[Communicator with display](#communicator-with-display).

#### Start and resets

- From the host's `multiapp run` the REPL answers within about 1.5 s. Its boot takes 84 ms for
  `phy` and `sdr` and 222 ms for the app (`multiapp info`).
- Three soft resets give the same heap each time, and files and `esdr.shell()` keep working.
- A 4.69 MB buffer reaching within 11 KB of the top of PSRAM takes a pattern every 4 KiB and reads
  it back.
- `/FLASH:`: 128 KiB written, read back whole and from a seek, directories made and removed, files
  still there after soft resets, the apps' files still loading after that.
- Leaving: three times to `wpan` and back with `esdr.shell("multiapp run wpan")`, and
  `machine.reset()`, all with reset reason 12 and no crash recorded.

#### Image updates from the REPL

- `west dfu`, `west dfu --storage`, `west dfu --no-confirm` and `west dfu --esptool` all work from
  the REPL.
- A new image boots as a drive boot, so its check and confirm go through the shell. With an
  autostarted REPL the confirm goes through `esdr.shell()`, which works (the Communicator).
- `--storage` hit "Cannot claim interface - LIBUSB_ERROR_BUSY" on its first try in 3 of 11 updates
  from the REPL and in 0 of 6 from a shell boot; the retry worked each time.
- Later three tries in one second all failed and left the board in DFU mode (`west dfu
  --dfu-board` recovers it).
- fwupd's DFU plugin logged a probe of the new device at that moment, so `west dfu` now waits 2 s
  between tries.

#### Stack

- `mp_stack` peaks at 4880 of 16384 bytes at the REPL, against 4912 standalone.
- Deep recursion takes it to 15520, where Python's own stack check stops it, and the same applies
  standalone.

#### Python speed

Python runs slower, because the interpreter runs from PSRAM and is built position independent.
Three rounds of the same script, in milliseconds, each stable to 1 ms except one wrapped reading on
the standalone image (a negative time, left out):

| | Loop | Calls | Float | List | String | Dict | Bytes | Allocate |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Standalone | 179 | 115 | 128 | 104 | 138 | 62 | 218 | 74 |
| As an app | 203 | 127 | 141 | 116 | 143 | 67 | 247 | 70 |
| Change | +13 % | +10 % | +10 % | +12 % | +4 % | +8 % | +13 % | -5 % |

#### Receiving and transmitting

- Receiving through `esdr`: 0 gaps at every rate from 500 kS/s to 15.6 kS/s, and at 250 kS/s
  counting for 15 s, into a 4 MB PSRAM buffer, into a wrapping ring for 15 s, and with
  `rx_latest()` polled as a display does while Python allocates on the other CPU.
- Ring cycles per pair match standalone within 0.1 (12.63 counting, 13.12 to a buffer, 13.30
  wrapping), and with the monitor they are lower (13.6, against 14.0).
- So the sink running from PSRAM has not cost anything yet; a display was still to come
  ([XIAO with display](#xiao-with-display)).
- Transmitting: 0 underruns at 500, 250 and 125 kS/s, generated or from a buffer.
- At 500 kS/s a 10 s session usually has one DAC restart, dropping about 550 samples: 9 restarts in
  12 sessions over three runs here, 3 in 4 standalone. None at the lower rates.

#### Over the air and GNU Radio

- From Python, against the WHY2025 badge's radio: the badge hears the S3's tone at -44 dB and the
  S3 hears the badge's at -50 to -52 dB, on this image and standalone alike.
- A flowgraph on the frozen GNU Radio shim (`soapy.source`, `head`, `null_sink`): 500000 samples,
  0 gaps.
- Resets, leaving for another app and image updates with the ring or the transmitter on: all
  clean. A soft reset leaves the next capture at 0 gaps.

#### File reads with the ring on

- File reads with the ring on return correct data. But the flash operation parks CPU 1, and a bank
  switch can come late (`RING_LATE`), which restarts the ring with about 3 ms lost.
- A 4 KiB read every 100 ms restarted it 41 to 63 times per 145 reads, against 9 to 26 standalone,
  losing about 1 % of the samples.
- That difference is not explained: reads are faster here (694 us against 908 us), and pinning
  `main` did not change it.
- A tight read loop breaks the ring on both images (750 to 1010 and 584 to 875 restarts in 15 s).
- Writing 2 MiB with the ring on took 12 s and read back correctly, with 285 restarts; not compared
  with standalone.
- Neither image is gapless while files are in use.

#### The other apps

On this image the other apps match the numbers above.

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
