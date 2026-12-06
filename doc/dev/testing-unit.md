# Testing: unit tests

<!-- nav-start -->
Previous: [Testing](testing.md) · Up: [Testing](testing.md) · Next: [Testing: host tests](testing-host.md)
<!-- nav-end -->

This page lists the ztest suites by area and what each checks. Read it when you add or run a unit test. It belongs to [Testing](testing.md).

## Unit tests

### Suites

Each table lists the ztest suites of one area and what they check.

#### Radio, DSP and sample paths

| Suite | Covers |
|---|---|
| `iq_pack` | the `vrt_49_2` S3 app's I/Q packing |
| `vrt_49_2_s3` | the `vrt_49_2` S3 build (`src/s3/`): the replies and esp_sdr calls for command packets of the receive and transmit stream, the ignored input, and the receive stream's context and data packets, against golden bytes (`golden.h`) |
| `diag_dsp` | the diagnostic-bus ring's box16 and CIC decimator, bit-exact against naive references |
| `dsp` | the shared signal processing helpers of `esp_sdr_dsp.h`: windows, sinc, the Kaiser window's I0 and beta, the FFT against a direct DFT, whole-cycle tones |
| `lte` | the LTE crystal calibration's estimator and temperature model (below) |
| `chancap_dsp` | the channelized + burst-gated capture's filter bank, decimator bank and detector, against a direct floating point model: tones per channel, rejection, the decimator, the detector |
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

#### LoRa

| Suite | Covers |
|---|---|
| `lora_phy` | the soft LoRa receiver (`lib/lora`): the coding chain against vectors of `apps/lora/tools/lora_ref.py` (`tests/unit/lora_phy/gen_vectors.py`), synthetic frames with carrier, timing and sample clock offsets and noise, and the five SX1280 recordings of `tests/host/data/lora` |

With `LORA_MATRIX_DIR` set to a directory of the 18 capture matrix recordings (`.cs16` and `.json`, not in the repository), `lora_phy` also decodes those. With `LORA_SWEEP` set it prints the frame success over SNR of one configuration, to compare with `tests/unit/lora_phy/sweep.py` (lora_ref.py's receivers).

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
| `ubertooth_specan` | its spectrum analyzer |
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

The other pages of this set: [Testing: host tests](testing-host.md), [Testing: integration tests](testing-integration.md), [Testing: regression tests](testing-regression.md), [Testing: bench apps](testing-bench.md) and [Testing: smoke tests, CI and other tools](testing-ci.md).

<!-- nav-start -->
Previous: [Testing](testing.md) · Up: [Testing](testing.md) · Next: [Testing: host tests](testing-host.md)
<!-- nav-end -->
