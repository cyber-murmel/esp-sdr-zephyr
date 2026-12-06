# Rate measurements

<!-- nav-start -->
Previous: [Coexistence measurements](coexistence-measurements.md) · Up: [Reference](index.md) · Next: [Ring measurements](ring-measurements.md)
<!-- nav-end -->

This log holds the detail behind [Sample rates per board](../samples/rates.md): every receive and transmit figure per board, the derived values, the conflicting figures and the open measurements. The summary comes first, then one entry per board and topic.

## Summary

| Result | Board | Value | Grade | Entry |
|---|---|---|---|---|
| Gapless receive into RAM | XIAO ESP32S3 | 16 MS/s, 10+10 bit | M | [XIAO ESP32S3](#xiao-esp32s3) |
| Gapless receive into RAM | XIAO ESP32C6 | 80 MS/s, 10+10 bit sent as int8 | M | [XIAO ESP32C6](#xiao-esp32c6) |
| Gapless receive into RAM | ESP32-C5-Zero | 40 MS/s, 4+4 bit | M | [ESP32-C5-Zero](#esp32-c5-zero) |
| Gapless receive into RAM | S31 CoreBoard | 80 MS/s, 4+4 bit | M | [S31 CoreBoard](#esp32-s31-function-coreboard) |
| Gapless over Ethernet | S31 CoreBoard | 80 MS/s of 4+4 bit, 10 min, 0 lost | M | [S31 CoreBoard](#esp32-s31-function-coreboard) |
| Gapless over USB high speed | S31 CoreBoard, VIEWE ES31S | 20 MS/s | M | [S31 CoreBoard](#esp32-s31-function-coreboard) |
| Transmit over Ethernet | S31 CoreBoard | 20 MS/s clean, 40 MS/s marginal | M | [Transmit margin](#transmit-over-ethernet-margin) |
| Transmit over USB | XIAO ESP32S3, C6, C5 | 400, 125 and 125 kS/s | M | [Transmit per board](#transmit-per-board) |
| Paced receive ceiling | ESP32-C6 | about 4.7 MS/s | S | [Conflicting figures](#conflicting-figures) |

## Receive per board

### XIAO ESP32S3

- Gapless into RAM: 16 MS/s, 10+10 bit, three-bank ring (measured); 4 MS/s with `RING_BOX4`, gapless for minutes (measured).
- On chip in real time: FIR output 500 to 15.625 kS/s, gapless (measured).
- Best link without Ethernet: USB full speed, vendor bulk (osmosdr): 500 kS/s of 8 or 4-bit I/Q, gapless in 5 s runs; 250 kS/s of 16 bit for 60 s (measured).
- The USB network carries only 0.204 MS/s of raw snapshots, not gapless (measured).
- The ESP32-S3-DevKitC has the same chip: no rate is measured on the DevKitC itself.

### XIAO ESP32C6

- Gapless into RAM: 80 MS/s, 10+10 bit sent as int8, gapless at the radio for 120 s (measured); burst gating keeps 1.07 to 1.87 MS/s (derived).
- On chip in real time: paced receive, boxcar of 80 MHz inputs, about 4.7 MS/s (stated).
- Best link without Ethernet: USB-Serial-JTAG, 250 kS/s of 8-bit I/Q, 125 kS/s of 16 bit (stated).

### ESP32-C5-Zero

- Gapless into RAM: 40 MS/s, 4+4 bit, 40 MB/s for 40 s, none skipped (measured).
- On chip in real time: after box16 and a CIC, at most 312.5 kS/s (derived).
- Best link without Ethernet: USB-Serial-JTAG, 250 kS/s of 8-bit I/Q for 60 s without an index jump (measured).

### ESP32-S31 Function CoreBoard

- Diagnostic bus: 40 MS/s, 8+8 bit, 60 s at each of 40, 20, 10 and 5 MS/s gapless (measured); 80 MS/s, 4+4 bit (`wide4`) (measured).
- Dump-engine ring: 20 MS/s, 10+10 bit, 99.995 % of the words in 1 s (measured).
- On chip in real time: decimated up to 250 kS/s, gapless; 2 MS/s from a 10 MS/s ring, gapless for 10 s (measured).
- Gigabit Ethernet, VITA 49.2 over UDP: 20 and 40 MS/s of 8+8 bit for 30 s, 0 lost (measured).
- The same over Ethernet: 80 MS/s of 4+4 bit on the two-core image for 10 min, 0 lost (measured); the one-core image loses 21 % at 80 MS/s and 31 % at 40 MS/s (measured).
- Best link without Ethernet: USB high speed, vendor bulk (osmosdr), 20 MS/s for 300 s at 40.157 MB/s (measured).

### VIEWE ES31S

- Gapless into RAM: as the CoreBoard where the pads allow. The diagnostic bus uses the panel's data lines, GPIO 2 to 17, which leaves the display dark.
- 20 MS/s over USB gapless (measured), with the same osmosdr app as on the CoreBoard.
- Display stream of 0.8 ms snapshots at 20 MS/s: 8.4 to 9.8 MS/s (derived), not gapless.
- On chip in real time: not measured on this board.

### MCH2022 badge

- No gapless path. Snapshots at 80, 40 or 16 MS/s (stated); raw rate 5.41 MS/s at 2 MS/s decimation (derived).
- CIC decimation of snapshots of 16380 samples: 676, 419, 238 and 65 kS/s out at 2 MS/s, 1 MS/s, 500 kS/s and 125 kS/s (derived), not gapless.
- Not gapless. Through the FPGA and the RP2040 over USB full speed: 449.6 kS/s at 2 MS/s; framed UART at 5 Mbaud: 178.9 kS/s (measured).

### WHY2025 badge

- Gapless into RAM: as the XIAO ESP32C6: the radio is the C6's.
- On chip in real time: the P4 channelizer dropped nothing at 8 MB/s kept (measured).
- Best link without Ethernet: USB high speed through the P4, 2 MS/s gapless in 5 s runs, 4.0 MB/s (measured).
- The C6 reaches the P4 over SDIO (11.6 MB/s raw) or UART.

## Transmit per board

- **XIAO ESP32S3:** loop transmit, 80 or 40 MS/s, gapless for periodic content (measured). `esp_sdr_tx_dac_play_gen()`, 40 MS/s, gapless; 500 kS/s generated on chip, gapless (measured). USB network (CDC-NCM): 8-bit 400 kS/s, 100 % on air (measured); osmosdr over USB full speed: 250 kS/s for 66 s without an underrun (measured).
- **XIAO ESP32C6:** no loop transmit, the library has no dump-engine loop transmit for the C6. Paced transmit, DAC up to 250 kS/s (stated). USB-Serial-JTAG: 125 kS/s is reliable, at 250 kS/s about 10 % arrives late (measured).
- **ESP32-C5-Zero:** loop or repeat, 80 or 40 MS/s, about 80 MS/s measured as cycles (measured). Paced transmit: library poll up to 1.35 MS/s, tight loop 8 MS/s (stated); DAC 500 kS/s in osmosdr serial (stated). 125 kS/s is the reliable rate; USB OUT delivers about 239 kS/s when 250 kS/s is asked; 250 kS/s "keeps up" in one source and "starves" in another (measured, conflicting).
- **S31 CoreBoard:** loop, 80, 40 or 20 MS/s, about 80 MS/s (measured). Paced transmit: 250 kS/s with interpolation 4 exact for 1 s; tight loop 2 MS/s exact, 5 MS/s with a few late writes (measured). Gigabit Ethernet: 20 MS/s clean, 40 MS/s marginal ([Transmit over Ethernet margin](#transmit-over-ethernet-margin)). No transmit app over USB high speed: [osmosdr](../../apps/osmosdr/doc/s31.rst) is receive only.
- **VIEWE ES31S:** as the CoreBoard (same chip), not measured on this board. Paced buffer, DAC up to 1 MHz per word, 2 MHz with the SMP block path (stated; the earlier figure was 1 MHz), 187 kS/s (derived). Over USB: not measured.
- **MCH2022 badge:** no transmit.
- **WHY2025 badge:** no loop transmit (the C6 has none). The C6's paced transmit, 250 kS/s (stated). USB high speed through the P4, forwarded to the C6: 250 kS/s (stated); SDIO from the P4 to the C6: 250 kS/s (measured).
- **ESP32-S3-DevKitC:** as the XIAO ESP32S3, not measured on the DevKitC itself.

## Transmit over Ethernet margin

The regression test judges a transmit run over Ethernet by a margin: at most 2 underruns, at most 2 resyncs and at most 10 parts per million of its samples late or lost (`MARGIN_EVENTS`, `MARGIN_PPM`, see [Testing](testing.md)). A late or underrun sample is one the DAC wanted before the host or the CPU delivered it.

- 20 MS/s stays within the margin: clean (measured).
- 40 MS/s is marginal, over the margin and reported, not judged.
- `vrt_tx` for 30 s had 30 underruns, 7 resyncs and 249,683 late words.
- Soapy CS8 for 20 s had 5 underruns and 2 resyncs.
- Soapy CF32 for 20 s had 9 underruns and 3 resyncs.

The transmit stream library is in [Transmit stream library](txs.md).

## Paced streams: setups and history

Setups and chronology behind [Paced streams](../samples/paced.md).

- **S31 setup:** the VIEWE board, with rfprobe and `tests/integration/esp_sdr_tx_paced_api`, heard on a XIAO ESP32-S3 a few cm away (`tmp/s31/tx/paced4.py` to `paced6.py` in the workspace). The panel run used MicroPython and `tmp/s31/tx/mp9.py`.
- **IRAM runs:** rfprobe's loops and input callback ran from flash and saw late writes now and then, up to 2255 cycles (7 us) with interrupts locked. The block path's first rfprobe run had the same (late_max 2170 to 2556) although its poll is in IRAM: the `tx dc` loop and `dc_input` were still in flash, the fill core's fetches sharing that cache.
- `tx dc` now runs both from IRAM (`tx_dc_run`, `dc_input`); not yet re-measured. The same loop in IRAM shows none in 40 s.
- **The 255 us glitch:** this is how the C6's paced receive behaved in the channel mode of pcap (`lib/esp_sdr/src/esp_sdr_paced.c`) before the block fill. Filled a quarter block a call, it was a glitch every 255 us.
- It was found in raw samples dumped from the badge: 158 of the gaps between spikes were 255 us.
- It broke one 802.15.4 symbol in about seventy (frames of the S3's software radio: 24 to 29 % decoded at any gain, the rest with one or two symbols wrong at a high LQI) and most Bluetooth LE packets.

## C5 bench setup

The second source of the C5 transmit dispute ([Host-fed transmit](../samples/transports.md#host-fed-transmit)) is a bench with one C5-Zero and a XIAO ESP32-C6 at the other end of a 30 dB coax attenuator. Neither source is dated.

## Link registers

- The SDIO link of the WHY2025 badge's C6 takes a host restart through bit 0 of the host's register 0x08C: the radio drops the send queue and starts its counters again (`apps/osmosdr/src/serial/link_sdio.c`).

## Tuning range

The old table of this page held the tuning range; the figures are on [Tuning](../radio/tuning.md) with their log in [Tuning bench](tuning-measurements.md). What the table stated:

- **ESP32-S3:** direct, PLL locks on air 2180 to 2793 MHz; VCO window (no -ERANGE) 2193 to 2781 MHz. 5/6 divider below 2210 MHz: LO 1817 MHz on air, 1828 MHz without -ERANGE; about 1865 MHz per the crystal calibration. Whole LO: 1817 to 2793 MHz on air, 1828 to 2781 MHz without -ERANGE; Scan grid 1840 to 2780 MHz. -ERANGE checked; one LO for RX and TX, TX also through the divider.
- **ESP32-C6:** direct, PLL locks on air 2128 to at least 2856 MHz; VCO window 2140 to 2884 MHz. Divider below 2210 MHz (`RFPLL_LO_DIV`, 0x62:16): LO 1774 MHz on air, 1784 MHz without -ERANGE; about 1775 MHz per the crystal calibration. Whole LO: 1774 to at least 2856 MHz on air, 1784 to 2884 MHz without -ERANGE; WHY2025 Scan 1800 to 2890 MHz. -ERANGE checked; one divider selector feeds RX and TX; paced TX 2400 to 2500 MHz.
- **ESP32-C5:** no divider, no PLL lock flag: -ERANGE outside the measured windows 2150 to 2716 and 4734 to 5900 MHz. The PHY tunes any MHz from 2400, below it through the offset call; 5 GHz path from 4500 MHz; LO at 2433, 2444, 5190 and 5200 MHz checked on Wi-Fi snapshots; paced TX in the same windows.
- **ESP32-S31:** no divider: 2200 to some 2900 MHz; -ERANGE below 2200 MHz. VIEWE Scan 2205 to 2870 MHz, about 1 LO in 100 refused at random. TX chain 2200 to 2900 MHz (stated).
- **ESP32 (MCH2022 badge):** divider below 2210 MHz in the code; no -ERANGE (PLL status not mapped); range not measured.
- **ESP32-P4 (WHY2025 badge, transport only):** no radio; it uses the C6's.
- The S31 also transmits a carrier from the PHY's tone generator ([Carrier](../samples/transmit.md#carrier)).

## Rate sources

Each number lives on the pages below, with its date and setup; code paths name the header or source file that states a limit.

- **ESP32-S3, tuning:** [Tuning](../radio/tuning.md) (VCO window and lock limits, bench 2026-10-09); [Crystal calibration](../radio/crystal-calibration.md) (about 1865 MHz); Scan in [micropython](../../apps/micropython/README.rst) (2026-11-10); `lo_tuning` in [Testing](testing.md); `include/esp_sdr/esp_sdr.h`, `lib/esp_sdr/src/esp_sdr.c`.
- **ESP32-S3, capture:** [Snapshots](../samples/snapshots.md); [Gapless receive](../samples/rings.md); [capture](../../samples/capture/README.rst); [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst); [osmosdr](../../apps/osmosdr/README.rst); [chancap](../../apps/chancap/README.rst); [pcap internals](../apps/pcap-internals.md); `include/esp_sdr/esp_sdr_ring.h`.
- **ESP32-S3, loop transmit:** [Transmit](../samples/transmit.md); [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst); [osmosdr](../../apps/osmosdr/README.rst); [IEEE 802.15.4](../modem/ieee802154.md); [Testing](testing.md); `include/esp_sdr/esp_sdr_tx.h`, `include/esp_sdr/esp_sdr_ring.h`.
- **ESP32-C6, tuning:** [Tuning](../radio/tuning.md) (bench 2026-10-09); [Crystal calibration](../radio/crystal-calibration.md); Scan in [micropython](../../apps/micropython/README.rst); [Paced streams](../samples/paced.md).
- **ESP32-C6, capture:** [Snapshots](../samples/snapshots.md); [Paced streams](../samples/paced.md); [Gapless receive](../samples/rings.md); [Host transports](../samples/transports.md); [osmosdr serial](../../apps/osmosdr/doc/serial.rst); [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst); [Testing](testing.md); `include/esp_sdr/esp_sdr_paced.h`, `include/esp_sdr/esp_sdr_trig.h`.
- **ESP32-C6, transmit:** [Paced streams](../samples/paced.md); [Host transports](../samples/transports.md); `include/esp_sdr/esp_sdr_tx.h`.
- **ESP32-C5:** tuning in [Tuning](../radio/tuning.md) and [Paced streams](../samples/paced.md); capture in [Snapshots](../samples/snapshots.md), [Gapless receive](../samples/rings.md), [Testing](testing.md) and `include/esp_sdr/esp_sdr_diag.h`; transmit in [Transmit](../samples/transmit.md), [Paced streams](../samples/paced.md), [Host transports](../samples/transports.md), [Testing](testing.md) and [micropython](../../apps/micropython/README.rst).
- **ESP32-S31:** tuning in [Tuning](../radio/tuning.md), Scan in [micropython](../../apps/micropython/README.rst), [osmosdr](../../apps/osmosdr/doc/s31.rst) and `lib/esp_sdr/src/esp_sdr_s31.c`; capture in [Snapshots](../samples/snapshots.md), [Gapless receive](../samples/rings.md), [Impairments](../radio/impairments.md) (one snapshot a frame near PSRAM-clock lines), `include/esp_sdr/esp_sdr_diag16.h` and `include/esp_sdr/esp_sdr_dumpring.h`; transmit in [Transmit](../samples/transmit.md), [Paced streams](../samples/paced.md), [Testing](testing.md), `include/esp_sdr/esp_sdr_replay.h` and `include/esp_sdr/esp_sdr_paced.h`.
- **ESP32 (MCH2022 badge):** `lib/esp_sdr/src/esp_sdr.c`; [MCH2022 badge](../apps/mch2022.md) (snapshot times, stream rates); [osmosdr serial](../../apps/osmosdr/doc/serial.rst); [micropython](../../apps/micropython/README.rst); `lib/esp_sdr/Kconfig`.
- **ESP32-P4:** [osmosdr on the P4](../../apps/osmosdr/doc/p4.rst); [Host transports](../samples/transports.md); [pcap internals](../apps/pcap-internals.md); [micropython](../../apps/micropython/README.rst).

## Derived values

- S3 Scan: 64 hops of 8192 samples in 0.54 s a sweep give 0.97 MS/s; in 0.65 s with the display, 0.81 MS/s.
- S3 decimated snapshots: 200 kS/s times 30 % coverage gives 60 kS/s.
- S3 `esp_sdr_tx_play_for()`: a 1.35 us hole is 108 samples at 80 MS/s, so 16380 / 16488 x 80 = 79.5 MS/s; at 40 MS/s it is 54 samples, 39.87 MS/s.
- C6 snapshots: 52 x 16320 = 0.85 MS/s; ceiling 16320 / (4 ms + 0.205 ms), about 3.9 MS/s; through the bridge 5.6 x 16320 = 91 kS/s.
- C6 gapless: the samples kept in a 20 s survey (21.3 M and 37.4 M at 80 MS/s, 42.0 M and 46.1 M at 40 MS/s) divided by 20 s. Reading the figures per survey matches the 2.2 M a second at 40 MS/s the P4 measured; the source does not confirm it.
- C5 diagnostic-bus ring: 40 MS/s / 16 (box16) / 8 (CIC) = 312.5 kS/s.
- C5 loop transmit restarted from the CPU: 16383 / (16383 + 37) x 80 = 79.8 MS/s.
- S31 display stream: 0.42 x 20 = 8.4 MS/s and 0.49 x 20 = 9.8 MS/s.
- S31 paced buffer: 26628 pairs / (0.1065 s + 0.036 s) = 187 kS/s.
- ESP32: a snapshot cycle (capture, CIC, packing) takes 3025, 2436, 2138 and 1905 us at 2 MS/s, 1 MS/s, 500 kS/s and 125 kS/s; its outputs, 16380 / m - 3, are 2044, 1020, 508 and 124 samples (`include/esp_sdr/esp_sdr_rx.h`). Raw: 16380 / 3.025 ms = 5.41 MS/s.

## Conflicting figures

Each disagreement has one home, named here.

- **C5 transmit at 250 kS/s:** home [Host-fed transmit](../samples/transports.md#host-fed-transmit). "Keeps up on the C5" against "starves on the C5 too". [Radio comparison](../radio/comparison.md) shows 125 kS/s as the reliable rate, on which both sources agree.
- **MCH2022 triggered snapshot:** [Operating modes](../samples/modes.md) lists the ESP32 for triggered snapshots, but no other page describes a trigger on it.
- **MCH2022 USB full speed:** 449.6 kS/s at 2 MS/s, some 900 kB/s, against about 700 kB/s of osmosdr serial's blocks for the fast line with the link bitstream ([MCH2022 badge](../apps/mch2022.md)).
- **C6 paced receive ceiling:** about 4.7 MS/s gapless ("nothing else in the loop", `esp_sdr_paced.h`) against [Paced streams](../samples/paced.md), where 2.5 MS/s leaves 3 % late and 3.2 MS/s does not fit.
- **S3 low LO edge:** home [Tuning](../radio/tuning.md#conflicting-figures): 1817 and 1828 MHz (`esp_sdr.h`), about 1865 MHz (crystal calibration), 1840 MHz (Scan grid).
- **S3 high LO edge:** the S3 locks up to 2793 MHz, yet the C6 measurement had the S3 transmitter reach at least 2856 MHz. These may be different boards; the sources do not say.
- **S31 high edge:** "some 2900" MHz stated, 2870 MHz reached by the VIEWE Scan.

## Not measured

- The ESP32 chip's LO range, and the C5's edges (no sweep, no lock flag). The C5's 1900 MHz direct step ([capture](../../samples/capture/README.rst)) is not shown to receive.
- The average of a pure snapshot cycle on every chip, of S3 `esp_sdr_tx_play()` and `esp_sdr_tx_sweep()`, and of a single S31 loop transmit pass. The restart hole was measured on the C5 only.
- The C6 snapshot ceiling (3.9 MS/s is derived); the 52 a second were limited by the traffic on air.

## Open measurements

- DevKitC: no rate is documented for the DevKitC itself; the XIAO ESP32S3 figures are the same chip.
- VIEWE ES31S: no figure for on-chip processing, for transmit over USB or for the dump-engine ring (the diagnostic-bus ring needs the panel's pads).
- ESP32-S31: no transmit app exists for USB high speed.
- ESP32-C5: the conflict about 250 kS/s of USB transmit is not settled.
- Ethernet is measured on the S31 CoreBoard only. No other board has an Ethernet path in the repository.
- WHY2025: gapless rate of the full C6 80 MS/s ring through the P4 to the host; only the burst-gated 3.9 M pairs/s and the 2 MS/s paced path are measured.
- Open cells of [Radio comparison](../radio/comparison.md): the RX to TX and TX to RX switch times of the C5 (half duplex only), the C6, the C6 behind the P4 and the S31 outside a vrt_49_2 run (the S3 and the S31 vrt_49_2 times are measured); the Wi-Fi rate of every chip.
- The sample format of the MCH2022 badge's snapshots on chip (over the serial links it is CS8); whether the MCH2022 ESP32 has a triggered snapshot.
- The CPU cost of the P4's decoders and of the C6 behind the P4 outside burst gating; the C5 and S31 channelizer; the C6 behind the P4 decimated cycles; the `link` throughput and the MicroPython figures of the standalone apps.

<!-- nav-start -->
Previous: [Coexistence measurements](coexistence-measurements.md) · Up: [Reference](index.md) · Next: [Ring measurements](ring-measurements.md)
<!-- nav-end -->
