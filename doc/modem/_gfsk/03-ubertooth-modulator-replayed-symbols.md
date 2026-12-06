## Ubertooth modulator: reused symbols

The transmit modes compute every DAC sample at 40 MS/s, 40 samples a symbol. That costs 6.7 cycles a sample as a static count, so 267 MHz for real time on one core.

At modulation index 0.5 (BLE advertising, TX_TEST with the LE modulation) a symbol's start phase is one of 4 values. The words of a symbol then depend only on the 3 bit history and that start phase: 32 rows of 40 words, 5 KB. Each transmit mode builds the rows when it starts. The DAC filler then copies one row a symbol.

Other deviations (BR 160 kHz, TX_GENERIC) and the ramps and edges of a burst keep the computed path. The rows give the same words as the computed path for the first 8192 symbols of a burst (a BLE packet has at most 400). After that a sample can differ by at most 4 LSB. The rows' placement and the copy loops are in the [demodulator studies](../../apps/ubertooth-internals-demod.md#modulator-reused-symbols).

| Path | Cycles a sample | Real time at 40 MS/s needs | Grade |
|---|---|---|---|
| Computed (static count) | 6.7 | 267 MHz | D |
| Computed, measured (XIAO S3, best of 32 blocks) | 7.9 | 316 MHz | [M](../../apps/ubertooth-internals-demod.md#modulator-reused-symbols) |
| Loop transmit, scalar copy | 3.1 | 124 MHz | [M](../../apps/ubertooth-internals-demod.md#modulator-reused-symbols) |
| Loop transmit, 128-bit copy (interrupts off) | 1.5 | 60 MHz | [M](../../apps/ubertooth-internals-demod.md#modulator-reused-symbols) |

A host's Bluetooth adapter sees the XIAO's BTLE_SLAVE advertising with the loop transmit path and with the computed path (M, [log](../../apps/ubertooth-internals-bugs.md#modulator-on-air)). Treat that as reception, not as a delivery rate.
