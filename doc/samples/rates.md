# Sample rates per board

<!-- nav-start -->
Previous: [Paced streams](paced.md) · Up: [Samples in and out](index.md) · Next: [Host transports](transports.md)
<!-- nav-end -->

This page gives the best gapless sample rate of every board: on the chip, over Ethernet and over the best link without it. Read it to see which board can feed your host at which rate. Every figure has a grade and a link to its log.

## How to read it

Grades: {term}`measured` is M, {term}`derived` is D and {term}`stated` is S. {term}`Not measured <not measured>` means no figure exists. A rate in MS/s is millions of complex samples a second. "10+10 bit" is I bits plus Q bits.

- {term}`Gapless <gapless>` means no sample is lost between the first and the last of a run.
- "No Ethernet" means the board has no Ethernet port, or no driver for it in this repository.
- {term}`Paced <paced>` transmit writes one sample at a time from the CPU, so its rates are low.
- {term}`Loop transmit <loop transmit>` repeats a waveform held in memory: gapless but periodic.

## Best rate per board

![Dot plot of the best sample rate per board on a log axis from 100 kS/s to 100 MS/s, in a receive panel and a transmit panel, each with the rate on the chip and the rate to or from the host. Values are measured unless marked stated or derived. Receive, chip then host: XIAO ESP32S3 16 MS/s and 500 kS/s over USB; XIAO ESP32C6 80 MS/s with burst gating and 250 kS/s over USB (stated); ESP32-C5-Zero 40 MS/s and 250 kS/s over USB; S31 CoreBoard 80 MS/s and 80 MS/s over Ethernet; VIEWE ES31S no chip figure (as the CoreBoard where the pads allow) and 20 MS/s over USB; MCH2022 badge snapshots only and 449.6 kS/s over USB, not gapless; WHY2025 badge 80 MS/s with burst gating as the C6 (stated) and 2 MS/s over USB. Transmit, chip then host: S3 80 MS/s loop and 400 kS/s over USB; C6 250 kS/s paced (stated) and 125 kS/s over USB; C5 80 MS/s loop and 125 kS/s over USB; S31 CoreBoard 80 MS/s loop and 40 MS/s over Ethernet, marginal; VIEWE not measured; MCH2022 none; WHY2025 250 kS/s paced (stated) and 250 kS/s over USB (stated).](rates-best.svg)

*Only the S31 CoreBoard carries its full on-chip receive rate to the host, 80 MS/s over Ethernet. Over USB the host links stay at 2 MS/s or less, except the S31 boards at 20 MS/s over USB high speed. In transmit only Ethernet on the S31 CoreBoard exceeds 400 kS/s (20 MS/s clean, 40 MS/s marginal).*

The two tables below are the same data as the figure. S31 transmit at 40 MS/s over Ethernet is marginal: it is over the test margin ([margin entry](../dev/rate-measurements.md#transmit-over-ethernet-margin)).

## Receive

| Board (chip) | Gapless into RAM | Gapless over Ethernet | Best link without Ethernet |
|---|---|---|---|
| XIAO ESP32S3 (ESP32-S3) | 16 MS/s, 10+10 bit (M) | No Ethernet | 500 kS/s over USB full speed (M) |
| ESP32-S3-DevKitC (ESP32-S3) | As the XIAO ESP32S3 (same chip), not measured here | No Ethernet | As the XIAO ESP32S3, not measured here |
| XIAO ESP32C6 (ESP32-C6) | 80 MS/s, 10+10 bit sent as int8, 120 s (M) | No Ethernet | 250 kS/s of 8-bit I/Q over USB (S) |
| ESP32-C5-Zero (ESP32-C5) | 40 MS/s, 4+4 bit, 40 s (M) | No Ethernet | 250 kS/s of 8-bit I/Q over USB, 60 s (M) |
| S31 Function CoreBoard (ESP32-S31) | 80 MS/s, 4+4 bit (M) | 80 MS/s of 4+4 bit, 10 min, 0 lost (M) | 20 MS/s over USB high speed, 300 s (M) |
| VIEWE ES31S (ESP32-S31) | As the CoreBoard where the pads allow | No Ethernet | 20 MS/s over USB, gapless (M) |
| MCH2022 badge (ESP32) | No gapless path; snapshots at 80, 40 or 16 MS/s (S) | No Ethernet | 449.6 kS/s over USB with 2 MS/s decimation, not gapless (M) |
| WHY2025 badge (ESP32-P4, ESP32-C6) | As the XIAO ESP32C6: the radio is the C6's | No Ethernet | 2 MS/s over USB high speed, 5 s runs (M) |

## Transmit

| Board (chip) | Loop or paced transmit | Gapless from the host over Ethernet | Best link from the host without Ethernet |
|---|---|---|---|
| XIAO ESP32S3 (ESP32-S3) | Loop transmit, 80 or 40 MS/s, periodic content (M) | No Ethernet | 400 kS/s over the USB network, 100 % on air (M) |
| ESP32-S3-DevKitC (ESP32-S3) | As the XIAO ESP32S3, not measured here | No Ethernet | As the XIAO ESP32S3, not measured here |
| XIAO ESP32C6 (ESP32-C6) | No loop transmit; paced, DAC up to 250 kS/s (S) | No Ethernet | 125 kS/s over USB is reliable (M) |
| ESP32-C5-Zero (ESP32-C5) | Loop, 80 or 40 MS/s, measured at about 80 MS/s (M) | No Ethernet | 125 kS/s over USB is reliable (M, {term}`disputed` above that) |
| S31 Function CoreBoard (ESP32-S31) | Loop, 80, 40 or 20 MS/s, measured at about 80 MS/s (M) | 20 MS/s clean, 40 MS/s is marginal (M) | No transmit app over USB high speed |
| VIEWE ES31S (ESP32-S31) | As the CoreBoard (same chip). Not measured on this board. | No Ethernet | Not measured |
| MCH2022 badge (ESP32) | None: no transmit. | No Ethernet | None |
| WHY2025 badge (ESP32-P4, ESP32-C6) | The C6's paced transmit, 250 kS/s (S) | No Ethernet | 250 kS/s over USB high speed through the P4 (S) |

## Details per board

The tables give the headline per cell. The rest is here, with its grade; every entry is in the [rate log](../dev/rate-measurements.md).

:::{dropdown} Receive details
- **XIAO ESP32S3:** 4 MS/s with `RING_BOX4` is gapless for minutes (M). FIR output runs at 500 to 15.625 kS/s, gapless (M). 250 kS/s of 16 bit holds for 60 s (M). The USB network carries only 0.204 MS/s of raw snapshots, not gapless (M).
- **XIAO ESP32C6:** burst gating keeps 1.07 to 1.87 MS/s (D). Paced receive reaches about 4.7 MS/s of boxcar (S); [Paced streams](paced.md) has the ceiling.
- **ESP32-C5-Zero:** after box16 and a CIC the on-chip rate is at most 312.5 kS/s (D).
- **S31 CoreBoard:** the diagnostic bus holds 40 MS/s of 8+8 bit for 60 s (M). The dump-engine ring holds 20 MS/s of 10+10 bit, 99.995 % of the words in 1 s (M). The one-core image loses 21 % at 80 MS/s over Ethernet (M).
- **VIEWE ES31S:** the diagnostic bus uses the panel's data lines and leaves the display dark. The display stream reaches 8.4 to 9.8 MS/s, not gapless (D).
- **MCH2022 badge:** the raw rate is 5.41 MS/s at 2 MS/s decimation (D). The framed UART at 5 Mbaud carries 178.9 kS/s (M).
- **WHY2025 badge:** the P4 channelizer dropped nothing at 8 MB/s kept (M).
:::

:::{dropdown} Transmit details
- **XIAO ESP32S3:** the generator mode gives 40 MS/s, gapless; 500 kS/s generated on chip is gapless (M). Osmosdr over USB full speed holds 250 kS/s for 66 s without an underrun (M).
- **ESP32-C5-Zero:** the paced library poll keeps up to 1.35 MS/s and a tight loop 8 MS/s (S). The loop rate is measured as cycles (M).
- **S31 CoreBoard:** paced transmit is exact at 250 kS/s for 1 s (M). Over Ethernet 20 MS/s stays inside the test margin and 40 MS/s does not (M).
- **VIEWE ES31S:** the paced DAC word rate runs up to 2 MHz with the SMP block path (S); the paced buffer gives 187 kS/s (D).
- **WHY2025 badge:** SDIO from the P4 to the C6 carries 250 kS/s (M).
:::

## Conflicting figures

Each disagreement has one home. This page states the headline.

- **C5 transmit at 250 kS/s:** {term}`disputed`. 125 kS/s is reliable on both sources. Home: [Host-fed transmit](transports.md#host-fed-transmit).
- **C6 paced receive ceiling:** about 4.7 MS/s (S), against a measured 2.5 MS/s with 3 % late; 3.2 MS/s does not fit (M). Home: [rate log](../dev/rate-measurements.md#conflicting-figures).
- **S3 low LO edge:** four values, 1817 MHz on air. Home: [Tuning](../radio/tuning.md#conflicting-figures).
- **MCH2022 USB full speed and triggered snapshot:** see the [rate log](../dev/rate-measurements.md#conflicting-figures).

## Derived values

The arithmetic behind every (D) value is in the [rate log](../dev/rate-measurements.md#derived-values): a rate is a count of samples divided by a time.

## Open measurements

No rate exists yet for these (not measured):

- the DevKitC itself, and VIEWE ES31S on-chip processing and USB transmit;
- Ethernet on any board but the S31 CoreBoard, and a gapless WHY2025 ring through the P4;
- the open cells of [Radio comparison](../radio/comparison.md).

The full list is in the [rate log](../dev/rate-measurements.md#open-measurements).

## Further reading

- **Use it:** [Gapless receive](rings.md): which ring gives the rate.
- **Go deeper:** [Radio comparison](../radio/comparison.md): acquisition modes per chip.
- **Evidence:** [Rate measurements](../dev/rate-measurements.md): every figure with its grade.
- **Look up:** [Glossary](../glossary.md): the terms of this page.

<!-- nav-start -->
Previous: [Paced streams](paced.md) · Up: [Samples in and out](index.md) · Next: [Host transports](transports.md)
<!-- nav-end -->
