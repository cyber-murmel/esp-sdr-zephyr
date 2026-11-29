## fix32_fft

Source: https://github.com/cnlohr/fix32_fft (MIT, optionally New BSD).

**Verdict.** Worth it in one place: the no-FPU chips (C6, C5), where the repo runs a soft-float
FFT: `esp_sdr_fft()` (`include/esp_sdr/esp_sdr_dsp.h:176`) as the LTE crystal calibration uses it
(`esp_sdr_lte.h:352`, `esp_sdr_lte_pss_search()` at `:446`, rfprobe on the XIAO C6 with
`CONFIG_ESP_SDR_LTE_CAL`). Elsewhere the repo has something as fast or faster: S3 PIE, P4 PIE with
FPU, the int32 and Q15 kernel in `apps/micropython/cmod/esdr_scan.c`, the PFB kernels.

**What it is.** A single header with a radix-2 in-place complex FFT on split `int32_t` arrays up
to 2^24 points, Q31 `mulh` multiplies (one instruction on RV32IM) and no saturation (the caller
pre-scales: int16 shifted up by 14 - ceil(M/2), 9 for 1024 points). Its "forward" transform uses
exp(+j...), so bin k comes out at N - k; pass `inverse = 1` for the usual sign.

**Cost on rv32imac** (GCC 13.2 `-O2`, emulated, whole transform with bit reversal; cycles are
instructions plus 2 per taken branch, a guess for the in-order core, not measured on a chip):

| Kernel | 256 pt | 1024 pt | 4096 pt | cycles per point at 1024 (estimate) |
| --- | --- | --- | --- | --- |
| fix32_fft, default rounding | 173 | 196 | 221 | 214 |
| fix32_fft, precise rounding | 287 | 336 | 389 | 354 |
| repo `esdr_scan.c` int32 and Q15 twiddles | 144 | 180 | 214 | 189 |
| repo `esp_sdr_fft()`, soft float | 3559 | 4471 | 5387 | 5386 |

About 1.3 ms for 1024 points on the C6 (160 MHz) and 0.9 ms on the C5 (240 MHz), against about
34 ms and 23 ms soft float.

**Accuracy** against a float64 DFT of int16 input, 1024 points: default rounding gives 107 dB SNR
at noise 3000 rms and 78 dB at noise 100 rms (floor -158 dBFS, worst spur -135 dBc); precise
rounding 118 and 89 dB; float32 140 dB; the repo's int32 and Q15 kernel 45 and 16 dB (floor -96
dBFS, spur -83 dBc). Default rounding is already 30 dB below the input's own quantization, so
precise rounding (+70 % instructions) buys nothing. The Q15 kernel is fine for a 256-point display
of 8 to 10 bit samples but loses weak signals in long transforms.

**Where it helps.** `esp_sdr_lte_pss_search()` runs 230 or more transforms a capture (3 sequences,
about 71 coarse offsets, fine refinements, each a pointwise product and an inverse FFT of `n_fft`,
1024 on the C6), and only 1.3 % of C6 captures hold a PSS pair. The FFT is about 85 % of the
soft-float cost. Swapping it alone is 4 to 5 times faster; doing the product and peak search in
int32 too is 15 to 20 times faster, about 1 s instead of 8 s per capture **(estimate)**. Memory
stays the same, so it does not fix the C5-Zero's missing SRAM.

**Licence and upstream.** MIT, compatible with the repo's GPL-3.0-or-later when the notice is
kept. The upstream README prohibits AI contributions and takes no regular PRs, so nothing is sent
upstream and the port is an in-repo function, not a vendored header.

**Item:** `esp_sdr_fft_q31()` in `esp_sdr_dsp.h`, used only without an FPU: exp(-j...) sign, a full
Q31 twiddle table (4 KB at 1024 points), the first two stages without multiplies as `esdr_scan.c`
does, about 130 to 150 instructions a point **(estimate)**. Keep the float path as the host
reference (`tests/unit/lte`) and measure on the C6 before claiming a speedup.

**Applies to:** C6 and C5 only. **Status:** deferred: needs the C6. The benchmark scripts are not
in the repo; the tables above are their summary.

## esp32s2-cookbook

Source: https://github.com/cnlohr/esp32s2-cookbook (`examples/`, `idf_sandbox`,
`ch32v003programmer/main/funprog_port.h`).

**Verdict.** ESP32-S2 clock and peripheral hacking with no radio or PHY register work; its only
analog (regi2c) writes go to the BBPLL and APLL. Three things are worth taking, one as a test.

### 1. I2S bit clock divider of 1, and the inverted pin

`idf_sandbox/tools/i2stest/sandbox.c` sets `I2S_TX_BCK_DIV_NUM = 1`, which the S2 TRM forbids, and
gets serial data at 80 Mb/s from the 160 MHz clock. It also routes the inverse of the TX pin to a
second pin through the GPIO matrix.

- This answers the open question of the 1-bit DMA bitstream DAC (does I2S accept a divider below
  the driver's limit?) for the S2 only. On the S3 and C6 the hal writes `val - 1` with no assert
  (`i2s_ll_tx_set_bck_div_num()`, `esp_hal_i2s/esp32s3/include/hal/i2s_ll.h:329`, C6 `:335`), so
  writing 1 is the test. Our 40 MHz pad limit still applies to what reaches the pad.
- An inverted pin pair makes a push-pull output: +6 dB of swing, with even-order products and
  common mode cancelled. Edge skew between the two pins becomes the error term, so use adjacent
  pins with the same drive and measure the image.
- **Item:** a bench command that programs I2S TX with divider 1, puts the data on a pad and its
  inverse on a second pad, and measures the real bit rate with PCNT reading the pad back through
  the GPIO matrix (no wire), and checks that the pair is complementary. The result decides
  whether the lolra and PWM bitstream ideas below get a spike.

**The bench as built:** `probe i2s <bck_div> [pattern hex] [slot bits] [src MHz]` in `tests/bench/rfprobe`
(`src/i2sbench.c`, ESP32-S3 only; rfprobe already has the shell and builds for `esp32s3_devkitc`
with no overlay: `build-clanker/esp32s3_devkitc/rfprobe-i2s`). The hal LL programs I2S0 TX: source
PLL_F160M (or 240 or XTAL by the last argument), mclk divider 2, `i2s_ll_tx_set_bck_div_num()`,
slot 1 to 32 bits, a one-descriptor GDMA ring (channel 0) of the pattern word. GPIO4 carries
`I2S0O_SD_OUT_IDX`, GPIO5 the same signal with `inv_sel`; both are read back through the matrix
into four PCNT units (D, D while DN high, DN while D high, DN) and into a `GPIO.in` snapshot. Bit
rate = source / (2 * bck_div). PCNT limit: APB 80 MHz clock, pulses of at least one cycle, so
rising edges above about 40 MHz (80 Mb/s of an alternating pattern) are not counted reliably;
the bench prints the configured and measured rates side by side, and bck_div 2, 4 and 8 give
rates PCNT can count to extrapolate from. In the event PCNT counted the 40 MHz edges of bck_div 1
cleanly (the same 0.05 % short as at the slower rates, the gate's timing).

| Run (bck_div, src, pattern) | Configured bit rate | Measured bit rate | `tx_bck_div_num` read back | Complementary |
| --- | --- | --- | --- | --- |
| 1, 160 MHz, `55555555` | 80 Mb/s | 79.96 Mb/s | 0 | yes |
| 2, 160 MHz, `55555555` | 40 Mb/s | 39.98 Mb/s | 1 | yes |
| 4, 160 MHz, `55555555` | 20 Mb/s | 19.99 Mb/s | 3 | yes |
| 8, 160 MHz, `55555555` | 10 Mb/s | 9.99 Mb/s | 7 | yes |
| 1, 160 MHz, `FFFF0000` (duty) | 80 Mb/s | 79.96 Mb/s, high in 2000 of 4000 samples | 0 | yes |
| 1, 240 MHz, `55555555` | 120 Mb/s | 39.98 Mb/s: not taken, the mux falls back | 0 | yes |

**Applies to:** S3, C5, C6, P4, S31 (any I2S, PARL_IO or LCD_CAM TX with GPIO matrix inversion).
Measured on the ESP32-S3 DevKitC (2026-11-24, `probe i2s`, no wires): the S3's I2S TX accepts
bck_div 1 (the field holds 0) and puts out 80 Mb/s from the 160 MHz clock; the 240 MHz source
does not reach I2S, so 80 Mb/s is the ceiling. The GPIO-matrix inverse on the second pad is
complementary: with the line held, the pads never agree (0 of 200 samples either way), and during
the pattern 0 of 4000 snapshots find them equal. Pad edge skew is below what PCNT and the CPU can
resolve; the image a skew would leave needs a receiver to measure.

**Status:** done (S3). The 1-bit bitstream DAC ideas (lolra's hard-limited phase, the PWM-coded
bitstream) have their 80 Mb/s path; an S3 spike of them is the next step there, and it needs a
receiver for the alias they would put on air.

### 2. APLL as a fractional clock on a pin

`EnableMCO()` in `funprog_port.h` routes the APLL through the I2S clock mux to a GPIO (about
125 MHz is safe, steps of about 150 Hz). Use: a tunable test tone or comb, and exact non-integer
I2S or PARL_IO rates for host-side test DACs. It is not a radio LO. Only chips with an APLL can do
it (the P4 has `clk_ll_apll_*` in the hal; the S31 per an earlier note not in the repo, **check**).
**Status:** deferred: needs the P4 or S31 board.

### 3. Hot reload without a reboot

`idf_sandbox` writes code into an IRAM scratch buffer over USB HID and calls it, about 200 ms from
save to run. `multiapp` already loads llext apps, but switching apps rebooted at the time because of the USB
classes and the shared RAM. What carries over: a shell or USB command that loads one small llext
into the running app and swaps a function pointer for one DSP stage (a FIR, the GFSK slicer, the
ACK slot builder). It works for kernels that touch neither USB nor the ring's RAM, on the S3 and
S31. It is a tuning-speed gain for the loops in [Hot loops](../hot-loops.md), not a feature.
**Status:** done: `multiapp stage` hot-swaps one DSP stage of a running app, see
[Hot-swapping a stage](../../apps/multiapp-internals-swapping.md#hot-swapping-a-stage).

### Small uses and the rest

| Idea | Verdict |
| --- | --- |
| Dedicated GPIO (one-cycle `EE.*GPIO_OUT` on the S3, CSR-mapped on C5, C6, P4), unused by the repo | scope markers around a hot loop or a unit boundary; deferred: needs a scope |
| SAR ADC with DMA from the APLL (1.3 MS/s on the S2) | auxiliary inputs only; the radio has its own ADC. deferred: needs the P4 or S31 |
| ULP, RMT, LEDC dithering, reboot to bootloader | slow, covered elsewhere or S2 specific |
| Register store cost: one store is buffered, a second right after stalls, a read stalls | same rule as "the timed loop only stores" in [Hot loops](../hot-loops.md), item 6 |
| Overclock through the BBPLL | no gain: the PHY ADC clock follows the PLL, cycles per sample stay the same, the C6 HP root is fixed at PLL/3 and the S3 and C5 only divide 480 MHz by integers |

One idea the cookbook suggests: feed the crystal clock of one board into XTAL_P of a second for a
common reference in coherent capture (TDoA, direction finding). GPIO jitter is multiplied by about
60 up to 2.4 GHz and only the RF PLL's loop removes it. **(check)** whether these chips accept a
driven XTAL_P and what phase noise results. **Status:** deferred: needs two boards and the check.
