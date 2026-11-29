## Principle

- The LO and the sample clock of every chip here come from one crystal, which is several ppm off:
  two boards differ by 6 to 10 ppm ([Impairments](../impairments.md#clock-offset-between-boards)).
- An LTE base station's carrier is accurate to about 0.05 ppm and sits on the 100 kHz channel
  raster.
- So a received LTE downlink is a frequency reference: where its carrier lands in the baseband
  tells how far the crystal is off.

## API and Kconfig

- `esp_sdr_lte_calibrate()` (`include/esp_sdr/esp_sdr_cal.h`, `CONFIG_ESP_SDR_LTE_CAL`) measures
  the error on a chip with the radio. The library applies it to every tuning.
- With `CONFIG_ESP_SDR_CALSTORE` it is kept in Zephyr settings and applied at every start.
- With the die temperature sensor (`CONFIG_ESP_SDR_TEMP`) each measurement records the
  temperature, and calibrations at several temperatures make a model the correction follows.
- A radio behind a link (the WHY2025 badge's ESP32-C6) is measured by its host (the badge's
  ESP32-P4, `ltecal`) and told the result over the protocol (`ESDR_REQ_SET_CAL`).

## The measurement

`include/esp_sdr/esp_sdr_lte.h` does the signal processing on a capture of about 2 MS/s. It is
header only, plain C, and also used on the host, on the P4 and in `tests/unit/lte`. Six steps take
it from the samples to the crystal error.

### PSS search

- The three primary synchronization sequences (Zadoff-Chu roots 25, 29, 34 on 62 subcarriers
  either side of DC) are correlated with the capture at carrier offsets in 15 kHz steps.
- The correlation is normalised by the energy of each symbol-long window: the downlink's power
  comes in bursts 12 dB over its floor, and an unnormalised peak locks onto them.
- The templates are evaluated at the capture's own sample rate, so no 1.92 MS/s resampler is
  needed.
- The search looks at windows of the transform length less a symbol, back to back over the first
  5 ms (the period of the synchronization signals, so one of them holds a PSS whole), until one
  gives a valid cell.
- The whole capture feeds the decoding and the refinement, and the work memory stays 8 floats a
  point of the transform.

### Candidates

- A Zadoff-Chu sequence trades frequency error for timing error: a coarse step a few kHz off puts
  the peak tens of samples from the true start.
- Such ridge points can outdo the true one in peak height or in peak over mean alike.
- So the six strongest coarse points are refined in 2.5 kHz steps and ordered by how well their
  demodulated subcarriers match the sequence.

### SSS decode

- For each candidate the timing is refined to an eighth of a sample and the frequency to 250 Hz.
- Then the secondary synchronization signal in front of every PSS in the capture (one symbol
  earlier, 71.35 us, frequency division duplex, normal cyclic prefix) is tested against all 168
  cell groups and both half frames.
- `z = Y_sss conj(Y_pss)` per subcarrier removes the channel.
- The candidate whose SSS matches best wins. The PSS alone cannot tell the ridge points apart, and
  the true point is sometimes the sixth (a real capture with the cell's power 15 dB under the
  band's).

### Synchronization offset

The phase between the SSS and PSS symbols gives the residual frequency error: range +-7 kHz, about
1 kHz at a single pair (`offset_sync_hz`).

### Reference signal offset

- The decoded cell's port 0 cell-specific reference signals (CRS: symbols 0 and 4 of every slot,
  the central six resource blocks, which every bandwidth has) give the channel per subcarrier,
  symbol by symbol.
- Its phase turns at the residual error. The two neighbouring symbols (0.21 and 0.29 ms apart, on
  interleaved subcarriers) agree only at the true offset within +-7 kHz, like a vernier.
- The same subcarriers 0.5, 2 and 8 ms apart then refine it, each lag inside the range the last
  one leaves. That is a few Hz over a 20 ms capture, 0.002 ppm at 2.1 GHz.
- The coherence of the reference signals 0.5 ms apart (`crs_metric`, about 0.92 on the badge, 0.1
  for noise) gates it: below 0.5 the synchronization offset stands (`crs_symbols` is 0).
- The calibration runs take an estimate only from a cell whose reference signals cohere. The SSS
  alone, at the 0.55 and 1.25 to 1 margins, now and then "decodes" a cell in a capture of noise (a
  cell 150 at a spot without any cell, SSS 0.68, no coherent reference symbol).

### Crystal error

The carrier snaps to the 100 kHz raster, which is right while the receiver is off by less than
50 kHz. `esp_sdr_lte_ppb()` returns `1e9 (raster - carrier) / LO`, positive when the LO runs high.

### Pitfalls

Two details cost a day each:

- The subcarrier phase of the demodulation must be relative to the symbol start (the carrier phase
  relative to the capture start). Otherwise the k-linear phase looks like a timing shift, and every
  ambiguity shows up.
- A 4-bit capture loses the PSS, which sits in the quiet parts of the signal at 1.7 LSB rms.

## The calibration run

### LO scan and cell search

- `esp_sdr_lte_calibrate()` steps the LO across the scan range (default LTE band 1 downlink, 2110
  to 2170 MHz) by 1 MHz and measures the received power at each step the LO reaches.
- Below 2210 MHz the LO is the PLL through a 5/6 divider, which reaches down to about 1865 MHz on
  the S3 and 1775 on the C6. Steps beyond that are left out; `unreachable` counts them.
  [Tuning](../tuning.md#the-56-divider) sets this reach beside the bench's measured limits.
- A carrier is 5 to 20 MHz wide and its synchronization signals sit at its centre. So the run takes
  the runs of steps 6 dB over the median power, strongest first, each from its centre outwards, and
  captures there until a cell decodes (`candidates`, `tries`).
- Then it collects `estimates` from that cell.
- Only FDD cells decode (the SSS one symbol before the PSS): bands 1, 3, 7, not the TDD bands 38 to
  41.

### Estimates and the LO residual

- Each estimate is relative to where the LO is. The correction in force, held for the whole run,
  reaches the PLL in whole kHz (the classic ESP32's ROM in 1/1024 MHz after that).
- So even a right correction leaves the LO up to 500 Hz at the PLL (417 Hz at the RF below
  2210 MHz, through the 5/6 divider) from the frequency asked for.
- `esp_sdr_get_lo_residual_hz()` tells that rest, and the run measures against the LO it asked for
  plus it.
- The median of the estimates, on top of the correction, goes to `esp_sdr_cal_update()`: a point of
  the temperature model, applied and stored.
- Estimates spread by more than 500 ppb fail the run (`-ERANGE`).
- The caller's thread needs about 9 KiB of stack (rfprobe's shell thread peaks at 11.6 KiB of its
  16 KiB on the S3).

### Per chip

| Chip | Capture | Synchronization pair in a capture | Work memory |
|---|---|---|---|
| ESP32-S3 | 16 MS/s, CIC by 8 | 0.95 ms: about 18 % of captures | `ESP_SDR_LTE_CAL_FFT` points, 2048: about 80 KiB heap |
| ESP32-C5 | 4 MS/s, CIC by 2 | as the S3 at 2048 points, longer at 4096 | as the S3; the C5-Zero's SRAM has no room, rfprobe leaves it out there |
| ESP32-C6 | 80 MS/s, CIC by 40 | 0.2 ms: about 1.3 % of captures | 1024 points static, above the capture bank |

The C6 captures 80 MS/s bursts only, so it needs many more captures. On the WHY2025 badge its
stream (2 MS/s through the P4) is the source, and the P4 does the measuring
([On the WHY2025 badge](#on-the-why2025-badge)).
