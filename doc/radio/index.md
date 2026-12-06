# The radio

<!-- nav-start -->
Previous: [Dependencies](../overview-dependencies.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Radio concepts](concepts.md)
<!-- nav-end -->

This part follows the signal through the analog radio of each chip: antenna to ADC on receive, DAC to
antenna on transmit. You learn which chips receive, which transmit and which frequencies they tune.

## Start here

- New to SDR: [Radio concepts](concepts.md) explains I/Q samples, direct conversion and the chips.
- Which chip fits: [Radio comparison](comparison.md) puts the five chips side by side.
- Which frequencies: [Tuning](tuning.md) gives the lock ranges with their measurements.
- Samples to a host: [Samples in and out](../samples/index.md) starts where the ADC ends.
- Apps per chip: [Apps](../apps/index.md).

## Chips at a glance

| Chip | Receives | Transmits | LO on air | Details |
|---|---|---|---|---|
| ESP32-S3 | yes | yes | 1817 to 2793 MHz (M) | [Tuning](tuning.md) |
| ESP32-C6 | yes | yes | 1774 to at least 2856 MHz (M) | [Tuning](tuning.md) |
| ESP32-C5 | yes | yes | 2140 to 2716 and 4734 to 5900 MHz (M) | [Tuning](tuning.md) |
| ESP32-S31 | yes | yes | 2200 to about 2900 MHz (S) | [Tuning](tuning.md) |
| ESP32 (classic) | yes | no | not measured | [Radio concepts](concepts.md#chip-lineup) |

## This part

1. [Radio concepts](concepts.md): I/Q samples, direct conversion, the chip lineup and bench setups.
2. [Radio comparison](comparison.md): the chips side by side, with the rates and switch times.
3. [Transceiver](transceiver.md): the analog chain block by block, with registers and calls.
4. [Tuning](tuning.md): the RF PLL, the lock ranges, the retune time and where the LO sits.
5. [Gain](gain.md): the receive gain and AGC, the clip guard and the transmit gain.
6. [Filters](filters.md): the low-pass filters, the channel bandwidth and aliasing.
7. [Impairments](impairments.md): DC offset, LO leakage, spurs, clipping and phase noise.
8. [Crystal calibration](crystal-calibration.md): the crystal's error against LTE and its storage.
9. [Coexistence](coexistence.md): what the SDR, Wi-Fi and ESP-NOW share.

```{toctree}
:maxdepth: 1
:hidden:

concepts
comparison
transceiver
tuning
gain
filters
impairments
crystal-calibration
coexistence
```

<!-- nav-start -->
Previous: [Dependencies](../overview-dependencies.md) · Up: [esp-sdr-zephyr](../index.rst) · Next: [Radio concepts](concepts.md)
<!-- nav-end -->
