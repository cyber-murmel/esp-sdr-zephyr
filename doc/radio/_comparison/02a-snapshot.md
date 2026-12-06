:::{tab-item} Snapshot

A {term}`snapshot` is one capture into a bank, 256 to 16380 samples.

| Chip | Receive rates | Receive format | Transmit counterpart rates | Transmit format | Switch RX to TX | Switch TX to RX | Condition |
|---|---|---|---|---|---|---|---|
| ESP32 (MCH2022) | 80, 40, 16 MS/s (S) [details](#cmp-acq-snap-esp32) | CS8 over the serial links (S) [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) | N/A: no transmit | N/A | N/A | N/A | N/A |
| ESP32-S3 | 80, 40 or 16 MS/s (S) [details](#cmp-acq-snap-esp32-s3) | 10+10 (M) [Sample word formats](../../samples/index.md#sample-word-formats) | 80 or 40 MS/s snapshot play / nm [details](#cmp-acq-snap-esp32-s3) | 10+10, I in bits 9:0, Q in bits 19:10 (M) [Sample word formats](../../samples/index.md#sample-word-formats) | 143 to 156 us (M) [details](#cmp-acq-snap-esp32-s3) | 140 to 158 us (M) [details](#cmp-acq-snap-esp32-s3) | 50 us settle; the default switch with a retune takes about 3 ms (S) [Transmit](../../samples/transmit.md#turnaround) |
| ESP32-C5 | 80, 40, 20, 10, 8 or 4 MS/s / nm (M) [details](#cmp-acq-snap-esp32-c5) | 10+10 (D: the C6's engine with a rate field) [Snapshots](../../samples/snapshots.md#esp32-c5) | 80 or 40 MS/s, one pass / 79.8 MS/s (D) [details](#cmp-acq-snap-esp32-c5) | 10+10, I 9:0, Q 19:10 (S) [Transmit](../../samples/transmit.md#esp32-c5) | TBD (half duplex only) [The radio](../concepts.md#half-duplex) | TBD | TBD |
| ESP32-C6 | `esp_sdr_rx_capture()`, `ESDR_REQ_CAPTURE_BURST`: 80 MS/s only, up to 16380 samples / nm (S) [Snapshots](../../samples/snapshots.md#esp32-c6) | 10+10 (S, assumed: not checked against a tone) [Sample word formats](../../samples/index.md#sample-word-formats) | N/A: no dump-engine loop transmit in the library [details](#cmp-acq-snap-esp32-c6) | N/A | TBD | TBD | TBD |
| ESP32-S31 | up to 80 MS/s / VIEWE display stream 8.4 to 9.8 MS/s (D) [details](#cmp-acq-snap-esp32-s31) | 10+10 (D) [Gapless receive](../../samples/rings.md) | `esp_sdr_replay`, one pass: 80, 40 or 20 MS/s, up to 32768 words / nm [Transmit](../../samples/transmit.md#esp32-s31-loop-transmit) | 10+10, I 9:0, Q 19:10 (S) [Transmit](../../samples/transmit.md#words-and-level) | TBD | TBD | TBD |

**Details**

(cmp-acq-snap-esp32)=
**ESP32 (MCH2022)**

- Receive: `esp_sdr_rx_capture()` (Wi-Fi driver on, no `librftest.a`): 80, 40 or 16 MS/s / nm [Snapshots](../../samples/snapshots.md#lengths-and-rates)
- Receive: No gapless path. `esp_sdr_rx_capture_decimated()` snapshots of 16380 samples at 16 MS/s (about 1 ms), CIC to 2 MS/s down to 125 kS/s / 676, 419, 238 and 65 kS/s at 2 MS/s, 1 MS/s, 500 kS/s and 125 kS/s (D), coverage of the 16 MS/s input, 5.41 MS/s at 2 MS/s (D) [Sample rates per board](../../samples/rates.md#derived-values)
- Receive: Through the FPGA and the RP2040 over USB full speed 449.6, 415.8, 236.0, 126.1 and 64.8 kS/s at 2 MS/s, 1 MS/s, 500, 250 and 125 kS/s; framed UART at 5 Mbaud 178.9 kS/s and plain UART at 2 Mbaud 89.1 kS/s, both at 2 MS/s (M) [MCH2022 badge](../../apps/mch2022.md)

(cmp-acq-snap-esp32-s3)=
**ESP32-S3**

- Receive: `esp_sdr_rx_capture()`: 80, 40 or 16 MS/s, 256 to 16380 samples / snapshot cycle nm (S) [Snapshots](../../samples/snapshots.md#lengths-and-rates)
- Receive: Scan app (8192 samples at 80 MS/s and a retune a hop): 80 MS/s / 0.97 MS/s, 0.81 MS/s with the display (D)
- Receive: `apps/vrt_49_2` (S3 variant) raw snapshots of 1404 samples: 16 MS/s / 0.204 MS/s at the host over CDC-NCM (M); 0.24, 0.32, 0.48 MS/s at 16, 12, 8 bit (S) [vrt_49_2 on the ESP32-S3](../../../apps/vrt_49_2/doc/s3.rst)
- Receive: `esp_sdr_rx_capture_decimated()`: 16/m MS/s / about 30 % coverage at 200 kS/s, so 60 kS/s (D)
- Transmit: Snapshot play: `esp_sdr_tx_play()`: 80 or 40 MS/s, up to 16380 words / nm
- Transmit: `esp_sdr_tx_play_for()`: 80 or 40 MS/s / 79.5 or 39.87 MS/s (D)
- Transmit: `esp_sdr_tx_sweep()`: 80 or 40 MS/s / pauses between segments, nm
- Transmit: Snapshot play from a ring run: one bank at 40 MS/s / nm [Transmit](../../samples/transmit.md)
- Switch RX to TX: 143 to 156 us (M, 2026-10-12, XIAO S3 against C6, 50 us settle) [Transmit](../../samples/transmit.md#front-end-switch-cost)
- Switch RX to TX: 802.15.4 ACK in a ring run (C6 sending): the ACK starts 192 us after the frame's end (397 of 400, the rest up to about 350 us), the front end is in TX 86 us after the end, at most 208 us (M) [Sending ACKs](../../modem/ieee802154.md)
- Switch TX to RX: 140 to 158 us (M, same run) [Transmit](../../samples/transmit.md#front-end-switch-cost)
- Switch TX to RX: 802.15.4 ACK in a ring run: capture running again about 670 us after the end (M) [Sending ACKs](../../modem/ieee802154.md)

(cmp-acq-snap-esp32-c5)=
**ESP32-C5**

- Receive: `esp_sdr_rx_capture()`: 80, 40, 20, 10, 8 or 4 MS/s, up to 16380 samples, which took 208 to 4098 us / nm (M) [Snapshots](../../samples/snapshots.md#esp32-c5)
- Transmit: `esp_sdr_replay`, one pass: 80 or 40 MS/s, up to 16383 words / a restart from the CPU leaves 35 to 37 samples out, so 79.8 MS/s (D) [Transmit](../../samples/transmit.md#esp32-c5)

(cmp-acq-snap-esp32-c6)=
**ESP32-C6**

- Transmit: N/A: no dump-engine loop transmit in the library; a transmission that drains (`ESDR_MODE_F_DRAIN`) takes the paced path [Transmit](../../samples/transmit.md)

(cmp-acq-snap-esp32-s31)=
**ESP32-S31**

- Receive: `esp_sdr_rx_capture()` (no Wi-Fi driver, `librftest.a` always): 80, 40, 20, 10, 8 or 4 MS/s, up to 16380 samples plus 256 settling / VIEWE display stream of 0.8 ms snapshots at 20 MS/s: 42 to 49 % coverage, so 8.4 to 9.8 MS/s (D); near PSRAM-clock lines one snapshot a frame (58.5 Hz) [Snapshots](../../samples/snapshots.md#esp32-s31), [Sample rates per board](../../samples/rates.md#derived-values)

:::
