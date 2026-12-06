# Testing: host tests

<!-- nav-start -->
Previous: [Testing: unit tests](testing-unit.md) · Up: [Testing](testing.md) · Next: [Testing: integration tests](testing-integration.md)
<!-- nav-end -->

This page lists the Python tools that have host tests (pytest) and what each covers. Read it when you change a host tool. It belongs to [Testing](testing.md).

## Host tests

### Covered tools

#### Build and CI tools

| Tool or test | Notes |
|---|---|
| multiapp's build steps: `mkfat.py` | its output read back by a FAT reader written from the spec |
| multiapp's build steps: `apptrail.py`, `appconfig.py`, `buildid.py`, `exports.py` | |
| the register page tools | |
| `twister-flash.py`, `coverage-summary.py` | |
| `test_place_lint.py` | the placement lint ([Flags and checks](code-placement.md#flags-and-checks)) |
| `test_place_macros.py` | runs the placement macros through the host preprocessor with stub headers |
| `test_vrt_49_2_c.py` | builds the C tests of the half duplex VITA 49.2 image's host tools (`tests/host/vrt_49_2/`: `test_unpack`, `test_tx`) under the sanitizers and runs them; the loopback scripts (a minute each) run with `VRT_49_2_LOOPBACK=1` |

#### MicroPython app

| Test | Subject | Checks |
|---|---|---|
| tools | `mkegg.py`, `eggs_index.py`, `check_capture.py` | the MicroPython app tools |
| `test_dusk.py` | its colours | `modules/dusk.py` holds what `tools/dusk.py` derives; its text pairs reach WCAG AA; the heat scale only gets lighter |
| `test_fsk.py` | its packet modem | the Python reference through a noisy channel, the C modem against it |
| `test_datalink.py` | its Data link egg | the unmodified export on the gnuradio stand-ins against a simulated peer, also 24 kHz off (the receiver follows it) and with a receive ring that loses input |
| `test_bursts.py` | its hand-written Bursts egg on a fake radio | the gapless source first, the triggered snapshots where the radio refuses or lacks it, the chooser between them |
| `test_pcap_egg.py` | its Pcap egg: the packet capture, the table and the app | [Pcap egg](#pcap-egg) |
| `test_scan_core.py` | its Scan egg: the spectrum of a snapshot in fixed point | [Scan egg](#scan-egg) |
| `test_scan_egg.py` | its Scan egg: the hop plans, the edges and the app | [Scan egg](#scan-egg) |

#### Pcap egg

`test_pcap_egg.py` tests the packet capture: `cmod/esdr_pcap_core.c` with apps/pcap's decoders,
built with the host compiler. It checks:

- the channel mode and decoders on synthetic Bluetooth LE and 802.15.4 streams fed in pieces of
  any size;
- a gap;
- 8-bit items;
- burst records;
- the detector's word-wise shift against samples scaled before;
- the table's dissector, filters, groups and sorts;
- the table's lines;
- the dissector in C against the Python one on every record cut short and on random bytes;
- the app on a fake radio whose capture is that C, with and without the engine:
  - the table;
  - the choosers;
  - an overrun;
  - Save's pcapng read back.

#### Scan egg

`test_scan_core.py` tests the spectrum of a snapshot in fixed point: `cmod/esdr_scan.c`, built with
the host compiler both ways. It checks:

- the int32 FFT against numpy;
- the S3's esp-dsp 16-bit kernel against numpy: its vector frame passes in C, its rounding bias
  taken off and each frame scaled up;
- the fold into the panorama.

`test_scan_egg.py` checks:

- the hop plans: every bin owned once, within the guard and the step;
- the edges' bisection;
- the app on a fake radio of each flavour (also a C6 that reports its PLL's lock, bisected, and
  one from before that report, on its table):
  - tones in their bins;
  - each spectrum from the second CPU's worker without a capture into the buffer it reads;
  - a refused or stuck hop;
  - a clipped hop;
  - a gain change;
  - tabs;
  - headless;
  - Save's rtl_power lines.

#### Library and app host tools

| Test | Subject | Checks |
|---|---|---|
| `test_ring_stage.py` | lib/esp_sdr's ring stage of the S3, on a buffer standing in for SRAM bank 2 | [Ring stage](#ring-stage) |
| `test_ble_pcap.py` | chancap's BLE pcap tool | the ubertooth_le golden packets, GFSK modulated with noise and a carrier offset at 2 and 4 samples a symbol |
| `test_esdr_pcap.py` | the pcap app's Wireshark extcap on a fake pyusb and badge | its interface, DLT and configuration output and options; a capture's vendor requests; the copy loop's resynchronisation and stop paths |
| | a stream from the image's pcapng writer and records, built with the host compiler | read back by a reader from the specification and, where it is installed, by tshark with the burst dissector (Lua) |
| `test_gr_pcap.py` | the pcap app's wideband host tool | [Wideband pcap tool](#wideband-pcap-tool) |

#### Ring stage

`test_ring_stage.py` checks:

- the sink's words in order;
- the stream index over holes and new runs;
- pairs averaged;
- a reader the sink laps;
- a lap after 2^31 samples without a hole;
- a stage started over;
- more holes than its log keeps.

#### Wideband pcap tool

`test_gr_pcap.py` runs the tool on a synthetic 20 MS/s recording. Its channels are cut with numpy
and, where GNU Radio is installed, by the tool's own flowgraph. It checks:

- Bluetooth LE and 802.15.4 packets on five channels each once;
- a data channel's packet through the access address a CONNECT_IND on another channel taught;
- no record of what a neighbouring channel decoded;
- one wideband record over a 12 MHz band;
- the cross-channel rules on records made by hand:
  - leaks;
  - duplicates;
  - a weak wide signal's pieces.

### Running

```
esp-sdr-zephyr/scripts/run-host-tests.sh              # all, then the coverage report
esp-sdr-zephyr/scripts/run-host-tests.sh -k mkfat     # some (pytest arguments)
```

- pytest runs under coverage.py, in under a minute (most of it the Data link simulation).
- The nix shell has both; elsewhere `tests/host/requirements.txt` pins them, with PyYAML,
  pyelftools and numpy.
- The tools are loaded by path (`tests/host/conftest.py`).
- `test_exports.py` compiles a small shared library with the host compiler and is skipped without
  one. So are the C parts of `test_fsk.py` and `test_datalink.py`
  (`apps/micropython/cmod/esdr_fsk.c`, through ctypes).
- `tests/host/coveragerc` sets what counts: the build and CI tools under `apps/multiapp/`,
  `apps/micropython/tools/`, `scripts/` and `doc/registers/`, files no test imports included.
- The bench tools under `apps/*/tools` and `tests/bench/*/tools` need boards and stay out.

The other pages of this set: [Testing: unit tests](testing-unit.md), [Testing: integration tests](testing-integration.md), [Testing: regression tests](testing-regression.md), [Testing: bench apps](testing-bench.md) and [Testing: smoke tests, CI and other tools](testing-ci.md).

<!-- nav-start -->
Previous: [Testing: unit tests](testing-unit.md) · Up: [Testing](testing.md) · Next: [Testing: integration tests](testing-integration.md)
<!-- nav-end -->
