/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The Scan app's measurement (zsdr_scan.h). A frame's FFT in fixed point, radix 2, every stage
 * halved, in one of two kinds:
 *
 * - int32 values with Q15 twiddles (the P4, the S31): the samples go in doubled, so the output is
 *   2 DFT / N, a frame's complex values stay within 32768 sqrt(2) and no product passes 2^31. The
 *   rounding's noise is some 1 unit squared a bin: a floor of 30 int16 rms in I and in Q (about one
 *   raw LSB, the S3's at gain 0) reads half a dB high; the radios' floors at gain 48 (300 to 1200
 *   rms) are hundreds of times the rounding.
 * - int16 on the S3's vector unit (ZSDR_SCAN_FFT16: esp-dsp's dsps_fft2r_sc16_aes3_(), through
 *   zsdr_scan_fft16() in zsdr_scan_pie.c; the host tests build the same arithmetic in C, which
 *   the XIAO's kernel matches bit for bit). Each frame goes in at a gain of 2^e, the largest that
 *   keeps its values within FFT16_LIM (block floating point), and its power comes out divided by
 *   4^e, so the rounding scales with the frame's strongest component, not with full scale: a
 *   floor of 10 int16 rms reads within 0.05 dB. The kernel truncates; the bias that adds up to is
 *   taken off (zsdr_scan_init()), what is left is noise-like, 74 dB under the strongest
 *   component, and a clean strong tone's spurs some 62 dB under it, the worst within the DC
 *   guard the panorama does not read.
 *
 * tests/host/test_scan_core.py holds both to numpy. On the XIAO S3 (2026-11-10) the library's
 * float FFT (zsdr_gui.c's psd()) took 0.6 ms a 256-point frame, the int32 kind 265 us a frame in
 * all, the 16-bit one 59 us with its range and window on the vector unit too (100 in C: the
 * range 28, the window 23 to 30, the FFT 15 to 20, the power 32 to 40), plus 0.12 ms a hop for
 * the dB (0.7 ms with libm's log10f()).
 */

#include <math.h>
#include <stddef.h>

#include "zsdr_scan.h"

#pragma GCC optimize("O3")

#define N    ZSDR_SCAN_N
#define LOGN 8U

#if defined(CONFIG_SOC_SERIES_ESP32S3)
#define ZSDR_SCAN_FFT16 1
#endif

/* Single precision only: the multiapp host exports libm's float functions (psd() uses them). */
static int16_t q15(float value, float full)
{
	float scaled = value * full;
	int32_t i = (int32_t)(scaled < 0.0f ? scaled - 0.5f : scaled + 0.5f);

	return (int16_t)(i > 32767 ? 32767 : (i < -32768 ? -32768 : i));
}

#if defined(ZSDR_SCAN_FFT16)
/*
 * The kernel truncates: each of its shifts takes 0.5 off on average, a butterfly's sum 1
 * in I and in Q (two shifts), its difference nothing, and the stages carry that on into a
 * fixed pattern (some 8 in I and Q at DC, 3 to 6 next to it: -55 dB of a full-scale tone
 * at the gain 1); the window's shift (zsdr_scan_window()) truncates too, 0.5 off every
 * input. Worked out as its butterflies carry it (acc and peak as scratch) and taken off
 * each frame, rounded: what is left is some 1.2 rms a bin, 74 dB under a full-scale tone
 * (tests/host/test_scan_core.py).
 */
static void scan_bias(struct zsdr_scan *scan)
{
	float *scratch_re = scan->acc, *scratch_im = scan->peak;
	const float k = 32767.0f / 32768.0f / 2.0f;

	for (uint32_t i = 0; i < N; i++) {
		scratch_re[i] = -0.5f;
		scratch_im[i] = -0.5f;
	}
	for (uint32_t half = N / 2U, groups = 1U; half > 0U; half >>= 1, groups <<= 1) {
		uint32_t upper_index = 0;

		for (uint32_t j = 0; j < groups; j++) {
			const float twiddle_cos = (float)scan->tw[2U * j] / 32767.0f;
			const float twiddle_sin = (float)scan->tw[2U * j + 1U] / 32767.0f;

			for (uint32_t i = 0; i < half; i++, upper_index++) {
				const uint32_t lower_index = upper_index + half;
				const float upper_re = scratch_re[upper_index] * k,
					    upper_im = scratch_im[upper_index] * k;
				const float twiddled_re = (scratch_re[lower_index] * twiddle_cos +
							   scratch_im[lower_index] * twiddle_sin) *
							  k;
				const float twiddled_im = (scratch_im[lower_index] * twiddle_cos -
							   scratch_re[lower_index] * twiddle_sin) *
							  k;

				scratch_re[upper_index] = upper_re + twiddled_re - 1.0f;
				scratch_im[upper_index] = upper_im + twiddled_im - 1.0f;
				scratch_re[lower_index] = upper_re - twiddled_re;
				scratch_im[lower_index] = upper_im - twiddled_im;
			}
			upper_index += half;
		}
	}
	for (uint32_t i = 0; i < N; i++) {
		scan->bias[2U * i] = (int8_t)(scratch_re[i] < 0.0f ? scratch_re[i] - 0.5f
								   : scratch_re[i] + 0.5f);
		scan->bias[2U * i + 1U] = (int8_t)(scratch_im[i] < 0.0f ? scratch_im[i] - 0.5f
									: scratch_im[i] + 0.5f);
	}
}
#endif

void zsdr_scan_init(struct zsdr_scan *scan)
{
	/* Blackman-Harris, four terms, periodic: sidelobes 92 dB down, a main lobe 4 bins each side. */
	static const float bh_terms[4] = {0.35875f, 0.48829f, 0.14128f, 0.01168f};
	const float tau = 6.2831853f;
	float sum = 0.0f;

	for (uint32_t k = 0; k < N; k++) {
		float angle = tau * (float)k / (float)N;
		float window_value = bh_terms[0] - bh_terms[1] * cosf(angle) +
				     bh_terms[2] * cosf(2.0f * angle) -
				     bh_terms[3] * cosf(3.0f * angle);

		scan->win[k] = q15(window_value, 32768.0f);
		scan->win2[2U * k] = scan->win[k];
		scan->win2[2U * k + 1U] = scan->win[k];
		sum += (float)scan->win[k] / 32768.0f;
	}
	for (uint32_t k = 0; k < N; k++) {
		uint32_t reversed = 0;

		for (uint32_t bit = 0; bit < LOGN; bit++) {
			reversed |= ((k >> bit) & 1U) << (LOGN - 1U - bit);
		}
		scan->rev[k] = (uint8_t)reversed;
	}
#if defined(ZSDR_SCAN_FFT16)
	/* esp-dsp's table: cos, sin of tau r / N, r the bit reversal of k (7 bits), times 32767. */
	for (uint32_t k = 0; k < N / 2U; k++) {
		const float angle = tau * (float)(scan->rev[k] >> 1) / (float)N;

		scan->tw[2U * k] = q15(cosf(angle), 32767.0f);
		scan->tw[2U * k + 1U] = q15(sinf(angle), 32767.0f);
	}
	scan_bias(scan);
	/*
	 * A full-scale tone at a bin's centre: 16384 times the window's mean (DFT / N), times
	 * 32767 / 32768 a stage (the kernel halves by that factor).
	 */
	scan->ref_db = 20.0f * log10f(16384.0f * sum / (float)N) +
		       20.0f * (float)LOGN * log10f(32767.0f / 32768.0f);
#else
	for (uint32_t k = 0; k < N / 2U; k++) {
		scan->tw[2U * k] = q15(cosf(-tau * (float)k / (float)N), 32768.0f);
		scan->tw[2U * k + 1U] = q15(sinf(-tau * (float)k / (float)N), 32768.0f);
	}
	/* A full-scale tone at a bin's centre: 2 times 16384 times the window's mean (2 DFT / N). */
	scan->ref_db = 20.0f * log10f(2.0f * 16384.0f * sum / (float)N);
#endif
}

/*
 * The frame's centre (its mean for the int32 FFT, the middle of its range for the 16-bit one), the
 * samples clipped, and (16-bit) how far any lies from the centre.
 */
struct frame_stats {
	int32_t mi, mq;
	int32_t dev;
	uint32_t clip;
};

static int32_t iabs(int32_t value)
{
	return value < 0 ? -value : value;
}

#if defined(ZSDR_SCAN_FFT16)
static uint32_t clip_count(const int16_t *frame)
{
	uint32_t clip = 0;

	for (uint32_t k = 0; k < N; k++) {
		const int32_t abs_i = iabs(frame[2U * k]), abs_q = iabs(frame[2U * k + 1U]);

		clip += (abs_i > abs_q ? abs_i : abs_q) >= ZSDR_SCAN_CLIP ? 1U : 0U;
	}
	return clip;
}
#else
static void frame_stats(const int16_t *samples, struct frame_stats *stats)
{
	int32_t sum_i = 0, sum_q = 0;
	uint32_t clip = 0;

	for (uint32_t k = 0; k < N; k++) {
		const int32_t i = samples[2U * k], q = samples[2U * k + 1U];
		const int32_t abs_i = iabs(i), abs_q = iabs(q);

		sum_i += i;
		sum_q += q;
		clip += (abs_i > abs_q ? abs_i : abs_q) >= ZSDR_SCAN_CLIP ? 1U : 0U;
	}
	stats->mi = (sum_i + (int32_t)(N / 2U)) >> LOGN;
	stats->mq = (sum_q + (int32_t)(N / 2U)) >> LOGN;
	stats->clip = clip;
	stats->dev = 0;
}
#endif

#if defined(ZSDR_SCAN_FFT16)

/*
 * The windowed frame's I and Q at most this: complex values within FFT16_LIM sqrt(2) (32527),
 * which no stage makes larger (each halves a sum of two), so none passes int16 (the kernel's
 * adds saturate besides).
 */
#define FFT16_LIM 23000

static int16_t sat16(int32_t value)
{
	return (int16_t)(value > 32767 ? 32767 : (value < -32768 ? -32768 : value));
}

void zsdr_scan_minmax_c(const int16_t *frame, int16_t *minmax_out)
{
	for (uint32_t lane = 0; lane < 8U; lane++) {
		minmax_out[lane] = frame[lane];
		minmax_out[8U + lane] = frame[lane];
	}
	for (uint32_t k = 8U; k < 2U * N; k += 8U) {
		for (uint32_t lane = 0; lane < 8U; lane++) {
			minmax_out[lane] = frame[k + lane] > minmax_out[lane] ? frame[k + lane]
									      : minmax_out[lane];
			minmax_out[8U + lane] = frame[k + lane] < minmax_out[8U + lane]
							? frame[k + lane]
							: minmax_out[8U + lane];
		}
	}
}

void zsdr_scan_window_c(const int16_t *frame, int16_t *dst, const int16_t *window_pairs,
			uint32_t centre, uint32_t sar)
{
	const int32_t centre_i = (int16_t)(centre & 0xffffU), centre_q = (int16_t)(centre >> 16);

	for (uint32_t k = 0; k < 2U * N; k += 2U) {
		dst[k] = (int16_t)((sat16(frame[k] - centre_i) * window_pairs[k]) >> sar);
		dst[k + 1U] =
			(int16_t)((sat16(frame[k + 1U] - centre_q) * window_pairs[k + 1U]) >> sar);
	}
}

#if defined(ZSDR_SCAN_FFT16_MODEL)
void zsdr_scan_minmax(const int16_t *frame, int16_t *minmax_out)
{
	zsdr_scan_minmax_c(frame, minmax_out);
}

void zsdr_scan_window(const int16_t *frame, int16_t *dst, const int16_t *window_pairs,
		      uint32_t centre, uint32_t sar)
{
	zsdr_scan_window_c(frame, dst, window_pairs, centre, sar);
}

/*
 * esp-dsp's dsps_fft2r_sc16_aes3_() in C, step for step (the host tests): radix 2 in place,
 * natural order in, bit reversed out; per butterfly a times 32767 and b times the conjugate
 * twiddle, each shifted down 16 (halved) on its own, then added and subtracted saturating.
 */
void zsdr_scan_fft16(int16_t *data, const int16_t *twiddles)
{
	for (uint32_t half = N / 2U, groups = 1U; half > 0U; half >>= 1, groups <<= 1) {
		uint32_t upper_index = 0;

		for (uint32_t j = 0; j < groups; j++) {
			const int32_t twiddle_cos = twiddles[2U * j],
				      twiddle_sin = twiddles[2U * j + 1U];

			for (uint32_t i = 0; i < half; i++, upper_index++) {
				const uint32_t lower_index = upper_index + half;
				const int32_t upper_re = (data[2U * upper_index] * 32767) >> 16;
				const int32_t upper_im =
					(data[2U * upper_index + 1U] * 32767) >> 16;
				const int32_t lower_re = data[2U * lower_index],
					      lower_im = data[2U * lower_index + 1U];
				const int32_t twiddled_re =
					(lower_re * twiddle_cos + lower_im * twiddle_sin) >> 16;
				const int32_t twiddled_im =
					(lower_im * twiddle_cos - lower_re * twiddle_sin) >> 16;

				data[2U * lower_index] = sat16(upper_re - twiddled_re);
				data[2U * lower_index + 1U] = sat16(upper_im - twiddled_im);
				data[2U * upper_index] = sat16(upper_re + twiddled_re);
				data[2U * upper_index + 1U] = sat16(upper_im + twiddled_im);
			}
			upper_index += half;
		}
	}
}
#endif

/* 4^-e, e from -2 to 15. */
static float pow4_neg(int exponent)
{
	return exponent >= 0 ? 1.0f / (float)(1UL << (2 * exponent))
			     : (float)(1UL << (-2 * exponent));
}

/*
 * Each lane's largest and smallest (zsdr_scan_minmax()): the centre in the middle of the range
 * (any constant reaches only the 7 bins around DC through this window, which the panorama takes
 * from the next hop, and the middle leaves the most gain), the clipped samples counted only where
 * the range reaches ZSDR_SCAN_CLIP.
 */
static void frame_stats16(const int16_t *frame, struct frame_stats *stats)
{
	int16_t mm[16] __attribute__((aligned(16)));
	int32_t imax, imin, qmax, qmin;

	zsdr_scan_minmax(frame, mm);
	imax = mm[0];
	qmax = mm[1];
	imin = mm[8];
	qmin = mm[9];
	for (uint32_t lane = 2U; lane < 8U; lane += 2U) {
		imax = mm[lane] > imax ? mm[lane] : imax;
		qmax = mm[lane + 1U] > qmax ? mm[lane + 1U] : qmax;
		imin = mm[8U + lane] < imin ? mm[8U + lane] : imin;
		qmin = mm[9U + lane] < qmin ? mm[9U + lane] : qmin;
	}
	stats->mi = (imax + imin) >> 1;
	stats->mq = (qmax + qmin) >> 1;
	stats->dev = imax - stats->mi;
	stats->dev = stats->mi - imin > stats->dev ? stats->mi - imin : stats->dev;
	stats->dev = qmax - stats->mq > stats->dev ? qmax - stats->mq : stats->dev;
	stats->dev = stats->mq - qmin > stats->dev ? stats->mq - qmin : stats->dev;
	stats->clip = (imax >= ZSDR_SCAN_CLIP || imin <= -ZSDR_SCAN_CLIP ||
		       qmax >= ZSDR_SCAN_CLIP || qmin <= -ZSDR_SCAN_CLIP)
			      ? clip_count(frame)
			      : 0U;
}

/* One frame into acc and peak (DFT / N of its samples, power). */
static void frame16(struct zsdr_scan *scan, const int16_t *frame, const struct frame_stats *stats)
{
	int16_t d[2U * N] __attribute__((aligned(16)));
	const uint32_t dev = (uint32_t)stats->dev;
	int gain_exp = 15;

	/*
	 * The gain: 2^e, the most that keeps the frame within FFT16_LIM: 1/2 at least, since no
	 * int16 lies more than 32768 from the middle of its frame's range (the S3's 10-bit samples
	 * times 32 never take less than 1).
	 */
	while (gain_exp > 0 && (dev << gain_exp) > FFT16_LIM) {
		gain_exp--;
	}
	while (gain_exp > -2 && gain_exp <= 0 && (dev >> -gain_exp) > FFT16_LIM) {
		gain_exp--;
	}
	if (gain_exp >= 0) {
		/* (x - c) times the window, shifted down 15 - e: within 16 bits all the way. */
		const uint32_t centre =
			((uint32_t)stats->mi & 0xffffU) | ((uint32_t)stats->mq << 16);

		zsdr_scan_window(frame, d, scan->win2, centre, 15U - (uint32_t)gain_exp);
	} else {
		const uint32_t sh = 15U + (uint32_t)-gain_exp;
		const int32_t round = (int32_t)1 << (sh - 1U);

		for (uint32_t k = 0; k < N; k++) {
			const int32_t window_coeff = scan->win[k];

			d[2U * k] =
				(int16_t)(((frame[2U * k] - stats->mi) * window_coeff + round) >>
					  sh);
			d[2U * k + 1U] =
				(int16_t)(((frame[2U * k + 1U] - stats->mq) * window_coeff +
					   round) >>
					  sh);
		}
	}
	zsdr_scan_fft16(d, scan->tw);

	const float gain_power = pow4_neg(gain_exp);

	/*
	 * Out in bit reversed order (bin rev[i] at i), and so into acc and peak, the bias off. Four
	 * bins a step: the FPU's latencies overlap.
	 */
	for (uint32_t i = 0; i < N; i += 4U) {
		float power[4];

		for (uint32_t j = 0; j < 4U; j++) {
			const int32_t bin_re = d[2U * (i + j)] - scan->bias[2U * (i + j)];
			const int32_t bin_im = d[2U * (i + j) + 1U] - scan->bias[2U * (i + j) + 1U];

			power[j] =
				(float)((uint32_t)(bin_re * bin_re) + (uint32_t)(bin_im * bin_im)) *
				gain_power;
		}
		for (uint32_t j = 0; j < 4U; j++) {
			scan->acc[i + j] += power[j];
			scan->peak[i + j] =
				power[j] > scan->peak[i + j] ? power[j] : scan->peak[i + j];
		}
	}
}

/* Where frame16() put bin k. */
#define BIN_AT(s, k) ((s)->rev[k])

/* An empty bin in dB: 1e-3 of the int32 kind's unit squared, in this kind's (a quarter). */
#define POWER_FLOOR 2.5e-4f

#else /* !ZSDR_SCAN_FFT16 */

/* a, b to (a + b) / 2, (a - b) / 2, rounded. */
#define HALVE(ar, ai, br, bi)                                                                     \
	do {                                                                                      \
		const int32_t t0 = (ar), t1 = (ai), t2 = (br), t3 = (bi);                        \
		(ar) = (t0 + t2 + 1) >> 1;                                                        \
		(ai) = (t1 + t3 + 1) >> 1;                                                        \
		(br) = (t0 - t2 + 1) >> 1;                                                        \
		(bi) = (t1 - t3 + 1) >> 1;                                                        \
	} while (0)

static void fft(int32_t *data_re, int32_t *data_im, const int16_t *twiddle_table)
{
	/* The first two stages take no multiplication: twiddles 1, then 1 and -j. */
	for (uint32_t i = 0; i < N; i += 4U) {
		int32_t twiddled_re, twiddled_im;

		HALVE(data_re[i], data_im[i], data_re[i + 1U], data_im[i + 1U]);
		HALVE(data_re[i + 2U], data_im[i + 2U], data_re[i + 3U], data_im[i + 3U]);
		HALVE(data_re[i], data_im[i], data_re[i + 2U], data_im[i + 2U]);
		/* (i + 3) times -j: (data_im, -data_re). */
		twiddled_re = data_im[i + 3U];
		twiddled_im = -data_re[i + 3U];
		data_re[i + 3U] = twiddled_re;
		data_im[i + 3U] = twiddled_im;
		HALVE(data_re[i + 1U], data_im[i + 1U], data_re[i + 3U], data_im[i + 3U]);
	}
	for (uint32_t half = 4U; half < N; half <<= 1) {
		const uint32_t step = N / (2U * half);

		/* Twiddle 1 at k = 0. */
		for (uint32_t i = 0; i < N; i += 2U * half) {
			HALVE(data_re[i], data_im[i], data_re[i + half], data_im[i + half]);
		}
		for (uint32_t k = 1; k < half; k++) {
			const int32_t weight_re = twiddle_table[2U * k * step],
				      weight_im = twiddle_table[2U * k * step + 1U];

			for (uint32_t i = k; i < N; i += 2U * half) {
				const uint32_t j = i + half;
				const int32_t twiddled_re =
					(data_re[j] * weight_re - data_im[j] * weight_im + 16384) >>
					15;
				const int32_t twiddled_im =
					(data_re[j] * weight_im + data_im[j] * weight_re + 16384) >>
					15;
				const int32_t upper_re = data_re[i], upper_im = data_im[i];

				data_re[i] = (upper_re + twiddled_re + 1) >> 1;
				data_im[i] = (upper_im + twiddled_im + 1) >> 1;
				data_re[j] = (upper_re - twiddled_re + 1) >> 1;
				data_im[j] = (upper_im - twiddled_im + 1) >> 1;
			}
		}
	}
}

static int32_t clamp14(int32_t value)
{
	return value > 16384 ? 16384 : (value < -16384 ? -16384 : value);
}

/* One frame into acc and peak (2 DFT / N of its samples, power). */
static void frame32(struct zsdr_scan *scan, const int16_t *samples, const struct frame_stats *stats)
{
	/*
	 * The frame's values on the stack: the interpreter's in internal RAM, the Scan
	 * worker's in PSRAM (a 2 KB working set the cache holds: 5.6 ms a hop on the S31 either
	 * way).
	 */
	int32_t data_re[N], data_im[N];

	for (uint32_t k = 0; k < N; k++) {
		const uint32_t slot = scan->rev[k];
		const int32_t weight = scan->win[k];

		/* Doubled: one bit more over the rounding (2^15 * 2^15 still fits). */
		data_re[slot] = (clamp14(samples[2U * k] - stats->mi) * weight + 8192) >> 14;
		data_im[slot] = (clamp14(samples[2U * k + 1U] - stats->mq) * weight + 8192) >> 14;
	}
	fft(data_re, data_im, scan->tw);
	for (uint32_t k = 0; k < N; k++) {
		const float power = (float)((uint32_t)(data_re[k] * data_re[k]) +
					    (uint32_t)(data_im[k] * data_im[k]));

		scan->acc[k] += power;
		scan->peak[k] = power > scan->peak[k] ? power : scan->peak[k];
	}
}

#define BIN_AT(s, k) (k)
#define POWER_FLOOR 1e-3f

#endif /* ZSDR_SCAN_FFT16 */

/*
 * 10 log10(power) for a power > 0 (normal): log2 from the exponent and a polynomial of the
 * mantissa, within 0.0002 dB. libm's log10f() took some 1.4 us a call on the S3, 512 of them a hop.
 */
static float db10(float power)
{
	union {
		float as_float;
		uint32_t as_bits;
	} pun = {.as_float = power};
	const float exponent = (float)((int32_t)((pun.as_bits >> 23) & 0xffU) - 127);
	float frac, poly;

	pun.as_bits = (pun.as_bits & 0x007fffffU) | 0x3f800000U;
	frac = pun.as_float - 1.0f;
	poly = 0.0599455865f;
	poly = poly * frac - 0.227712643f;
	poly = poly * frac + 0.442274178f;
	poly = poly * frac - 0.717063932f;
	poly = poly * frac + 1.44261568f;
	return 3.01029996f * (exponent + frac * poly);
}

uint32_t zsdr_scan_spectrum(struct zsdr_scan *scan, const int16_t *iq_pairs, uint32_t count_samples,
			    uint32_t frames_max, float *mean_db, float *peak_db, uint32_t *clipped)
{
	uint32_t frames = count_samples / N, clip = 0;

	if (frames_max != 0U && frames > frames_max) {
		frames = frames_max;
	}
	if (clipped != NULL) {
		*clipped = 0;
	}
	if (frames == 0U) {
		return 0;
	}
	for (uint32_t k = 0; k < N; k++) {
		scan->acc[k] = 0.0f;
		scan->peak[k] = 0.0f;
	}
	for (uint32_t frame_index = 0; frame_index < frames; frame_index++) {
		const int16_t *frame_iq = iq_pairs + 2U * N * frame_index;
		struct frame_stats stats;

#if defined(ZSDR_SCAN_FFT16)
		frame_stats16(frame_iq, &stats);
		frame16(scan, frame_iq, &stats);
#else
		frame_stats(frame_iq, &stats);
		frame32(scan, frame_iq, &stats);
#endif
		clip += stats.clip;
	}
	const float inv = 1.0f / (float)frames;

	for (uint32_t k = 0; k < N; k++) {
		/* Bin k (natural order, DC first) to out[k + N / 2]: the lowest frequency first. */
		const uint32_t out_index = (k + N / 2U) & (N - 1U);
		const uint32_t j = BIN_AT(scan, k);

		mean_db[out_index] = db10(scan->acc[j] * inv + POWER_FLOOR) - scan->ref_db;
		if (peak_db != NULL) {
			peak_db[out_index] = db10(scan->peak[j] + POWER_FLOOR) - scan->ref_db;
		}
	}
	if (clipped != NULL) {
		*clipped = clip;
	}
	return frames;
}

int zsdr_scan_fold(const float *mean_db, const float *peak_db, const float *corr_db,
		   const uint16_t *segs, uint32_t nsegs, float *recent, float *maxh, float *avg,
		   float *floor_db, uint32_t len, float alpha, float rise, float *peak_max,
		   float *floor_mean)
{
	/* 10^(x/10) and 10 log10(y) through e. */
	const float to_ln = 0.230258509f, to_db = 4.342944819f;
	const int hold = alpha > 0.0f;
	float best = ZSDR_SCAN_EMPTY, sum = 0.0f;
	uint32_t count = 0;

	for (uint32_t segment = 0; segment < nsegs; segment++) {
		const uint32_t src_start = segs[3U * segment], dst_start = segs[3U * segment + 1U],
			       seg_len = segs[3U * segment + 2U];

		if (src_start + seg_len > N || dst_start + seg_len > len) {
			return -1;
		}
	}
	for (uint32_t segment = 0; segment < nsegs; segment++) {
		const uint32_t src_start = segs[3U * segment], dst_start = segs[3U * segment + 1U],
			       seg_len = segs[3U * segment + 2U];

		for (uint32_t i = 0; i < seg_len; i++) {
			const float correction = corr_db != NULL ? corr_db[src_start + i] : 0.0f;
			const float mean = mean_db[src_start + i] + correction;
			const float peak = (peak_db != NULL ? peak_db[src_start + i]
							    : mean_db[src_start + i]) +
					   correction;
			const uint32_t dst_index = dst_start + i;

			if (recent[dst_index] <= ZSDR_SCAN_EMPTY || mean > recent[dst_index]) {
				recent[dst_index] = mean;
			}
			sum += mean;
			count++;
			if (peak > best) {
				best = peak;
			}
			if (!hold) {
				continue;
			}
			if (maxh[dst_index] <= ZSDR_SCAN_EMPTY || peak > maxh[dst_index]) {
				maxh[dst_index] = peak;
			}
			if (avg[dst_index] <= ZSDR_SCAN_EMPTY || !(alpha < 1.0f)) {
				avg[dst_index] = mean;
			} else {
				avg[dst_index] =
					to_db * logf(alpha * expf(mean * to_ln) +
						     (1.0f - alpha) * expf(avg[dst_index] * to_ln));
			}
			if (floor_db[dst_index] <= ZSDR_SCAN_EMPTY ||
			    mean < floor_db[dst_index] + rise) {
				floor_db[dst_index] = mean;
			} else {
				floor_db[dst_index] += rise;
			}
		}
	}
	if (peak_max != NULL) {
		*peak_max = best;
	}
	if (floor_mean != NULL) {
		*floor_mean = count != 0U ? sum / (float)count : ZSDR_SCAN_EMPTY;
	}
	return 0;
}

void zsdr_scan_q8(const float *levels_db, uint8_t *q, uint32_t count)
{
	for (uint32_t k = 0; k < count; k++) {
		const float level = levels_db[k];

		if (level <= ZSDR_SCAN_EMPTY || level < -127.25f) {
			q[k] = 0;
		} else {
			const float scaled = 255.0f + 2.0f * level;
			const int32_t i = (int32_t)(scaled + 0.5f);

			q[k] = (uint8_t)(i > 255 ? 255 : (i < 1 ? 1 : i));
		}
	}
}
