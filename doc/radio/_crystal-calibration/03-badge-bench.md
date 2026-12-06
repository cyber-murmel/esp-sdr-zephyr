## On the WHY2025 badge

The P4 has the C6's 2 MS/s stream and the estimator (`esdr.lte_detect()`). The frozen `ltecal` module does what the library's run does:

1. `ltecal.calibrate()` surveys the band and captures 20 ms at the strongest places until a cell decodes.
2. It collects estimates, each from `esdr.radio_state()['centre']` (the LO with its residual) and `GET_CAL`'s correction in force.
3. It hands the median with the temperature to the C6 (`SET_CAL` 0), then keeps the record in `/FLASH:/esdr_cal.bin`.
4. The C6 keeps the calibration for its session. `ltecal.restore()` sends the file's record (`SET_CAL` 3) and runs whenever an app starts the radio.

The module also has show, set, clear, measure and survey calls. The estimator is in `cmod/esdr_lte.c`.

## Limits

- **Work memory:** the P4's comes from the Python heap, which is PSRAM. So a transform's size decides the time. 4096 points in three windows (128 KiB) take about 7 s per 20 ms capture at the +-520 kHz `ltecal` searches. One 16384-point window takes 25 s, and the host 0.1 s.
- **Transform size:** 2048 points picked a wrong cell on one capture.
- **No cell:** at two other spots the same badge received the band 1 carriers' power. No PSS stood out, or the band was flat (every MHz within 2 dB of the median). When a run finds no cell, check reception first. Use the `esdr` waterfall, `ltecal.survey()` or a capture.
- **Sensor:** streaming warms the C6 by only about 2 degC, and its sensor reads in steps of about 2 degC.

## Results

WHY2025 badge, ESP32-C6, a band 1 cell at 2134.5 MHz, received on the chip antenna indoors at 2 MS/s. Grades are those of the [Glossary](../../glossary.md).

| Capture | Result | Grade |
|---|---|---|
| One 20 ms capture, the first run (temperature not recorded) | -4379 ppb | {term}`measured` (M) |
| 1 ms windows of it | -4370 to -4585 ppb | M |
| Later, eight 20 ms captures over 7 minutes, reference signals | -5520.5 to -5522.9 ppb from the third capture on | M |
| The same by the synchronization offset alone | -5482 to -5648 ppb, median about -5520 | M |

The eight captures ran at 35.7 to 37.7 degC. They differ by about 1 ppb between captures by the reference signals, where the synchronization offset alone scattered by +-80. The first run's -4379 ppb differs from them by about 1100 ppb.

:::{dropdown} Eight captures, one by one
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
:::
