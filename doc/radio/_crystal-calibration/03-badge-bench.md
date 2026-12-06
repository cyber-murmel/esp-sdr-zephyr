## On the WHY2025 badge

The P4 has the C6's 2 MS/s stream and the estimator (`zsdr.lte_detect()`). The frozen `ltecal` module does what the library's run does:

1. `ltecal.calibrate()` surveys the band and captures 20 ms at the strongest places until a cell decodes.
2. It collects estimates, each from `zsdr.radio_state()['centre']` (the LO with its residual) and `GET_CAL`'s correction in force.
3. It hands the median with the temperature to the C6 (`SET_CAL` 0), then keeps the record in `/FLASH:/esdr_cal.bin`.
4. The C6 keeps the calibration for its session. `ltecal.restore()` sends the file's record (`SET_CAL` 3) and runs whenever an app starts the radio.

The module also has show, set, clear, measure and survey calls. The estimator is in `cmod/zsdr_mp_lte.c`.

## Limits

- **Work memory:** the P4's comes from the Python heap, which is PSRAM. So a transform's size decides the time per 20 ms capture ([log](../../dev/crystal-calibration-measurements.md#p4-estimator-time-bench-date-not-recorded)).
- **Transform size:** 2048 points picked a wrong cell on one capture.
- **No cell:** either no PSS stands out or the band is flat, every MHz within 2 dB of the median. At two spots the badge received the band 1 carriers' power, but no PSS stood out or the band was flat ([log](../../dev/crystal-calibration-measurements.md#wrong-and-absent-cells-bench-date-not-recorded)). When a run finds no cell, check reception first. Use the `zsdr` waterfall, `ltecal.survey()` or a capture.
- **Sensor:** streaming warms the C6 by only about 2 degC, and its sensor reads in steps of about 2 degC.

## Results

On the WHY2025 badge's ESP32-C6 the reference signals gave -5520.5 to -5522.9 ppb from the third of eight 20 ms captures on (M). The synchronization offset alone gave -5482 to -5648 ppb (M). The reference signals differ by about 1 ppb between captures, where the synchronization offset scattered by +-80. The badge's first run, with no temperature recorded, gave -4379 ppb, about 1100 ppb off the later runs. The [log](../../dev/crystal-calibration-measurements.md#why2025-badge-crystal-error-runs-bench-date-not-recorded) has the setup, the temperatures and each capture. Grades are those of the [Glossary](../../glossary.md).
