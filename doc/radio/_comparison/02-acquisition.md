Receive and transmit share one front end, so a switch between them is a turnaround
([Transmit](../../samples/transmit.md#turnaround)). Transmit counterparts are
{term}`snapshot play`, {term}`loop transmit` and {term}`stream transmit`, or the paced transmit of the
CPU. Cells with several lines read **path: instantaneous rate / average rate**, as in
[Sample rates per board](../../samples/rates.md#rates-per-chip), where the tuning range per chip stays.

::::{tab-set}

:::{tab-item} Snapshot
:sync: acq

A {term}`snapshot` is one capture into a bank, 256 to 16380 samples.

| Chip | Receive rates | Receive format | Transmit counterpart rates | Transmit format | Switch RX to TX | Switch TX to RX | Condition |
|---|---|---|---|---|---|---|---|
| ESP32 (MCH2022) | 80, 40, 16 MS/s (S) [Snapshots](../../samples/snapshots.md#lengths-and-rates)<br>`esp_sdr_rx_capture()` (Wi-Fi driver on, no `librftest.a`): 80, 40 or 16 MS/s / nm<br>No gapless path. `esp_sdr_rx_capture_decimated()` snapshots of 16380 samples at 16 MS/s (about 1 ms), CIC to 2 MS/s down to 125 kS/s / 676, 419, 238 and 65 kS/s at 2 MS/s, 1 MS/s, 500 kS/s and 125 kS/s (D), coverage of the 16 MS/s input, 5.41 MS/s at 2 MS/s (D) [Sample rates per board](../../samples/rates.md#derived-values)<br>Through the FPGA and the RP2040 over USB full speed 449.6, 415.8, 236.0, 126.1 and 64.8 kS/s at 2 MS/s, 1 MS/s, 500, 250 and 125 kS/s; framed UART at 5 Mbaud 178.9 kS/s and plain UART at 2 Mbaud 89.1 kS/s, both at 2 MS/s (M) [MCH2022 badge](../../apps/mch2022.md) | CS8 over the serial links (S) [osmosdr_serial](../../../apps/osmosdr_serial/README.rst) | N/A: no transmit | N/A | N/A | N/A | N/A |
| ESP32-S3 | `esp_sdr_rx_capture()`: 80, 40 or 16 MS/s, 256 to 16380 samples / snapshot cycle nm (S) [Snapshots](../../samples/snapshots.md#lengths-and-rates)<br>Scan app (8192 samples at 80 MS/s and a retune a hop): 80 MS/s / 0.97 MS/s, 0.81 MS/s with the display (D)<br>`apps/stream` raw snapshots of 1404 samples: 16 MS/s / 0.204 MS/s at the host over CDC-NCM (M); 0.24, 0.32, 0.48 MS/s at 16, 12, 8 bit (S) [stream](../../../apps/stream/README.rst)<br>`esp_sdr_rx_capture_decimated()`: 16/m MS/s / about 30 % coverage at 200 kS/s, so 60 kS/s (D) | 10+10 (M) [Sample word formats](../../samples/index.md#sample-word-formats) | Snapshot play: `esp_sdr_tx_play()`: 80 or 40 MS/s, up to 16380 words / nm<br>`esp_sdr_tx_play_for()`: 80 or 40 MS/s / 79.5 or 39.87 MS/s (D)<br>`esp_sdr_tx_sweep()`: 80 or 40 MS/s / pauses between segments, nm<br>Snapshot play from a ring run: one bank at 40 MS/s / nm [Transmit](../../samples/transmit.md) | 10+10, I in bits 9:0, Q in bits 19:10 (M) [Sample word formats](../../samples/index.md#sample-word-formats) | 143 to 156 us (M, 2026-10-12, XIAO S3 against C6, 50 us settle) [Transmit](../../samples/transmit.md#front-end-switch-cost)<br>802.15.4 ACK in a ring run (C6 sending): the ACK starts 192 us after the frame's end (397 of 400, the rest up to about 350 us), the front end is in TX 86 us after the end, at most 208 us (M) [Sending ACKs](../../modem/ieee802154.md) | 140 to 158 us (M, same run) [Transmit](../../samples/transmit.md#front-end-switch-cost)<br>802.15.4 ACK in a ring run: capture running again about 670 us after the end (M) [Sending ACKs](../../modem/ieee802154.md) | 50 us settle; the default switch with a retune takes about 3 ms (S) [Transmit](../../samples/transmit.md#turnaround) |
| ESP32-C5 | `esp_sdr_rx_capture()`: 80, 40, 20, 10, 8 or 4 MS/s, up to 16380 samples, which took 208 to 4098 us / nm (M) [Snapshots](../../samples/snapshots.md#esp32-c5) | 10+10 (D: the C6's engine with a rate field) [Snapshots](../../samples/snapshots.md#esp32-c5) | `esp_sdr_replay`, one pass: 80 or 40 MS/s, up to 16383 words / a restart from the CPU leaves 35 to 37 samples out, so 79.8 MS/s (D) [Transmit](../../samples/transmit.md#esp32-c5) | 10+10, I 9:0, Q 19:10 (S) [Transmit](../../samples/transmit.md#esp32-c5) | TBD (half duplex only) [The radio](../index.md#half-duplex) | TBD | TBD |
| ESP32-C6 | `esp_sdr_rx_capture()`, `ESDR_REQ_CAPTURE_BURST`: 80 MS/s only, up to 16380 samples / nm (S) [Snapshots](../../samples/snapshots.md#esp32-c6) | 10+10 (S, assumed: not checked against a tone) [Sample word formats](../../samples/index.md#sample-word-formats) | N/A: no dump-engine loop transmit in the library; a transmission that drains (`ESDR_MODE_F_DRAIN`) takes the paced path [Transmit](../../samples/transmit.md) | N/A | TBD | TBD | TBD |
| ESP32-S31 | `esp_sdr_rx_capture()` (no Wi-Fi driver, `librftest.a` always): 80, 40, 20, 10, 8 or 4 MS/s, up to 16380 samples plus 256 settling / VIEWE display stream of 0.8 ms snapshots at 20 MS/s: 42 to 49 % coverage, so 8.4 to 9.8 MS/s (D); near PSRAM-clock lines one snapshot a frame (58.5 Hz) [Snapshots](../../samples/snapshots.md#esp32-s31), [Sample rates per board](../../samples/rates.md#derived-values) | 10+10 (D) [Gapless receive](../../samples/rings.md) | `esp_sdr_replay`, one pass: 80, 40 or 20 MS/s, up to 32768 words / nm [Transmit](../../samples/transmit.md#esp32-s31-loop-transmit) | 10+10, I 9:0, Q 19:10 (S) [Transmit](../../samples/transmit.md#words-and-level) | TBD | TBD | TBD |

:::

:::{tab-item} Triggered snapshot
:sync: acq

A {term}`triggered snapshot` is cut from a ring around a trigger (`ESDR_MODE_TRIGGER`).

| Chip | Receive rates | Receive format | Transmit counterpart rates | Transmit format | Switch RX to TX | Switch TX to RX | Condition |
|---|---|---|---|---|---|---|---|
| ESP32 (MCH2022) | TBD: [Operating modes](../../samples/modes.md) lists it, no page describes a trigger on this chip | TBD | N/A: no transmit | N/A | N/A | N/A | N/A |
| ESP32-S3 | N/A: no trigger path | N/A | N/A | N/A | N/A | N/A | N/A |
| ESP32-C5 | N/A: no trigger path | N/A | N/A | N/A | N/A | N/A | N/A |
| ESP32-C6 | `esp_sdr_trig`: 80 MS/s, 16320 samples a snapshot / 52 a second over SDIO to the P4, so 0.85 MS/s (D); ceiling about 3.9 MS/s from the 4 ms dead time (D); the C6 does not limit the P4's 5.6 a second (see the P4 row) [Snapshots](../../samples/snapshots.md#triggered-snapshots), [Sample rates per board](../../samples/rates.md#derived-values) | 10+10 (S, assumed) [Sample word formats](../../samples/index.md#sample-word-formats) | N/A: the C6 has no snapshot play | N/A | TBD | TBD | TBD |
| ESP32-C6 behind P4 (WHY2025) | The P4 passes C6 snapshots through at 5.6 a second, limited by the source, so 91 kS/s (D) [Snapshots](../../samples/snapshots.md#triggered-snapshots), [Sample rates per board](../../samples/rates.md#derived-values) | as the C6 | N/A: the C6 has no snapshot play | N/A | TBD | TBD | TBD |
| ESP32-S31 | N/A: no trigger path | N/A | N/A | N/A | N/A | N/A | N/A |

:::

:::{tab-item} Stream
:sync: acq

A {term}`stream` is gapless and ring-based.

| Chip | Receive rates | Receive format | Transmit counterpart rates | Transmit format | Switch RX to TX | Switch TX to RX | Condition |
|---|---|---|---|---|---|---|---|
| ESP32 (MCH2022) | N/A: no gapless path | N/A | N/A: no transmit | N/A | N/A | N/A | N/A |
| ESP32-S3 | `esp_sdr_ring` (banks 0 to 2): 16 MS/s into the ring, FIR output 500 to 15.625 kS/s / gapless; osmosdr over USB full speed 250 kS/s 16-bit for 60 s gapless, 500 kS/s 8 or 4-bit gapless in 5 s runs (M)<br>`CONFIG_ESP_SDR_RING_BOX4`: 4 MS/s / gapless for minutes; ring stage at 2 MS/s: no input lost (M)<br>`CONFIG_ESP_SDR_RING_RAW` (chancap): 16 MS/s to the sink / about 250 kS/s of 16-bit captures at the host over USB full speed (S) [Gapless receive](../../samples/rings-s3.md), [osmosdr](../../../apps/osmosdr/README.rst) | 10+10 (S) [Gapless receive](../../samples/rings.md) | `esp_sdr_tx_loop_*()`: 80 or 40 MS/s / the same, gapless (periodic content) (M)<br>`esp_sdr_tx_*()` stream: DAC at 40 MS/s, input 40/n MS/s with n at least 2 / 100 % at 8-bit 400 kS/s over CDC-NCM; osmosdr 250 kS/s for 66 s without an underrun; 500 kS/s gapless generated on chip (M)<br>`esp_sdr_tx_dac_play_gen()`: 40 MS/s / gapless; one block late in about 400 frames (M) [Transmit](../../samples/transmit.md#gapless-streaming) | 10+10 (S); host side 8-bit items (M) [stream](../../../apps/stream/README.rst) | 143 to 156 us (M) [Transmit](../../samples/transmit.md#front-end-switch-cost) | 140 to 158 us (M) [Transmit](../../samples/transmit.md#front-end-switch-cost) | 50 us settle (S); the default switch with a retune takes about 3 ms [Transmit](../../samples/transmit.md#turnaround) |
| ESP32-C5 | `esp_sdr_diag`: 40 MS/s, 4+4 bit / 40 MB/s for 40 s, none skipped; after box16 and a CIC 2.5 MS/s divided by the decimation, at most 312.5 kS/s (D); 250 kS/s over USB-Serial-JTAG for 60 s without an index jump (M) [ESP32-C5 diagnostic-bus ring](../../samples/rings-c5-diag.md#measured) | 4+4 (M) [Gapless receive](../../samples/rings.md) | `esp_sdr_replay` with LOOP or REPEAT: 80 or 40 MS/s / about 80 MS/s (12240047 against 12240000 cycles) (M) [Transmit](../../samples/transmit.md#esp32-c5) | 10+10, I 9:0, Q 19:10 (S) [Transmit](../../samples/transmit.md#esp32-c5) | TBD (half duplex only) | TBD | TBD |
| ESP32-C6 | `esp_sdr_gapless` (no Wi-Fi driver): 80 MS/s, 40 with `ESDR_GAPLESS_F_HALF` / gapless at the radio for 120 s (9.6 G samples); kept 1.07 to 1.87 MS/s at 80 and 2.10 to 2.31 MS/s at 40 (D); SDIO budget 11 MB/s (S) [Gapless receive](../../samples/rings-c6.md) | 10+10 sent as int8 (S) [Gapless receive](../../samples/rings.md) | N/A: no dump-engine loop transmit [Transmit](../../samples/transmit.md) | N/A | TBD | TBD | TBD |
| ESP32-C6 behind P4 (WHY2025) | the C6's ring through the P4 bridge: 3.9 M pairs/s (M) [Gapless receive](../../samples/rings-c6.md), [Channelizer](../../modem/channelizer.md) | 10+10 sent as int8 (S) [Gapless receive](../../samples/rings.md) | N/A: no dump-engine loop transmit | N/A | TBD | TBD | TBD |
| ESP32-S31 | `esp_sdr_diag16` (16 pads, not with the panel): 40 down to 0.64 MS/s, 8+8 bit / 60 s at each of 40, 20, 10, 5 MS/s gapless; `wide4` 80 MS/s, 4+4 (M) [ESP32-S31 diagnostic-bus ring](../../samples/rings-s31-diag.md)<br>`esp_sdr_dumpring`: 20, 10, 8 or 4 MS/s, 10+10 bit / 99.995 % of the words in 1 s at 20 MS/s; decimated on chip up to 250 kS/s gapless; 2 MS/s from a 10 MS/s ring gapless for 10 s (M) [ESP32-S31 dump-engine ring](../../samples/rings-s31-dump.md) | diag16 8+8 and 4+4 (`wide4`); dump ring 10+10 (S) [Gapless receive](../../samples/rings.md) | `esp_sdr_replay` with LOOP: 80, 40 or 20 MS/s / about 80 MS/s (89 cycles more over 255 passes) (M) [Transmit](../../samples/transmit.md#esp32-s31-loop-transmit)<br>Stream transmit over Gigabit Ethernet: 20 MS/s clean, 40 MS/s marginal (M) [Host transports](../../samples/transports.md#ethernet) | 10+10 (S); host side iq8, 8+8 (M) [vrt_49_2](../../../apps/vrt_49_2/README.rst) | `TXGO` to the receive mode quiet 1.8 to 1.9 ms with the ring running (0.05 ms when it was not), to the engine playing 4.6 to 5.7 ms, to the first whole-group flip 6.3 to 7.4 ms (M) [vrt_49_2](../../../apps/vrt_49_2/README.rst) | End of a run to the receive mode back: ring enabled and radio retuned 16 to 23 ms, once 160 ms; first ring node 2.2 ms after that, first frame 0.3 ms after the first node (M) [vrt_49_2](../../../apps/vrt_49_2/README.rst) | RF off throughout (no `--rf`, no `tx arm`); one subscriber, one direction at a time [vrt_49_2](../../../apps/vrt_49_2/README.rst) |

:::

:::{tab-item} Paced stream
:sync: acq

A {term}`paced stream` is one where the CPU moves each sample through registers.

| Chip | Receive rates | Receive format | Transmit counterpart rates | Transmit format | Switch RX to TX | Switch TX to RX | Condition |
|---|---|---|---|---|---|---|---|
| ESP32 (MCH2022) | N/A | N/A | N/A: no transmit | N/A | N/A | N/A | N/A |
| ESP32-S3 | N/A: no paced path | N/A | N/A | N/A | N/A | N/A | N/A |
| ESP32-C5 | `esp_sdr_rx_paced`: as on the C6 / 250 kS/s over USB-Serial-JTAG (M) [Paced streams](../../samples/paced.md) | 8-bit items above 250 kS/s, 16 bit up to 125 kS/s (S) [Host transports](../../samples/transports.md#usb-serial-jtag) | `esp_sdr_tx_paced`: library poll up to 1.35 MS/s, tight loop 8 MS/s; DAC 500 kS/s in osmosdr_serial (125 kS/s x 4) (S) / USB OUT delivers about 239 kS/s (M); 250 kS/s keeps up or starves (conflict, see below) (M) [Host transports](../../samples/transports.md#host-fed-transmit), [osmosdr_serial](../../../apps/osmosdr_serial/README.rst)<br>MicroPython `tx_start()` buffer: paced, see the Paced stream tab | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | TBD (half duplex only) | TBD | TBD |
| ESP32-C6 | `esp_sdr_rx_paced`: boxcar of 80 MHz inputs, about 4.7 MS/s (S) [esp_sdr_paced.h](../../../include/esp_sdr/esp_sdr_paced.h), though 3.2 MS/s does not fit and 2.5 MS/s leaves 3 % late ([Paced streams](../../samples/paced.md)) / USB-Serial-JTAG or UART 250 kS/s 8-bit, 16-bit up to 125 kS/s; SDIO 2 MS/s (2.5 MS/s leaves 3 % late) (M) [Paced streams](../../samples/paced.md) | 8-bit items above 250 kS/s, 16 bit up to 125 kS/s (S) [Host transports](../../samples/transports.md#usb-serial-jtag) | `esp_sdr_tx_paced`: DAC up to 250 kS/s (125 kS/s x 2) (S) / over USB-Serial-JTAG about 10 % arrives late at 250 kS/s, so 125 kS/s is reliable; SDIO 250 kS/s (M) [Host transports](../../samples/transports.md#host-fed-transmit) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | TBD | TBD | TBD |
| ESP32-C6 behind P4 (WHY2025) | C6 paced 2 MS/s: 4.0 MB/s gapless through the P4 over USB high speed (M) [Paced streams](../../samples/paced.md) | 8-bit items (S) [Paced streams](../../samples/paced.md) | `esp_sdr_tx_paced` of the C6: USB high speed through the P4, forwarded to the C6, 250 kS/s (S); SDIO from the P4 to the C6 250 kS/s (M) [osmosdr_bridge](../../../apps/osmosdr_bridge/README.rst) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | TBD | TBD | TBD |
| ESP32-S31 | N/A: paced receive is transmit only on the S31 [Operating modes](../../samples/modes.md) | N/A | `esp_sdr_tx_paced`: rate times interpolation up to 1 MHz per word, 2 MHz with the SMP block path (S) / 250 kS/s x 4 exact for 1 s; tight loop 2 MS/s exact, 5 MS/s with a few late writes (M); block path tested at 500 kS/s x 4 and 250 kS/s x 8 (M)<br>MicroPython paced buffer: DAC up to 1 MHz / 187 kS/s (D) [Paced streams](../../samples/paced.md) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | TBD | TBD | TBD |

:::

::::
