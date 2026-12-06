# Radio concepts

<!-- nav-start -->
Previous: [The radio](index.md) · Up: [The radio](index.md) · Next: [Radio comparison](comparison.md)
<!-- nav-end -->

This page explains what the radio hands you: complex samples centered on the LO, and the
direct conversion that puts the unwanted products in the middle. It also lists the five chips. Read it first if you are new to SDR; the next pages assume it.

## Concept

### Complex baseband

The radio delivers its signal as complex samples, I/Q, centered on the local oscillator (LO).
Frequency 0 in the samples is the LO's frequency on air.

A complex stream shows a band as wide as its sample rate. What lies further out folds into that band
unless a filter keeps it out ([Filters](filters.md)). A snapshot is as wide as its rate
([micropython](../../apps/micropython/README.rst)). Which rates each chip delivers is the subject of
[Samples in and out](../samples/index.md).

### Direct conversion

The receiver is a direct conversion (zero IF) design: the RF mixer brings the channel straight down
to baseband. No vendor source says so. The evidence below points that way.

In a direct conversion receiver, the DC offset, the LO leakage and the 1/f noise land at 0 Hz, in the
middle of the band. [Impairments](impairments.md) measures them. [Tuning](tuning.md) shows how the
library moves the LO off the channel to keep them out.

:::{dropdown} Evidence for direct conversion
- The baseband I/Q is centered on the LO.
- The receive DC stands far over the noise floor at a paced stream's center
  ([Impairments](impairments.md#servos)).
- A tone of frequency 0 from the transmit tone generator is a carrier at the LO
  ([ESP32-C6 registers](../dev/registers-esp32c6.md#register-fe_tone0_reg-fe_tone1_reg-0x600a0420-0x600a0424)).
- The transmitter shows LO leakage and an I/Q image at -f ([Impairments](impairments.md)).
- The first baseband block after the mixer has separate I/Q capacitor codes, so the 90 degree split
  is inferred to sit at the RF mixer ([Transceiver](transceiver.md)).
:::

### One crystal

One crystal drives both the LO and the sample clock of every chip here. When it runs off, the carrier
and the sample rate move by the same ratio. [Impairments](impairments.md) measures the offset between
two boards. [Crystal calibration](crystal-calibration.md) measures the crystal against an LTE base
station and corrects it.

### Half duplex

Every chip has one RF front end and one antenna pin for both directions. It receives or transmits,
never both at once. [Transmit](../samples/transmit.md) explains the lock that keeps the two apart
and the turnaround between them.

## Chip lineup

The library runs on five chips. Their sample paths are in [Samples in and out](../samples/index.md),
the apps per chip in [Apps](../apps/index.md).

### Chips and boards

| Chip | Boards | Cores |
|---|---|---|
| ESP32-S3 | XIAO ESP32S3, Hackaday Communicator badge | SMP or single core |
| ESP32-C6 | XIAO ESP32C6, the WHY2025 badge's radio co-chip | single core |
| ESP32-C5 | Waveshare ESP32-C5-Zero | single core |
| ESP32-S31 | ESP32-S31-Function-CoreBoard-1, VIEWE 4.3 inch touch display board | SMP or single core |
| ESP32 (classic) | MCH2022 badge | two cores |

Board details, crystals, flash sizes, the bench setups and the S31 boot path are in [Chip notes](../dev/chips.md).

### Radio per chip

| Chip | Receive | Transmit | Wi-Fi driver | Registers |
|---|---|---|---|---|
| ESP32-S3 | 80, 40, 16 MS/s | dump engine, 80 or 40 MS/s | needed, or without it | [S3](../dev/registers-esp32s3.md) |
| ESP32-C6 | 80 MS/s (40 {term}`disputed`) | CPU-paced DC value | needed, or without it | [C6](../dev/registers-esp32c6.md) |
| ESP32-C5 | 80 to 4 MS/s | CPU-paced; dump engine | needed | [Chip notes](../dev/chips.md) |
| ESP32-S31 | 80 to 4 MS/s | tone; CPU-paced; dump engine | runs without it | [Chip notes](../dev/chips.md) |
| ESP32 (classic) | 80, 40, 16 MS/s | none | needed | |

[Tuning](tuning.md) gives the PLL lock range and LO reach per chip with their measurements, and which
chips have the 5/6 divider. [Transceiver](transceiver.md) explains the 40 MS/s dispute of the C6.
[Samples in and out](../samples/chain.md#radio-without-the-wi-fi-driver) covers the radio without the Wi-Fi driver
(`CONFIG_ESP_SDR_PHY_ONLY`).

## Further reading

- **Use it:** [Tuning](tuning.md): where the LO sits and which frequencies tune.
- **Go deeper:** [Transceiver](transceiver.md): the analog chain block by block.
- **Evidence:** [Impairments](impairments.md): DC offset, LO leakage and image, measured.
- **Look up:** [Chip notes](../dev/chips.md): boards, revisions and boot paths.

<!-- nav-start -->
Previous: [The radio](index.md) · Up: [The radio](index.md) · Next: [Radio comparison](comparison.md)
<!-- nav-end -->
