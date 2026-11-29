# Bundled apps: Scan

<!-- nav-start -->
Previous: [Bundled apps: Data link and Pcap](apps-datalink-pcap.md) · Up: [micropython reference](index.md) · Next: [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md)
<!-- nav-end -->

Part of the reference of [micropython](../../../apps/micropython/README.rst); the other pages are [Launcher and apps](launcher.md), [GRC blocks and packet flowgraphs](grc-blocks.md), [The esdr module and bench scripts](esdr-module.md), [Bundled apps: Data link and Pcap](apps-datalink-pcap.md), [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md), [Boards: VIEWE ESP32-S31](boards-s31.md).

## Scan

`eggs/scan` is a survey of everything the board's radio tunes, as a panorama. It is not a GRC
export: a sweep retunes in a loop.

### Hops and spectra

- The radio hops its LO over the whole range its PLL locks in, an 80 MS/s snapshot of 8192 samples
  at each LO.
- `esdr.scan_hop()` (`cmod/esdr_scan.c`) makes its spectrum: 32 frames of 256 points, each
  frame's own center (the LO's DC) taken out, Blackman-Harris, a fixed-point FFT, so 312.5 kHz
  bins (16 to 5 MHz), and folds the hop's bins into the panorama.
- With two CPUs the spectrum is made on the second (`esdr.scan_start()`) while the first tunes
  the next hop (on the S3 and the S31 the capture runs on the second CPU, ahead of it).

| Chip | FFT |
| --- | --- |
| ESP32-S3 | esp-dsp's 16-bit kernel on the vector unit (`cmod/esdr_scan_pie.c`), each frame scaled up by a power of two to fill 16 bits and the kernel's rounding bias taken off. The frame's range and window run there too (`cmod/esdr_scan_vec.S`; its center is then the middle of its range, which differs from the mean in the bins within 3 of DC only) |
| ESP32-P4, ESP32-S31 | an int32 FFT in C |

### Hop plan

`scan_view.py` (pure Python, tested on the host) plans the hops:

- LOs on a 5 MHz grid.
- Each panorama bin comes from the nearest LO, but within a guard around it (its DC, its 1/f
  skirt, the window's main lobe; 2.8 to 3.75 MHz) from the neighbour on its side, never farther
  than the step between LOs.
- The step: 15 MHz on the S3 (its `channel_bw(2)` filter is within 1 dB to 15.6 MHz, 3 dB at
  20), 20 on the S31 and the C6.
- Two plans whose LOs differ take turns, so what moves with the LO (DC residue, images, LO
  spurs) lands at other frequencies on the next sweep.
- The outer flanks beyond the end LOs come from one hop, shaded.

### Range

The range is where `tune()` refuses an LO out of lock, bisected at start on the grid, an LO
refused twice counting as refused, each edge a grid step in. The title says which way the range
was found. [Tuning](../../radio/tuning.md) explains the lock and the VCO window.

- The S3 and the S31 refuse by themselves; the S31 refuses one in a hundred at random.
- The C6 behind the P4 tunes as asked and reports where its PLL's VCO ended
  (`ESDR_STATUS_LO_*` in `struct esdr_state`), and the P4's `tune()` then puts it back and
  raises.
- A C6 image from before that report (`radio_state()["locked"]` is None) takes a table
  instead: 1795 to 2845 MHz, a measured chip's range pulled in.

### Display

- The panorama shows the average power (orange), the strongest 3.2 us frame held (purple) and
  the floor (gray: the quietest readings, rising 1 dB a sweep at most, so bursts and what
  follows the LO stay out), in dB of a full-scale tone in a bin, at levels from the floor and
  the held peaks.
- The bar under it is the marker, a column of the plot a step of the knob. In a zoomed span a
  step past either end pans the view a quarter span that way, the view otherwise staying put.
- The marker's label: the frequency and the three levels there (`x40` at a crystal harmonic,
  the board's own known lines named).
- Below, the history: a row a second at most, the strongest of its sweeps.

### Controls

- Gain: fixed, since the AGC would move each hop's level; a change starts the holds anew.
- Span: the whole range, 100 or 25 MHz around the marker; the sweep always covers the whole
  range.
- Peak, Reset, Pause.
- Save, with an SD card: the history as rtl_power CSV (`/SD:/scan/scan-NNN.csv`, uptime as
  1970 dates, no RTC) and the panorama per bin (`scan-NNN-sum.csv`, the settings in its first
  line).

### Errors and availability

- A hop that clips (more than 16 samples at full scale) goes to the history only.
- A hop the radio refuses twice, or that does not finish in time, is marked over the plot.
- On the Communicator's short panel the panorama, the history and the controls have a tab each;
  without a display a summary line every 10 s.
- Not on the C5 (no snapshots) nor the ESP32 (no lock flag, its fixed gain unverified): the
  launcher hides it there (`esdr.scan_hop`).

### Scan measurements

Measured 2026-11-10, gain 48, in the office:

| Board | Range | Sweep | With the display | Notes |
| --- | --- | --- | --- | --- |
| XIAO ESP32S3 | 1840 to 2780 MHz of LO (panorama 1822 to 2797 MHz), 64 hops a plan | 0.54 s | 0.65 s | a hop: tune 4.1 ms, the snapshot 1.5 ms, the spectrum 2.1 ms on the second CPU meanwhile; inline 0.66 s; with the int32 FFT 9 ms a hop, 1.2 and 1.37 s a sweep |
| VIEWE ESP32-S31 | 2205 to 2870 MHz | 0.74 s | 0.79 s | 0.90 and about 1 s before: its 5.6 ms spectrum on the second CPU, and `rx_wait()` looking every 1 ms instead of 10 |
| WHY2025 badge | 1800 to 2890 MHz, bisected since its C6 reports the lock, 56 hops | 1.41 s | 2.27 s | 1.52 and 2.43 s before: its 7 ms spectrum, 4.9 on the second CPU, mostly within its 17 ms capture already. On the table: 1795 to 2845 MHz, 54 hops, 1.5 s |

[Tuning](../../radio/tuning.md) has the retune cost behind these hop times and how
`tune()` came to keep the kHz offset with a single retune.

### Scan tests

`tests/host/test_scan_core.py` holds `esdr_scan.c` (built with the host compiler, both FFTs:
the S3's kernel and frame passes in C, which matched the XIAO's bit for bit) to numpy.
`tests/host/test_scan_egg.py` tests:

- the plans (every bin owned once a plan, within the guard and the step);
- the bisection;
- the app on a fake radio of each flavour: the S3's float arguments, the link's ints and keyword
  `offset`, refusals before or after the LO moves, a C6 that reports its lock and one from
  before, each spectrum from the worker and no capture into the buffer it reads, a stuck
  capture, a clipped hop, a gain change, tabs, headless, Save's lines.

<!-- nav-start -->
Previous: [Bundled apps: Data link and Pcap](apps-datalink-pcap.md) · Up: [micropython reference](index.md) · Next: [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md)
<!-- nav-end -->
