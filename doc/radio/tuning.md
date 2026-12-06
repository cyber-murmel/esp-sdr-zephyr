# Tuning

<!-- nav-start -->
Previous: [Transceiver](transceiver.md) · Up: [The radio](index.md) · Next: [Gain](gain.md)
<!-- nav-end -->

This page says which frequencies each chip tunes to, what `esp_sdr_set_freq()` returns outside that range, and where the apps put the LO beside the channel. The first sections need no register knowledge. Mechanism sits in collapsed blocks.

## Tuning range

![Bar chart of the LO range on air per chip in MHz, on two panels, 1700 to 3000 and 4700 to 6000 MHz. ESP32-S3 1817 to 2793, ESP32-C6 1774 to at least 2856, ESP32-C5 2140 to 2716 and 4734 to 5900, ESP32-S31 2200 to about 2900 (stated), ESP32 not measured. Bands of other services are marked below.](tuning-range.svg)

*Every chip with a measured or stated range covers the 2.4 GHz band. Only the ESP32-C5 reaches 5 GHz. Only the ESP32-S3 and ESP32-C6 reach down to about 1.8 GHz.*

The table is the same data as the figure. Each range is {term}`measured` or {term}`stated`, graded M or S. The last column links to the log behind the value.

| Chip | LO on air | Below 2210 MHz | Log |
|---|---|---|---|
| ESP32-S3 | 1817 to 2793 MHz (M) | through the divider | [VCO bench](../dev/tuning-measurements.md#vco-window-and-lock-limits-bench-2026-10-09) |
| ESP32-C6 | 1774 to at least 2856 MHz (M) | through the divider | [VCO bench](../dev/tuning-measurements.md#vco-window-and-lock-limits-bench-2026-10-09) |
| ESP32-C5 | 2140 to 2716 and 4734 to 5900 MHz (M) | no divider | [C5 windows](../dev/tuning-measurements.md#esp32-c5-lock-windows) |
| ESP32-S31 | 2200 to about 2900 MHz (S); Scan 2205 to 2870 MHz (M) | no divider | [Scan log](../dev/tuning-measurements.md#scan-ranges-and-retunes-2026-11-10) |
| ESP32 | not measured | through the divider | none |

The C6 upper end is an {term}`at least` value: the S3 transmitter that served as its signal source stops at 2856 MHz. The C5 value is its lowest VCO lock; its carrier on air reaches down to 2150 MHz ([C5 low edge](../dev/tuning-measurements.md#esp32-c5-low-edge-carrier-2026-12-04)). The paced transmit path tunes a narrower range per chip ([Paced streams](../samples/paced.md)). The MicroPython Scan app finds the range each board tunes at start ([Scan](../apps/micropython/apps-scan.md)).

### What the call returns

The accepted range is 100 to 6000 MHz (`ESP_SDR_FREQ_MIN_MHZ`, `ESP_SDR_FREQ_MAX_MHZ`). `esp_sdr_set_freq()` returns `-EINVAL` outside it. Inside it can still refuse:

- When the PLL may not lock at the tuned LO, the call returns `-ERANGE`. The radio has tuned, but the signal is not reliable ([VCO window and -ERANGE](#vco-window-and--erange)).
- The `-ERANGE` limits sit about 12 MHz inside the lock limits, so a refused value may still work.
- The ESP32 never returns `-ERANGE`: its PLL status is not mapped. The ESP32-C5 compares the LO with measured windows instead of a lock flag.
- `esp_sdr_set_freq()` followed by `esp_sdr_set_freq_offset()` also checks the old offset at the new MHz, which can lie outside the window.
- To move MHz and offset together, use `esp_sdr_set_lo(mhz, khz)`: one retune, and only the final LO is checked.

### Conflicting figures

This page uses 1817 MHz as the ESP32-S3 low edge: the lowest LO seen on air (M). Other sources give 1828 to 1865 MHz.

:::{dropdown} Why the S3 low edge has four values
The sources measure different things: the LO on air (1817 MHz), the LO without `-ERANGE` (1828 MHz), how far the calibration steps reach (about 1865 MHz) and the `-ERANGE` edge of the Scan grid, one 5 MHz step in (1840 MHz). The sources do not say whether one board gave all four. [The log lists them](../dev/tuning-measurements.md#s3-low-edge-all-sources).
:::

The ESP32-C6 upper edge disagrees too. Its bench value, at least 2856 MHz, is the limit of the S3 transmitter that served as signal source, while an S3 locked on air only up to 2793 MHz. The sources do not say whether both used the same S3 board. The WHY2025 badge's Scan found 1800 to 2890 MHz (M) on its C6, above 2856 MHz and above the 2884 MHz `-ERANGE` limit. See the [Scan log](../dev/tuning-measurements.md#scan-ranges-and-retunes-2026-11-10).

```{include} _tuning/01-chip-limits.md
```

```{include} _tuning/02-frequency-plan.md
```

```{include} _tuning/03-vco-window.md
```

```{include} _tuning/04-retune-time.md
```

```{include} _tuning/05-lo-placement.md
```

## Further reading

- **Use it:** [Crystal calibration](crystal-calibration.md): measure and remove a board's clock offset.
- **Go deeper:** [Impairments](impairments.md): DC offset and LO leakage, measured.
- **Evidence:** [Tuning bench](../dev/tuning-measurements.md): the logs behind each range.
- **Look up:** [ESP32-S3 registers](../dev/registers-esp32s3.md): fields, vendor words and sources.
- **Look up:** [Transceiver registers](../dev/transceiver-registers.md): the LO registers per chip.

<!-- nav-start -->
Previous: [Transceiver](transceiver.md) · Up: [The radio](index.md) · Next: [Gain](gain.md)
<!-- nav-end -->
