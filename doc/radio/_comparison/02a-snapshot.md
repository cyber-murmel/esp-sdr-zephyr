:::{tab-item} Snapshot

A {term}`snapshot` is one capture into a bank, 256 to 16380 samples.

| Chip | Receive rates | Receive format | Transmit counterpart rates | Transmit format | Switching and condition |
|---|---|---|---|---|---|
| ESP32 (MCH2022) | 80, 40, 16 MS/s (S) [details](#cmp-acq-snap-esp32) | CS8 over the serial links (S) [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) | N/A: no transmit | N/A | N/A |
| ESP32-S3 | 80, 40 or 16 MS/s (S) [details](#cmp-acq-snap-esp32-s3) | 10+10 (M) [Sample word formats](../../samples/chain.md#sample-word-formats) | 80 or 40 MS/s snapshot play / not measured [details](#cmp-acq-snap-esp32-s3) | 10+10 (M) [Sample word formats](../../samples/chain.md#sample-word-formats) | RX to TX 143 to 156 us, TX to RX 140 to 158 us (M) [details](#cmp-acq-snap-esp32-s3); condition: 50 us settle |
| ESP32-C5 | 80, 40, 20, 10, 8 or 4 MS/s / not measured (M) [details](#cmp-acq-snap-esp32-c5) | 10+10 (D: the C6's engine with a rate field) [Snapshots](../../samples/snapshots.md#esp32-c5) | 80 or 40 MS/s, one pass / 79.8 MS/s (D) [details](#cmp-acq-snap-esp32-c5) | 10+10 (S) [Transmit](../../samples/transmit.md#esp32-c5) | not measured (half duplex only) |
| ESP32-C6 | 80 MS/s only, up to 16380 samples / not measured (S) [Snapshots](../../samples/snapshots.md#esp32-c6) | 10+10 (S, assumed: not checked against a tone) [Sample word formats](../../samples/chain.md#sample-word-formats) | N/A: no dump-engine loop transmit in the library [details](#cmp-acq-snap-esp32-c6) | N/A | not measured |
| ESP32-S31 | up to 80 MS/s / VIEWE display stream 8.4 to 9.8 MS/s (D) [details](#cmp-acq-snap-esp32-s31) | 10+10 (D) [Gapless receive](../../samples/rings.md) | One pass: 80, 40 or 20 MS/s, up to 32768 words / not measured [Transmit](../../samples/transmit.md#esp32-s31-loop-transmit) | 10+10 (S) [Transmit](../../samples/transmit.md#words-and-level) | not measured |

**Details**

(cmp-acq-snap-esp32)=
**ESP32, MCH2022 badge**

- Receive: `esp_sdr_rx_capture()` with the Wi-Fi driver on and no `librftest.a`: 80, 40 or 16 MS/s / not measured [Snapshots](../../samples/snapshots.md#lengths-and-rates). No gapless path. `esp_sdr_rx_capture_decimated()` takes snapshots of 16380 samples at 16 MS/s, about 1 ms each.
- Receive: a CIC filter decimates to 2 MS/s down to 125 kS/s. The average is 676, 419, 238 and 65 kS/s at 2 MS/s, 1 MS/s, 500 kS/s and 125 kS/s (D) [Sample rates per board](../../samples/rates.md#derived-values). The coverage of the 16 MS/s input is 5.41 MS/s at 2 MS/s (D).
- Receive: through the FPGA and the RP2040 over USB full speed, 449.6, 415.8, 236.0, 126.1 and 64.8 kS/s (M) [MCH2022 badge](../../apps/mch2022.md). Those rates are at 2 MS/s, 1 MS/s, 500, 250 and 125 kS/s.
- Receive: framed UART at 5 Mbaud gives 178.9 kS/s and plain UART at 2 Mbaud gives 89.1 kS/s, both at 2 MS/s (M).

(cmp-acq-snap-esp32-s3)=
**ESP32-S3**

- Receive: `esp_sdr_rx_capture()`: 80, 40 or 16 MS/s, 256 to 16380 samples / snapshot cycle not measured (S) [Snapshots](../../samples/snapshots.md#lengths-and-rates). Scan app, 8192 samples at 80 MS/s and a retune a hop: 80 MS/s / 0.97 MS/s, or 0.81 MS/s with the display (D).
- Receive: `apps/vrt_49_2` in its S3 variant takes raw snapshots of 1404 samples: 16 MS/s / 0.204 MS/s at the host over CDC-NCM (M) [vrt_49_2 on the ESP32-S3](../../../apps/vrt_49_2/doc/s3.rst). The same link carries 0.24, 0.32 and 0.48 MS/s at 16, 12 and 8 bit (S).
- Receive: `esp_sdr_rx_capture_decimated()`: 16/m MS/s / about 30 % coverage at 200 kS/s, so 60 kS/s (D).
- Transmit: snapshot play, `esp_sdr_tx_play()`: 80 or 40 MS/s, up to 16380 words / not measured. `esp_sdr_tx_play_for()`: 80 or 40 MS/s / 79.5 or 39.87 MS/s (D). `esp_sdr_tx_sweep()`: 80 or 40 MS/s / pauses between segments, not measured. Snapshot play from a ring run: one bank at 40 MS/s / not measured [Transmit](../../samples/transmit.md).
- Switch RX to TX: 143 to 156 us with a 50 us settle (M) [Transmit](../../samples/transmit.md#front-end-switch-cost). In a ring run with the C6 sending, the 802.15.4 ACK starts 192 us after the frame's end in 397 of 400 cases (M) [Sending ACKs](../../modem/ieee802154.md). The rest start up to about 350 us after it.
- Switch RX to TX: the front end is in TX 86 us after the end, at most 208 us (M).
- Switch with a retune: the default switch with a retune takes about 3 ms, most of it the retune's settle (S) [Transmit](../../samples/transmit.md#turnaround).
- Switch TX to RX: 140 to 158 us (M) [Transmit](../../samples/transmit.md#front-end-switch-cost). After an 802.15.4 ACK in a ring run, the capture runs again about 670 us after the end (M) [Sending ACKs](../../modem/ieee802154.md).

(cmp-acq-snap-esp32-c5)=
**ESP32-C5**

- Receive: `esp_sdr_rx_capture()`: 80, 40, 20, 10, 8 or 4 MS/s, up to 16380 samples, which took 208 to 4098 us / not measured (M) [Snapshots](../../samples/snapshots.md#esp32-c5).
- Transmit: `esp_sdr_replay`, one pass: 80 or 40 MS/s, up to 16383 words / a restart from the CPU leaves 35 to 37 samples out, so 79.8 MS/s (D) [Transmit](../../samples/transmit.md#esp32-c5).

(cmp-acq-snap-esp32-c6)=
**ESP32-C6**

- Transmit: N/A, because the library has no dump-engine loop transmit. A transmission that drains (`ESDR_MODE_F_DRAIN`) takes the paced path [Transmit](../../samples/transmit.md).

(cmp-acq-snap-esp32-s31)=
**ESP32-S31**

- Receive: `esp_sdr_rx_capture()` with no Wi-Fi driver and `librftest.a` always: 80, 40, 20, 10, 8 or 4 MS/s, up to 16380 samples plus 256 settling [Snapshots](../../samples/snapshots.md#esp32-s31). The VIEWE display stream of 0.8 ms snapshots at 20 MS/s covers 42 to 49 %, so 8.4 to 9.8 MS/s (D) [Sample rates per board](../../samples/rates.md#derived-values).
- Receive: near PSRAM-clock lines the stream gives one snapshot a frame, at 58.5 Hz.

:::
