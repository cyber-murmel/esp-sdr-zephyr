# The sample chain

<!-- nav-start -->
Previous: [Samples in and out](index.md) · Up: [Samples in and out](index.md) · Next: [Operating modes](modes.md)
<!-- nav-end -->

This page follows a sample from the ADC to a host and from a host to the DAC. You learn the sample word, the four pieces of hardware that move samples, what each chip's engine takes from memory and how the radio runs without the Wi-Fi driver. Read [The radio](../radio/index.md) first.

## Concept

### The digital chain

The flowchart follows the `vrt_49_2` app on the ESP32-S3: receive from the ADC to a host sample, transmit from a host sample to the DAC. Its labels name that app's path. The file names behind each step are in the block below the flowchart.

The packet types and sample formats are in [vrt_49_2 on the ESP32-S3](../../apps/vrt_49_2/doc/s3.rst). The analog blocks before the ADC and after the DAC are in [Transceiver](../radio/transceiver.md).

```mermaid
flowchart LR
    subgraph RX["RX: radio to host sample"]
        direction TB
        R1["`**Analog receive path**
The radio`"]
        R2["`**ADC**
10-bit I/Q`"]
        R3["`**Capture engine**
HW fills a DRAM bank`"]
        R4["`**Receive library**
raw / CIC decimate / fold`"]
        R5["`**Packing**
8/12/16-bit items`"]
        R6["`**VITA 49.2 packet**`"]
        R7["`**UDP/IPv6 send**`"]
        R8["`**USB CDC-NCM**
device side`"]
        R9["`**Host NIC**
esdr0`"]
        R10["`**Host script**
decode to IQ samples`"]
        R1 --> R2 --> R3 --> R4 --> R5 --> R6 --> R7 --> R8 --> R9 --> R10
    end

    subgraph TX["TX: host sample to radio"]
        direction TB
        T1["`**Host script**
encode VITA packets`"]
        T2["`**Host NIC**
esdr0`"]
        T3["`**USB CDC-NCM**
device side`"]
        T4["`**UDP receive**
decode, timestamp`"]
        T5["`**PSRAM ring buffer**
sample queue`"]
        T6["`**Bank fill**
PIE/C interpolation
into the idle bank`"]
        T7["`**2 DAC banks**
loop mode, bank flip`"]
        T8["`**DAC**
10-bit I/Q`"]
        T9["`**Analog transmit path**
The radio`"]
        T1 --> T2 --> T3 --> T4 --> T5 --> T6 --> T7 --> T8 --> T9
    end
```

:::{dropdown} Code behind each step
- Receive library: `esp_sdr_rx`; packing: `iq_pack`; packets: `vrt_rx.c`; send: `transport_udp.c`.
- USB CDC-NCM: `cdc_ncm_eth0` on the dwc2 device controller.
- Host scripts: `esp_sdr_lab.py` or `vrt_rx.py` on receive, `esp_sdr_lab.py txstream` or `vrt_tx.py` on transmit.
- Transmit device side: `vrt_tx.c` receives, decodes and timestamps; the leader's filler interpolates.
:::

### Receive chain

The dump engine writes raw I/Q words straight into a DRAM bank. The CPU touches no sample until the snapshot is complete ([Snapshots](snapshots.md)). The receive library then reads the words raw, CIC-decimated or folded, and packs them into 8, 12 or 16-bit items.

The app puts the items into VITA 49.2 packets and sends them over UDP/IPv6 through USB CDC-NCM. On the host they arrive at the network interface `esdr0`. A host script decodes them to I/Q samples. [Host transports](transports.md) describes the link.

### Transmit chain

On the host, a script encodes VITA 49.2 packets and sends them through `esdr0` and USB CDC-NCM. The device receives them over UDP, decodes them, places them by their timestamps and queues the samples in a ring in PSRAM.

The bank fill writes the idle one of two DAC banks, interpolating with PIE or in C. The DAC plays the banks in loop mode, flipping between them. The mechanism is in [Gapless streaming](transmit.md#gapless-streaming).

### Sample word formats

The dump engine uses 32-bit words with two 10-bit fields in both directions: it writes them on receive and plays them on transmit. Each field is two's complement, -512 to 511.

- Receive: the low field holds Q and the high field holds I. That is measured on the ESP32-S3 (M). On the ESP32-C6 it is assumed: no tone has checked it (not measured).
- Transmit: the low field holds I and the high field holds Q, and the top bits are 0. That is measured on both chips (M).
- Hosts conjugate the raw ring, because upstream says it comes out spectrally inverted (S).

The sources and the dates of the runs are in [Sample memory](../dev/sample-memory.md#sample-word-evidence).

:::{dropdown} Word layout
| Word | Bits 9:0 | Bits 19:10 | Bits 31:20 |
|---|---|---|---|
| Receive, in the bank | Q | I | S3: unused here (upstream reads 27:20 as gain metadata, unverified); C6: not stated |
| Transmit, played by the DAC | I | Q | 0 |

The packed form IQ8 is bits 19:12 then 9:2, I then Q.
:::

:::{dropdown} How the receive orientation was found
- On the S3, detuning only the receive LO against a known carrier: with I taken from the low field, a tone below the LO showed up above it.
- Upstream's code comments call the low field I.
- Upstream's docs say the raw ring comes out spectrally inverted, so hosts conjugate: the same finding from the other side.
- The ring keeps upstream's kernels, filters `j conj(z)` and swaps the outputs.
:::

### Hardware that moves samples

Four pieces of hardware move samples between the radio and memory or the CPU. Each gets one paragraph here. The pages of this part have the details.

#### Dump engine

The capture and the DAC loop transmit use the Wi-Fi MAC's undocumented dump engine, whose layout comes from upstream esp-sdr. In one-shot mode it fills a bank with a snapshot and stops ([Snapshots](snapshots.md)). In circular mode it writes a ring without a stop while the CPU follows its write index ([Gapless receive](rings.md)).

On the DAC side it plays words out of memory once, in a loop, or, on the C5 and S31, a number of times ([Transmit](transmit.md)). The register fields are on [ESP32-S3 registers](../dev/registers-esp32s3.md) and [ESP32-C6 registers](../dev/registers-esp32c6.md).

#### IQ estimator

The modem's IQ estimator sums the 80 MHz baseband samples in hardware. The CPU reads the running sums and takes their differences. Three paths use it:

- paced receive, for its samples ([Paced streams](paced.md));
- the C6 trigger, for its power windows ([Triggered snapshots](snapshots.md#triggered-snapshots));
- the C6 gapless ring, to choose what it keeps ([Gapless receive](rings.md)).

#### TX DC value register

The TX DC value register drives the DAC once the vendor tone path has turned the transmit chain on. The CPU writes it at each sample instant ([Paced streams](paced.md)). Its word is the transmit layout above, which the S31's dump engine also plays ([Transmit](transmit.md)).

#### Modem diagnostic bus

The modem's diagnostic bus carries the I/Q fields of the dump word. It is looped through pads into the PARLIO receiver and collected by a GDMA ring. That gives a gapless stream. The C5 carries 4+4 bits at 40 MS/s and the S31 8+8 bits, both (M). See [Gapless receive](rings.md).

## Use it

### Sample paths per chip

Each chip offers a different set of paths: snapshots, gapless rings, transmit and paced streams. To use one:

- Take one capture: [Snapshots](snapshots.md).
- Stream without gaps: [Gapless receive](rings.md).
- Send samples: [Transmit](transmit.md), or [Paced streams](paced.md) at low rates.

The block below names each path with its header and Kconfig option. The rates and tuning ranges chip by chip are in [Sample rates per board](rates.md).

:::{dropdown} Paths, headers and Kconfig
| Path | Header | Kconfig | Chips | Page |
|---|---|---|---|---|
| Snapshots | `esp_sdr_rx.h` | `CONFIG_ESP_SDR`; decimated and folded with `CONFIG_ESP_SDR_RX_DECIM` | S3, C6, C5, S31, ESP32 | [Snapshots](snapshots.md) |
| Triggered snapshots | `esp_sdr_trig.h` | `CONFIG_ESP_SDR_TRIG` | C6 | [Snapshots](snapshots.md) |
| Ring of three banks | `esp_sdr_ring.h` | `CONFIG_ESP_SDR_RING`, `CONFIG_ESP_SDR_RING_BOX4`, `CONFIG_ESP_SDR_RING_RAW` | S3 | [Gapless receive](rings.md) |
| Channelized snapshots | `esp_sdr_chancap.h` | `CONFIG_ESP_SDR_CHANCAP` | S3 | [Channelizer](../modem/channelizer.md) |
| Gapless 80 MS/s ring | `esp_sdr_gapless.h` | `CONFIG_ESP_SDR_GAPLESS` (with `CONFIG_ESP_SDR_PHY_ONLY`) | C6 | [Gapless receive](rings.md) |
| Diagnostic-bus ring, 4+4 bit | `esp_sdr_diag.h` | `CONFIG_ESP_SDR_DIAG` | C5 | [Gapless receive](rings.md) |
| Diagnostic-bus ring, 8+8 bit | `esp_sdr_diag16.h` | `CONFIG_ESP_SDR_DIAG16` | S31 | [Gapless receive](rings.md) |
| Dump-engine ring | `esp_sdr_dumpring.h` | `CONFIG_ESP_SDR_DUMPRING` | S31 | [Gapless receive](rings.md) |
| Transmit and loop transmit | `esp_sdr_tx.h` | `CONFIG_ESP_SDR`; two-bank loops with `CONFIG_ESP_SDR_BANK1` | S3 | [Transmit](transmit.md) |
| Gapless transmit stream | `esp_sdr_tx.h` | `CONFIG_ESP_SDR_TX` (needs PSRAM and `librftest.a`) | S3 | [Transmit](transmit.md) |
| Loop transmit | `esp_sdr_replay.h` | `CONFIG_ESP_SDR_REPLAY` | C5, S31 | [Transmit](transmit.md) |
| Transmit stream from the network | `lib/esp_sdr/src/txs` (no public header) | `CONFIG_ESP_SDR_S31_TXMEM`, `CONFIG_ESP_SDR_TXS_PIE` | S31 | [Transmit stream library](../dev/txs.md) |
| Carrier | `esp_sdr_tx.h` (`esp_sdr_tx_tone_start()`) | | S31 | [Transmit](transmit.md) |
| Paced receive | `esp_sdr_paced.h` | `CONFIG_ESP_SDR_PACED` | C6, C5 | [Paced streams](paced.md) |
| Paced transmit | `esp_sdr_paced.h` | `CONFIG_ESP_SDR_PACED` | C6, C5, S31 | [Paced streams](paced.md) |
| Memory to memory DMA | `esp_sdr_dma.h` | `CONFIG_ESP_SDR_DMA` | S3 | [DMA chains for I/Q](../dev/dma-chains.md) |
:::

## Per chip

### SRAM bank ownership

While the engine writes or reads a bank, the CPUs cannot reach any of it, so nothing else may live there. Linker snippets reserve the banks. A link error "DRAM image overlaps the ... bank(s)" means the image grew into one. The addresses are in [Sample memory](../dev/sample-memory.md#bank-ownership-by-chip).

- **ESP32-S3:** the engine takes one 64 KiB bank at a time. The ring uses three banks at the top of internal DRAM. The linker snippets keep the heap and the image below them. [Code placement](../dev/code-placement.md) has the limits of the rest of the RAM.
- **ESP32-C6:** the engine takes a whole 128 KiB block. The gapless rotation needs two blocks (1 and 2), and an image with the Wi-Fi driver fills blocks 0 and 1. So the ring needs the radio without the driver (below), whose image fits block 0.
- **ESP32-C5:** while the engine plays, it owns all of block 1 (128 KiB), the only bank for snapshots. The CPU's reads there return the last word it read, writes are dropped and nothing faults. No diagnostic-bus ring runs meanwhile.
- **ESP32-S31:** the engine works in 128 KiB groups of the TCM. What each path takes is in the block below.

:::{dropdown} Groups per path on the ESP32-S31
| Path | Group it takes | What it means for the CPU |
|---|---|---|
| Snapshots | the whole upper group, ROM data included | interrupts off, code and stack below, no ROM or PHY calls |
| Dump-engine ring | group 2; the upper group during a turn, up to 21 us (M) | CPU reads in group 2 give the engine's words, writes are lost |
| Loop transmit | group 2, while it plays | the image ends below group 2; a capture or the ring returns -EBUSY |
| diag16 ring | shares the loop transmit's group | as for loop transmit |
| Ring stage of the Pcap engine | the upper group, past the dump ring's words | written from IRAM |

- During a turn the other core waits in its stall interrupt.
- The upper group stays the CPU's for loop transmit: owning it would take the ROM's data (PHY table, cache writeback) from the CPUs. Whether the engine would play it was not measured on air ([S31 findings](../dev/txs-board-findings.md#measured-2026-11-25-the-dump-engine-and-its-groups)).
- A capture or the ring would write the ownership register, hence the -EBUSY while loop transmit plays.
:::

### Radio without the Wi-Fi driver

`CONFIG_ESP_SDR_PHY_ONLY` brings the PHY up without the Wi-Fi driver. The C6 needs it for the gapless ring, the S3 gains RAM from it, and the S31 always runs this way.

**ESP32-S3.** Unlike on the C6, the level does not drop. Against the same builds with the driver, on an S3 board:

- The noise floor, on the AGC and at a forced gain, is the same within 0.7 dB (M).
- `apps/osmosdr` at 250 kS/s shows no overflows either way, and `tests/bench/wpan` passes frames and ACKs both ways (M).
- The DRAM image ends about 30 KB lower and the signed image is about 300 KB smaller (M).
- `apps/multiapp` and `apps/ubertooth` select it on the S3. Ubertooth followed connections with the same stream loss either way (M).
- The other standalone S3 apps keep the driver.

The full table is in [Sample memory](../dev/sample-memory.md#phy-only-against-the-wi-fi-driver-on-the-s3).

**ESP32-C6.**

- The PHY comes up in about 70 ms (M), and the image fits block 0.
- Without the driver nothing sets a receive gain. The level stays some 20 dB low until a gain is forced (M).
- The driver's periodic receive glitch is gone.

**ESP32-S31.** Without the Wi-Fi driver's start, the receiver enable bit must be set by hand ([Transceiver](../radio/transceiver.md#esp32-s31-receiver-enable)).

:::{dropdown} How the option starts the PHY
- On the S3 it brings the PHY up as on the C6, with the S3's Wi-Fi clock enable for the modem clock. `CONFIG_ESP_PHY_ENABLE_USB` keeps the USB controller running from the PLL the PHY calibrates.
- On the C6 it calls `esp_timer_init()`, the Wi-Fi power domain and modem clock, `esp_phy_enable()` and `phy_wifi_enable_set()` through the HAL.
:::

## Further reading

- **Use it:** [Snapshots](snapshots.md): take and read one capture.
- **Go deeper:** [Gapless receive](rings.md): the rings that stream without gaps.
- **Go deeper:** [Transmit](transmit.md): loop transmit, gapless streaming and the carrier.
- **Evidence:** [Sample memory](../dev/sample-memory.md): bank addresses and word evidence.
- **Look up:** [Sample rates per board](rates.md): every path's rates per chip.

<!-- nav-start -->
Previous: [Samples in and out](index.md) · Up: [Samples in and out](index.md) · Next: [Operating modes](modes.md)
<!-- nav-end -->
