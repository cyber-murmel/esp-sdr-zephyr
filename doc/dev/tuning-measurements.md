# Tuning bench

<!-- nav-start -->
Previous: [ESP32-C6 registers](registers-esp32c6.md) · Up: [Reference](index.md) · Next: [Gain, filter and impairment bench](gain-measurements.md)
<!-- nav-end -->

This log holds the measurements behind [Tuning](../radio/tuning.md): lock limits, the capacitor code against PLL frequency, retune times and the ESP32-C5 low edge. The summary comes first, then one dated entry per run with its setup.

## Summary

| Result | Chip | Value | Grade | Entry |
|---|---|---|---|---|
| PLL locks on air | ESP32-S3 | 2180 to 2793 MHz | M | [VCO window](#vco-window-and-lock-limits-bench-2026-10-09) |
| LO on air through the divider | ESP32-S3 | 1817 to 2793 MHz | M | [VCO window](#vco-window-and-lock-limits-bench-2026-10-09) |
| PLL locks on air | ESP32-C6 | 2128 to at least 2856 MHz | M | [VCO window](#vco-window-and-lock-limits-bench-2026-10-09) |
| LO on air through the divider | ESP32-C6 | 1774 to at least 2856 MHz | M | [VCO window](#vco-window-and-lock-limits-bench-2026-10-09) |
| Lock windows | ESP32-C5 | 2140 to 2716 and 4734 to 5900 MHz | M | [C5 windows](#esp32-c5-lock-windows) |
| Carrier below 2400 MHz | ESP32-C5 | 2150 to 2400 MHz | M | [C5 low edge](#esp32-c5-low-edge-carrier-2026-12-04) |
| Retune time | ESP32-S3 | 3161 us on the grid, 3784 to 3804 us off it | M | [Retune time](#retune-time-2026-10-14) |
| Scan LO ranges | S3, S31, C6 | 1840 to 2780, 2205 to 2870 and 1800 to 2890 MHz | M | [Scan](#scan-ranges-and-retunes-2026-11-10) |
| Divider reach by LTE calibration | S3, C6 | about 1865 and 1775 MHz | M | [Calibration reach](#divider-reach-by-the-lte-calibration) |

The S3 low edge has four values from four sources, and the C6 upper edge disagrees with the S3's: [Conflicting figures](../radio/tuning.md#conflicting-figures) on the Tuning page names both.

## VCO window and lock limits, bench 2026-10-09

Setup: one chip each of the ESP32-S3 and the ESP32-C6; the sources do not name the boards. A search from 200 to 6000 MHz found nothing locking directly below 2180 or above 2793 MHz on the S3. The frequencies are the PLL's: the LO is the PLL divided by 1.2 behind the divider. Code is the capacitor code (`0x62:5` plus 256 times `0x62:7[2]`), reg 12 is the raw `0x62:12`.

![Capacitor code against PLL frequency on the ESP32-S3 and the ESP32-C6](tuning-codes.svg)

*A higher PLL frequency needs a lower capacitor code. Below the VCO window the code stays at its maximum (383 on the ESP32-S3, 351 on the ESP32-C6), above it at 0.*

### ESP32-S3

| PLL MHz | Code | Reg 12 |
|---|---|---|
| 2170 to 2192 | 383 | 0x04 (below the window) |
| 2193 | 383 | 0x00 |
| 2210 | 371 | 0x00 |
| 2300 | 293 | 0x00 |
| 2412 | 208 | 0x00 |
| 2500 | 148 | 0x00 |
| 2600 | 88 | 0x00 |
| 2700 | 34 | 0x02 |
| 2750 | 9 | 0x02 |
| 2780, 2781 | 0 | 0x02 |
| 2782 and up | 0 | 0x0a (above the window) |

| Limit | Range |
|---|---|
| VCO window, `0x62:12[3:2]` = 0 (PLL) | 2193 to 2781 MHz (2780 in another run) |
| PLL locks on air | 2180 to 2793 MHz |
| LO without `-ERANGE` | 1828 to 2781 MHz |
| LO on air | 1817 to 2793 MHz |

### ESP32-C6

| PLL MHz | Code | Reg 12 |
|---|---|---|
| 2110 to 2138 | 351 | 0x05 (below the window) |
| 2140 | 351 | 0x01 |
| 2412 | 189 (187 in another run) | 0x00 |
| 2413 | 187 | |
| 2437 | 177 | |
| 2600 | 102 | 0x00 |
| 2800 | 29 | 0x02 |
| 2884 | 3 | 0x02 |
| 2888 to 2900 | erratic: 324, 430, 337, 321 | 0x09 |
| 2904 | 0 | 0x02 |
| 2908 and up | 0 | 0x0a (above the window) |

| Limit | Range |
|---|---|
| VCO window, `0x62:12[3:2]` = 0 (PLL) | 2140 to 2884 MHz |
| PLL locks on air | 2128 to at least 2856 MHz (limit of the S3 transmitter) |
| LO without `-ERANGE` | 1784 to 2884 MHz |
| LO on air | 1774 to at least 2856 MHz |

The code 430, seen in the erratic band 2888 to 2900 MHz, shows that all 9 bits of the code exist.

Reading the run:

- Below the window the calibration pins the code at its maximum, above it at 0. Repeated calibrations at one frequency land a few codes apart.
- The window sits about 12 MHz inside the lock limits, so `-ERANGE` errs on the safe side.
- The limits are the same with and without the divider, so they are VCO limits. They are untested over temperature.
- `0x62:12[1]` is set from about 2700 MHz up on both chips, and `0x62:12[0]` below about 2412 MHz on the C6. Their meaning is unknown.
- The fields are RFPLL_R12 on the register pages ([ESP32-S3 registers](registers-esp32s3.md#register-rfpll_r12-0x6212), [ESP32-C6 registers](registers-esp32c6.md#register-rfpll_r12-0x6212)).

## ESP32-C5 lock windows

The C5 has no lock flag. The library compares the tuned LO with a table of windows measured on the bench; the sources give no date.

| Path | Locks | Note |
|---|---|---|
| Full channel setup | 2400 to 2716 MHz and 4734 to 5900 MHz | 2717 to 4733 MHz does not lock; above 5900 MHz the setup fails |
| Setup at 2400 MHz plus the offset call | down to 2140 MHz | 2130 MHz failed, possibly the receiver's limit |
| Table used for `-ERANGE` | 2150 to 2716 MHz and 4734 to 5900 MHz | floor `C5_LO_MIN_MHZ` is 2150 MHz |

Wi-Fi bursts received with the LO off the channel grid (2433, 2444, 5190, 5200 MHz) centered on 2437, 5180 and 5220 MHz within one 0.31 MHz bin. Below about 1100 MHz the PLL word goes negative, so those requests tune nothing.

## ESP32-C5 low-edge carrier, 2026-12-04

Setup: board A, a carrier tuned with `esp_sdr_set_freq()`, received by an ESP32-C6.

- From 2150 to 2400 MHz the C6 saw the carrier 22 to 39 dB above the noise.
- Below about 2250 MHz, spurs 7 to 19 MHz off are stronger than the tone.
- At exactly 2250 MHz the tone was weaker, about 20 dB above the noise, and 50 kHz off. The old raw-PLL method gives the same, so the new code is not the cause.
- Board B has not been measured yet.

## Retune time, 2026-10-14

Setup: `ubt tune <a> <b> 20` of the Ubertooth app on a XIAO ESP32-S3 (A4CB8FD1C700), timing `esp_sdr_set_freq()`.

| Frequencies | Min | Mean | Max |
|---|---|---|---|
| 2412 / 2417 MHz (Wi-Fi channel grid) | 3143 us | 3161 us | 3511 us |
| 2441 / 2442 MHz | 3143 us | 3473 us | 4175 us |
| 2402 / 2403, 2405 / 2408, 2426 / 2480 MHz (off grid) | 3766 us | 3784 to 3804 us | 4129 to 4240 us |

`ubt rx start` on the same board: the retune took about 4.2 ms and the first samples came about 4 ms after that. The stream at 4 MS/s then ran for minutes without a lost sample. The Ubertooth app's own retunes are in [Ubertooth internals results](../apps/ubertooth-internals-results.md).

## Scan ranges and retunes, 2026-11-10

Setup: the MicroPython Scan app bisects the range each board tunes at start ([Scan](../apps/micropython/apps-scan.md)).

| Board | LO range found | Note |
|---|---|---|
| XIAO ESP32S3 | 1840 to 2780 MHz (panorama 1822 to 2797 MHz) | the `-ERANGE` edge on a 5 MHz grid, each edge one step in, above the 1817 MHz of the VCO bench |
| VIEWE ESP32-S31 | 2205 to 2870 MHz | inside the stated 2200 to about 2900 MHz |
| WHY2025 badge (ESP32-C6) | 1800 to 2890 MHz | bisected on the lock flag its C6 reports; above the 2884 MHz `-ERANGE` limit and the at least 2856 MHz of the VCO bench |

The Scan runs also found retunes beyond the one a new frequency needs:

- `tune()` retunes once where the kHz offset stays. Before it retuned twice: 7.7 to 4.1 ms on the S3 and 14 to 10.7 ms on the S31.
- The P4 sends the C6 exact Hz: a float32 2405e6 was 2404 MHz plus 1000 kHz there, a second retune.
- The C6 (`apps/osmosdr (serial variant)`) now rounds to the nearest MHz and sets its kHz offset whenever it differs from the one the library keeps, also back to 0. Before, a whole MHz after a fractional one kept the old offset: the LO was off by it while the reported center said otherwise.

## Divider reach by the LTE calibration

The LTE calibration run of [Crystal calibration](../radio/crystal-calibration.md) steps the LO down through the divider and leaves out the steps it cannot reach. It counted about 1865 MHz as the S3 edge and about 1775 MHz as the C6 edge. The VCO bench above gives 1817 and 1774 MHz on air.

## S3 low edge, all sources

| Source | Value | What it measures |
|---|---|---|
| VCO bench 2026-10-09 | 1828 MHz | LO without `-ERANGE` |
| VCO bench 2026-10-09 | 1817 MHz | LO on air |
| LTE calibration run | about 1865 MHz | divider reach, steps left out beyond it |
| Scan grid 2026-11-10 | 1840 MHz | `-ERANGE` edge of the Scan grid, one 5 MHz step in |

The guide names the disagreement: [Conflicting figures](../radio/tuning.md#conflicting-figures).

<!-- nav-start -->
Previous: [ESP32-C6 registers](registers-esp32c6.md) · Up: [Reference](index.md) · Next: [Gain, filter and impairment bench](gain-measurements.md)
<!-- nav-end -->
