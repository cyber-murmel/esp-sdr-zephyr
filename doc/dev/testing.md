# Testing

<!-- nav-start -->
Previous: [Code placement](code-placement.md) · Up: [Reference](index.md) · Next: [ZigBit reference](zigbit.md)
<!-- nav-end -->

Every pass/fail test of the firmware is a twister test. All but the S3 variant of
`esp_sdr_rx_api` and `esp_sdr_chancap_api` also run end to end under twister; those two are
deployed by hand ([ESP32-S3](#esp32-s3)). The Python tools have host tests of their own (pytest).

This page goes from the tests that need no board to those that need two, then to CI and the
measuring tools that are not gates. [Code placement](code-placement.md) describes the placement
tools that the lints and the build report check.

## Test tiers

| Tier | Where | Runs on | Scope |
| --- | --- | --- | --- |
| [Unit](#unit-tests) | `tests/unit/` | host (`native_sim/native/64`), no board | portable code as ztest suites |
| [Host](#host-tests) | `tests/host/` | host (CPython), no board | the Python tools that run in builds and CI, and the host tools of the apps |
| [Integration](#integration-tests) | `tests/integration/` | one real board | ztest on the radio itself |
| [Regression](#regression-tests) | `tests/regression/` | two real boards, or one board and the PC | pytest through twister's harness |
| [Smoke](#smoke-tests) | `apps/*/sample.yaml` | build, and one board | every app builds; boot checks on the board |

The MCH2022 badge's FPGA gateware has simulations of its own, run with pytest in `gateware/`
([MCH2022 badge](../apps/mch2022.md#building-and-loading)).

## Unit tests

### Suites

Each table lists the ztest suites of one area and what they check.

#### Radio, DSP and sample paths

| Suite | Covers |
|---|---|
| `iq_pack` | the `stream` app's I/Q packing |
| `diag_dsp` | the diagnostic-bus ring's box16 and CIC decimator, bit-exact against naive references |
| `dsp` | the shared signal processing helpers of `esp_sdr_dsp.h`: windows, sinc, the Kaiser window's I0 and beta, the FFT against a direct DFT, whole-cycle tones |
| `lte` | the LTE crystal calibration's estimator and temperature model (below) |
| `chancap_dsp` | the channelized burst capture's filter bank, decimator bank and detector, against a direct floating point model: tones per channel, rejection, the decimator, the detector |
| `gapless_sort` | the C6 gapless receiver's width sorting on synthetic 80 MS/s dump words: Wi-Fi-wide noise wide; Bluetooth LE, 802.15.4 and two tones at any spacing narrow; the DC taken out; the mean frequency |
| `arb_pred` | the radio arbiter's wake predictor on synthetic Wi-Fi enable times: the period as a median (robust to an odd long awake phase), the phase, MAX modem and ESP-NOW patterns, a change of power save, staleness |
| `esdr_seg` | the gapless block's segment codec against a model of the format, also under ASan |

`lte` checks:

- cells decoded from synthetic synchronization signals in noise;
- offsets, and the reference signals' fine offset to a few Hz;
- a 1 ms window, and a search window shorter than the capture;
- noise rejected;
- the ppb arithmetic;
- the points and fit of `esp_sdr_cal.h`.

#### IEEE 802.15.4

| Suite | Covers |
|---|---|
| `ieee154_phy` | the 802.15.4 PHY |
| `ieee154_dsp` | the driver's signal processing |

With `IEEE154_TABLES` set, both also print their sweep tables ([Sweep tables](#sweep-tables)).

#### Link codecs and modems

`tests/unit/link` holds the link's codecs and modems:

| Suite | Covers |
|---|---|
| `link_rs` | RS(255,223) |
| `link_bch` | BCH |
| `link_hamming` | Hamming(128,120) |
| `link_qam`, `link_ofdm` | the QAM and OFDM modems: frames through a simulated channel, decoded as the host simulators in `apps/link/tools` do |

#### P4 channelizer and pcap

| Suite | Covers |
|---|---|
| `esdr_pfb` | the P4's channelizer and burst detector of the gapless stream: the tests' float reference bank against numpy; M = 20 too (numpy reference regenerated with it) |
| `esdr_pfbq` | the fixed-point bank and its PIE kernels against that reference; M = 20 too |
| `esdr_link_host` | the P4 apps' host side of the serial transport to the C6: requests, replies and the splitter of the radio's stream |
| `pcapng` | the pcap app's pcapng writer and records, byte for byte: blocks, the records, the comment |
| `pcap_ble` | its Bluetooth LE decoder: the ubertooth_le golden packets GFSK modulated at 2 and 4 samples a symbol, LE 1M and 2M, offsets, bad CRCs, CONNECT_IND, an SNR sweep |
| `pcap_wpan` | its 802.15.4 decoder and the PHY's receiver instances: frames through the fixed-point bank, from one bin and from two neighbours combined; the combination's signs; bad FCS; the channel mode's 2 MS/s from the C6's boxcar at three chip offsets |
| `pcap_generic` | its generic burst analysis on synthetic bursts; its sample cap |
| `pcap_chain` | the survey path end to end: Bluetooth LE packets GFSK modulated at 80 MS/s at six bins, through the bank, decoded from their bin; nothing from the mirror bin |

#### osmosdr and Ubertooth

| Suite | Covers |
|---|---|
| `esdr_dev` | the osmosdr protocol's request checks, GET_INFO reply and block header check |
| `ubertooth_core` | the Ubertooth app's USB requests, clock and queue |
| `ubertooth_tx` | its GFSK modulator and packet builders |
| `ubertooth_specan` | its spectrum analyser |
| `ubertooth_le` | its BLE packet finder and connection follower, against golden vectors of `tools/le_ref.py` |
| `ubertooth_demod` | its GFSK demodulator, BR symbol blocks, RSSI conventions and hop sequences (below) |

`ubertooth_demod` checks:

- LE and BR bursts from a generator of its own: clean, near full scale, 60 kHz off in noise;
- the squelch keeping noise out and the preamble in;
- the time stamps over a gap;
- the noise floor after a loud start and across a gap;
- the modes' floor measurement (a low percentile) on plain noise and under Wi-Fi bursts 91 % of
  the time;
- the clip guard's gain steps;
- blocks, idle fill and the status flags;
- the sweep and AFH channel orders;
- the production demodulator against the frozen reference `gfsk_ref`, symbol for symbol with
  level, floor and horizon, on 8 bit LE and BR streams, under Wi-Fi bursts and at the extremes,
  pushed in pieces of 1, 256, 3000 and random sizes, with gaps and squelch changes.

#### Zigbee

The Zigbee stack of `lib/zigbee` has five suites:

- `zigbee_crypto` and `zigbee_frame`, both against independent implementations;
- `zigbee_znp`;
- `zigbee_mac`;
- `zigbee_stack`.

### Running

```
esp-sdr-zephyr/scripts/run-unit-tests.sh
esp-sdr-zephyr/scripts/run-unit-tests.sh -s unit.esp_sdr.link    # one test
```

- The script runs twister on `native_sim/native/64` with `NSI_OPT=-O2`.
- Plain `native_sim` is 32-bit, and this nix shell has no 32-bit glibc.
- Without an optimization level, glibc's `_FORTIFY_SOURCE` check warns inside native_sim's own
  runtime code, and `-Werror` makes that fatal.
- `tests/unit/link` builds the link's sources with `-U__ZEPHYR__`, so their host branch is
  compiled instead of the ESP-IDF one.
- The suites draw their random input from `tests/common/include/test_rng.h` (xorshift64 and
  normal deviates), seeded before each case.

### UBSan

```
UBSAN=1 esp-sdr-zephyr/scripts/run-unit-tests.sh
```

- A second pass over every suite with `CONFIG_UBSAN=y` and `-fno-sanitize-recover=undefined`, so
  the first finding aborts the test and fails it. One switch, no per-suite scenarios.
- It writes to `twister-out-ubsan`. CI runs it after the unit tests; pre-commit runs only the
  normal pass, to keep its run time.
- Findings print `file:line: runtime error: ...` in the test's `handler_stderr.log`.

### Coverage

```
NIX_HARDENING_ENABLE= esp-sdr-zephyr/scripts/run-unit-tests.sh \
  --coverage --coverage-basedir . --coverage-formats html
esp-sdr-zephyr/scripts/coverage-summary.py esp-sdr-zephyr/twister-out/coverage_summary.json
```

#### Build

- Coverage builds without optimization.
- The nix shell's compiler wrapper defines `_FORTIFY_SOURCE` regardless, and glibc's warning about
  that is fatal under `-Werror`.
- The empty `NIX_HARDENING_ENABLE` turns the wrapper's hardening off for the run. Ubuntu's gcc, as
  in CI, defines it only when optimizing.

#### Output

- Twister builds the suites with `CONFIG_COVERAGE`, runs them and has gcovr merge the results. The
  script runs twister from the repository root.
- `twister-out/coverage/index.html` shows coverage per file and line.
- `twister-out/coverage_summary.json` feeds `scripts/coverage-summary.py`, which prints the
  Markdown table CI puts on the job's summary page.
- The test sources themselves (`tests/`) are left out.
- Coverage counts only the files some unit test compiles. The script lists the C sources under
  `lib/` and `apps/` that none does: the radio drivers and the app glue, which only the
  integration and regression tests reach on the boards.

### Sweep tables

#### Cases

`ieee154_phy` and `ieee154_dsp` each hold one more test case, skipped unless the environment
variable `IEEE154_TABLES` is set (to anything):

| Case | Table |
|---|---|
| `test_per_table` (`ieee154_phy`) | the PHY's packet error rate over SNR and carrier offset |
| `test_decimator_table` (`ieee154_dsp`) | the decoded fraction of the driver's chain through each decimator over SNR |
| `test_cfo_estimator_accuracy` | with the variable set, also prints its carrier offset estimates |

These are the tables [IEEE 802.15.4](../modem/ieee802154.md#simulated-error-rate) quotes, and
what tuning the PHY or a decimator needs.

#### Running the tables

```
esp-sdr-zephyr/scripts/unit-tables.sh          # both
esp-sdr-zephyr/scripts/unit-tables.sh phy      # the PHY error rate table
esp-sdr-zephyr/scripts/unit-tables.sh dsp      # the decimator table
```

- The script runs the two tests with `IEEE154_TABLES=1` and prints their logs.
- On an idle machine each table takes between half a minute and a minute, plus the build.
  Concurrent builds can triple that, hence the generous twister timeouts of these ids (300 s and
  900 s).
- The table cases also assert what the documentation claims, after printing the whole table, so a
  regression fails the run and still shows the numbers:
  - `phy`: no frame lost from 6 dB SNR up, none twice, none with wrong content;
  - `dsp`: each decimator column reads 1.000 from 2 dB above the SNR where it first does.
- Without the variable the cases are skipped, and the unit tests stay at a few seconds.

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

#### MicroPython app

| Test | Subject | Checks |
|---|---|---|
| tools | `mkegg.py`, `eggs_index.py`, `check_capture.py` | the MicroPython app tools |
| `test_dusk.py` | its colours | `modules/dusk.py` holds what `tools/dusk.py` derives; its text pairs reach WCAG AA; the heat scale only gets lighter |
| `test_fsk.py` | its packet modem | the Python reference through a noisy channel, the C modem against it |
| `test_datalink.py` | its Data link egg | the unmodified export on the gnuradio stand-ins against a simulated peer, also 24 kHz off (the receiver follows it) and with a receive ring that loses input |
| `test_bursts.py` | its hand-written Bursts egg on a fake radio | the gapless source first, the triggered snapshots where the radio refuses or lacks it, the chooser between them |
| `test_pcap_egg.py` | its Pcap egg: the packet capture, the table and the app | [Pcap egg](#pcap-egg) |
| `test_scan_core.py` | its Scan egg: the spectrum of a burst in fixed point | [Scan egg](#scan-egg) |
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

`test_scan_core.py` tests the spectrum of a burst in fixed point: `cmod/esdr_scan.c`, built with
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
| | a stream from the firmware's pcapng writer and records, built with the host compiler | read back by a reader from the specification and, where it is installed, by tshark with the burst dissector (Lua) |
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
- The bench tools under `apps/*/tools` need boards and stay out.

## Integration tests

### Suites

| Suite | Boards | Checks | On the air |
|---|---|---|---|
| `esp_sdr_rx_api` | S3, C6, C5, S31 | the receive API's contract: error codes, bounds, one real capture per supported rate | none: needs no antenna, peer or host tool, never transmits |
| `esp_sdr_diag16_api` | S31 | the gapless ring: rates, sampling phase, stops, a sink too slow for the DMA; at 80 MS/s (4+4 bit) the start-up test of the synchroniser edge, the run against a burst of the dump engine at its start and beside it, a refused start (no clean edge) and what it reports, the edge across a transmit run without RF (half duplex), a slab a consumer holds, the other core busy; the retries of the suite are counted and capped (a board with no clean edge for a while fails there) | none, as above |
| `esp_sdr_dumpring_api` | S31 | the ring through the dump engine alone, below | none, as above |
| `esp_sdr_diag_api` | C5 | the gapless diagnostic-bus ring: argument contract, a 10 s run's byte rate and integrity, every step of the decimation ladder, stop and restart | none, as above |
| `esp_sdr_replay_api` | C5, S31 | the DAC-engine replay, below | plays all-zero words, so only the LO leaks out: keep the board on its coax link |
| `esp_sdr_tx_paced_api` | S31 | the CPU-paced transmit, below | transmits a tone at an eighth of full scale |
| `esp_sdr_chancap_api` | S3 | the channelized burst capture, below | receives whatever is on the air |
| `display_transpose` | WHY2025 badge | the turned panel, below | |
| `esdr_fpga` | MCH2022 badge | the FPGA with a bitstream from `gateware/`: loaded at boot, the SPI link, the panel behind it, the DSP chain on a tone | |

`display_transpose` checks:

- every write transposed into the framebuffer, read back pixel for pixel over sizes and positions
  (blocks 32 n + 1 rows high among them);
- both by the PPA (`integration.display.transpose`) and by the CPU (`.cpu`);
- blocks of earlier frames kept through the double buffering;
- a full screen's time in LVGL's bands: 9.3 against 26 ms.

### Ids

Each test has one id per board:

| Id | Board and variant |
|---|---|
| `integration.esp_sdr.rx_api.c6`, `.c5`, `.s3`, `.s31` | one per chip |
| `integration.esp_sdr.diag_api.c5` | the C5's 4-bit ring |
| `integration.esp_sdr.diag16_api.s31`, `.s31.zerocopy`, `.s31.hdx`, `.s31.smp`, `.s31.hdx.smp` | the S31's 16-lane ring: the capture bank layout, with slabs handed to a consumer, the half duplex layout, and both cores in the capture bank and the half duplex layout |
| `integration.esp_sdr.dumpring_api.s31`, `.s31.smp` | the S31's ring without the bus, single core and both cores |
| `integration.esp_sdr.replay_api.c5`, `.s31` | the DAC-engine replay |
| `integration.esp_sdr.tx_paced_api.s31`, `.s31.smp_word`, `.s31.smp` | the S31's CPU-paced transmit: one core, SMP with the per-word path, SMP with the block path (the other core computes the words) |

### Deploying per board

`s3pty.py` in the commands below is the workspace's console bridge, not part of this repository.

#### ESP32-C5 and ESP32-C6

The C5 and the C6 both have a USB-Serial-JTAG console and are deployed the same way:

```
west twister -p waveshare_esp32c5_zero/esp32c5/hpcore -T esp-sdr-zephyr/tests/integration/esp_sdr_diag_api \
    --device-testing --flash-before \
    --device-serial-pty "python3 .claude/skills/esp32s3-console/s3pty.py <by-id port>" \
    --west-flash="--esp-device=<by-id port>" --outdir <dir> --runtime-artifact-cleanup pass
```

- The C6 is flashed directly with twister's device testing.
- Opening the C6's USB-Serial-JTAG port resets the chip, and the suite finishes before a plain
  `--device-serial` attach after the flash would see it.
- So open the console after the flash, so the reset reruns the suite (`--flash-before`), or use a
  `--device-serial-pty` script that resets the chip once it is attached.

#### ESP32-S3

- The board normally runs an app that owns the USB OTG port, so esptool cannot reset it into the
  ROM bootloader.
- The S3 variant therefore builds with sysbuild and MCUboot and has its own CDC-ACM shell and DFU.
- Deploy it with `west dfu -d <build dir> -s <usb serial>` and read its CDC-ACM console.
- The suite sleeps 10 s after boot so the host can enumerate the port first: CDC-ACM does not
  replay output printed before a reader attaches.
- `esp_sdr_chancap_api` is deployed by hand the same way.

#### ESP32-S31 and VIEWE

`esp_sdr_rx_api`, `esp_sdr_diag16_api`, `esp_sdr_dumpring_api`, `esp_sdr_tx_paced_api` and
`esp_sdr_replay_api` run over the board's UART bridge, whose RTS resets it:

```console
west twister -p esp32s31_function_coreboard/esp32s31/hpcore -T esp-sdr-zephyr/tests/integration/esp_sdr_diag16_api \
  --device-testing --flash-before --device-serial-pty "python3 .claude/skills/esp32s3-console/s3pty.py <UART>" \
  --west-flash=--esp-device=<UART> --runtime-artifact-cleanup pass -j 1
```

- `esp_sdr_diag16_api` wants the 16 pads of the ring
  ([Gapless receive](../samples/rings-s31-diag.md#pads)) free on J2.
- The VIEWE board (`ues31s043h800v480c_u/esp32s31/hpcore`, its CH340 as `<UART>`) runs both the
  same way; its ring uses the panel's data lines.

#### MCH2022

- `integration.esdr_fpga` embeds a bitstream, built with
  `python3 -m esdr_fpga.build top --out <dir>` in `gateware/`
  ([MCH2022 badge](../apps/mch2022.md#building-and-loading)).
- The ESP32's console is the RP2040's first interface, whose DTR/RTS reset is unreliable after
  esptool's download reset.
- `tests/integration/esdr_fpga/mch2022_pty.py` boots the application through the RP2040's USB
  reset instead.
- The suite takes about 1.3 s after boot.

```
west twister -p mch2022/esp32/procpu -T esp-sdr-zephyr/tests/integration/esdr_fpga \
    --device-testing --flash-before \
    --device-serial-pty "python3 esp-sdr-zephyr/tests/integration/esdr_fpga/mch2022_pty.py <if00 port>" \
    --west-flash="--esp-device=<if00 port>" \
    -x=CONFIG_ESDR_FPGA_IMAGE=\"<dir>/top/top.bin\" --outdir <dir> --runtime-artifact-cleanup pass
```

### Run times and checks

#### esp_sdr_dumpring_api

It checks the S31's ring through the dump engine alone:

- the argument contract;
- a second's words against its time, with every unit's ends checked;
- the turns' cost;
- a capture refused from inside a run;
- the receiver afterwards.

The `.smp` variant also checks what a busy thread on the other core keeps.

#### esp_sdr_diag_api

It runs about 25 s and drives 8 pads as outputs, toggling at up to 40 MHz: nothing may be wired to
the C5's GPIO 0, 1, 3, 4, 5, 7, 10 and 23. Its checks are the ring's contract, not a signal:

- every byte of 40 MB/s arrives for the time of the run, to 2 %;
- no block is skipped, and the interrupt never falls behind;
- the byte count follows the system timer: a byte lost per ring wrap would be -17 ppm, and the
  bound is 5 ppm;
- the consumer's cost stays under the 6 cycles per byte the CPU has at 240 MHz;
- the receiver's noise reaches the pads (the ring is not a constant);
- each step of the decimation ladder (250 to 15.625 kS/s) has the right rate, a gapless index and
  the right count.

#### esp_sdr_replay_api

On the C5 and the S31 it checks:

- the argument contract;
- the pass time at each rate;
- the repeat count;
- restarts;
- receive afterwards.

On the S31 it also checks:

- its group left as it was;
- the CPU and timers running while it plays;
- captures and the carrier refused meanwhile.

It runs about 10 s and times the engine against the CPU cycle counter.

- A pass of n words takes n x 3 cycles at 80 MS/s and n x 6 at 40 MS/s (240 MHz CPU), plus a
  start of under 400 cycles.
- So do 255 passes in a row, which shows the passes follow back to back.
- Pointing the 40 MS/s bit at bit 15 instead of 17 fails the two 40 MS/s cases (146363 cycles for
  96000).
- On the S31 it takes under a second: 4, 8 and 16 cycles a word (320 MHz CPU), the group's 32768
  words at 20 MS/s too.
- The S31 has three cases of its own that each let the engine play while they look (20 to
  150 ms).

#### esp_sdr_tx_paced_api

It checks the S31's CPU-paced transmit:

- the argument contract;
- the vendor tone and the stream excluding each other;
- one second at 250 kS/s x4 with interrupts locked, at the exact rate with no late write;
- every interpolation factor;
- missing input counted;
- the TX DC register as it was;
- the receive floor afterwards.

With the block path (`.s31.smp`, `CONFIG_ESP_SDR_PACED_TX_BLOCK`) it also checks:

- 250 kS/s x8, 500 kS/s x4, 400 kS/s x4 and 125 kS/s x8 with no late write and no starved block,
  and a ladder up to 3.2 MHz of writes that is printed only;
- a second start refused (`-EBUSY`) and three start and stop rounds;
- a callback that blocks past the sync's 1 s (`-ETIMEDOUT`, the idle word played, a second sync
  succeeding, a clean stream afterwards);
- the caller on CPU 1 with the fill on CPU 0 (also in `.s31.smp_word`).

It runs about 2 s (about 12 s with the block path).

- Its stream, input callback and polling loop are all in IRAM. So placed, every rate keeps its
  sample count to one and no write comes a whole period late; the worst lateness is about 27
  cycles.
- The receive check takes the third lowest of nine captures before and after, within 3 dB: a
  Wi-Fi frame can cover three captures in a row.

#### esp_sdr_chancap_api

It checks the S3's channelized burst capture:

- the start contract;
- the LO plan;
- the channelizer's timing on synthetic data;
- a bench with the vector kernels checked bit for bit against the C reference;
- short live runs.

## Regression tests

### Scenarios and ids

Four scenarios, all pytest through twister's harness. Three use two boards, each with its own pair
of images; `vrt_49_2` is one board and the PC:

| Scenario | Boards | What it checks |
|---|---|---|
| [`tests/regression/ieee802154_link`](#ieee802154_link) | C6, S3 | 802.15.4 frames between the C6's native radio and the S3's software radio |
| [`tests/regression/lo_tuning`](#lo_tuning) | S3, C6 | tones from the S3 to the C6 at overlapping LO frequencies, through the 5/6 divider and directly tuned; guards the transmit divider and `-ERANGE` |
| [`tests/regression/stream_gapless`](#stream_gapless) | C6, C5 | a tone streamed between the C6 and the C5 through a coax link, both ways, with no gap in the recording |
| [`tests/regression/vrt_49_2`](#vrt_49_2) | S31 CoreBoard, the PC | `apps/vrt_49_2` over Ethernet, RF off: `vrt_udp` receive and `vrt_tx` and the SoapySDR module's TX stream clean at 20 MS/s, the one-socket receive/transmit/receive cycles, busy both ways, the module's probe and its one device with two streams; receive at 80 MS/s (4+4 bit items) with `vrt_udp` and the module, rate switches 20 <-> 80, on the SMP image (the one core image has no 80 MS/s mode: the scenario asserts its refusal) |

- Each has three ids: `regression.esp_sdr.<test>.c6` and `.s3` only build the two images
  (`build_only`).
- `regression.esp_sdr.<test>` runs `pytest/` on both boards (`required_devices` and
  `required_applications`).
- `stream_gapless` has the C6 and two C5 images: `.c5`, the receive paced by the CPU through the
  IQ estimator, and `.c5_diag`, from the diagnostic-bus ring.
- It has a scenario for each: `regression.esp_sdr.stream_gapless.c6_c5` and `.c6_c5_diag`.

### Running

Run them with both boards attached:

```
esp-sdr-zephyr/scripts/run-regression-tests.sh -O <output dir>
```

- For each scenario the script builds the two images (the scenario id builds none of its own),
  puts them on the boards and runs the tests, a few minutes in all.
- `-s regression.esp_sdr.lo_tuning` picks one.
- A relative `-O` is relative to the repository root.
- What is specific to a desk is in `tests/regression/hardware-map.yaml`: change the serial
  numbers for another desk. The radio levels of `lo_tuning` are the exception
  ([Setup and analysis](#setup-and-analysis)).

### Twister harness

Four pieces make twister cope with these two boards.

#### twister-flash.py

- `scripts/twister-flash.py` is passed as `--flash-command`. Twister calls it once per board with
  that board's build directory and its id from the map.
- An MCUboot image (the S3) goes on with `west dfu -s <id>`, anything else with `west flash` to
  the port of that id.
- Twister's own `west flash` (esptool) cannot reset an S3 whose app owns the USB OTG port.
- Both boards flash at once.
- Afterwards `/tmp/esp-sdr-tty/<id>` points at the board's port, found by serial number alone.
- The map names the S3's port by this link, because its `/dev/serial/by-id` name carries the USB
  product string of whichever scenario's image is on it.

#### flash_before

`flash_before: true` in the map opens the console after the flash, because the C6 resets when its
port is opened, and the S3's port goes away and comes back during the DFU update.

#### pytest_dut_scope and timeouts

`pytest_dut_scope: module` and a generous `timeout` in each scenario: both boards are flashed once
for all tests, and the flashing counts against the timeout.

#### conftest Ctrl-C

- `tests/regression/conftest.py` presses Ctrl-C on each shell before twister looks for the
  prompt.
- Twister presses Enter with a bare LF, which a Zephyr shell swallows after a CR (`process_nl()`
  in `subsys/shell/shell.c`), and `west dfu` ends its lines with CR LF. So the S3 would never
  show a prompt.
- Pytest loads this conftest for both scenarios because twister runs it from its own working
  directory (the repository root with the script). With no pytest ini file in the tree, that
  directory becomes pytest's rootdir.

### -Werror and the CDC-ACM log

- Twister compiles with `-Werror`; a plain `west build` does not.
- With CDC-ACM as console and shell, `usbd_cdc_acm.c` turns its own logging off with a
  `#warning`, which is fatal under twister.
- Every S3 app with a CDC-ACM shell therefore sets `CONFIG_USBD_CDC_ACM_LOG_LEVEL_OFF=y` itself.

### ieee802154_link

#### Build

`tests/regression/ieee802154_link` builds `apps/wpan` from its own directory.

- `src/main.c` is built by path, and `APPLICATION_CONFIG_DIR` and `KCONFIG_ROOT` point Zephyr's
  config lookup there. So `prj.conf`, `socs/`, `boards/`, `Kconfig` and the placement rules
  (`place.h`) are the app's own and cannot drift.
- Only `sysbuild.conf` is a copy, because sysbuild looks it up before the image's
  `CMakeLists.txt` runs.

#### What passes

- On channels 11, 15, 20 and 25, in both directions, 100 test frames of 100 bytes at 5 ms spacing.
- Every frame the transmitter completed must arrive, none corrupt or twice.
- A transmitter may fail up to 3 of the 100 itself. The S3's DAC generator fills a block late
  about once in 400 frames and cuts the frame (`-EIO`), and the C6 now and then reports a tx error
  of its own.
- That is not a receive loss, which is what the test is for, so it is bounded loosely and the
  receiver is held to what the transmitter reports as sent.
- The ACK check sends 20 frames with an ACK request from the S3 to the C6 and allows 2 to fail or
  go unanswered.
- When a check fails, the message carries `wpan status` of both boards.

#### Other desks: DevKitC and chip antenna

- `regression.esp_sdr.ieee802154_link.devkit` runs the same tests with an ESP32-S3-DevKitC
  (N16R8) in place of the XIAO S3 (`.s3_devkit` builds its image, `apps/wpan/boards/` gives it
  the 8 MB PSRAM overlay) and the C6 on its chip antenna (`.c6_chip`).
- The XIAO C6's RF switch is driven only by the board's `board.c` with
  `CONFIG_XIAO_ESP32C6_EXT_ANTENNA`; without it the radio is nearly deaf (LQI 5-7). `.c6_chip` sets
  `CONFIG_XIAO_ESP32C6_EXT_ANTENNA=n` and `CONFIG_WPAN_C6_CHIP_ANTENNA=y`, so that `apps/wpan`
  powers the switch and selects the chip antenna itself.
- First run, 2026-11-23, the two boards side by side on the desk: the sniffer cases, the ACK case
  and every C6 to devkit direction passed; devkit to C6 lost 7, 1, 0 and 2 of 100 frames on
  channels 11, 15, 20 and 25 (RSSI -67 to -78 dBm). By hand, 7 to 12 % of the 111-byte frames
  and about 3 % of 31-byte ones, at 5 or 10 ms spacing, with the sniffer built in or out. So it
  is this desk's radio link, which `test_frames_both_ways_no_loss` allows nothing for: its
  limits come from the XIAO S3 desk with coax.
- The devkit has its own entry in `hardware-map.yaml`. To run only this scenario:

```
esp-sdr-zephyr/scripts/run-regression-tests.sh -O <output dir> \
    -s regression.esp_sdr.ieee802154_link.devkit
```

#### Sniffer case

`pytest/test_sniffer.py` runs in both pytest scenarios, in either order relative to `test_interop.py`.

- On channel 15 one board sniffs (`sniffer start`) while the other sends 100 frames of 20 bytes,
  10 ms apart; then the roles swap.
- Every capture line must parse with the Wireshark extcap's own code
  (`apps/wpan/tools/wpan_sniffer.py`), which also builds a pcap in pytest's tmp dir; with `tshark`
  installed every frame's FCS must be ok.
- The capture holds every test frame the sniffer's `wpan status` counted, and `sniffer stats` has
  `drop=0` and `enq` equal to the frames captured.
- The transmitter may fail 3 frames, as above.
- Afterwards both radios are back to `wpan on`, promiscuous mode off and their addresses.

#### Bugs it guards against

The test guards against the two bugs that only ever showed as lost frames between real boards,
frames the sender had sent that never arrived:

- the Wi-Fi MAC interrupt inside the ring
  ([Gapless receive](../samples/rings-s3.md#interrupts-inside-the-ring));
- the sample ring generation race (`lib/ieee802154/ieee154_esp_sdr.c`).

#### interop.py by hand

`apps/wpan/tools/interop.py --native <C6> --sdr <S3> --channels 11,15,20,25` runs a similar
exchange by hand. It has its own defaults (200 frames of 16 bytes, 10 ms apart) and, when a
direction fails completely, the I/Q inversion fallbacks.

### stream_gapless

#### Setup

- `tests/regression/stream_gapless` builds `apps/osmosdr_serial` from its own directory, as
  `ieee802154_link` does `apps/wpan`. `diag.conf` of the app selects the ring for the `.c5_diag`
  image.
- It needs the C6 and a C5 on a coax link with a 30 dB attenuator between their U.FL ports, at
  2437 MHz.
- The pytest asks twister for the flashed boards, lets go of their consoles (the stream is binary)
  and drives them with `apps/osmosdr_serial/tools/esdr_serial.py`.
- For each direction (C6 to C5, C5 to C6) and for the receive rates 250 and 31.25 kS/s, one board
  transmits a tone at 125 kS/s.
- After 15 s (the transmitter's tone drifts a few ppm while it warms up) the other records 10 s.

#### What passes

- A usable link: the tone at least 30 dB over the median bin and inside the band.
- The samples the stream owes (98 %), no index jump, no overflow flag, no lost sample counted by
  the device (`rx_overflows`, `rx_ring_lost_pairs`).
- `apps/osmosdr_serial/tools/gapcheck.py` finds no gap in the tone. It tracks the tone segment by
  segment, demodulates, averages blocks of 64 samples and looks for a spike in the block phase (k
  lost samples are k * 360 * f / fs degrees) or a dip of the amplitude (zero-filled samples).
- Phase noise of the blocks is about 1 degree at the bench levels; the threshold is 30 degrees.
- The transmitter played 99.5 % of what it was given (`tx_underruns`), and the host fed it in real
  time.
- A failure carries the evidence in one line: sample count, flags, index jumps, the tone's
  frequency and level, and the device's counters.

#### Desk levels and overrides

| Setting | Desk value | Override |
|---|---|---|
| C5 receive gain index | 40, about 10 dB below full scale; from index 48 up the C5 clips | `ESP_SDR_STREAM_C5_RX_GAIN` |
| C6 receive gain index | 30 | `ESP_SDR_STREAM_C6_RX_GAIN` |
| transmit step | 2 | `ESP_SDR_STREAM_C5_TX_STEP`, `ESP_SDR_STREAM_C6_TX_STEP` |
| recording time | 10 s | `ESP_SDR_STREAM_CAPTURE_S` |

Another SoC pair is another entry in the pytest's `CHIPS` and the gains, and another set of ids in
`testcase.yaml`.

#### Checked failure

The diagnostic-bus scenario was checked to fail on the bug it guards. Serving the USB FIFO once per
8 KiB ring block instead of every 2 KiB failed `c6_to_c5` at 250 kS/s with 1.55 M of 2.5 M
samples, 758 index jumps and 761 receiver overflows, while the other three streams passed.

#### gapcheck.py by hand

`gapcheck.py` also runs by hand on any recording:

```
esdr_serial.py <port> rx --out x.npy
gapcheck.py x.npy --rate 250000
```

`--selftest` checks the detector itself.

### lo_tuning

#### Setup and analysis

`tests/regression/lo_tuning` builds `apps/rfprobe` from its own directory for both boards, as
`ieee802154_link` does `apps/wpan`, and drives its `probe` shell:

| Command | Board | What it does |
|---|---|---|
| `probe f` | both | tunes and prints `esp_sdr_set_freq()`'s return code |
| `probe tone on`/`off` | S3 | loops a tone (loop playback, no gaps) |
| `probe rx 8192 0` | C6 | dumps 8192 samples at 80 MS/s as base64 |

- The pytest does the analysis: a Welch average of eight 1024-point FFTs, each bin compared with
  the median of the bins within 1 MHz, so the C6's uneven noise floor does not count as a tone.
- It reports the strongest tone and the level at the expected offset.
- Every filter is open: receive and transmit low-pass code 0.
- The C6 receives at fixed gain index 40 on its U.FL port, and the S3 transmits at its weakest
  step: on this desk the tones arrive 35 to 51 dB above the floor without clipping.
- Another RF path (an attenuator, antennas) may need other `RX_GAIN` and `TX_STEP` in
  `pytest/test_lo_tuning.py`.
- Before any other check the scenario measures the link at 2412 MHz, a Wi-Fi channel tuned the
  vendor's way, and stops with a "no usable link" message if the tone is missing there.

#### Pass rule

- A tone sent at TX LO + 3 MHz must show up at (TX LO - RX LO) + 3 MHz.
- It must stand at least 20 dB above the local floor and be the strongest one in the capture,
  within 150 kHz (the two crystals plus an FFT bin).
- Equal LOs alone would miss two PLLs that both land on the same wrong frequency. So each
  frequency is also checked with the boards 10 MHz apart, both ways round (the cross pairs).
- The sweeps of `tools/rfprobe.py` ([rfprobe](../../apps/rfprobe/README.rst)) pass a pair by the
  same rule.

#### Checks

- 1900 to 2610 MHz, in the divider band (PLL at 6/5) and directly tuned. Together with the pairs
  around 2210 MHz they keep the PLL between 2210 and 2651 MHz, the envelope upstream esp-sdr
  qualified on all chips.
- The switch at 2209/2210 MHz: divider on one board, direct tuning on the other.
- A 2000 MHz transmission is absent at 2400 MHz + 3 MHz, where it went out before the transmit
  path selected the divider.
- With the transmitter silent, nothing at the offset (the detector itself).
- `-ERANGE` on both boards at 1000, 1700, 3000 and 5000 MHz.
- No `-ERANGE` means the PLL locks. The S3's window edges are found by tuning MHz by MHz, from
  1880 MHz down and from 2610 MHz up, and must exist.
- At the last 3 MHz inside each end, wherever both boards tune without `-ERANGE` (the C6 8 MHz
  further in, or 16 if it reports `-ERANGE` itself), the tone must arrive. At least 2 of the 3 per
  end must tune.
- `-ERANGE` itself is conservative (`esp_sdr.h`) and is not checked for being reported too often.

The VCO window and the lock limits these checks rest on are in
[Tuning](../radio/tuning.md#vco-window-and--erange).

### vrt_49_2

#### Setup

- `tests/regression/vrt_49_2` builds `apps/vrt_49_2` from its own directory (the app's
  `sources.cmake`), as `stream_gapless` does `apps/osmosdr_serial`. The image is the app's own, the default scenario, with
  MCUboot as the app ships it: the scenarios have `sysbuild: true`, `sysbuild.cmake` includes the app's and `sysbuild.conf`
  is a link to the app's. There is no plain (simple boot) scenario any more: no image of the app is released without
  MCUboot, and the plain image differs from the shipped one in memory (group 0) and in the reset path.
- One ESP32-S31 CoreBoard: its CP2102N UART on the PC (console, and `west flash --esp-device` through
  `twister-flash.py`, which writes MCUboot and the signed image; a sysbuild image goes by `west dfu` only for a board id that
  is a USB serial number, not for this /dev path; its own entry in `hardware-map.yaml`, with the fixture `vrt_49_2` that the scenario asks
  for and `run_with_fixture_only` so that no other S31 scenario takes it), its Ethernet port on a cable to the PC.
- **RF is off, always.** The test never types `tx arm`, never gives `vrt_tx` `--rf` and never sets
  `tx_rf`; the helpers refuse such a thing (and the word `rf` in a console command), and the last test reads `tx net` for "RF off, not armed".
- What belongs to the desk and not to the repository comes from the environment, and only from there. Without
  these the first test fails at once and says which is missing:
  - `VRT_49_2_ADDR`, the board's IPv6 link-local address (it is in the board's console after `vrt status`, or
    `ip -6 neigh show dev <interface>`), and `VRT_49_2_IFACE`, the PC's interface to it;
  - `VRT_49_2_TOOLS`, a directory with `vrt_udp`, `vrt_tx`, `soapy_tx` and `soapy_hdx` (and `SoapySDRUtil`, unless
    it is on the `PATH`; `soapy_capture`, from `apps/osmosdr/soapy/tests/`, for the module's receive cases at 80 MS/s);
  - `VRT_49_2_MODULE`, the directory with `libEsdrSupport.so`.
  - Optional: `VRT_49_2_SSH`, a command that runs the host tools on another machine, `ssh <host>` for example, when the
    PC with the board's console has no wired link to it (80 MS/s is 680 Mbit/s: Wi-Fi does not carry it). The tools
    directory, the module directory and the interface are then those of that machine, which has the board on its LAN
    (the tools run there under `timeout`; the ones the test ends early run under `ssh -tt`, so that the remote tool ends with
    the local ssh process: the command must end with the host); `hdx_cycle.py` is a script of this tree, standard library only: it goes to
    the standard input of `VRT_49_2_PYTHON` (an interpreter, default `python3`, on the remote host when `VRT_49_2_SSH`
    is set, else local; set it to a full path when the remote machine has no `python3` on the PATH of a non-interactive ssh command, as on a NixOS host, or the
    one-socket cycles fail to start). `VRT_49_2_NO_TX=1` skips every case marked `tx` (the transmit mode is not
    driven, `tx init` is not typed: the receiver alone, `vrt_tx`, `soapy_tx` and `soapy_hdx` are not needed), and
    the image without the transmit mode (the `.onecore` scenario) skips them itself. `VRT_49_2_TX_AT_80=1` also
    runs `test_hdx_rx80`, the receive 80 MS/s, transmit 20 MS/s (RF off), receive 80 MS/s cycle, skipped otherwise.
- The PC's UDP receive buffers: the runs ask for 8 MiB (`hdx_cycle.py` says "warning: the socket's receive buffer is ..."
  when the kernel gives less), and the kernel stops at `net.core.rmem_max` (often 208 KB). Raise it for the run
  (`sysctl -w net.core.rmem_max=16777216` as root, or the NixOS option `boot.kernel.sysctl."net.core.rmem_max"`); a
  small buffer shows as lost packets and kernel drops at 20 MS/s that are the host's, not the board's.
- **Do not give twister `--fixture vrt_49_2` (or any `--fixture`)**: the command line tags every entry of the map
  with it, and twister then takes the first S31 entry (the USB port of multiapp's `s31.hil`, which is not
  attached) and fails to flash it. The fixture is in the map entry already.
- The host tools are built as in `.github/workflows/build.yml` "SoapySDR module": in one shell with one libc
  (`nix-shell -p soapysdr cmake gcc libusb1 gnumake`; the Zephyr shell's libc and headers differ and the module
  then does not load), the module with `cmake -DCMAKE_BUILD_TYPE=Release`, `vrt_tx` with
  `make -C apps/vrt_49_2/tools OUT=<dir> all`, `vrt_udp` with `make -C apps/vrt_49_2/tools OUT=<dir> LIBVRT=<libvrt> rx`,
  `soapy_tx` and `soapy_hdx` from `apps/osmosdr/soapy/tests/` (their headers have the commands). Run twister
  from that same shell, so that the tools find their libraries.

```
VRT_49_2_ADDR=<address> VRT_49_2_IFACE=<interface> \
VRT_49_2_TOOLS=<dir> VRT_49_2_MODULE=<dir> \
esp-sdr-zephyr/scripts/run-regression-tests.sh -O <output dir> -s regression.esp_sdr.vrt_49_2
```

- `-s` picks the scenario; without it the script runs the others as well, which need their boards (and this
  one, which fails without the variables).
- `west twister -T tests/regression/vrt_49_2 -p esp32s31_function_coreboard/esp32s31/hpcore --build-only`
  only builds the image, as CI does.

#### What passes

- The test resets the board over its UART (RTS), waits for the shell to answer `vrt status`, types `tx init`; its
  canary must say PASS and so must `tx init` itself.
- **Receive loss** (every receive run, at 20 and at 80 MS/s; user decision 2026-12-01): a tiny fraction of the samples may be lost,
  `LOSS_FRACTION = 1e-4` at the top of the test, on the network or flagged lost by the board (and, in the module's
  counters, the packets the board never sent): the start of a stream is a transient, and a bound of zero fails on
  the first packets of a run. Kernel drops and restarts stay 0 (restarts as many as the run's own rate changes). A
  `vrt_udp` run also loses nothing after its first `LOSS_QUIET_AFTER_S = 2` seconds (the per-second lines carry the totals:
  the seconds whose total went up are the ones with a loss). Every run logs its numbers and the seconds that had a
  loss, also into `margins.txt`. The board's own staging counters are judged for the run: its nodes are the difference of two
  `vrt status` readings (the node count is since boot), the dropped ones are those of its receive start (they are cleared
  at every start).
- The two transmit runs at 20 MS/s (`vrt_tx`, the module's CS8) have a **margin** (`MARGIN_EVENTS = 2` and `MARGIN_PPM = 10` at the top of the
  test): a desktop PC has now and then one late packet mid-run, which the board cannot help (about one run in four
  on the desk, 2 of 10 runs in [txs.md](txs.md), "Measured on the board"). A run passes with at most 2 loss events
  and at most 10 parts per million of its words (samples) lost or late. The events are the underruns and the
  resyncs, each at most 2 (a late packet shows as 1 underrun or 2 and 1 resync, so the sum would count one
  event three times). The measured values are
  logged on every run and go to `margins.txt` in the test's build directory, like the 40 MS/s report; over the
  margin the case fails with the numbers. Everything else stays strict: no starved packets or send errors, the
  module's END_BURST acknowledged and nothing clipped, the board's session reports without parse errors and with 0
  wrong words in the bank it read back.
- Receive: `vrt_udp` at 20 MS/s for 30 s: within the receive loss bound above (lost and board-flagged samples), no
  kernel drops, no restarts; the board counts no MAC underflows and no descriptor waits.
- `vrt_tx` at 20 MS/s for 30 s (`--source board`): within the margin (underruns, resyncs, late and lost words); the
  board's report of the session ends with "parse errors none" and has at most 2 underruns.
- The module's CS8 stream at 20 MS/s for 20 s (`soapy_tx`): within the margin (its `vrt_tx_underruns`, `_resyncs`,
  `_late_words` and `_lost_words` sensors), one END_BURST, `vrt_tx_clipped` 0.
- `-n 4096 -b 5`: 5 bursts, 5 END_BURST events, 5 sessions on the board. `-n 100000 -b 2 -Q -D`: deactivation
  right after the last write, all 200,000 samples written and nothing "queued and not played". `-n 100001
  -b 3`: bursts that end in a partial packet, 3 END_BURST events.
- One socket, five cycles (`apps/vrt_49_2/tools/hdx_cycle.py`): subscribe and receive, `TXGO` (a run without
  sample packets, ended by `TXEN` or by itself), the stream back on the same subscription: no data packet during the
  run, the packet count of the stream never jumps.
- Busy, both ways: while `vrt_udp` receives (14 s), `vrt_tx` (another socket) is refused (exit 3) and the receive stream is
  within the receive loss bound; while `vrt_tx` runs, `vrt_udp` is refused with VRTB (exit 3) and the run goes on to its end.
- The module's probe (`SoapySDRUtil --probe`): "Channels: 1 Rx, 1 Tx", hardware "ESP-SDR vrt_49_2 (half duplex
  VITA 49.2 over UDP)", "Full-duplex: NO". `soapy_hdx -s 1 -t 1 -Q`: the transmit stream pauses the receive stream of the
  same device (0 samples meanwhile) and it resumes, flagged END_BURST (and the other order), with "done (RX errors 0)"; `soapy_hdx -X 4`: both streams activated by two threads at once,
  four rounds in either order, with a short burst each ("4 rounds, 0 bad", 0 receive errors).
- Receive at 80 MS/s (no transmit mode involved; the receive loss bound above; the one core image, built with
  `CONFIG_APP_VRT_RX80=n`, skips these and asserts the refusal instead: `test_rx_80_refused`, vrt_udp's request ends with
  "the board refused a setting", the module's dry run is refused and it lists no 80 MS/s):
  `vrt_udp` 10 s (`test_rx_80`: at least 9 s of samples, "format: 4 bit items", no over-range indicator, `vrt status`:
  "verified YES", 0 give-ups, no MAC underflow, at most `LOSS_FRACTION` of the nodes dropped), `vrt_udp` at 20, 80, 20, 80 MS/s one after the other (the 20 MS/s legs 10 s), the
  module's CS8 and CF32 streams of 10 s (`soapy_capture`: the module lists 80 MS/s, its loss sensors), and the
  module's rate set while streaming, 80 -> 20 -> 80 (at least 2 END_BURST, no read error, 2 restarts in the module's
  sensor, the loss within the bound).
- 40 MS/s (`vrt_udp` 30 s, `vrt_tx` 30 s, the module with CS8 and CF32 20 s each) is run and logged (the counts go to the
  log and to `ms40.txt` in the test's build directory), never asserted: the case cannot fail: it underruns now and then on a desktop host
  ("Measured on the board" in [txs.md](txs.md)).
- At the end the board is idle with the canaries intact (`vrt mode`: "words changed 0", "stray ends 0"; `vrt check`: 0
  words changed); `tx net`: "RF off, not armed", 0 RF runs cut; every `tx done` line of the whole run says "parse
  errors none"; no fatal error on the console.
- **Reset through MCUboot** (the cases marked `reboot`, last in the file, after the end state: they reset the board; board only,
  CI builds the test and runs none of it): `kernel reboot cold` with nothing running, in a `vrt_udp` receive run (20 MS/s) and in a
  `vrt_tx` run (20 MS/s, RF off). Each time the uptime starts again, the shell answers `vrt status` with mode idle, the console of the
  boot shows MCUboot ran (the ROM's `entry 0x...` is MCUboot's entry point, read from `mcuboot/zephyr/zephyr.elf`, or the loader's
  segment lines end in `map`; board-verified on 2026-12-01: after `kernel reboot cold` the console has the ROM's `rst:0xc (SW_CPU_RESET)` and
  `entry 0x2f05ad94`, MCUboot's entry point, then `I (soc_init): MCUboot 2nd stage bootloader` and `I (boot): IROM : lma=... map`, and
  both patterns match), no fatal error or "SHA-256 comparison failed" appears, `tx init` passes again (the TCM ownership is the CPU's after the reset) and a `vrt_udp` run of 6 s at 20 MS/s is
  clean. They are skipped without MCUboot, the kernel shell or `CONFIG_REBOOT` in the image's `.config`, and with `VRT_49_2_NO_REBOOT=1`. The
  reset path is `apps/common/src/reboot_s31.c` (`apps/common/reboot_s31.cmake`), which stops the ring, the dump engine, the DAC reader and the MAC's DMA before
  `sys_arch_reboot()`.
- About 15 minutes in all (the runs and their pauses, the reset cases, plus the flash of two images).

## Smoke tests

### Builds and console boot

- Every app builds for its boards (`apps/*/sample.yaml`); `apps/pcap` builds for both P4 boards.
- `apps/capture` also boots on the S3 and the C6 and must print `esp-sdr rx: ready` (console
  harness).
- `apps/multiapp` boots into an app from its file on the FAT volume (pytest,
  `sample.esp_sdr.multiapp.hil`, below).

### multiapp desk checks

Four `sample.esp_sdr.multiapp.*` scenarios check [multiapp](../../apps/multiapp/README.rst) on a
board on the desk. They use `scripts/twister-flash.py` and `tests/regression/hardware-map.yaml`
([Twister harness](#twister-harness)).

#### hil

`sample.esp_sdr.multiapp.hil` builds the multiapp host with `hello` as its autostart app
(`apps/multiapp/hil.conf`).

- `scripts/twister-flash.py` puts the image on the S3 with `west dfu` and, because the build has a
  FAT volume image, the volume with `west dfu --storage`.
- `apps/multiapp/pytest/test_multiapp.py` then checks that every app's file is on the volume and
  equals its built-in copy, that the boot ran `hello` from its file, and that hello's commands
  answer, its PSRAM atomics included.
- Through `CONFIG_MULTIAPP_MODULE_TESTS` it also checks calls across modules in PSRAM and internal
  RAM, a device in a module, and calls into the PHY's blobs as a module.

From the repository root, with the S3 attached:

```
west twister -T apps/multiapp -s sample.esp_sdr.multiapp.hil --device-testing \
    --hardware-map tests/regression/hardware-map.yaml \
    --flash-command "$PWD/scripts/twister-flash.py"
```

- About a minute, flashing included.
- It leaves the test image on the board: `west dfu` and `west dfu --storage` of a normal multiapp
  build afterwards.

#### wifi.hil

`sample.esp_sdr.multiapp.wifi.hil` is the same with `wifitest` as the autostart app
(`apps/multiapp/hil-wifi.conf`, `pytest/test_wifi.py`).

- The Wi-Fi module loads from its file, on the host's interface.
- `wifi scan` lists access points, so it needs one in range.

#### micropython.hil

`sample.esp_sdr.multiapp.micropython.hil` has `micropython` as the autostart app
(`apps/multiapp/hil-micropython.conf`, `pytest/test_micropython.py`).

- It has no built-in copy, and it takes the CDC-ACM port for its REPL. So the test works through
  that REPL and reaches the host's commands with `esdr.shell()`.
- It boots from its file with only `phy` and `sdr` (the modules it loaded are checked), USB on
  CPU 0, a heap of the spare PSRAM.
- A file is written and read back on `/FLASH:`.
- A ring runs at 250 kS/s with 0 gaps.
- A soft reset keeps the heap, and nothing crashes.
- On a board with a display it also runs `spectrum` from the launcher and checks that it draws
  with the ring gapless.

#### s31.hil

`sample.esp_sdr.multiapp.s31.hil` is the ESP32-S31-Function-CoreBoard-1 in its own configuration,
booting into `osmosdr_hs` (`pytest/test_multiapp_s31.py`). It checks that:

- every file on the volume equals its built-in copy;
- the boot ran `osmosdr_hs` from its file with the vendor class;
- the radio module's IRAM_ATTR code is in internal RAM and the rest in PSRAM;
- the last reset was clean;
- the network host works: DHCP gives an address, MCUmgr over UDP refuses while the gate is closed, answers after
  `mcumgr arm`, moves files of three sizes and refuses a path outside `/FLASH:/`;
- the SSH server works (needs an OpenSSH client): the host key's fingerprint is the one clients see, logins with an
  ed25519 and an ECDSA P-256 key, exec output and status, the interactive shell, unknown and RSA keys and passwords refused,
  fast session cycles, concurrent, killed and idle clients, the key file refused to change while `esdr_usb` streams (skipped
  without that tool), and the host key surviving a reboot;
- MicroPython runs (marker `switches_app`, after all other tests, as the switch reboots the board): the REPL over SSH
  and on the CDC-ACM port, Ctrl-C and Ctrl-D, `esdr.shell()` and the stack rule, flash access from Python refused, a
  calibration request, piped and pasted input; then the board returns to `osmosdr_hs`.

The whole file is 41 tests, all passing on the CoreBoard (2026-11-27). It needs the board's USB HS port J4 on the PC through a cable
with VBUS cut, the Ethernet port on a LAN with DHCP and the PC on that LAN, and its hardware map
entry (id `<USB serial>`, the board on this desk). The same command with
`-s sample.esp_sdr.multiapp.s31.hil` runs it; it leaves the board as it should be.

## Continuous integration

### Boards and jobs

`.github/workflows/build.yml` runs on every push and pull request. It builds every app and test
for each board it allows, one job per board:

| Board | Chip |
|---|---|
| `xiao_esp32s3/esp32s3/procpu` | ESP32-S3 |
| `communicator_badge/esp32s3/procpu` | ESP32-S3 |
| `xiao_esp32c6/esp32c6/hpcore` | ESP32-C6 |
| `why2025_badge/esp32c6/hpcore` with `why2025_badge/esp32p4/hpcore` | ESP32-C6 and ESP32-P4 |
| `waveshare_esp32c5_zero/esp32c5/hpcore` | ESP32-C5 |
| `esp32s31_function_coreboard/esp32s31/hpcore` | ESP32-S31 |
| `ues31s043h800v480c_u/esp32s31/hpcore` | ESP32-S31 |
| `mch2022/esp32/procpu` | ESP32 |
| `mch2022_rp2040/rp2040` | RP2040 |

- It also builds and runs the unit tests on `native_sim` and `native_sim/native/64`.
- A GitHub runner has no boards, so the integration and regression tests and the console smoke
  test are only built there; run them on the desk as above.
- The "SoapySDR module" job also runs the host side of the transmit stream, all on the loopback: the
  module's `loopback_test.sh` (the VRT link against `vrt_sim`, the transmit stream against `tx_fake`,
  about 11 minutes, most of it fixed waits and run times; it also runs the half duplex image's cases, `vrt_sim -H` with `soapy_hdx`: detection, receive, the two streams in one device, simultaneous activation, bursts, the subscription let go of, busy) and `make -C apps/vrt_49_2/tools test`
  (the sender's unit test under AddressSanitizer and UBSan, and `vrt_tx` against `tx_fake`, about 2 minutes).
  `vrt_sim` compiles libvrt in, fetched at the revision `west.yml` pins. `MS40=info` is set there: the 40 MS/s
  cases (receive and transmit) are run and reported but never fail the job, since a shared runner stalls
  a thread for milliseconds now and then and such a case fails about one run in 30 even on a quiet laptop.
  Run locally without it, they are strict. The job's limit is 30 minutes.
- The twister reports of each job are kept as artifacts.

### Workspace and caches

- `.github/actions/zephyr-setup` sets up each job's workspace, SDK and ccache as Zephyr's own setup
  action does, and caches the blobs too.
- It leaves out Zephyr's compliance requirements: nothing here runs them, and one comes from
  codeberg.org, which timed out under a dozen parallel jobs.
- Only pushes to main save caches; branches, tags and pull requests restore main's.

### Coverage reports

- The unit test job also measures code coverage ([Coverage](#coverage)): its summary page shows a
  table per source file, and the `coverage` artifact holds gcovr's HTML report.
- The "Host tools" job runs the host tests under coverage the same way: a table on its summary
  page, the HTML report in `host-coverage`.

### Git hooks

`.pre-commit-config.yaml` runs the same checks locally with [pre-commit](https://pre-commit.com)
(in the nix shell); `pre-commit install` once sets up both hooks. Each check runs only when its
files are staged or pushed:

| Hook | Check | When |
| --- | --- | --- |
| `svd2md` | the register pages match `doc/registers/*.svd` | commit |
| `svdmerge` | those SVDs merge into Espressif's | commit |
| `host-tests` | the host tests of the Python tools, with coverage | commit |
| `soapy` | the SoapySDR module builds (in `build-soapy/`) | commit |
| `docs` | Doxygen and Sphinx with warnings as errors | push |
| `unit-tests` | twister on `native_sim/native/64` (the shell has no 32-bit glibc) | push |
| `build-boards` | twister `--build-only` for the boards | by hand |

- `pre-commit run --hook-stage manual <hook> --all-files` runs one on demand; `build-boards` only
  runs this way.
- `SKIP=<hook>[,<hook>] git commit` (or `git push`) skips some, for example offline.
- `docs` fetches Zephyr's intersphinx inventory, and `svdmerge` downloads Espressif's SVDs into
  `.cache/esp-sdr-zephyr/svd` in the west workspace the first time.

## Other tools

Measuring tools, not pass/fail gates; the sweep tables are under [Sweep tables](#sweep-tables):

- `scripts/place/`: where code and data went and how hot it is: the build report, `place_diff.py`,
  `prof_map.py`, `hot_text.py` and `icache.py` ([Code placement](code-placement.md#tools)).
- `apps/rfprobe` and its `tools/rfprobe.py`: LO pair sweeps with a tone between two boards, raw
  PLL sweeps, PLL register scans, analog register dumps and diffs, the receive noise floor.
- `apps/wpan/tools/interop.py` and `iq_dump.py`: two-board interop runs and raw captures.
- The pcap bench check: `apps/pcap/tools/esdr_pcap.py -w` on the badge, then tshark, with 802.15.4 from
  `apps/wpan` on an S3 (`wpan on`, `wpan set chan 25`, `wpan tx 400 20 20`). The test frames'
  bytes follow from their counter, so every wrong symbol shows.

<!-- nav-start -->
Previous: [Code placement](code-placement.md) · Up: [Reference](index.md) · Next: [ZigBit reference](zigbit.md)
<!-- nav-end -->
