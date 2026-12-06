/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Signal processing of the channelized burst capture (esp_sdr_chancap.h), plain C on integers so
 * that the same code runs in the unit test on the host and is the reference the ESP32-S3 vector
 * kernels (esp_sdr_chancap_pie.S) must match bit for bit.
 *
 * Input: planar int16 I/Q at the ring rate, raw 10-bit words times 64 (the ring's unpack scale).
 * Two engines split the band into channels:
 *
 * - The polyphase filter bank (PFB): M channels spaced fs / M apart, one prototype low pass of
 *   K * M taps, outputs at fs / D with D = M (critically sampled) or M / 2. Odd stacking shifts
 *   every channel by half a spacing, so the LO (the DC spur) sits on a channel edge. Frame j
 *   takes the newest input pair n = j * D + M - 1; the branch sums use lane i = M - 1 - rho for
 *   branch rho, so that a lane reads the input in natural order; the DFT twiddles absorb that.
 * - The DDC bank: one mixer and decimating FIR per channel for grids that do not divide fs,
 *   outputs at fs / D_c.
 *
 * Integer model, the same as the vector unit's: products of int16 accumulate in a 40-bit
 * accumulator, the result is shifted right arithmetically and saturated to int16
 * (chancap_sat16()). Complex twiddles are Q14 (CHANCAP_TW_ONE).
 */

#ifndef ESP_SDR_CHANCAP_DSP_H_
#define ESP_SDR_CHANCAP_DSP_H_

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <esp_sdr/esp_sdr_dsp.h>

#define CHANCAP_M_MAX     16U /* channels of one PFB */
#define CHANCAP_K_MAX     16U /* taps per branch */
#define CHANCAP_L_MAX     (CHANCAP_M_MAX * CHANCAP_K_MAX)
#define CHANCAP_TW_SHIFT  14
#define CHANCAP_TW_ONE    (1 << CHANCAP_TW_SHIFT)
/* Prototype taps: DC gain CHANCAP_H_ONE, so the filter shift returns the input scale. */
#define CHANCAP_H_SHIFT   14
#define CHANCAP_H_ONE     (1 << CHANCAP_H_SHIFT)
/* Input and output full scale: the ring's 10-bit words times 64. */
#define CHANCAP_FULL_SCALE 32768

static inline int16_t chancap_sat16(int64_t value)
{
	return (int16_t)(value > 32767 ? 32767 : (value < -32768 ? -32768 : value));
}

/* ---- prototype filter design (Kaiser window), float on the host and at start ---- */

/*
 * Kaiser-windowed sinc low pass of @p tap_count taps: cutoff @p cutoff (fraction of the input rate,
 * 0.5 = Nyquist), window parameter @p beta; the taps are scaled to a DC gain of CHANCAP_H_ONE as
 * int16 (rounded, the rounding error spread on the centre tap).
 */
static inline void chancap_design_lowpass(int16_t *taps, unsigned int tap_count, float cutoff,
					  float beta)
{
	float windowed_taps[CHANCAP_L_MAX], sum = 0.0f;
	float i0b = esp_sdr_bessel_i0f(beta), mid = ((float)tap_count - 1.0f) / 2.0f;
	int32_t isum = 0;

	for (unsigned int i = 0; i < tap_count; i++) {
		float offset = (float)i - mid, position = 2.0f * offset / ((float)tap_count - 1.0f);
		float sinc = offset == 0.0f ? 2.0f * cutoff
					    : sinf(ESP_SDR_TAU_F * cutoff * offset) /
						      ((ESP_SDR_TAU_F / 2.0f) * offset);
		float win = esp_sdr_bessel_i0f(beta * sqrtf(1.0f - position * position)) / i0b;

		windowed_taps[i] = sinc * win;
		sum += windowed_taps[i];
	}
	for (unsigned int i = 0; i < tap_count; i++) {
		taps[i] = (int16_t)lroundf(windowed_taps[i] / sum * (float)CHANCAP_H_ONE);
		isum += taps[i];
	}
	/* The rounding remainder on the centre tap(s), keeping the taps symmetric within 1. */
	if ((tap_count & 1U) != 0U) {
		taps[tap_count / 2] = (int16_t)(taps[tap_count / 2] + (CHANCAP_H_ONE - isum));
	} else {
		int32_t remainder = CHANCAP_H_ONE - isum, half = remainder / 2;

		taps[tap_count / 2 - 1] = (int16_t)(taps[tap_count / 2 - 1] + half);
		taps[tap_count / 2] = (int16_t)(taps[tap_count / 2] + (remainder - half));
	}
}

/* ---- polyphase filter bank ---- */

struct chancap_pfb {
	unsigned int m, d, k, l;
	/* Odd stacking: channel rho is centred at (rho + 1/2) fs / m instead of rho fs / m. */
	bool odd;
	/*
	 * Per-lane taps: hk[k][i] = h'[(m - 1 - i) + k m], h' = h with the sign of every other
	 * block of m taps flipped when odd (the half-spacing mix folded into the taps).
	 */
	int16_t hk[CHANCAP_K_MAX][CHANCAP_M_MAX];
	/* Branch twiddle exp(-j pi i / m) per lane i (odd stacking only), Q14. */
	int16_t br[CHANCAP_M_MAX], bi[CHANCAP_M_MAX];
	/* m = 8, odd: the branch twiddle merged into the DFT's stage 1 (chancap_dft8_odd()). */
	int16_t t8r[8], t8i[8];
	/*
	 * DFT: channel c (c = 0 .. m - 1, centre c - m / 2 spacings from the LO, plus a half if
	 * odd) sums lane i times exp(-j 2 pi mc i / m), mc = c - m / 2; wr/wi hold those twiddles,
	 * Q14.
	 */
	int16_t wr[CHANCAP_M_MAX][CHANCAP_M_MAX], wi[CHANCAP_M_MAX][CHANCAP_M_MAX];
	/*
	 * Output rotation per frame phase: frame j multiplies channel c by
	 * exp(-j 2 pi (mc + odd / 2) j d / m), periodic in j with period rot_n (at most 4).
	 */
	unsigned int rot_n;
	int16_t rr[4][CHANCAP_M_MAX], ri[4][CHANCAP_M_MAX];
	/* Frames produced; the next frame ends at input pair frames * d + m - 1. */
	uint64_t frames;
};

/*
 * Set up a bank of @p channel_count channels, decimation @p decimation (m or m / 2), @p k taps per
 * branch, the prototype's cutoff @p cutoff (fraction of the input rate) and stop band @p atten_db.
 * Returns false for an unsupported geometry.
 */
static inline bool chancap_pfb_init(struct chancap_pfb *bank, unsigned int channel_count,
				    unsigned int decimation, unsigned int k, bool odd, float cutoff,
				    float atten_db)
{
	int16_t prototype[CHANCAP_L_MAX];

	if (channel_count < 2U || channel_count > CHANCAP_M_MAX ||
	    (channel_count & (channel_count - 1U)) != 0U || k == 0U || k > CHANCAP_K_MAX ||
	    (decimation != channel_count && decimation != channel_count / 2U) || cutoff <= 0.0f ||
	    cutoff >= 0.5f) {
		return false;
	}
	memset(bank, 0, sizeof(*bank));
	bank->m = channel_count;
	bank->d = decimation;
	bank->k = k;
	bank->l = k * channel_count;
	bank->odd = odd;
	chancap_design_lowpass(prototype, bank->l, cutoff, esp_sdr_kaiser_beta(atten_db));
	for (unsigned int tap = 0; tap < k; tap++) {
		for (unsigned int i = 0; i < channel_count; i++) {
			int16_t tap_value =
				prototype[(channel_count - 1U - i) + tap * channel_count];

			if (odd && (tap & 1U) != 0U) {
				tap_value = (int16_t)-tap_value;
			}
			/* m = 8 runs the staged DFT: its "c - 4" is (-1)^i on the lanes. */
			if (channel_count == 8U && (i & 1U) != 0U) {
				tap_value = (int16_t)-tap_value;
			}
			bank->hk[tap][i] = tap_value;
		}
	}
	/*
	 * Mixing by minus the centre of channel c, (mc + odd / 2) fs / m, at input pair
	 * n - t with t = (m - 1 - i) + k m and n = j d + m - 1 gives exp(-j 2 pi (mc + odd / 2)
	 * (j d + i - k m) / m): a per-frame rotation, a per-lane twiddle, and (-1)^k for odd
	 * stacking (in the taps above).
	 */
	for (unsigned int i = 0; i < channel_count; i++) {
		double lane_angle_rad =
			odd ? -(ESP_SDR_TAU / 2.0) * (double)i / (double)channel_count : 0.0;

		bank->br[i] = (int16_t)lround(cos(lane_angle_rad) * CHANCAP_TW_ONE);
		bank->bi[i] = (int16_t)lround(sin(lane_angle_rad) * CHANCAP_TW_ONE);
		for (unsigned int channel = 0; channel < channel_count; channel++) {
			int channel_offset = (int)channel - (int)(channel_count / 2U);
			double twiddle_angle_rad = -ESP_SDR_TAU * (double)channel_offset *
						   (double)i / (double)channel_count;

			bank->wr[channel][i] =
				(int16_t)lround(cos(twiddle_angle_rad) * CHANCAP_TW_ONE);
			bank->wi[channel][i] =
				(int16_t)lround(sin(twiddle_angle_rad) * CHANCAP_TW_ONE);
		}
	}
	/* m = 8: b_i on lanes 0..3, b_i W^i = exp(-j 3 pi i / 8) on lanes 4..7. */
	for (unsigned int k = 0; k < 8; k++) {
		double lane_angle_rad = k < 4U ? -(ESP_SDR_TAU / 2.0) * (double)k / 8.0
				  : -3.0 * (ESP_SDR_TAU / 2.0) * (double)(k - 4U) / 8.0;

		bank->t8r[k] = (int16_t)lround(cos(lane_angle_rad) * CHANCAP_TW_ONE);
		bank->t8i[k] = (int16_t)lround(sin(lane_angle_rad) * CHANCAP_TW_ONE);
	}
	/* 2 m / gcd(d (2 mc + odd), 2 m) frames per period: 2 for d = m, 4 for d = m / 2 at most. */
	bank->rot_n = decimation == channel_count ? (odd ? 2U : 1U) : (odd ? 4U : 2U);
	for (unsigned int j = 0; j < bank->rot_n; j++) {
		for (unsigned int channel = 0; channel < channel_count; channel++) {
			double mc2 = 2.0 * ((double)channel - (double)(channel_count / 2U)) +
				     (odd ? 1.0 : 0.0);
			double twiddle_angle_rad = -(ESP_SDR_TAU / 2.0) * mc2 * (double)j *
						   (double)decimation / (double)channel_count;

			bank->rr[j][channel] =
				(int16_t)lround(cos(twiddle_angle_rad) * CHANCAP_TW_ONE);
			bank->ri[j][channel] =
				(int16_t)lround(sin(twiddle_angle_rad) * CHANCAP_TW_ONE);
		}
	}
	return true;
}

/* Taps the frame needs before its newest pair: the window is [n - l + 1, n]. */
static inline unsigned int chancap_pfb_history(const struct chancap_pfb *bank)
{
	return bank->l - 1U;
}

/* ---- the 8-point DFT as the vector unit computes it ---- */

static inline int16_t chancap_add16(int32_t left, int32_t right)
{
	return chancap_sat16((int64_t)left + right);
}

/*
 * Y[c] = sum_i u[i] exp(-j 2 pi (c - 4) i / 8) as three radix-2 stages on 8 lanes, with the
 * (-1)^i of the "c - 4" folded into the taps by the caller (chancap_pfb_init() negates the
 * odd lanes' taps for m = 8). Stage 1 pairs lanes (i, i + 4): sums to lanes 0 to 3, differences
 * times W^i (Q14, one rounding) to lanes 4 to 7; stage 2 pairs (i, i + 2) within each half the
 * same way, with -j on lanes 5 and 7; stage 3 pairs (i, i + 1). The bins come out in natural
 * order. Saturating 16-bit adds throughout, as EE.VADDS.S16 does.
 */

/*
 * Stages 2 and 3 of the 8-point DFT on stage 1's output @p stage1_i / @p stage1_q (sums on lanes
 * 0..3, twiddled differences on 4..7); the bins to @p bin_i / @p bin_q in natural order.
 */
static inline void chancap_dft8_tail(const int16_t *stage1_i, const int16_t *stage1_q,
				     int16_t *bin_i, int16_t *bin_q)
{
	static const unsigned int first_lane[4] = {0, 1, 4, 5};
	int16_t stage2_i[8], stage2_q[8];

	/* Stage 2: pairs (0,2) (1,3) (4,6) (5,7); sums to lanes 0..3, differences to 4..7. */
	for (unsigned int k = 0; k < 4; k++) {
		unsigned int lane_a = first_lane[k], lane_b = first_lane[k] + 2U;

		stage2_i[k] = chancap_add16(stage1_i[lane_a], stage1_i[lane_b]);
		stage2_q[k] = chancap_add16(stage1_q[lane_a], stage1_q[lane_b]);
		stage2_i[k + 4] = chancap_sat16((int32_t)stage1_i[lane_a] - stage1_i[lane_b]);
		stage2_q[k + 4] = chancap_sat16((int32_t)stage1_q[lane_a] - stage1_q[lane_b]);
	}
	/* -j on lanes 5 and 7: (x + jy)(-j) = y - jx, the negation saturating as EE.VSUBS does. */
	for (unsigned int k = 5; k < 8; k += 2U) {
		int16_t old_i = stage2_i[k];

		stage2_i[k] = stage2_q[k];
		stage2_q[k] = chancap_sat16(-(int32_t)old_i);
	}
	/* Stage 3: pairs (0,1) (2,3) (4,5) (6,7). */
	for (unsigned int k = 0; k < 4; k++) {
		unsigned int lane_a = 2U * k, lane_b = 2U * k + 1U;

		bin_i[k] = chancap_add16(stage2_i[lane_a], stage2_i[lane_b]);
		bin_q[k] = chancap_add16(stage2_q[lane_a], stage2_q[lane_b]);
		bin_i[k + 4] = chancap_sat16((int32_t)stage2_i[lane_a] - stage2_i[lane_b]);
		bin_q[k + 4] = chancap_sat16((int32_t)stage2_q[lane_a] - stage2_q[lane_b]);
	}
}

static inline void chancap_dft8_staged(int16_t *lane_i, int16_t *lane_q)
{
	/* W^i = exp(-j 2 pi i / 8), i = 0..3, Q14. */
	static const int16_t twiddle_r[4] = {16384, 11585, 0, -11585};
	static const int16_t twiddle_i[4] = {0, -11585, -16384, -11585};
	int16_t stage1_i[8], stage1_q[8];

	/* Stage 1. */
	for (unsigned int i = 0; i < 4; i++) {
		int16_t diff_i = chancap_sat16((int32_t)lane_i[i] - lane_i[i + 4]);
		int16_t diff_q = chancap_sat16((int32_t)lane_q[i] - lane_q[i + 4]);

		stage1_i[i] = chancap_add16(lane_i[i], lane_i[i + 4]);
		stage1_q[i] = chancap_add16(lane_q[i], lane_q[i + 4]);
		stage1_i[i + 4] = chancap_sat16(
			((int64_t)diff_i * twiddle_r[i] - (int64_t)diff_q * twiddle_i[i]) >>
			CHANCAP_TW_SHIFT);
		stage1_q[i + 4] = chancap_sat16(
			((int64_t)diff_i * twiddle_i[i] + (int64_t)diff_q * twiddle_r[i]) >>
			CHANCAP_TW_SHIFT);
	}
	chancap_dft8_tail(stage1_i, stage1_q, lane_i, lane_q);
}

/*
 * The frame's first half: the branch sums, lane i, tap reading
 * x[n - (m - 1 - i) - tap m] = window[(k - 1 - tap) m + i]. On the ESP32-S3 the ring's CPU computes
 * these (esp_sdr_chancap_sums_n()).
 */
static inline void chancap_pfb_sums(const struct chancap_pfb *bank, const int16_t *samples_i,
				    const int16_t *samples_q, int16_t *lane_i, int16_t *lane_q)
{
	const unsigned int channel_count = bank->m, k = bank->k;

	for (unsigned int i = 0; i < channel_count; i++) {
		int64_t acc_i = 0, acc_q = 0;

		for (unsigned int tap = 0; tap < k; tap++) {
			unsigned int sample_index = (k - 1U - tap) * channel_count + i;

			acc_i += (int64_t)bank->hk[tap][i] * samples_i[sample_index];
			acc_q += (int64_t)bank->hk[tap][i] * samples_q[sample_index];
		}
		lane_i[i] = chancap_sat16(acc_i >> CHANCAP_H_SHIFT);
		lane_q[i] = chancap_sat16(acc_q >> CHANCAP_H_SHIFT);
	}
}

/*
 * Stage 1 of the 8-point DFT with the odd-stacking twiddle b_i = exp(-j pi i / 8) merged in:
 * b_{i+4} = -j b_i, so t_i = b_i (u_i - j u_{i+4}) and t_{i+4} = b_i W^i (u_i + j u_{i+4}): the
 * saturating combinations first, then one Q14 multiply of every lane by t8 (b_i on lanes 0..3,
 * b_i W^i on lanes 4..7), then stages 2 and 3 (chancap_dft8_tail()).
 */
static inline void chancap_dft8_odd(int16_t *lane_i, int16_t *lane_q, const int16_t *t8r,
				    const int16_t *t8i)
{
	int16_t stage1_i[8], stage1_q[8];

	for (unsigned int i = 0; i < 4; i++) {
		/* u_i - j u_{i+4} = (I_i + Q_{i+4}) + j (Q_i - I_{i+4}); u_i + j u_{i+4} the other
		 * way. */
		stage1_i[i] = chancap_add16(lane_i[i], lane_q[i + 4]);
		stage1_q[i] = chancap_sat16((int32_t)lane_q[i] - lane_i[i + 4]);
		stage1_i[i + 4] = chancap_sat16((int32_t)lane_i[i] - lane_q[i + 4]);
		stage1_q[i + 4] = chancap_add16(lane_q[i], lane_i[i + 4]);
	}
	for (unsigned int k = 0; k < 8; k++) {
		int32_t in_i = stage1_i[k], in_q = stage1_q[k];

		stage1_i[k] = chancap_sat16((in_i * t8r[k] - in_q * t8i[k]) >> CHANCAP_TW_SHIFT);
		stage1_q[k] = chancap_sat16((in_i * t8i[k] + in_q * t8r[k]) >> CHANCAP_TW_SHIFT);
	}
	chancap_dft8_tail(stage1_i, stage1_q, lane_i, lane_q);
}

/*
 * The frame's second half: the branch twiddle (odd stacking), the DFT, the per-frame rotation.
 * On the ESP32-S3 the channelizer's CPU computes these for 8 channels at decimation 8
 * (esp_sdr_chancap_post_n()).
 */
static inline void chancap_pfb_post(struct chancap_pfb *bank, int16_t *lane_i, int16_t *lane_q,
				    int16_t *out_i, int16_t *out_q)
{
	const unsigned int channel_count = bank->m;
	/* rot_n is a power of two: no 64-bit division per frame. */
	unsigned int phase = (unsigned int)bank->frames & (bank->rot_n - 1U);

	if (channel_count == 8U && bank->odd) {
		chancap_dft8_odd(lane_i, lane_q, bank->t8r, bank->t8i);
	} else if (bank->odd) {
		for (unsigned int i = 0; i < channel_count; i++) {
			int32_t bin_i = lane_i[i], bin_q = lane_q[i];

			lane_i[i] = chancap_sat16(
				((int64_t)bin_i * bank->br[i] - (int64_t)bin_q * bank->bi[i]) >>
				CHANCAP_TW_SHIFT);
			lane_q[i] = chancap_sat16(
				((int64_t)bin_i * bank->bi[i] + (int64_t)bin_q * bank->br[i]) >>
				CHANCAP_TW_SHIFT);
		}
	}
	/* DFT; the prototype's unity DC gain already holds the 1 / m of the branches. */
	if (channel_count == 8U && !bank->odd) {
		chancap_dft8_staged(lane_i, lane_q);
	}
	for (unsigned int channel = 0; channel < channel_count; channel++) {
		int64_t sum_i = 0, sum_q = 0;
		int32_t bin_i, bin_q;

		if (channel_count == 8U) {
			bin_i = lane_i[channel];
			bin_q = lane_q[channel];
		} else {
			for (unsigned int i = 0; i < channel_count; i++) {
				sum_i += (int64_t)bank->wr[channel][i] * lane_i[i] -
					 (int64_t)bank->wi[channel][i] * lane_q[i];
				sum_q += (int64_t)bank->wi[channel][i] * lane_i[i] +
					 (int64_t)bank->wr[channel][i] * lane_q[i];
			}
			bin_i = chancap_sat16(sum_i >> CHANCAP_TW_SHIFT);
			bin_q = chancap_sat16(sum_q >> CHANCAP_TW_SHIFT);
		}
		if (bank->rot_n > 1U) {
			out_i[channel] =
				chancap_sat16(((int64_t)bin_i * bank->rr[phase][channel] -
					       (int64_t)bin_q * bank->ri[phase][channel]) >>
					      CHANCAP_TW_SHIFT);
			out_q[channel] =
				chancap_sat16(((int64_t)bin_i * bank->ri[phase][channel] +
					       (int64_t)bin_q * bank->rr[phase][channel]) >>
					      CHANCAP_TW_SHIFT);
		} else {
			out_i[channel] = (int16_t)bin_i;
			out_q[channel] = (int16_t)bin_q;
		}
	}
	bank->frames++;
}

/*
 * One frame: @p samples_i / @p samples_q point at the frame's window, the input pair n - l + 1
 * first (n = frames * d + m - 1 is the newest pair). Writes the m channel samples to @p out_i / @p
 * out_q in channel order (channel c centred (c - m / 2 [+ 1/2]) spacings above the LO).
 */
static inline void chancap_pfb_frame(struct chancap_pfb *bank, const int16_t *samples_i,
				     const int16_t *samples_q, int16_t *out_i, int16_t *out_q)
{
	int16_t lane_i[CHANCAP_M_MAX], lane_q[CHANCAP_M_MAX];

	chancap_pfb_sums(bank, samples_i, samples_q, lane_i, lane_q);
	chancap_pfb_post(bank, lane_i, lane_q, out_i, out_q);
}

/*
 * Frame-major runs: a frame is 16 int16, the 8 lanes' I then their Q. The power of 8 frames
 * per lane, sum of I^2 + Q^2 divided by 16 (pack it with chancap_run8_pack()).
 */
static inline void chancap_power8(const int16_t frames[8][16], uint32_t power[8])
{
	for (unsigned int lane = 0; lane < 8; lane++) {
		uint64_t sum_squares = 0;

		for (unsigned int frame = 0; frame < 8; frame++) {
			int32_t i = frames[frame][lane], q = frames[frame][8U + lane];

			sum_squares += (uint64_t)(i * i) + (uint64_t)(q * q);
		}
		power[lane] = (uint32_t)(sum_squares >> 4);
	}
}

/* ---- a run: 8 frames of the bank to the channels ---- */

/*
 * 8 frames of 8 lanes (lane = channel), transposed: each lane's 8 samples, I/Q interleaved, to
 * dst[lane] (16-byte aligned, 32 bytes), and its power[lane] = sum over the 8 samples of
 * I^2 + Q^2, divided by 16 (so two runs add up to the mean over 16 samples).
 */
static inline void chancap_run8(const int16_t frames_i[8][8], const int16_t frames_q[8][8],
				int16_t *const dst[8], uint32_t power[8])
{
	for (unsigned int lane = 0; lane < 8; lane++) {
		uint64_t sum_squares = 0;

		for (unsigned int frame = 0; frame < 8; frame++) {
			int32_t i = frames_i[frame][lane], q = frames_q[frame][lane];

			dst[lane][2U * frame] = (int16_t)i;
			dst[lane][2U * frame + 1U] = (int16_t)q;
			sum_squares += (uint64_t)(i * i) + (uint64_t)(q * q);
		}
		power[lane] = (uint32_t)(sum_squares >> 4);
	}
}

/*
 * The power of @p frame_count frames per lane as the vector unit's esp_sdr_chancap_power()
 * delivers it: the sum of I^2 + Q^2 over the frames as fine = sat16(sum >> fine_shift) and
 * coarse = sat16(sum >> (fine_shift + coarse_shift)).
 */
static inline void chancap_power_n(const int16_t (*frames)[16], unsigned int frame_count,
				   unsigned int fine_shift, unsigned int coarse_shift,
				   int16_t fine[8], int16_t coarse[8])
{
	for (unsigned int lane = 0; lane < 8; lane++) {
		uint64_t sum_squares = 0;

		for (unsigned int frame = 0; frame < frame_count; frame++) {
			int32_t i = frames[frame][lane], q = frames[frame][8U + lane];

			sum_squares += (uint64_t)(i * i) + (uint64_t)(q * q);
		}
		fine[lane] = chancap_sat16((int64_t)(sum_squares >> fine_shift));
		coarse[lane] = chancap_sat16((int64_t)(sum_squares >> (fine_shift + coarse_shift)));
	}
}

/*
 * The energy of @p frame_count frames over all 8 lanes, sat32(sum of I^2 + Q^2 >> shift), as
 * esp_sdr_chancap_energy() accumulates it.
 */
static inline uint32_t chancap_energy(const int16_t (*frames)[16], unsigned int frame_count,
				      unsigned int shift)
{
	uint64_t sum_squares = 0;

	for (unsigned int frame = 0; frame < frame_count; frame++) {
		for (unsigned int k = 0; k < 16; k++) {
			sum_squares += (uint64_t)((int32_t)frames[frame][k] * frames[frame][k]);
		}
	}
	sum_squares >>= shift;
	return sum_squares > INT32_MAX ? (uint32_t)INT32_MAX : (uint32_t)sum_squares;
}

/*
 * The vector unit extracts a run's power as two saturated 16-bit values, sum >> 9 and
 * sum >> 19 (about 3 % resolution from the switch point up, full scale at 2^34); this packs
 * chancap_run8()'s power (power = sum >> 4) the same way, so both paths agree bit for bit.
 */
static inline uint32_t chancap_run8_pack(uint32_t power)
{
	uint32_t fine = power >> 5, coarse = power >> 15;

	if (fine < 32767U) {
		return fine << 5;
	}
	return (coarse > 32767U ? 32767U : coarse) << 15;
}

/* ---- DDC bank: one channel ---- */

#define CHANCAP_DDC_L     32U /* taps of the decimating FIR */
#define CHANCAP_DDC_PMAX  128U /* longest mixer period in input pairs */

struct chancap_ddc {
	unsigned int d, period;
	/* Mixer exp(-j 2 pi f n / fs) over one period, Q14. */
	int16_t cr[CHANCAP_DDC_PMAX], ci[CHANCAP_DDC_PMAX];
	/* Taps in window order (newest input last), DC gain CHANCAP_H_ONE. */
	int16_t h[CHANCAP_DDC_L];
	uint64_t outputs;
};

/*
 * A channel @p num / @p den of the input rate above the LO (the mixer period is den pairs,
 * at most CHANCAP_DDC_PMAX), output rate fs / @p decimation, prototype cutoff @p cutoff of the
 * input rate.
 */
static inline bool chancap_ddc_init(struct chancap_ddc *ddc, int num, unsigned int den,
				    unsigned int decimation, float cutoff, float atten_db)
{
	int16_t prototype[CHANCAP_DDC_L];

	int32_t habs = 0;

	/* A power-of-two period: the phase is the pair index masked, no division. */
	if (den == 0U || den > CHANCAP_DDC_PMAX || (den & (den - 1U)) != 0U || decimation == 0U ||
	    decimation > CHANCAP_DDC_L || cutoff <= 0.0f || cutoff >= 0.5f) {
		return false;
	}
	memset(ddc, 0, sizeof(*ddc));
	ddc->d = decimation;
	ddc->period = den;
	for (unsigned int i = 0; i < den; i++) {
		double angle_rad = -ESP_SDR_TAU * (double)num * (double)i / (double)den;

		ddc->cr[i] = (int16_t)lround(cos(angle_rad) * CHANCAP_TW_ONE);
		ddc->ci[i] = (int16_t)lround(sin(angle_rad) * CHANCAP_TW_ONE);
	}
	chancap_design_lowpass(prototype, CHANCAP_DDC_L, cutoff, esp_sdr_kaiser_beta(atten_db));
	/* h is symmetric; kept in window order for the dot product with the input. */
	for (unsigned int i = 0; i < CHANCAP_DDC_L; i++) {
		ddc->h[i] = prototype[CHANCAP_DDC_L - 1U - i];
		habs += prototype[i] < 0 ? -prototype[i] : prototype[i];
	}
	/* The filter's 32-bit accumulators: sum |h| x 32768 must stay below 2^31. */
	return habs < 65536;
}

static inline unsigned int chancap_ddc_history(const struct chancap_ddc *ddc)
{
	return CHANCAP_DDC_L - 1U;
}

/*
 * Mix @p pair_count input pairs, the first at pair index @p first_pair, to baseband: m = sat16(x c
 * >> 14) with the Q14 mixer, 16 bits kept as the vector unit does. Products and their sum stay
 * within 2^30, so 32-bit arithmetic is exact.
 */
static inline void chancap_ddc_mix(const struct chancap_ddc *ddc, const int16_t *samples_i,
				   const int16_t *samples_q, uint64_t first_pair,
				   unsigned int pair_count, int16_t *mixed_i, int16_t *mixed_q)
{
	unsigned int phase = (unsigned int)first_pair & (ddc->period - 1U);

	for (unsigned int pair = 0; pair < pair_count; pair++) {
		int32_t in_i = samples_i[pair], in_q = samples_q[pair], mixer_cos = ddc->cr[phase],
			mixer_sin = ddc->ci[phase];

		mixed_i[pair] =
			chancap_sat16((in_i * mixer_cos - in_q * mixer_sin) >> CHANCAP_TW_SHIFT);
		mixed_q[pair] =
			chancap_sat16((in_i * mixer_sin + in_q * mixer_cos) >> CHANCAP_TW_SHIFT);
		phase = (phase + 1U) & (ddc->period - 1U);
	}
}

/*
 * The decimating filter on a mixed window of CHANCAP_DDC_L pairs, the oldest first. 32-bit
 * accumulators: sum |h| < 2^16 (chancap_ddc_init()) keeps them exact.
 */
static inline void chancap_ddc_fir(const struct chancap_ddc *ddc, const int16_t *mixed_i,
				   const int16_t *mixed_q, int16_t *out_i, int16_t *out_q)
{
	int32_t acc_i = 0, acc_q = 0;

	for (unsigned int tap = 0; tap < CHANCAP_DDC_L; tap++) {
		acc_i += (int32_t)ddc->h[tap] * mixed_i[tap];
		acc_q += (int32_t)ddc->h[tap] * mixed_q[tap];
	}
	*out_i = chancap_sat16(acc_i >> CHANCAP_H_SHIFT);
	*out_q = chancap_sat16(acc_q >> CHANCAP_H_SHIFT);
}

/*
 * One output: @p samples_i / @p samples_q point at the window [n - L + 1, n] of the newest input
 * pair n = outputs * d + d - 1; @p first_pair is the pair index of the window's first sample (for
 * the mixer phase). A mixed sample depends only on its pair index, so mixing once per input and
 * filtering the mixed history (chancap_ddc_mix(), chancap_ddc_fir()) gives the same outputs.
 */
static inline void chancap_ddc_output(struct chancap_ddc *ddc, const int16_t *samples_i,
				      const int16_t *samples_q, uint64_t first_pair, int16_t *out_i,
				      int16_t *out_q)
{
	int16_t mixed_i[CHANCAP_DDC_L], mixed_q[CHANCAP_DDC_L];

	chancap_ddc_mix(ddc, samples_i, samples_q, first_pair, CHANCAP_DDC_L, mixed_i, mixed_q);
	chancap_ddc_fir(ddc, mixed_i, mixed_q, out_i, out_q);
	ddc->outputs++;
}

/* ---- power, noise floor and detector ---- */

/*
 * Mean power of @p sample_count complex samples in units of full scale squared times 2^-30 (a full
 * scale tone of amplitude 32767 gives about 2^30 per sample): sum of I^2 + Q^2 over
 * sample_count, then divided by sample_count; a power of two keeps it exact as the vector unit's
 * shift does.
 */
static inline uint32_t chancap_power(const int16_t *i, const int16_t *q, unsigned int sample_count)
{
	uint64_t sum_squares = 0;

	for (unsigned int j = 0; j < sample_count; j++) {
		sum_squares += (uint64_t)((int32_t)i[j] * i[j]) + (uint64_t)((int32_t)q[j] * q[j]);
	}
	return (uint32_t)(sum_squares / sample_count);
}

/* Power in dB relative to a full scale tone (amplitude 32767 on both axes). */
static inline float chancap_power_db(uint32_t power)
{
	return 10.0f * log10f(((float)power + 0.5f) / (2.0f * 32767.0f * 32767.0f));
}

/*
 * A detector on one power stream (per block of samples): a slowly tracked noise floor, a
 * threshold a fixed number of dB above it, and a hang time after the power drops.
 *
 * The floor follows power below 4 times the floor at 1/64 per block (down quickly, up slowly),
 * and otherwise creeps up by 1/1024 per block, so that a burst never captures it.
 */
struct chancap_det {
	uint32_t floor;
	/* Threshold factor x256 (open) and its 3 dB lower close factor. */
	uint32_t open_x256, close_x256;
	uint32_t hang_blocks, hang_left;
	bool open;
	/* Blocks seen while the floor settles: the first ones only set it. */
	uint32_t warmup;
	/* Peak power of the current burst. */
	uint32_t peak;
};

static inline void chancap_det_init(struct chancap_det *det, int16_t threshold_db,
				    uint32_t hang_blocks)
{
	float factor = powf(10.0f, (float)threshold_db / 10.0f);

	memset(det, 0, sizeof(*det));
	det->open_x256 = (uint32_t)lroundf(factor * 256.0f);
	det->close_x256 = (uint32_t)lroundf(factor * 256.0f / 2.0f);
	if (det->close_x256 < 256U) {
		det->close_x256 = 256U;
	}
	det->hang_blocks = hang_blocks;
	det->warmup = 16;
	det->floor = 1;
}

/* Feed one block's power; returns true when the detector is open after it. */
static inline bool chancap_det_update(struct chancap_det *det, uint32_t power)
{
	/* 32-bit arithmetic but for the threshold products: a few cycles per block and channel. */
	uint32_t floor_previous = det->floor;

	if (det->warmup != 0U) {
		det->warmup--;
		det->floor = det->warmup == 0U ? (det->floor + power) / 2U
					       : (det->floor > power ? power : det->floor);
		if (det->floor == 0U) {
			det->floor = 1U;
		}
		return false;
	}
	if (power < 4U * floor_previous) {
		/* A 64th of the way to power, rounded down as an arithmetic shift would. */
		if (power >= floor_previous) {
			det->floor = floor_previous + ((power - floor_previous) >> 6);
		} else {
			uint32_t drop = floor_previous - power;

			det->floor = floor_previous - (drop >> 6) - ((drop & 63U) != 0U ? 1U : 0U);
		}
	} else {
		det->floor = floor_previous + (floor_previous >> 10) + 1U;
	}
	if (det->floor == 0U) {
		det->floor = 1U;
	}
	if (det->open) {
		if ((uint64_t)power << 8 >= (uint64_t)floor_previous * det->close_x256) {
			det->hang_left = det->hang_blocks;
			if (power > det->peak) {
				det->peak = power;
			}
		} else if (det->hang_left == 0U) {
			det->open = false;
		} else {
			det->hang_left--;
		}
	} else if ((uint64_t)power << 8 >= (uint64_t)floor_previous * det->open_x256) {
		det->open = true;
		det->hang_left = det->hang_blocks;
		det->peak = power;
	}
	return det->open;
}

#endif /* ESP_SDR_CHANCAP_DSP_H_ */
