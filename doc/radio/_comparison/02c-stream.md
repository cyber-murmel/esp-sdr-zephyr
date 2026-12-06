:::{tab-item} Stream

A {term}`stream` is gapless and ring-based.

| Chip | Receive rates | Receive format | Transmit counterpart rates | Transmit format | Switching and condition |
|---|---|---|---|---|---|
| ESP32 (MCH2022) | N/A: no gapless path | N/A | N/A: no transmit | N/A | N/A |
| ESP32-S3 | 16 MS/s ring, FIR output 500 to 15.625 kS/s gapless (M) [details](#cmp-acq-stream-esp32-s3) | 10+10 (S) [Gapless receive](../../samples/rings.md) | 80 or 40 MS/s loop, gapless (M) [details](#cmp-acq-stream-esp32-s3) | 10+10 (S); host side 8-bit items (M) [vrt_49_2 on the ESP32-S3](../../../apps/vrt_49_2/doc/s3.rst) | RX to TX 143 to 156 us, TX to RX 140 to 158 us (M) [Transmit](../../samples/transmit.md#front-end-switch-cost); condition: 50 us settle (S); the default switch with a retune takes about 3 ms [Transmit](../../samples/transmit.md#turnaround) |
| ESP32-C5 | 40 MS/s, 4+4 bit / 40 MB/s for 40 s (M) [details](#cmp-acq-stream-esp32-c5) | 4+4 (M) [Gapless receive](../../samples/rings.md) | 80 or 40 MS/s / about 80 MS/s (M) [details](#cmp-acq-stream-esp32-c5) | 10+10, I in bits 9:0, Q in bits 19:10 (S) [Transmit](../../samples/transmit.md#esp32-c5) | not measured (half duplex only) |
| ESP32-C6 | 80 MS/s gapless at the radio for 120 s; kept 1.07 to 1.87 MS/s (D) [details](#cmp-acq-stream-esp32-c6) | 10+10 sent as int8 (S) [Gapless receive](../../samples/rings.md) | N/A: no dump-engine loop transmit [Transmit](../../samples/transmit.md) | N/A | not measured |
| ESP32-C6 behind P4 (WHY2025) | 3.9 M pairs/s through the P4 bridge (M) [details](#cmp-acq-stream-esp32-c6-p4) | 10+10 sent as int8 (S) [Gapless receive](../../samples/rings.md) | N/A: no dump-engine loop transmit | N/A | not measured |
| ESP32-S31 | 40 MS/s 8+8, 80 MS/s 4+4 (wide mode) (M)<br>dump ring 20 MS/s 10+10 (M) [details](#cmp-acq-stream-esp32-s31) | diag16 8+8 and 4+4 (wide mode); dump ring 10+10 (S) [Gapless receive](../../samples/rings.md) | 80, 40 or 20 MS/s loop; Gigabit Ethernet 20 MS/s clean, 40 MS/s marginal (M) [details](#cmp-acq-stream-esp32-s31) | 10+10 (S); host side iq8, 8+8 (M) [vrt_49_2](../../../apps/vrt_49_2/README.rst) | RX to TX: 1.8 to 1.9 ms to receive quiet, ring running (0.05 ms when not) (M) [details](#cmp-acq-stream-esp32-s31); TX to RX: 16 to 23 ms, once 160 ms (M) [details](#cmp-acq-stream-esp32-s31); condition: RF off throughout; one subscriber, one direction at a time [vrt_49_2](../../../apps/vrt_49_2/README.rst) |

**Details**

(cmp-acq-stream-esp32-s3)=
**ESP32-S3**

- Receive: `esp_sdr_ring`, banks 0 to 2: 16 MS/s into the ring, FIR output 500 to 15.625 kS/s / gapless (M). Osmosdr over USB full speed carries 250 kS/s of 16 bit gapless for 60 s (M). It carries 500 kS/s of 8 or 4 bit gapless in 5 s runs (M).
- Receive: `CONFIG_ESP_SDR_RING_BOX4`: 4 MS/s / gapless for minutes. The ring stage at 2 MS/s lost no input (M). `CONFIG_ESP_SDR_RING_RAW`, used by chancap: 16 MS/s to the sink / about 250 kS/s of 16-bit captures at the host over USB full speed (S) [Gapless receive](../../samples/rings-s3.md), [osmosdr](../../../apps/osmosdr/README.rst).
- Transmit: `esp_sdr_tx_loop_*()`: 80 or 40 MS/s / the same, gapless for periodic content (M). The `esp_sdr_tx_*()` stream runs the DAC at 40 MS/s with input 40/n MS/s, n at least 2. It reaches 100 % at 8-bit 400 kS/s over CDC-NCM (M).
- Transmit: osmosdr sends 250 kS/s for 66 s without an underrun, and 500 kS/s gapless generated on chip (M). `esp_sdr_tx_dac_play_gen()`: 40 MS/s / gapless, with one block late in about 400 frames (M) [Transmit](../../samples/transmit.md#gapless-streaming).

(cmp-acq-stream-esp32-c5)=
**ESP32-C5**

- Receive: `esp_sdr_diag`: 40 MS/s, 4+4 bit / 40 MB/s for 40 s, none skipped (M) [ESP32-C5 diagnostic-bus ring](../../samples/rings-c5-diag.md#results). After box16 and a CIC, 2.5 MS/s divided by the decimation, at most 312.5 kS/s (D).
- Receive: 250 kS/s over USB-Serial-JTAG for 60 s without an index jump (M).
- Transmit: `esp_sdr_replay` with LOOP or REPEAT: 80 or 40 MS/s / about 80 MS/s, 12240047 against 12240000 cycles (M) [Transmit](../../samples/transmit.md#esp32-c5).

(cmp-acq-stream-esp32-c6)=
**ESP32-C6**

- Receive: `esp_sdr_gapless` with no Wi-Fi driver: 80 MS/s, or 40 with `ESDR_GAPLESS_F_HALF` / gapless at the radio for 120 s, 9.6 G samples [Gapless receive](../../samples/rings-c6.md). The kept rate is 1.07 to 1.87 MS/s at 80 and 2.10 to 2.31 MS/s at 40 (D). The SDIO budget is 11 MB/s (S).

(cmp-acq-stream-esp32-c6-p4)=
**ESP32-C6 behind P4, WHY2025**

- Receive: the C6's ring through the P4 bridge gives 3.9 M pairs/s (M) [Gapless receive](../../samples/rings-c6.md), [Channelizer](../../modem/channelizer.md).

(cmp-acq-stream-esp32-s31)=
**ESP32-S31**

- Receive: `esp_sdr_diag16` runs on 16 pads, not with the panel, from 40 down to 0.64 MS/s at 8+8 bit. It was gapless for 60 s at each of 40, 20, 10 and 5 MS/s (M) [ESP32-S31 diagnostic-bus ring](../../samples/rings-s31-diag.md). `wide4` runs 80 MS/s, 4+4 (M).
- Receive: `esp_sdr_dumpring`: 20, 10, 8 or 4 MS/s, 10+10 bit / 99.995 % of the words in 1 s at 20 MS/s (M) [ESP32-S31 dump-engine ring](../../samples/rings-s31-dump.md). Decimated on chip it is gapless up to 250 kS/s, and 2 MS/s from a 10 MS/s ring is gapless for 10 s (M).
- Transmit: `esp_sdr_replay` with LOOP: 80, 40 or 20 MS/s / about 80 MS/s, 89 cycles more over 255 passes (M) [Transmit](../../samples/transmit.md#esp32-s31-loop-transmit). Stream transmit over Gigabit Ethernet is clean at 20 MS/s and marginal at 40 MS/s (M) [Host transports](../../samples/transports.md#ethernet).
- Condition: RF stays off (no `--rf`, no `tx arm`).
- Switch RX to TX: from `TXGO` to the receive mode quiet takes 1.8 to 1.9 ms with the ring running, or 0.05 ms when it was not (M) [vrt_49_2](../../../apps/vrt_49_2/README.rst). To the engine playing takes 4.6 to 5.7 ms, and to the first whole-group flip 6.3 to 7.4 ms (M).
- Switch TX to RX: from the end of a run to the receive mode back, with the ring enabled and the radio retuned, takes 16 to 23 ms (M). It took 160 ms once.
- Switch TX to RX: the first ring node comes 2.2 ms after that, and the first frame 0.3 ms after the first node (M).

:::
