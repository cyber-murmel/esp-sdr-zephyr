## Status at a glance

| Source | Item | Chip | Status |
| --- | --- | --- | --- |
| cnlohr_tricks | 1: renormalize the sweep oscillator | S3 (all chips with the sweep) | done (S3), unit-tested; over the air capture pending |
| cnlohr_tricks | 2: UBSan on the unit tests | native_sim | done |
| cnlohr_tricks | 3: burst center from three bins | pcap survey | deferred: low value, no consumer yet |
| cnlohr_tricks | 4: Goertzel | any | deferred: no feature needs it |
| fix32_fft | in-repo Q31 FFT for LTE calibration | C6, C5 | deferred: needs the C6 |
| esp32s2-cookbook | 1: I2S bit clock divider of 1, inverted pin pair | S3 first | done: 80 Mb/s, complementary pair |
| esp32s2-cookbook | 2: APLL clock on a pin | P4, S31 | deferred: needs the P4 or S31 |
| esp32s2-cookbook | 3: hot reload of one kernel | S3, S31 | done: `multiapp stage`, run on the S31 |
| lolra | hard-limited phase bitstream, chirp-table LoRa | S3, C5, C6 | deferred: waits for the divider result and a 1-bit DMA path; source scripts missing |
| CH570Composite | noise-shaped PWM bitstream | any with I2S | deferred: waits for the same path; simulation script missing |
| CH570 radio | companion node, test source | CH570 | deferred: no board |

## cnlohr_tricks

Source: https://github.com/cnlohr/cnlohr_tricks (README and `archive/CORDIC.md`).

**Verdict.** Most of the page is already in the repo, often in a stronger form. Two items are worth
doing.

Already in the repo, so skipped: binary angles (`apps/pcap/src/refine.c`, `NCO_SCALE`, <!-- term-ok -->
`esdr_fsk_angle()`), wrap-safe timestamps (`(int32_t)(now - target)`), shift-only IIRs
(`dc_track()`, `esp_sdr_paced.c:88`), squares instead of sqrt (`peak_within()`), Q14 and Q15 fixed
point, LFSR whitening and the profile-then-assembly ladder (`esp_sdr_prof`, per-function O3, PIE).

### 1. TX sweep oscillator drift

`sweep_fill()` rotated `z` by `w` each sample and `w` by `c`, all in float32, for up to
`ESP_SDR_SAMPLES_MAX` = 16380 samples (`include/esp_sdr/esp_sdr.h:44`) a bank, with no
renormalization. A float simulation at 40 MS/s, -15 to +15 MHz in 10 ms, amplitude 511 gave:

| Variant | Worst amplitude error at a bank's end | Worst phase error |
| --- | --- | --- |
| Today | 3.1 % (about 16 LSB of 511, 0.27 dB) | 0.11 rad (6.5 degrees) |
| Renormalize `z` and `w` by `g = 1.5 - 0.5 abs(z)^2` every 64 samples | 0.007 % (0 LSB) | 0.11 rad |
| Also start `w` at `f + k / (2 fs)` (half a chirp step) | 0 LSB | 0.024 rad |
| Also re-derive `w` from double every 64 samples | 0 LSB | 0.00017 rad |

Two causes:

- **Amplitude.** Float rounding makes the length of `w` walk away from 1, and the length of `z` is
  the product of all of them. One Newton step (4 multiplies) removes it.
- **Phase.** The step from sample j to j+1 of a discrete chirp is `f + k (j + 0.5) / fs`, but `w`
  started at `f`: half a chirp step short, `n pi k / fs^2` over a bank, 0.096 rad here. When the
  chirp rate is small the update `w * c` also loses `c` in the rounding: `cos(c)` is exactly 1 and
  `sin(c)` is added to a number of size 1 with an ulp of 6e-8.

**Done** (2026-11-24, `lib/esp_sdr/src/esp_sdr_sweep.h`, test `tests/unit/tx_sweep`). The unit test
runs the old recursion and the new fill over full 16380-sample banks of eight sweeps (the fastest
the API allows, 1 ms across +-39.9 MHz at 80 MS/s and +-19.9 MHz at 40 MS/s, up to 1 Hz in 5 s and
a constant tone) and compares `z` with the exact double phase:

| | Worst amplitude error | Worst phase error |
| --- | --- | --- |
| Old, 40 MS/s +-15 MHz 10 ms (the case above) | 3.8 % | 0.10 rad |
| Old, worst of the eight sweeps | 3667 % (80 MS/s +-30 MHz 100 ms) | 1.3 rad |
| New, worst of the eight sweeps | 1.0e-5 | 4.3e-4 rad |

The old recursion fails far worse than the simulation at the rates in between, probably because
`|c|` is above 1 by `sin(c)^2 / 2` per sample once `cos(c)` rounds to 1 (not isolated). The new fill (all measured on the
host, in float32 with the same operation order as the S3):

- `w` is no longer a recursion: `w = wl * exp(j psi)`. `wl` is re-derived from double every 1024
  samples (angle split into a float and its remainder, so the rounding of the angle is carried),
  `exp(j psi)` is a short polynomial (`psi` stays below 0.2) of `psi = n * dpsi`, a product and not
  a running sum (the sum's rounding added up to 1e-3 rad).
- `w` is constant over blocks of 4 samples, at the block's middle frequency (half a chirp step
  built in); the error of that is at most `tau k / fs^2` times 2, 3e-4 rad at the fastest sweep.
- `z` is renormalized with one Newton step every 128 samples.

Cost, an estimate (not measured on the board): the old loop did 4 multiplies and 2 adds on `z` and
the same on `w` per sample. The new one does the `w` work (polynomial and complex multiply, about
18 flops) once per 4 samples, so about 1.5 flops a sample less, plus the renormalization (about
0.1 flops a sample) and two `sinf`/`cosf` and a few soft-double operations per 1024 samples (about
1 cycle a sample at 150 to 200 cycles each). That is neutral to slightly faster than before, not
slower; to be checked with the cycle counter. A capture of a sweep on the second board shows the
amplitude flat (pending).

The integer form from the page (`a += b*d; b -= a*d`) stays bounded but traces an ellipse (radius
ripple about 4 %, an image near -28 dBc **(estimate)**): a test tone for cores without an FPU,
not a clean I/Q source.

**Applies to:** the sweep on the S3 first (the board with the capture partner on the desk); the
same function serves the other chips. **Status:** done on the host (S3 build checked); the over
the air capture is still to do.

### 2. UBSan on the unit tests

Zephyr already builds with `-fno-strict-aliasing`, so the page's type-punning advice is covered.
The remaining optimizer trap is undefined behaviour in fixed-point code: left shifts of negative
values, `int32` products that overflow before a `>> 15`, shifts by 32. The repo forces
`optimize("O3")` on many hot functions. Zephyr has `CONFIG_UBSAN` for native_sim. Only `esdr_seg`
ran a sanitizer before the item below (ASan, `tests/unit/esdr_seg/testcase.yaml`).

**Item:** a twister variant with `CONFIG_UBSAN=y` (and ASan where it works) for the plain-C DSP
suites (`gapless_sort`, `pcap_generic`, `ieee154_dsp`, `chancap_dsp`, `esdr_pfbq`,
`ubertooth_*`), run by `scripts/run-unit-tests.sh`. The cost is CI time. The repo's
`(int32_t)(a - b)` wrap compares use unsigned operands, so they should not fire.

**Status:** done. Not a per-suite variant: `UBSAN=1 scripts/run-unit-tests.sh` (and a CI step)
reruns all unit suites with `CONFIG_UBSAN=y` and `-fno-sanitize-recover=undefined`, so a finding
fails the test ([testing](../testing-unit.md#ubsan)). It found only two cases, both in tests, not in the
fixed-point code: `memcpy(dst, NULL, 0)` in `tests/unit/zigbee_znp` and `zigbee_stack` helpers
(fixed with a length guard). All 37 suites were clean on 2026-11-24.

### 3 and 4. Burst center, Goertzel

- **Burst center between channels.** The survey reports a burst at its channel center
  (`apps/pcap/src/survey.c`) and `refine.c` finds the exact frequency later. The two neighbour
  channels' powers give the offset almost free, with the Gaussian vertex
  `d = 0.5 ln(u/l) / (2 ln c - ln u - ln l)` or a table from the channelizer's response (not
  cnlohr's rough formula). It saves no CPU. **Status:** deferred: no consumer asks for it yet.
- **Goertzel.** 2 real multiplies a sample for complex I/Q against 4 for a direct correlation, with
  no table; fixed point loses precision near DC. **Status:** deferred: nothing needs an on-device
  tone or image measurement today.
