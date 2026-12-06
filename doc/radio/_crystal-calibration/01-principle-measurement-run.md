## Concept

The LO and the sample clock of every chip here come from one crystal, which is several ppm off. Two boards differ by 6 to 10 ppm ([Impairments](../impairments.md#clock-offset-between-boards)).

An LTE base station's carrier is accurate to about 0.05 ppm and sits on the 100 kHz channel raster. So a received LTE downlink is a frequency reference: where its carrier lands in the baseband tells how far the crystal is off.

The measurement takes a capture of about 2 MS/s and runs six steps on it:

1. **PSS search:** find the primary synchronization signal, which gives a coarse carrier offset and timing.
2. **Candidates:** refine the six strongest coarse points, because a wrong point can look as strong as the true one.
3. **SSS decode:** pick the cell by its secondary synchronization signal.
4. **Synchronization offset:** the phase between the two signals gives the residual error to about 1 kHz.
5. **Reference signal offset:** the cell's reference signals refine it to a few Hz.
6. **Crystal error:** snap the carrier to the raster and return the error in ppb.

The signal processing is in `include/esp_sdr/esp_sdr_lte.h`. It is header only, plain C, and also used on the host, on the P4 and in `tests/unit/lte`.

:::{dropdown} The six steps in detail
**PSS search**

- The three primary synchronization sequences (Zadoff-Chu roots 25, 29, 34 on 62 subcarriers either side of DC) are correlated with the capture at carrier offsets in 15 kHz steps.
- The correlation is normalized by the energy of each symbol-long window. The downlink's power comes in bursts 12 dB over its floor, and an unnormalized peak locks onto them.
- The templates are evaluated at the capture's own sample rate, so no 1.92 MS/s resampler is needed.
- The search takes windows of the transform length less a symbol, back to back over the first 5 ms. That is the period of the synchronization signals, so one of them holds a PSS whole. It stops at the first window that gives a valid cell.
- The whole capture feeds the decoding and the refinement. The work memory stays 8 floats a point of the transform.

**Candidates**

- A Zadoff-Chu sequence trades frequency error for timing error. A coarse step a few kHz off puts the peak tens of samples from the true start.
- Such ridge points can outdo the true one in peak height or in peak over mean alike.
- So the six strongest coarse points are refined in 2.5 kHz steps. They are ordered by how well their demodulated subcarriers match the sequence.

**SSS decode**

- For each candidate the timing is refined to an eighth of a sample and the frequency to 250 Hz.
- Then the secondary synchronization signal in front of every PSS in the capture is tested against all 168 cell groups and both half frames. It sits one symbol earlier (71.35 us, frequency division duplex, normal cyclic prefix).
- `z = Y_sss conj(Y_pss)` per subcarrier removes the channel.
- The candidate whose SSS matches best wins. The PSS alone cannot tell the ridge points apart.
- The true point is sometimes the sixth ([log](../../dev/crystal-calibration-measurements.md#wrong-and-absent-cells-bench-date-not-recorded)).

**Synchronization offset**

The phase between the SSS and PSS symbols gives the residual frequency error. The range is +-7 kHz, and a single pair gives about 1 kHz (`offset_sync_hz`).

**Reference signal offset**

- The decoded cell's port 0 cell-specific reference signals give the channel per subcarrier, symbol by symbol. They sit in symbols 0 and 4 of every slot, in the central six resource blocks, which every bandwidth has.
- Its phase turns at the residual error. The two neighbouring symbols (0.21 and 0.29 ms apart, on interleaved subcarriers) agree only at the true offset within +-7 kHz, like a vernier.
- The same subcarriers 0.5, 2 and 8 ms apart then refine it, each lag inside the range the last one leaves. That is a few Hz over a 20 ms capture, 0.002 ppm at 2.1 GHz.
- The coherence of the reference signals 0.5 ms apart (`crs_metric`) gates the step. It is about 0.92 on the badge and 0.1 for noise. Below 0.5 the synchronization offset stands, and `crs_symbols` is 0.
- The calibration runs take an estimate only from a cell whose reference signals cohere. The SSS alone can "decode" a cell in a capture of noise at the 0.55 and 1.25 to 1 margins, and one run did ([log](../../dev/crystal-calibration-measurements.md#wrong-and-absent-cells-bench-date-not-recorded)).

**Crystal error**

The carrier snaps to the 100 kHz raster, which is right while the receiver is off by less than 50 kHz. `esp_sdr_lte_ppb()` returns `1e9 (raster - carrier) / LO`, positive when the LO runs high.

**Pitfalls**

Two details matter:

- The subcarrier phase of the demodulation must be relative to the symbol start, not to the capture start as the carrier phase is. Otherwise the k-linear phase looks like a timing shift, and every ambiguity shows up.
- A 4-bit capture loses the PSS, which sits in the quiet parts of the signal at 1.7 LSB rms.
:::

## Use it

- **Measure:** `esp_sdr_lte_calibrate()` (`include/esp_sdr/esp_sdr_cal.h`, `CONFIG_ESP_SDR_LTE_CAL`) measures the error on a chip with the radio. The library applies it to every tuning.
- **Store:** with `CONFIG_ESP_SDR_CALSTORE` the correction is kept in Zephyr settings and applied at every start.
- **Follow the temperature:** with the die temperature sensor (`CONFIG_ESP_SDR_TEMP`) each measurement records the temperature. Calibrations at several temperatures make a model the correction follows.
- **Behind a link:** a radio behind a link is measured by its host and told the result over the protocol (`ESDR_REQ_SET_CAL`). On the WHY2025 badge the host is the ESP32-P4 (`ltecal`) and the radio is its ESP32-C6.

### The calibration run

`esp_sdr_lte_calibrate()` does the following.

1. **Scan.** It steps the LO across the scan range by 1 MHz and measures the received power at each step the LO reaches. The default range is LTE band 1 downlink, 2110 to 2170 MHz.
2. **Search.** It takes the runs of steps 6 dB over the median power, strongest first, each from its center outwards. A carrier is 5 to 20 MHz wide and its synchronization signals sit at its center. It captures there until a cell decodes (`candidates`, `tries`).
3. **Estimate.** It collects `estimates` from that cell. Only FDD cells decode: bands 1, 3, 7, not the TDD bands 38 to 41.
4. **Update.** The median of the estimates, on top of the correction, goes to `esp_sdr_cal_update()`. That is a point of the temperature model, applied and stored.

Estimates that spread by more than 500 ppb fail the run (`-ERANGE`). The caller's thread needs about 9 KiB of stack, and the rfprobe shell thread peaks higher ([log](../../dev/crystal-calibration-measurements.md#stack-use-of-the-calibration-run-bench-date-not-recorded)).

:::{dropdown} Scan range and the LO residual
- Below 2210 MHz the LO is the PLL through a 5/6 divider. It reaches down to about 1865 MHz on the S3 and 1775 MHz on the C6. Steps beyond that are left out, and `unreachable` counts them. [Tuning](../tuning.md#the-56-divider) sets this reach beside the bench's measured limits.
- Each estimate is relative to where the LO is. The correction in force, held for the whole run, reaches the PLL in whole kHz. The ESP32's ROM takes it in 1/1024 MHz after that.
- So even a right correction leaves the LO up to 500 Hz at the PLL from the frequency asked for. That is 417 Hz at the RF below 2210 MHz, through the 5/6 divider.
- `esp_sdr_get_lo_residual_hz()` tells that rest. The run measures against the LO it asked for plus the residual.
:::

## Per chip

| Chip | Capture | Synchronization pair in a capture | Work memory |
|---|---|---|---|
| ESP32-S3 | 16 MS/s, CIC by 8 | 0.95 ms: about 18 % of captures | 2048 points: about 80 KiB heap |
| ESP32-C5 | 4 MS/s, CIC by 2 | as the S3 at 2048 points | as the S3; none on the C5-Zero |
| ESP32-C6 | 80 MS/s, CIC by 40 | 0.2 ms: about 1.3 % of captures | 1024 points static, above the bank |

:::{dropdown} Per chip notes
- **S3:** the work memory is `ESP_SDR_LTE_CAL_FFT` points, 2048 by default.
- **C5:** the synchronization pair is longer at 4096 points. The C5-Zero's SRAM has no room, so rfprobe leaves the run out there.
- **C6:** it captures 80 MS/s snapshots only, so it needs many more captures. On the WHY2025 badge its stream (2 MS/s through the P4) is the source, and the P4 does the measuring ([On the WHY2025 badge](#on-the-why2025-badge)).
:::
