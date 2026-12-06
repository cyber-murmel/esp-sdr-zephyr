Columns: the input rate the chip can take in that mode, the output rate, the CPU load or cycles per sample, and the app that does it. The load is read against the budget the rate leaves. A step may combine with another, and the last tab holds the combinations. A {term}`burst` is a signal on air.

::::{tab-set}

:::{tab-item} Raw

The {term}`raw` samples are as the engine delivers them.

| Chip | Input rate | Output rate | CPU load or cycles per sample | App |
|---|---|---|---|---|
| ESP32 (MCH2022) | 80, 40 or 16 MS/s snapshots (S) [Snapshots](../../samples/snapshots.md#lengths-and-rates) | coverage of the 16 MS/s input, 5.41 MS/s at 2 MS/s decimation (D) [Sample rates per board](../../samples/rates.md#derived-values) | not measured | [osmosdr serial](../../../apps/osmosdr/doc/serial.rst), [capture](../../../samples/capture/README.rst) |
| ESP32-S3 | 16 MS/s ring, `CONFIG_ESP_SDR_RING_RAW` (S) [ESP32-S3 ring](../../samples/rings-s3.md) | 16 MS/s to the sink (S) | the unpack's 3 cycles per pair plus about 1 for the history, of 15 (S) [ESP32-S3 ring](../../samples/rings-s3.md) | [chancap](../../../apps/chancap/README.rst) |
| ESP32-C5 | 40 MS/s of 4+4 bit, diagnostic bus (M) [ESP32-C5 diagnostic-bus ring](../../samples/rings-c5-diag.md) | 40 MS/s, 40 MB/s for 40 s (M) | GDMA collects it; the CPU only decimates (S) [Gapless receive](../../samples/rings.md) | [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) |
| ESP32-C6 | 80 MS/s ring (M) [ESP32-C6 gapless 80 MS/s](../../samples/rings-c6.md) | raw snapshots of 16380 samples at 80 MS/s; no gapless raw output (S) [details](#cmp-pre-raw-esp32-c6) | 2 cycles a sample available (S) | [capture](../../../samples/capture/README.rst) |
| ESP32-S31 | diag16 8+8 up to 40 MS/s, `wide4` 4+4 at 80 MS/s; dump ring 10+10 at 20 MS/s (M) [Gapless receive](../../samples/rings.md) | USB high speed 20 MS/s at 40.157 MB/s (M); Gigabit Ethernet up to 80 MS/s (M) [details](#cmp-pre-raw-esp32-s31) | dump ring: near 4 of the 16 cycles a word at 20 MS/s (M) [details](#cmp-pre-raw-esp32-s31) | [osmosdr](../../../apps/osmosdr/doc/s31.rst), [vrt_49_2](../../../apps/vrt_49_2/README.rst) |
| ESP32-C6 behind P4 (WHY2025) | as the C6: 80 MS/s ring (M) | the C6's raw ring does not cross the SDIO link: it is burst gated or paced (M) [Host transports](../../samples/transports.md#sdio-ceiling) | not measured | [osmosdr on the P4](../../../apps/osmosdr/doc/p4.rst) |

**Details**

(cmp-pre-raw-esp32-c6)=
**ESP32-C6**

- Output rate: raw snapshots of 16380 samples at 80 MS/s leave the chip (S) [ESP32-C6 gapless 80 MS/s](../../samples/rings-c6.md). There is no gapless raw output. The CPU has 2 cycles a sample at 80 MS/s and cannot touch every sample.

(cmp-pre-raw-esp32-s31)=
**ESP32-S31**

- Output rate: USB high speed carries 20 MS/s at 40.157 MB/s (M) [Host transports](../../samples/transports.md). Gigabit Ethernet carries 20 and 40 MS/s of 8+8 and 80 MS/s of 4+4 (M).
- CPU load or cycles per sample: on the dump ring, marks and scans cost near 4 of the 16 cycles a word at 20 MS/s (M) [ESP32-S31 dump-engine ring](../../samples/rings-s31-dump.md). On diag16, GDMA collects the samples.

:::

:::{tab-item} Decimated

Decimated samples went through a low-pass filter and every M-th was kept (CIC or boxcar).

| Chip | Input rate | Output rate | CPU load or cycles per sample | App |
|---|---|---|---|---|
| ESP32 (MCH2022) | 16 MS/s snapshots of 16380 samples, CIC (S) [MCH2022 badge](../../apps/mch2022.md) | 676, 419, 238 and 65 kS/s at 2 MS/s, 1 MS/s, 500 kS/s and 125 kS/s (D), not gapless | 3025 to 1905 us a snapshot cycle (D) [details](#cmp-pre-decimated-esp32-mch2022) | [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) |
| ESP32-S3 | 16 MS/s ring (M) | FIR output 500 to 15.625 kS/s gapless (M); boxcar of 4: 4 MS/s (M); snapshots: 16/m MS/s (S) | FIR at decimation 64: 12.7 to 13.3 cycles of 15 (M) [details](#cmp-pre-decimated-esp32-s3) | [osmosdr](../../../apps/osmosdr/README.rst), [wpan](../../../tests/bench/wpan/README.rst), [ubertooth](../../../apps/ubertooth/README.rst) |
| ESP32-C5 | 40 MS/s of 4+4 bit (M) | at most 312.5 kS/s after box16 and a CIC (D); 250 kS/s for 60 s without an index jump (M) | 4.1 to 4.4 cycles per byte of 6.0 (M) [details](#cmp-pre-decimated-esp32-c5) | [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) |
| ESP32-C6 | paced receive: boxcar of 80 MHz inputs (S) | about 4.7 MS/s (S); 2 MS/s over SDIO (M) [details](#cmp-pre-decimated-esp32-c6) | block fill at 2 MS/s: 59 cycles a sample of the 80 there are (M) [Paced streams](../../samples/paced.md#block-fill-at-2-mss) | [osmosdr serial](../../../apps/osmosdr/doc/serial.rst), [pcap](../../../apps/pcap/README.rst) |
| ESP32-S31 | dump ring 20 MS/s, or 10 MS/s for 2 MS/s (M) | up to 250 kS/s gapless (M) [details](#cmp-pre-decimated-esp32-s31) | 12 of the 14.6 cycles a word at 250 kS/s (M) [ESP32-S31 dump-engine ring](../../samples/rings-s31-dump.md#up-to-3125-kss) | [micropython](../../../apps/micropython/README.rst) |
| ESP32-C6 behind P4 (WHY2025) | C6 paced 2 MS/s (M) | 4.0 MB/s gapless at 2 MS/s through the P4 over high-speed USB (M) [Host transports](../../samples/transports.md#esp32-p4-bridge) | not measured | [osmosdr on the P4](../../../apps/osmosdr/doc/p4.rst) |

**Details**

(cmp-pre-decimated-esp32-mch2022)=
**ESP32, MCH2022 badge**

- CPU load or cycles per sample: a snapshot cycle takes 3025, 2436, 2138 and 1905 us at 2 MS/s down to 125 kS/s (D) [Sample rates per board](../../samples/rates.md#derived-values).

(cmp-pre-decimated-esp32-s3)=
**ESP32-S3**

- CPU load or cycles per sample: FIR at decimation 64 takes 12.7 to 13.3 cycles of 15 (M) [ESP32-S3 ring](../../samples/rings-s3.md). A boxcar of 4 takes 11.4 to 12.1 cycles, 11.7 at the default unit (M). Every 4th pair takes 8.2 (M).

(cmp-pre-decimated-esp32-c5)=
**ESP32-C5**

- CPU load or cycles per sample: box16 and a third-order CIC take 4.1 to 4.4 cycles per byte of 6.0, or 5.7 with the USB service (M) [ESP32-C5 diagnostic-bus ring](../../samples/rings-c5-diag.md#results).

(cmp-pre-decimated-esp32-s31)=
**ESP32-S31**

- Output rate: up to 250 kS/s gapless (M) [ESP32-S31 dump-engine ring](../../samples/rings-s31-dump.md#up-to-3125-kss).
- Output rate: 312.5 kS/s restarts some 1.3 times a second (M).
- Output rate: 2 MS/s from a 10 MS/s ring is gapless for 10 s (M).

(cmp-pre-decimated-esp32-c6)=
**ESP32-C6**

- Output rate: about 4.7 MS/s (S) [esp_sdr_paced.h](../../../include/esp_sdr/esp_sdr_paced.h).
- Output rate: 3.2 MS/s does not fit and 2.5 MS/s leaves 3 % late, which conflicts with that figure [Paced streams](../../samples/paced.md). Over SDIO it gives 2 MS/s, and 2.5 MS/s leaves 3 % late (M).

:::

:::{tab-item} Burst gating

{term}`Burst gating` keeps only the intervals with a signal, found with the IQ estimator.

| Chip | Input rate | Output rate | CPU load or cycles per sample | App |
|---|---|---|---|---|
| ESP32 (MCH2022) | N/A | N/A | N/A | N/A |
| ESP32-S3 | N/A on its own; only with the channelizer (see Combinations) | N/A | N/A | N/A |
| ESP32-C5 | N/A | N/A | N/A | N/A |
| ESP32-C6 | 80 MS/s, 40 with `ESDR_GAPLESS_F_HALF` (M) [ESP32-C6 gapless 80 MS/s](../../samples/rings-c6.md#burst-gating-by-the-iq-estimator) | kept 1.07 to 1.87 MS/s at 80 and 2.10 to 2.31 MS/s at 40 (D); a burst arrives whole up to some 50 us | copying a kept sample 3.6 cycles, estimator windows 18 % of the CPU (M) [details](#cmp-pre-burst-gating-esp32-c6) | [osmosdr serial](../../../apps/osmosdr/doc/serial.rst), [pcap](../../../apps/pcap/README.rst) |
| ESP32-S31 | N/A | N/A | N/A | N/A |
| ESP32-C6 behind P4 (WHY2025) | 80 MS/s at the radio (M) | 3.9 M pairs/s through the P4 bridge (M) [Sample rates per board](../../samples/rates.md) | 12 to 27 % of the P4's CPU to spare, 3.9 M samples/s kept (M) [details](#cmp-pre-burst-gating-esp32-c6-behind-p4-why2025) | [pcap](../../../apps/pcap/README.rst), [osmosdr on the P4](../../../apps/osmosdr/doc/p4.rst) |

**Details**

(cmp-pre-burst-gating-esp32-c6)=
**ESP32-C6**

- CPU load or cycles per sample: on the WHY2025 badge, copying a kept sample takes 3.6 cycles and packing to int8 about 20 (M) [ESP32-C6 gapless 80 MS/s](../../samples/rings-c6.md#burst-gating-by-the-iq-estimator). The estimator windows take 18 % of the CPU and the markers 9 % (M).
- CPU load or cycles per sample: an earlier run gave 2.5, 9 to 13 and 300 to 450 cycles, and 2000 cycles a unit (M). A judged point costs 103 cycles, and the sorting 5 to 12 % of the CPU (M) [Burst gating and detection](../../modem/burst-gating.md).

(cmp-pre-burst-gating-esp32-c6-behind-p4-why2025)=
**ESP32-C6 behind P4, WHY2025**

- CPU load or cycles per sample: the P4 bridge took the C6's whole link at 3.9 M samples/s kept, with nothing dropped (M) [Channelizer](../../modem/channelizer.md).
- CPU load or cycles per sample: 12 to 27 % of the P4's CPU was to spare (M).

:::

:::{tab-item} Channelized

A {term}`channelized` stream is the band split into channels on the chip.

| Chip | Input rate | Output rate | CPU load or cycles per sample | App |
|---|---|---|---|---|
| ESP32 (MCH2022) | N/A | N/A | N/A | N/A |
| ESP32-S3 | 16 MS/s ring (S) | 8 channels of 2 MHz at 2 MS/s (BLE) and 3 channels of 5 MHz at 4 MS/s (802.15.4) (S) | 8 x 2 MHz in real time on average; 3 x 5 MHz 3.8 times its budget, does not fit (M) [details](#cmp-pre-channelized-esp32-s3) | [chancap](../../../apps/chancap/README.rst) |
| ESP32-C5 | not measured: 40 MS/s of 4-bit I/Q would need a decimating stage first | not measured | not measured | not measured |
| ESP32-C6 | N/A: no gapless raw stream and 2 cycles a sample, nothing on it can channelize | N/A | N/A | N/A |
| ESP32-S31 | not measured | not measured | not measured | not measured |
| ESP32-C6 behind P4 (WHY2025) | the C6's burst-gated stream, 3.9 M samples/s kept (M) | filterbank of 40 channels, 2x oversampled | 77 to 83 cycles a sample at 360 MHz, 40 channels (M) [details](#cmp-pre-channelized-esp32-c6-behind-p4-why2025) | [pcap](../../../apps/pcap/README.rst) |

**Details**

(cmp-pre-channelized-esp32-s3)=
**ESP32-S3**

- CPU load or cycles per sample: 8 x 2 MHz takes 11.5 cycles in the ring and 11.6 in the channelizer, in real time on average (M) [Channelizer](../../modem/channelizer.md).
- CPU load or cycles per sample: 3 x 5 MHz takes 6.5 in the ring and 56 in the decimators, 3.8 times its budget, so it does not fit (M).

(cmp-pre-channelized-esp32-c6-behind-p4-why2025)=
**ESP32-C6 behind P4, WHY2025**

- CPU load or cycles per sample: 77 to 83 cycles a sample at 360 MHz with 40 channels on busy 2.4 GHz air (M) [Channelizer](../../modem/channelizer.md). The filterbank takes 39, the detector 15 and the channel blocks 10 to 15.

:::

:::{tab-item} Demodulated

A {term}`demodulated` stream is symbols or bits instead of samples.

| Chip | Input rate | Output rate | CPU load or cycles per sample | App |
|---|---|---|---|---|
| ESP32 (MCH2022) | N/A | N/A | N/A | N/A |
| ESP32-S3 | 4 MS/s from the 16 MS/s ring (S) | symbols, bits and frames | Ubertooth about 53 of 60 cycles a sample; 802.15.4 about 40 of 60 (M) [details](#cmp-pre-demodulated-esp32-s3) | [ubertooth](../../../apps/ubertooth/README.rst), [wpan](../../../tests/bench/wpan/README.rst) |
| ESP32-C5 | N/A | N/A | N/A | N/A |
| ESP32-C6 | N/A: demodulation of its stream runs on the P4 behind it (next row) | N/A | N/A | N/A |
| ESP32-S31 | N/A | N/A | N/A | N/A |
| ESP32-C6 behind P4 (WHY2025) | 4 MS/s channels from the P4's filterbank (S) | pcapng packets | the P4's decoders: not measured (the bridge as a whole is 77 to 83 cycles a sample) | [pcap](../../../apps/pcap/README.rst) |

**Details**

(cmp-pre-demodulated-esp32-s3)=
**ESP32-S3**

- CPU load or cycles per sample: the Ubertooth full path takes about 53 of 60 cycles a sample open, and 10 closed (M) [GFSK and Bluetooth LE](../../modem/gfsk.md).
- CPU load or cycles per sample: 802.15.4 takes about 40 of 60 cycles, some 70 % of CPU 0 (M) [IEEE 802.15.4](../../modem/ieee802154.md).

:::

:::{tab-item} Combinations

Steps written with "+" run together.

| Chip | Input rate | Output rate | CPU load or cycles per sample | App |
|---|---|---|---|---|
| ESP32-S3: channelized + burst gating | 16 MS/s ring, 8 channels of 2 MHz (BLE) (S) | channel captures per packet | 8 x 2 MHz in real time on average (M) [details](#cmp-pre-combinations-esp32-s3-channelized-burst-gating) | [chancap](../../../apps/chancap/README.rst) |
| ESP32-S3: decimated + demodulated | 16 MS/s ring, every 4th pair or boxcar of 4 | 4 MS/s, then symbols | Ubertooth with a boxcar: 11.7 cycles a pair in the ring (M) [details](#cmp-pre-combinations-esp32-s3-decimated-demodulated) | [ubertooth](../../../apps/ubertooth/README.rst) |
| ESP32-C6 behind P4 (WHY2025): burst gating + channelized + demodulated | 80 MS/s at the radio (M) | 4 MS/s channels, frames | 77 to 83 cycles a sample at 360 MHz (M) [details](#cmp-pre-combinations-esp32-c6-behind-p4-why2025-burst-gating-channelized-demodulated) | [pcap](../../../apps/pcap/README.rst) |
| ESP32-C6 behind P4 (WHY2025): decimated + burst detection (paced channel mode) | 2 MS/s from the paced receive (M) | 802.15.4 frames, read at 4 MS/s through an interpolator | the P4's burst detector: 25 % of the CPU (M) [details](#cmp-pre-combinations-esp32-c6-behind-p4-why2025-decimated-burst-detection) | [pcap](../../../apps/pcap/README.rst) |
| ESP32-C5, ESP32-S31 | not measured | not measured | not measured | not measured |

**Details**

(cmp-pre-combinations-esp32-s3-channelized-burst-gating)=
**ESP32-S3: channelized + burst gating**

- CPU load or cycles per sample: 8 x 2 MHz runs in real time on average (M) [Channelizer](../../modem/channelizer.md). On air with the gates on, a few percent of the ring captures end in an overrun (M).

(cmp-pre-combinations-esp32-s3-decimated-demodulated)=
**ESP32-S3: decimated + demodulated**

- CPU load or cycles per sample: Ubertooth with a boxcar takes 11.7 cycles a pair in the ring (M) [ESP32-S3 ring](../../samples/rings-s3.md#decimation-by-four). The demodulator adds its 53 of 60.

(cmp-pre-combinations-esp32-c6-behind-p4-why2025-burst-gating-channelized-demodulated)=
**ESP32-C6 behind P4, WHY2025: burst gating + channelized + demodulated**

- CPU load or cycles per sample: the P4 bridge takes 77 to 83 cycles a sample at 360 MHz (M) [Channelizer](../../modem/channelizer.md).
- CPU load or cycles per sample: 12 to 27 % of the P4's CPU is to spare at the C6's 3.9 M samples/s.


(cmp-pre-combinations-esp32-c6-behind-p4-why2025-decimated-burst-detection)=
**ESP32-C6 behind P4, WHY2025: decimated + burst detection**

- CPU load or cycles per sample: the P4's burst detector takes 25 % of the CPU (M) [Burst gating and detection](../../modem/burst-gating.md). It took 54 % when it read sample by sample at 2 MS/s (M).
:::

::::
