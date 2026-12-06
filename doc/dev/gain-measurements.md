# Gain, filter and impairment bench

<!-- nav-start -->
Previous: [Tuning bench](tuning-measurements.md) · Up: [Reference](index.md) · Next: [Crystal calibration bench](crystal-calibration-measurements.md)
<!-- nav-end -->

This log holds the setups, dates, addresses and bench tables behind [Gain](../radio/gain.md), [Filters](../radio/filters.md) and [Impairments](../radio/impairments.md). The summary comes first, then one entry per run. An entry says "date not recorded" where its source gives none.

## Summary

| Result | Chip | Where the value stands | Grade | Entry |
|---|---|---|---|---|
| Level per gain index, 28 to 60 | S3 receiving a C6 | [Gain](../radio/gain.md#level-per-index) | M | [Level per index](#level-and-noise-floor-per-index-bench-2026-11-11) |
| Packets against analog gain | C6 | [Gain](../radio/gain.md#packets-against-analog-gain) | M | [C6 packets](#c6-packets-against-analog-gain-bench-date-not-recorded) |
| Lost forced gain | S3 link | [Gain](../radio/gain.md#lost-forced-gain) | M | [Lost forced gain](#lost-forced-gain-bench-date-not-recorded) |
| Clip guard doubling | S3 | [Gain](../radio/gain.md#clip-guard) | M | [Doubling](#clip-guard-doubling-bench-2026-11-12-night) |
| TX gain ladder | S3 | [Gain](../radio/gain.md#tx-gain-ladder) | D, M | [TX ladder](#tx-gain-ladder-bench-2026-10-05) |
| Transmit level per chip | C5, S31 | [Gain](../radio/gain.md#level-per-chip) | M | [Level per chip](#transmit-level-per-chip-benches-dates-not-recorded) |
| DC offset and floor at the LO | S3 | [Impairments](../radio/impairments.md#at-the-lo) | M | [DC offset](#dc-offset-and-noise-floor-at-the-lo-bench-2026-10-14) |
| Panel and PSRAM lines | S31 on VIEWE | [Impairments](../radio/impairments.md#display-panel-and-psram-clock) | M | [Panel](#display-panel-and-psram-clock-viewe-board-dates-not-recorded) |
| ADC clipping products | Ubertooth simulator | [Impairments](../radio/impairments.md#adc-clipping-products) | M | [ADC clipping](#adc-clipping-in-the-ubertooth-simulator-bench-2026-11-12-night) |
| Filter attenuation | C6, S31, S3 | [Filters](../radio/filters.md#attenuation) | M | [Filter surveys](#filter-attenuation-surveys-benches-2026-10-27-and-others) |

```{include} _gain-measurements/01-receive-gain.md
```

```{include} _gain-measurements/02-transmit-gain.md
```

```{include} _gain-measurements/03-impairments.md
```

```{include} _gain-measurements/04-filters.md
```

<!-- nav-start -->
Previous: [Tuning bench](tuning-measurements.md) · Up: [Reference](index.md) · Next: [Crystal calibration bench](crystal-calibration-measurements.md)
<!-- nav-end -->
