## On the WHY2025 badge

The P4 has the C6's 2 MS/s stream and the estimator (`esdr.lte_detect()`, `cmod/esdr_lte.c`).

- Its work memory comes from the Python heap, which is PSRAM, so a transform's size decides the
  time.
- 4096 points, three windows, 128 KiB, take about 7 s a 20 ms capture at the +-520 kHz `ltecal`
  searches, against 25 s for one 16384-point window and 0.1 s on the host.
- 2048 points picked a wrong cell on the 23 Oct capture.

The frozen `ltecal` module does what the library's run does:

- `ltecal.calibrate()` surveys the band and captures 20 ms at the strongest places until a cell
  decodes.
- It collects estimates, each from `esdr.radio_state()['centre']` (the LO with its residual) and
  `GET_CAL`'s correction in force.
- It hands the median with the temperature to the C6 (`SET_CAL` 0), then keeps the record in
  `/FLASH:/esdr_cal.bin`.
- `ltecal.show()`, `set_ppb()`, `clear()`, `measure(mhz)` and `survey()` are the parts.
- The C6 keeps the calibration for its session; `ltecal.restore()` sends the file's record
  (`SET_CAL` 3) and runs whenever an app starts the radio.

## Bench results

WHY2025 badge, ESP32-C6, a band 1 cell at 2134.5 MHz (cell id 69), received on the chip antenna
indoors at 2 MS/s.

### One capture

- From one 20 ms capture: -4379 ppb (the temperature of the first run was not recorded).
- From 1 ms windows of it: -4370 to -4585 ppb. One window with a partial PSS was flagged invalid,
  windows without a PSS rejected.

### Eight captures

Later, eight 20 ms captures over 7 minutes at 35.7 to 37.7 degC. By the synchronization offset
alone they gave -5482 to -5648 ppb, median about -5520. Through the reference signal stage:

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

- About 1 ppb between captures, where the synchronization offset alone scattered by +-80.
- Coherence 0.90 to 0.96, all 80 reference symbols used.
- The first capture decodes only with all six candidates tried: its true PSS point ranked sixth.
- Streaming warms the C6 by only about 2 degC; the sensor reads in steps of about 2 degC there.

### When no cell decodes

At two other spots the same badge received the band 1 carriers' power, but no PSS stood out, or
the band was flat (every MHz within 2 dB of the median). Check reception first (the `esdr`
waterfall, `ltecal.survey()`, or a capture) when a run finds no cell.
