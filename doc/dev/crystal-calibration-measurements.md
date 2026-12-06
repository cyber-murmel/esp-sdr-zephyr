# Crystal calibration bench

<!-- nav-start -->
Previous: [Gain, filter and impairment bench](gain-measurements.md) · Up: [Reference](index.md) · Next: [Coexistence measurements](coexistence-measurements.md)
<!-- nav-end -->

This log holds the bench evidence behind [Crystal calibration](../radio/crystal-calibration.md): the badge's crystal error runs, the P4's time per capture, and captures that decoded a wrong cell or none. The summary comes first, then one entry per run. "-" in the grade column means the source gives none. Grades are defined in the [Glossary](../glossary.md).

## Summary

| Result | Value | Grade | Entry |
|---|---|---|---|
| Crystal error, reference signals, eight 20 ms captures | -5520.5 to -5522.9 ppb from the third capture on | M | [Badge runs](#why2025-badge-crystal-error-runs-bench-date-not-recorded) |
| The same by the synchronization offset alone | -5482 to -5648 ppb, median about -5520 | M | [Badge runs](#why2025-badge-crystal-error-runs-bench-date-not-recorded) |
| First run, one 20 ms capture | -4379 ppb | M | [Badge runs](#why2025-badge-crystal-error-runs-bench-date-not-recorded) |
| Estimator time on the P4 | about 7 s per capture at 4096 points, 25 s at 16384 | - | [P4 estimator time](#p4-estimator-time-bench-date-not-recorded) |
| Captures that decoded a wrong cell or none | true point ranked sixth; cell 150 decoded from noise; two spots with no PSS or a flat band | - | [Wrong and absent cells](#wrong-and-absent-cells-bench-date-not-recorded) |
| Shell thread stack of the calibration run | 11.6 KiB of 16 KiB on the S3 | - | [Stack use](#stack-use-of-the-calibration-run-bench-date-not-recorded) |

## WHY2025 badge crystal error runs, bench date not recorded

Setup: the WHY2025 badge, ESP32-C6, a band 1 cell at 2134.5 MHz, received on the chip antenna indoors at 2 MS/s.

| Capture | Result | Grade |
|---|---|---|
| One 20 ms capture, the first run (temperature not recorded) | -4379 ppb | {term}`measured` (M) |
| 1 ms windows of it | -4370 to -4585 ppb | M |
| Later, eight 20 ms captures over 7 minutes, reference signals | -5520.5 to -5522.9 ppb from the third capture on | M |
| The same by the synchronization offset alone | -5482 to -5648 ppb, median about -5520 | M |

The eight captures ran at 35.7 to 37.7 degC. They differ by about 1 ppb between captures by the reference signals, where the synchronization offset alone scattered by +-80. The first run's -4379 ppb differs from them by about 1100 ppb.

The eight captures one by one:

| Capture | ppb by reference signals |
|---|---|
| 1 (35.7 degC, warming) | -5571.8 |
| 2 | -5530.5 |
| 3 | -5522.9 |
| 4 | -5521.7 |
| 5 | -5520.5 |
| 6 | -5521.6 |
| 7 | -5521.4 |
| 8 (37.7 degC) | -5521.4 |

- Coherence was 0.90 to 0.96, and all 80 reference symbols were used.
- The first capture decodes only with all six candidates tried, because its true PSS point ranked sixth.
- The temperature of the one-capture run was not recorded.
- Of the 1 ms windows, one with a partial PSS was flagged invalid, and windows without a PSS were rejected.

## P4 estimator time, bench date not recorded

The P4's work memory comes from the Python heap, which is PSRAM, so a transform's size decides the time. 4096 points in three windows (128 KiB) take about 7 s per 20 ms capture at the +-520 kHz `ltecal` searches. One 16384-point window takes 25 s, and the host 0.1 s.

## Wrong and absent cells, bench date not recorded

- A real capture with the cell's power 15 dB under the band's showed that the true point is sometimes the sixth candidate.
- The SSS alone can "decode" a cell in a capture of noise at the 0.55 and 1.25 to 1 margins. One run found a cell 150 at a spot without any cell, with SSS 0.68 and no coherent reference symbol.
- At two spots the same badge received the band 1 carriers' power. No PSS stood out, or the band was flat (every MHz within 2 dB of the median).

## Stack use of the calibration run, bench date not recorded

The rfprobe shell thread, which calls `esp_sdr_lte_calibrate()`, peaks at 11.6 KiB of its 16 KiB on the S3. [Crystal calibration](../radio/crystal-calibration.md#the-calibration-run) gives about 9 KiB the caller's thread needs.

## Further reading

Use [Crystal calibration](../radio/crystal-calibration.md) for the method these runs check, and [Tuning bench](tuning-measurements.md#divider-reach-by-the-lte-calibration) for the divider reach the calibration found.

<!-- nav-start -->
Previous: [Gain, filter and impairment bench](gain-measurements.md) · Up: [Reference](index.md) · Next: [Coexistence measurements](coexistence-measurements.md)
<!-- nav-end -->
