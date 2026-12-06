# Boards: ESP32-C5 coordinator and badges

<!-- nav-start -->
Previous: [Bundled apps: Scan](apps-scan.md) · Up: [micropython reference](index.md) · Next: [Boards: VIEWE ESP32-S31](boards-s31.md)
<!-- nav-end -->

How the MicroPython app runs on the ESP32-C5 bench coordinator and on the WHY2025 and MCH2022 badges: radio, memory, building and updating each board. Read the part of your board; the general setup is in the [micropython](../../../apps/micropython/README.rst) README.

## ESP32-C5 bench coordinator

The same app builds for the Waveshare ESP32-C5-Zero (`waveshare_esp32c5_zero/esp32c5/hpcore`),
the bench's coordinator. It is the C5's normal image:

- MicroPython without a display on the USB-Serial-JTAG console;
- the radio for packet flowgraphs;
- the bench's RF switch from Python;
- the bundled apps that run headless (`CONFIG_APP_EGGS`: Data link).

```console
west build -d build/micropython-c5 -b waveshare_esp32c5_zero/esp32c5/hpcore esp-sdr-zephyr/apps/micropython
west flash -d build/micropython-c5 --esp-device /dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_<MAC>-if00
```

Simple boot, no MCUboot and no DFU (as for the C5's other apps). Every open of a
USB-Serial-JTAG port that changes DTR or RTS resets the chip: open it with both lines asserted
(pyserial: set `dtr` and `rts` before `open()`), as `mpremote` does not.

### C5 radio

The C5's `esdr` module is `cmod/esdr_c5.c`.

- Receive through the diagnostic-bus ring (`esp_sdr_diag.h`) at the gapless rates 2.5 MHz
  over a whole ratio, 250 to 15.625 kS/s in 10 steps
  ([Gapless receive](../../samples/rings.md)).
- Transmit through the CPU-paced TX DC path (`esp_sdr_paced.h`;
  [Paced streams](../../samples/paced.md)); half duplex.
- The packet receiver runs inside the ring's consumer, so the samples need no buffer in RAM:
  `rx_start(rate, fsk=state)` and `fsk_frames()`.
- A snapshot plays inside `tx_start()` with interrupts locked.
- The C5's level follows the samples only: the transmit gain steps 0 to 17 scale them, 1 dB a
  step.
- `rx_lsb()` picks the bus's 4-bit window (a signal above 8 << n of the ADC's 512 counts
  wraps).
- The ring's pads are GPIO 3 to 7 and the test points 23 to 25: GPIO 0 to 2 and 8 to 10 drive the
  RF switch.

### C5 memory

There is no PSRAM. About 89 KiB of Python heap are free at a fresh prompt:

| Part of the Python heap | Size |
| --- | --- |
| static | 20 KiB |
| the upper half of SRAM block 1 less an 8 KiB guard, which the dump engine owns only while it captures (this image never captures: no `rx_capture`, no automatic window) | 56 KiB |
| what the libc heap has left, less 4 KiB | what is left |

- A packet flowgraph's burst buffer (21 KiB, a 64-byte packet) is taken when `gnuradio` is
  first imported, while the heap is still in one piece.
- The Wi-Fi driver gets 40 KiB of kernel heap.

### Headless launcher

The launcher lists the apps and stays in the REPL; `launcher.run("datalink")` starts one,
Ctrl-C ends it. A Qt GUI flowgraph's controls are on the console ([Without a display](launcher.md#without-a-display)).

### The RF switch

`rfswitch` (`modules_c5/rfswitch.py`) drives the bench's two 8-port RF switch boards on
`machine.Pin`. Their common ports are joined, so the selected DUT port meets the selected load
port; load port 4 leads through 30 dB to the C5's own antenna. The DUT board is on GPIO 0, 1, 2, the load board on GPIO 8, 9, 10, bits A, B, C of
the port number minus one; port 1 of both is a 50 ohm load (idle).

```pycon
>>> import rfswitch
>>> rfswitch.select(dut="s31", load="ant")   # the S31 to the antenna
(4, 8)
>>> rfswitch.select(load="short")            # the load board to the short, the DUT stays
(4, 3)
>>> rfswitch.path()
(4, 3)
>>> rfswitch.select(dut="lora", load="coord")  # the C5 receives the LoRa board
(6, 4)
>>> rfswitch.idle()
(1, 1)
```

DUT ports: `50`, `s31` (4), `s3` (5), `lora` (6), `c6` (7), `c5` (8). Load ports: `50`, `open`
(2), `short` (3), `coord` (4), `ant` (8). Transmitters next to the bench reach the C5 past the
switches too: at its highest receive gain it overloads, a gain near 30 keeps the switched path
about 30 dB above the rest. At the board's first start `_boot.py` selects idle, or the path a
file `/FLASH:/rfswitch` holds ("4 8"); soft resets keep the pins as they are.

## WHY2025 badge

On the WHY2025 badge the app runs on its ESP32-P4 (`why2025_badge/esp32p4/hpcore`):

- the 720x720 display, the keyboard as on the Communicator, the SD card at `/SD:`, a 16 MiB
  Python heap in PSRAM;
- its radio is the badge's ESP32-C6 running [osmosdr serial](../../../apps/osmosdr/doc/serial.rst)
  over SDIO (`cmod/esdr_remote.c`);
- the REPL and DFU are on USB-C port J8 (CDC-ACM, OTG high speed); the CH340 shows the boot
  messages only.

A badge with its stock image gets the release images, with backups of both chips and the way
back, as [WHY2025 badge](../why2025.md) describes.

### Building the P4 image

```console
west build --sysbuild -b why2025_badge/esp32p4/hpcore esp-sdr-zephyr/apps/micropython
west flash --esp-device /dev/ttyUSB0      # once, through the CH340: MCUboot and the app
west dfu                                  # from then on, over J8
```

### Updating the C6

J8 reaches either the P4's USB or the C6's USB-Serial-JTAG (P4 GPIO2). `esdr.usb_to_c6(s)`
hands it to the C6 for `s` seconds and then takes it back, which is how the C6 is updated
without the CH340 (a `build` directory of `apps/osmosdr (serial variant)` for
`why2025_badge/esp32c6/hpcore`):

```
west dfu --c6 -d build-c6
```

`--c6-time` sets how long the C6 keeps the port (30 s). The P4 reopens its SDIO link to a C6
that restarted by itself.

The image carries the C6's `osmosdr-serial` image (`CONFIG_ESDR_C6_IMAGE`) and checks the C6's
flash by MD5 at every boot, writing it on a mismatch ([WHY2025 badge](../why2025.md)).
`esdr.c6_update(force=False)` does it again; `force=True` writes anyway. It needs the radio
link's UART: `OSError(EBUSY)` once the radio was used in this boot, so call it first or reset.
It resets the badge keyboard controller with the C6's enable: reboot afterwards to use the
keyboard. `CONFIG_ESDR_C6_UPDATE_AT_BOOT=n` leaves a C6 with an image of its own alone.

### Two CPUs

The badge's P4 runs both CPUs (SMP, pin-only):

- CPU 1: the Pcap engine's detector and decoders, the gapless channelizer and the Scan app's
  spectra;
- CPU 0: everything else; a thread nobody pins stays there.
- On CPU 0 the USB threads are preemptible, above MicroPython's (main, priority 10) and below the
  system work queue, which feeds the liveness watchdog. A cooperative USB thread held it off
  through a DFU download until the board reset.

The EV board's P4 stays on one CPU.

### Gapless stream

With the C6's gapless stream ([osmosdr serial](../../../apps/osmosdr/doc/serial.rst): the badge's C6
builds it by default), `esdr.gapless_start()` streams the whole 80 MHz gapless.

- With `half=True`: 40 MHz at 40 MS/s, every other sample, behind an analog filter
  ([Gapless receive](../../samples/rings.md) has what folds in).
- The C6 keeps the 10 us windows that stand out, as many as the budget it is given (2 MB/s by
  default) holds.
- Their samples go to the monitor (full scale 16384, as snapshots), so the spectrum and waterfall
  sinks show them; `soapy.source` at 80 and 40 MS/s takes this for displays.

### Channels and bursts

With `channels` the P4 also runs the fixed-point polyphase filterbank and burst detector of
`lib/esdr` (`esp_sdr/esdr_pfbq.h`) on its PIE SIMD in a thread of its own (`cmod/esdr_gl.c`,
some 80 to 130 cycles a sample with more on the air, its memory in PSRAM).
[Channelizer](../../modem/channelizer.md) describes the filterbank.

- `esdr.chan_power()`: per channel the power, floor, peak and share of time open.
- `esdr.chan_bursts()`: the bursts that ended, with frequency, start, length from the opening
  block to the last loud one, level.
- A hole in the stream longer than 0.5 ms ends a burst; the radio's budget can cut a long burst
  short or into pieces. The Bursts app shows them.
- `esdr.chan_spectrum()` makes spectrum rows of the bursts alone. A loud block of a channel in
  a burst is transformed over its 16 frames, the passband's 8 bins averaged over the burst and
  placed at the channel's frequency (peak hold over the row). The rest of the row reads the
  channels' floors with a little noise, so the time the radio kept nothing and the quiet
  channels look quiet.
- `soapy.source` runs the channelizer on channels of 1 MHz for displays (125 kHz bins), and the
  spectrum and waterfall sinks draw these rows (some 10 to 20 cycles a sample more).

## MCH2022 badge

On the MCH2022 badge (`mch2022/esp32/procpu`) the app runs on its ESP32:

- the 320x240 display;
- the buttons as an LVGL keypad: the joystick moves and changes, A and the joystick's press
  select, B goes back, HOME held 1.5 s goes to the launcher;
- the SD card at `/SD:`, a 3 MiB Python heap in PSRAM.

### Snapshot-only radio

The radio is the chip's own, which captures snapshots only (`cmod/esdr_local.c` behind the
interface `cmod/esdr_remote.c` has on the P4).

- The snapshot rates come as captured.
- The stream rates (`esdr.RATES`: every rate 16 MHz / m reaches exactly from 2 MS/s to
  125 kS/s, `cmod/esdr_rates.h`) are 16 MS/s snapshots decimated by the library, about 1 ms each
  with gaps between them (`esdr.rx_stats()`): good for displays, not for demodulators.
  [MCH2022 badge](../mch2022.md) has the rates measured over the badge's links.
- A display-only run captures a snapshot whenever the display has taken the last one.
- No transmit: the launcher hides the apps that need it.
- The Wi-Fi driver takes its heap from PSRAM and runs with a few buffers: the DRAM the image
  leaves is the libc heap, and the radio only listens.

### Console and flashing

The REPL is on the console UART, which the badge's RP2040 bridges to its first USB serial port;
flashing goes through it too (no MCUboot, no DFU).

```console
west build -b mch2022/esp32/procpu esp-sdr-zephyr/apps/micropython
west flash --esp-device /dev/serial/by-id/usb-Badge.team_MCH2022_badge_*-if00
```

### FPGA sinks

With a bitstream of the badge's FPGA (`gateware/`, see
[MCH2022 badge](../mch2022.md)) built in:

- the FPGA owns the display, and LVGL's drawing passes through it;
- the first waterfall and frequency sinks of an app hand their plot areas to it
  (`modules/gnuradio/_fpga.py`, the `fpga` module of `cmod/esdr_fpga.c`): it computes the
  spectrum of every monitored sample and draws a line per redraw; the sinks keep only their
  label rows;
- other sinks, and an image without a bitstream, draw in software.

```console
west build -b mch2022/esp32/procpu esp-sdr-zephyr/apps/micropython -- \
  -DCONFIG_ESDR_FPGA_IMAGE=\"<gateware build>/top/top.bin\"
```

`tools/bench/egg_fpga.py` runs an app with the gateware's counters.

<!-- nav-start -->
Previous: [Bundled apps: Scan](apps-scan.md) · Up: [micropython reference](index.md) · Next: [Boards: VIEWE ESP32-S31](boards-s31.md)
<!-- nav-end -->
