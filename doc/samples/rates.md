# Sample rates per board

<!-- nav-start -->
Previous: [Paced streams](paced.md) · Up: [Samples in and out](index.md) · Next: [Host transports](transports.md)
<!-- nav-end -->

This page compares the sample rates of every board for two jobs: work done on the chip itself,
limited by CPU and memory speed, and gapless streaming to a host. The first two tables give the
best figure per board. The later sections, moved here from [Samples in and out](index.md), give every
path chip by chip with its Kconfig option, tuning range and sources.

Each value carries a tag: *measured* (a run on a board), *derived* (arithmetic on other figures) or
*stated* (a limit given by the code or a page, not a run). "No Ethernet" means the board has no
Ethernet port or no driver for it in this repository. "Not measured" means the docs hold no figure.
Terms are in the [Glossary](../glossary.md). A rate in MS/s is millions of complex samples a
second; a bit count such as 8+8 is I bits plus Q bits.

## Receive

| Board (chip) | Gapless receive into RAM | Processed on chip in real time | Gapless to the host over Ethernet | Best gapless link to the host without Ethernet |
|---|---|---|---|---|
| XIAO ESP32S3 (ESP32-S3) | 16 MS/s, 10+10 bit, three-bank ring (measured); 4 MS/s with `RING_BOX4`, gapless for minutes (measured). [Gapless receive](rings.md), [Radio comparison](../radio/comparison.md#acquisition-modes) | FIR output 500 to 15.625 kS/s, gapless (measured). [Radio comparison](../radio/comparison.md#acquisition-modes) | No Ethernet | USB full speed, vendor bulk (osmosdr): 500 kS/s of 8 or 4-bit I/Q, gapless in 5 s runs; 250 kS/s of 16 bit for 60 s (measured). The USB network carries only 0.204 MS/s of raw snapshots, not gapless (measured). [Host transports](transports.md), [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst) |
| ESP32-S3-DevKitC (ESP32-S3) | As the XIAO ESP32S3 (same chip). No rate measured on the DevKitC itself. | As the XIAO ESP32S3 (same chip) | No Ethernet | As the XIAO ESP32S3 (same chip). Not measured on the DevKitC. |
| XIAO ESP32C6 (ESP32-C6) | 80 MS/s, 10+10 bit sent as int8, gapless at the radio for 120 s (measured); burst gating keeps 1.07 to 1.87 MS/s (derived). [Gapless receive](rings.md), [Burst gating by the IQ estimator](rings-c6.md#burst-gating-by-the-iq-estimator) | Paced receive, boxcar of 80 MHz inputs, about 4.7 MS/s (stated). [Paced streams](paced.md) | No Ethernet | USB-Serial-JTAG: 250 kS/s of 8-bit I/Q, 125 kS/s of 16 bit (stated). [Host transports](transports.md#serial-links) |
| ESP32-C5-Zero (Waveshare, ESP32-C5) | 40 MS/s, 4+4 bit, 40 MB/s for 40 s, none skipped (measured). [Gapless receive](rings.md) | After box16 and a CIC, at most 312.5 kS/s (derived). [Derived values](#derived-values) | No Ethernet | USB-Serial-JTAG: 250 kS/s of 8-bit I/Q for 60 s without an index jump (measured). [Host transports](transports.md#serial-links) |
| ESP32-S31 Function CoreBoard (ESP32-S31) | Diagnostic bus: 40 MS/s, 8+8 bit, 60 s at each of 40, 20, 10 and 5 MS/s gapless (measured); 80 MS/s, 4+4 bit (`wide4`) (measured). Dump-engine ring: 20 MS/s, 10+10 bit, 99.995 % of the words in 1 s (measured). [Gapless receive](rings.md) | Decimated on chip up to 250 kS/s, gapless; 2 MS/s from a 10 MS/s ring, gapless for 10 s (measured). [Gapless receive](rings.md) | Gigabit Ethernet, VITA 49.2 over UDP: 20 and 40 MS/s of 8+8 bit for 30 s, 0 lost (measured); 80 MS/s of 4+4 bit on the two-core image for 10 min, 0 lost (measured); the one-core image loses 21 % at 80 MS/s and 31 % at 40 MS/s (measured). [vrt_49_2](../../apps/vrt_49_2/README.rst), [Host transports](transports.md) | USB high speed, vendor bulk (osmosdr): 20 MS/s for 300 s at 40.157 MB/s (measured). [osmosdr](../../apps/osmosdr/doc/s31.rst) |
| VIEWE ES31S (ESP32-S31) | As the CoreBoard where the pads allow: the diagnostic bus uses the panel's data lines, GPIO 2 to 17, which leaves the display dark; 20 MS/s over USB gapless (measured). Display stream of 0.8 ms snapshots at 20 MS/s: 8.4 to 9.8 MS/s (derived), not gapless. [Gapless receive](rings-s31-diag.md#viewe-board), [Radio comparison](../radio/comparison.md#acquisition-modes) | Not measured on this board | No Ethernet | USB high speed, vendor bulk (osmosdr), the same app as on the CoreBoard. Rate on this board: 20 MS/s over USB gapless (measured). [osmosdr](../../apps/osmosdr/doc/s31.rst) |
| MCH2022 badge (ESP32) | No gapless path. Snapshots at 80, 40 or 16 MS/s (stated); raw rate 5.41 MS/s at 2 MS/s decimation (derived). [Radio comparison](../radio/comparison.md#acquisition-modes), [MCH2022 badge](../apps/mch2022.md) | CIC decimation of snapshots of 16380 samples: 676, 419, 238 and 65 kS/s out at 2 MS/s, 1 MS/s, 500 kS/s and 125 kS/s (derived), not gapless | No Ethernet | Not gapless. Through the FPGA and the RP2040 over USB full speed: 449.6 kS/s at 2 MS/s; framed UART at 5 Mbaud: 178.9 kS/s (measured). [Host transports](transports.md), [MCH2022 badge](../apps/mch2022.md) |
| WHY2025 badge (ESP32-P4 and ESP32-C6) | As the XIAO ESP32C6: the radio is the C6's. [Gapless receive](rings.md) | The P4 channelizer dropped nothing at 8 MB/s kept (measured). [Radio comparison](../radio/comparison.md#acquisition-modes) | No Ethernet | USB high speed through the P4: 2 MS/s gapless in 5 s runs, 4.0 MB/s (measured). The C6 reaches the P4 over SDIO (11.6 MB/s raw) or UART. [Host transports](transports.md), [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst) |

Legend:

- {term}`Gapless <gapless>` means no sample is lost between the first and the last of a run.
  A {term}`ring` is the memory a gapless stream flows through; the {term}`dump engine` and the
  {term}`diagnostic bus` fill it.
- "10+10 bit" and "8+8 bit" are I bits plus Q bits of one {term}`sample`.
- {term}`Burst gating <burst gating>` keeps only the windows above the noise, so its kept rate
  is a fraction of the 80 MS/s the radio runs at. {term}`Paced <paced>` receive reads one sample at a
  time from the CPU.
- A {term}`CIC` filter lowers the {term}`sample rate`; box16 is a boxcar of 16.
- The {term}`USB network <USB network>` is CDC-NCM; a {term}`snapshot` is taken in one shot.

## Transmit

| Board (chip) | Gapless transmit from memory | Generated or processed on chip in real time | Gapless from the host over Ethernet | Best link from the host without Ethernet |
|---|---|---|---|---|
| XIAO ESP32S3 (ESP32-S3) | Loop transmit, 80 or 40 MS/s, gapless for periodic content (measured). [Transmit](transmit.md) | `esp_sdr_tx_dac_play_gen()`, 40 MS/s, gapless; 500 kS/s generated on chip, gapless (measured). [Radio comparison](../radio/comparison.md#acquisition-modes) | No Ethernet | USB network (CDC-NCM): 8-bit 400 kS/s, 100 % on air (measured); osmosdr over USB full speed: 250 kS/s for 66 s without an underrun (measured). [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst), [Host transports](transports.md) |
| ESP32-S3-DevKitC (ESP32-S3) | As the XIAO ESP32S3 (same chip). Not measured on the DevKitC itself. | As the XIAO ESP32S3 (same chip) | No Ethernet | As the XIAO ESP32S3 (same chip). Not measured on the DevKitC. |
| XIAO ESP32C6 (ESP32-C6) | None: the library has no dump-engine loop transmit for the C6. [Transmit](transmit.md) | Paced transmit, DAC up to 250 kS/s (stated). [Paced streams](paced.md) | No Ethernet | USB-Serial-JTAG: 125 kS/s is reliable, at 250 kS/s about 10 % arrives late (measured). [Host transports](transports.md#host-fed-transmit) |
| ESP32-C5-Zero (Waveshare, ESP32-C5) | Loop or repeat, 80 or 40 MS/s, about 80 MS/s measured as cycles (measured). [Transmit](transmit.md) | Paced transmit: library poll up to 1.35 MS/s, tight loop 8 MS/s (stated); DAC 500 kS/s in osmosdr serial (stated). [Paced streams](paced.md) | No Ethernet | 125 kS/s is the reliable rate; USB OUT delivers about 239 kS/s when 250 kS/s is asked; 250 kS/s "keeps up" in one source and "starves" in another (measured, conflicting). [Host transports](transports.md#host-fed-transmit), [Conflicting figures](#conflicting-figures) |
| ESP32-S31 Function CoreBoard (ESP32-S31) | Loop, 80, 40 or 20 MS/s, about 80 MS/s (measured). [Transmit](transmit.md) | Paced transmit: 250 kS/s with interpolation 4 exact for 1 s; tight loop 2 MS/s exact, 5 MS/s with a few late writes (measured). [Paced streams](paced.md) | Gigabit Ethernet, VITA 49.2 over UDP: 20 MS/s clean, 40 MS/s is marginal, over the test margin: `vrt_tx` 30 s had 30 underruns, 7 resyncs and 249,683 late words; Soapy CS8 20 s 5 underruns and 2 resyncs; Soapy CF32 20 s 9 underruns and 3 resyncs (measured). [Host transports](transports.md), [Transmit stream library](../dev/txs.md) | No transmit app: [osmosdr](../../apps/osmosdr/doc/s31.rst) is receive only |
| VIEWE ES31S (ESP32-S31) | As the CoreBoard (same chip). Not measured on this board. | Paced buffer, DAC up to 1 MHz per word, 2 MHz with the SMP block path (stated; the earlier figure was 1 MHz), 187 kS/s (derived). [Paced streams](paced.md) | No Ethernet | Not measured |
| MCH2022 badge (ESP32) | None: no transmit. | None | No Ethernet | None |
| WHY2025 badge (ESP32-P4 and ESP32-C6) | None (the C6 has no loop transmit). | The C6's paced transmit, 250 kS/s (stated). [Paced streams](paced.md) | No Ethernet | USB high speed through the P4, forwarded to the C6: 250 kS/s (stated); SDIO from the P4 to the C6: 250 kS/s (measured). [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst) |

Legend:

- {term}`Loop transmit <loop transmit>` repeats a waveform held in memory; it is gapless but periodic.
- {term}`Paced <paced>` transmit writes one sample at a time from the CPU, so its rates are low.
- The {term}`USB network <USB network>` is CDC-NCM.
- A "late" or "underrun" means the DAC wanted a sample the host or the CPU had not delivered yet.
- The margin of the regression test is: a transmit run over Ethernet passes with at most 2
  underruns, at most 2 resyncs and at most 10 parts per million of its samples late or lost
  (`MARGIN_EVENTS`, `MARGIN_PPM`, see [Testing](../dev/testing.md)). The test judges 20 MS/s this
  way and 20 MS/s stays within it. 40 MS/s is marginal, over that margin and reported, not judged:
  `vrt_tx` 30 s had 30 underruns, 7 resyncs and 249,683 late words; Soapy CS8 20 s 5 underruns and
  2 resyncs; Soapy CF32 20 s 9 underruns and 3 resyncs (see [txs.md](../dev/txs.md)).

## Open measurements

- DevKitC: no rate is documented for the DevKitC itself; the XIAO ESP32S3 figures are the same chip.
- VIEWE ES31S: no figure for on-chip processing, for transmit over USB or for the dump-engine ring
  (the diagnostic-bus ring needs the panel's pads).
- ESP32-S31: no transmit app exists for USB high speed ([osmosdr](../../apps/osmosdr/doc/s31.rst) is receive only).
- ESP32-C5: the conflict about 250 kS/s of USB transmit (see below) is not settled.
- Ethernet is measured on the S31 CoreBoard only. No other board has an Ethernet path in the
  repository.
- Average of a pure snapshot cycle on every chip, of S3 `esp_sdr_tx_play()` and `esp_sdr_tx_sweep()`,
  and of a single S31 loop transmit pass (see "Not measured" below).
- WHY2025: gapless rate of the full C6 80 MS/s ring through the P4 to the host; only the burst-gated
  3.9 M pairs/s and the 2 MS/s paced path are measured.
- Open cells of [Radio comparison](../radio/comparison.md): the RX to TX and TX to RX switch times of
  the C5 (half duplex only), the C6, the C6 behind the P4 and the S31 outside a vrt_49_2 run (the S3
  and the S31 vrt_49_2 times are measured); the Wi-Fi rate of every chip; the sample format of the
  MCH2022 badge's snapshots on chip (over the serial links it is CS8); whether the MCH2022 ESP32 has a triggered snapshot
  ([Operating modes](modes.md) lists it, no page describes it); the CPU cost of the P4's decoders
  and of the C6 behind the P4 outside burst gating; the C5 and S31 channelizer; the C6 behind the P4
  decimated cycles; the `link` throughput and the
  MicroPython figures of the standalone apps.

## Rates per chip

This table holds the tuning range: where the PLL locks and the LO reaches, not the 100 to 6000 MHz
the API accepts. The rates moved to [Radio comparison](../radio/comparison.md#acquisition-modes),
whose legend explains how a cell line reads (**path: instantaneous / average**: the rate at which a
path moves samples while it runs, and the samples delivered over a whole run, gaps included, per
second; "nm" means not measured). Instantaneous rates are the rates a path is set to. Averages and
run results were measured unless marked *(derived)*, arithmetic on other figures, or *(stated)*, a
limit given by the code or a page rather than a run.

The capture and transmit columns of this table, with their values unchanged, moved to the
acquisition tabs of [Radio comparison](../radio/comparison.md#acquisition-modes): snapshot,
triggered snapshot, stream and paced stream, each with the receive and transmit sides, the formats
and the switch times. What stays here is the tuning range.

| Chip | Tuning range |
|---|---|
| ESP32-S3 | Direct: PLL locks on air 2180 to 2793 MHz; VCO window (no -ERANGE) 2193 to 2781 MHz<br>5/6 divider below 2210 MHz: LO 1817 MHz on air, 1828 MHz without -ERANGE; about 1865 MHz per the crystal calibration<br>Whole LO: 1817 to 2793 MHz on air, 1828 to 2781 MHz without -ERANGE; Scan grid 1840 to 2780 MHz<br>-ERANGE checked; one LO for RX and TX, TX also through the divider |
| ESP32-C6 | Direct: PLL locks on air 2128 to at least 2856 MHz; VCO window 2140 to 2884 MHz<br>Divider below 2210 MHz (`RFPLL_LO_DIV`, 0x62:16): LO 1774 MHz on air, 1784 MHz without -ERANGE; about 1775 MHz per the crystal calibration<br>Whole LO: 1774 to at least 2856 MHz on air, 1784 to 2884 MHz without -ERANGE; WHY2025 Scan 1800 to 2890 MHz<br>-ERANGE checked; one divider selector feeds RX and TX; paced TX 2400 to 2500 MHz |
| ESP32-C5 | No divider, no PLL lock flag: -ERANGE outside the measured windows 2150 to 2716 and 4734 to 5900 MHz<br>The PHY tunes any MHz from 2400, below it through the offset call; 5 GHz path from 4500 MHz; LO at 2433, 2444, 5190 and 5200 MHz checked on Wi-Fi snapshots<br> paced TX in the same windows |
| ESP32-S31 | No divider: 2200 to some 2900 MHz; -ERANGE below 2200 MHz<br>VIEWE Scan 2205 to 2870 MHz, about 1 LO in 100 refused at random<br>TX chain 2200 to 2900 MHz *(stated)* |
| ESP32 (MCH2022 badge) | Divider below 2210 MHz in the code; no -ERANGE (PLL status not mapped)<br>Range nm |
| ESP32-P4 (WHY2025 badge, transport only) | No radio; it uses the C6's |

The S31 also transmits a carrier from the PHY's tone generator ([Carrier](transmit.md#carrier)).

## Rate sources

Each number in the table lives on the pages below, with its date and setup; code paths name the
header or source file that states a limit.

| Chip | Tuning | Capture | Loop transmit |
|---|---|---|---|
| ESP32-S3 | [Tuning](../radio/tuning.md) (VCO window and lock limits, bench 2026-10-09); [Crystal calibration](../radio/crystal-calibration.md) (about 1865 MHz); Scan in [micropython](../../apps/micropython/README.rst) (2026-11-10); `lo_tuning` in [Testing](../dev/testing.md); `include/esp_sdr/esp_sdr.h`, `lib/esp_sdr/src/esp_sdr.c` | [Snapshots](snapshots.md); [Gapless receive](rings.md); [capture](../../samples/capture/README.rst); [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst); [osmosdr](../../apps/osmosdr/README.rst); [chancap](../../apps/chancap/README.rst); [pcap internals](../apps/pcap-internals.md); `include/esp_sdr/esp_sdr_ring.h` | [Transmit](transmit.md); [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst); [osmosdr](../../apps/osmosdr/README.rst); [IEEE 802.15.4](../modem/ieee802154.md); [Testing](../dev/testing.md); `include/esp_sdr/esp_sdr_tx.h`, `include/esp_sdr/esp_sdr_ring.h` |
| ESP32-C6 | [Tuning](../radio/tuning.md) (bench 2026-10-09); [Crystal calibration](../radio/crystal-calibration.md); Scan in [micropython](../../apps/micropython/README.rst); [Paced streams](paced.md) | [Snapshots](snapshots.md); [Paced streams](paced.md); [Gapless receive](rings.md); [Host transports](transports.md); [osmosdr serial](../../apps/osmosdr/doc/serial.rst); [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst); [Testing](../dev/testing.md); `include/esp_sdr/esp_sdr_paced.h`, `include/esp_sdr/esp_sdr_trig.h` | [Paced streams](paced.md); [Host transports](transports.md); `include/esp_sdr/esp_sdr_tx.h` |
| ESP32-C5 | [Tuning](../radio/tuning.md); [Paced streams](paced.md) | [Snapshots](snapshots.md); [Gapless receive](rings.md); [Testing](../dev/testing.md); `include/esp_sdr/esp_sdr_diag.h` | [Transmit](transmit.md); [Paced streams](paced.md); [Host transports](transports.md); [Testing](../dev/testing.md); [micropython](../../apps/micropython/README.rst) |
| ESP32-S31 | [Tuning](../radio/tuning.md); Scan in [micropython](../../apps/micropython/README.rst); [osmosdr](../../apps/osmosdr/doc/s31.rst); `lib/esp_sdr/src/esp_sdr_s31.c` | [Snapshots](snapshots.md); [Gapless receive](rings.md); [Impairments](../radio/impairments.md) (one snapshot a frame near PSRAM-clock lines); [osmosdr](../../apps/osmosdr/doc/s31.rst); [micropython](../../apps/micropython/README.rst); `include/esp_sdr/esp_sdr_diag16.h`, `include/esp_sdr/esp_sdr_dumpring.h` | [Transmit](transmit.md); [Paced streams](paced.md); [Testing](../dev/testing.md); `include/esp_sdr/esp_sdr_replay.h`, `include/esp_sdr/esp_sdr_paced.h` |
| ESP32 | `lib/esp_sdr/src/esp_sdr.c` | [MCH2022 badge](../apps/mch2022.md) (snapshot times, stream rates); [osmosdr serial](../../apps/osmosdr/doc/serial.rst); [micropython](../../apps/micropython/README.rst); `lib/esp_sdr/Kconfig` | [osmosdr serial](../../apps/osmosdr/doc/serial.rst); [micropython](../../apps/micropython/README.rst) |
| ESP32-P4 | [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst) | [Host transports](transports.md); [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst); [pcap internals](../apps/pcap-internals.md); [micropython](../../apps/micropython/README.rst) | [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst) |

## Derived values

- S3 Scan: 64 hops of 8192 samples in 0.54 s a sweep give 0.97 MS/s; in 0.65 s with the display,
  0.81 MS/s.
- S3 decimated snapshots: 200 kS/s times 30 % coverage gives 60 kS/s.
- S3 `esp_sdr_tx_play_for()`: a 1.35 us hole is 108 samples at 80 MS/s, so 16380 / 16488 x 80 =
  79.5 MS/s; at 40 MS/s it is 54 samples, 39.87 MS/s.
- C6 snapshots: 52 x 16320 = 0.85 MS/s; ceiling 16320 / (4 ms + 0.205 ms), about 3.9 MS/s;
  through the bridge 5.6 x 16320 = 91 kS/s.
- C6 gapless: the samples kept in a 20 s survey (21.3 M and 37.4 M at 80 MS/s, 42.0 M and
  46.1 M at 40 MS/s) divided by 20 s. Reading the figures per survey matches the 2.2 M a second at
  40 MS/s the P4 measured; the source does not confirm it.
- C5 diagnostic-bus ring: 40 MS/s / 16 (box16) / 8 (CIC) = 312.5 kS/s.
- C5 loop transmit restarted from the CPU: 16383 / (16383 + 37) x 80 = 79.8 MS/s.
- S31 display stream: 0.42 x 20 = 8.4 MS/s and 0.49 x 20 = 9.8 MS/s.
- S31 paced buffer: 26628 pairs / (0.1065 s + 0.036 s) = 187 kS/s.
- ESP32: a snapshot cycle (capture, CIC, packing) takes 3025, 2436, 2138 and 1905 us at 2 MS/s,
  1 MS/s, 500 kS/s and 125 kS/s; its outputs, 16380 / m - 3, are 2044, 1020, 508 and 124 samples
  (`include/esp_sdr/esp_sdr_rx.h`). Raw: 16380 / 3.025 ms = 5.41 MS/s.

## Conflicting figures

- **C5 transmit at 250 kS/s:** "keeps up on the C5" against "starves on the C5 too", both in
  [Host transports](transports.md#host-fed-transmit). [Radio comparison](../radio/comparison.md)
  shows 125 kS/s as the reliable rate, on which both sources agree, and notes the conflict at
  250 kS/s in its cell.
- **MCH2022 triggered snapshot:** [Operating modes](modes.md) lists the ESP32 for triggered
  snapshots, but no other page describes a trigger on it.
- **MCH2022 USB full speed:** 449.6 kS/s at 2 MS/s, some 900 kB/s, against about 700 kB/s of
  osmosdr serial's blocks for the fast line with the link bitstream ([MCH2022 badge](../apps/mch2022.md)).
- **C6 paced receive ceiling:** about 4.7 MS/s gapless ("nothing else in the loop",
  `esp_sdr_paced.h`) against [Paced streams](paced.md), where 2.5 MS/s leaves 3 % late and 3.2 MS/s
  does not fit.
- **S3 low LO edge:** 1817 and 1828 MHz (`esp_sdr.h`, [Tuning](../radio/tuning.md)), about
  1865 MHz ([Crystal calibration](../radio/crystal-calibration.md)), 1840 MHz (Scan grid).
- **S3 high LO edge:** the S3 locks up to 2793 MHz, yet the C6 measurement had the S3 transmitter
  reach at least 2856 MHz ([Tuning](../radio/tuning.md)). These may be different boards; the
  sources do not say.
- **S31 high edge:** "some 2900" MHz stated, 2870 MHz reached by the VIEWE Scan.

## Not measured

- The ESP32 chip's LO range, and the C5's edges (no sweep, no lock flag). The C5's 1900 MHz
  direct step ([capture](../../samples/capture/README.rst)) is not shown to receive.
- The average of a pure snapshot cycle on every chip, of S3 `esp_sdr_tx_play()` and
  `esp_sdr_tx_sweep()`, and of a single S31 loop transmit pass. The restart hole was measured on the C5
  only.
- The C6 snapshot ceiling (3.9 MS/s is derived); the 52 a second were limited by the traffic on air.

## Lock range

The lock range is the LO's reach on air: the PLL directly from 2210 MHz up and, below it,
through the 5/6 divider on the S3, the C6 and the ESP32; the C5 and the S31 have none.
Sources disagree on the S3's edges and the S31's high edge; all figures are kept under
"Conflicting figures" above.

<!-- nav-start -->
Previous: [Paced streams](paced.md) · Up: [Samples in and out](index.md) · Next: [Host transports](transports.md)
<!-- nav-end -->
