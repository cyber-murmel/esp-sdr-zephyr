/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The generic analysis of a burst no decoder claimed (decode.h, doc/modem/burst-gating.md "Decoders"):
 * its centre, bandwidth, modulation class, symbol rate and bits, best effort. Plain C, no Zephyr:
 * tests/unit/pcap_generic runs it on native_sim.
 *
 * Measure and refine. The loud part, trimmed to where the envelope stands clear of the floor, is
 * measured from its averaged power spectrum (256 points, Hann, up to SPEC_SEGS segments over it):
 * the noise per bin is the corrected 25th percentile of the bins, the signal what lies above it,
 * its centre and width the band of its middle 90 %. While refine_decim() allows (the signal fills
 * less than a quarter of the rate), the stream is mixed to that centre and decimated (refine.c),
 * then measured again (or, when no further step can follow and the bins coarsen little, the
 * measurement carried over: the spectra are a short burst's main cost): the analysis runs at a
 * rate fitting the signal, without the noise beside it. The transforms are this file's (radix 4
 * where the size allows, the tables built by symmetry), cheaper than esp_sdr_fft()'s on the P4.
 *
 * Classify, from the envelope and the phase steps (dec_step(), about the measured centre):
 * - OOK: the smoothed power splits into two levels (Otsu), the lower one near the noise, with a
 *   gap inside the burst;
 * - FSK: the frequency's histogram has two to four peaks about the centre, or no carrier line
 *   comes and the frequency spreads; the transitions (its sign changes) give the symbol grid, and
 *   on it the histogram of the symbols' mean frequencies shows two or four tones with the eye
 *   open between them; MSK when two tones lie a quarter of the symbol rate either side (measured
 *   over the symbols' middles) and the frequency steps sharply at the boundaries (BLE's GFSK and
 *   GMSK, smooth, stay 2FSK);
 * - CW: one frequency, a steady envelope, the spectrum's power within two bins of its peak;
 * - BPSK and QPSK: one frequency, a line in the spectrum of the squared (fourth power) samples
 *   at twice (four times) the centre, the phase steps on a grid;
 * - WIDEBAND: a strong signal filling the band, its power spread as Gaussian noise's;
 * - UNKNOWN otherwise.
 * The symbol rate comes from the times of the transitions (frequency sign changes, envelope edges,
 * phase steps): the highest cluster of their intervals (the smallest, for clean OOK edges), the
 * period error from their phase drift across the burst, a least-squares grid through them, checked
 * against twice and half its period. The bits are sliced on that grid: FSK and MSK the mean
 * frequency over the middle SLICE_SPAN of a symbol against the centre (4FSK Gray coded: sign,
 * then inner), OOK the mean power against the levels' midpoint, BPSK the differential phase
 * (DBPSK), QPSK the differential quadrant (DQPSK, Gray coded). Estimates that disagree (too few
 * transitions or symbols, transitions off the grid, an eye that is not open) give UNKNOWN and no
 * bits (OOK keeps its class without a rate).
 */

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <esp_sdr/esp_sdr_dsp.h>

#include "dec_util.h"
#include "decode.h"
#include "refine.h"

/* Spectrum: points, the shortest transform, segments averaged at most. */
#define SPEC_N      256U
#define SPEC_MIN    32U
#define SPEC_SEGS   4U
/* A refined stream keeps at least this many samples. */
#define REFINE_KEEP 256U
/* In-band signal to noise ratio (power) below which nothing is refined or classified. */
#define SNR_MIN     2.0f
/* Window of the envelope that trims the loud part, samples. */
#define TRIM_WIN    16U
/* Transitions kept for the symbol rate; symbols kept for the tones and the bits (a record's
 * bits are fewer). */
#define TR_MAX      2048U
#define SYM_MAX     4096U
/* Lags (and the envelope's smoothing) at most, samples. */
#define LAG_MAX     64U
/* Histogram of the frequency: bins, binary angle units a bin is 2^FH_SHIFT. */
#define FH_N        64U
#define FH_SHIFT    10U
/* Histogram of the smoothed power: bins. */
#define EH_N        64U
/* Interval histogram: bins over four times the median interval. */
#define LH_N        128U
/* Transitions a grid needs at least. */
#define GRID_MIN    8U
/* Transitions a block of the grid's phase holds: coarse, fine. */
#define GRID_BLK1   4U
#define GRID_BLK2   16U
/* Peaks of the frequency histogram: at most, the share of the highest one a peak needs, the
 * valley (share of the lower peak) below which two peaks stay apart. */
#define PK_MAX      6U
#define PK_REL      0.15f
#define PK_VALLEY   0.75f
/* A peak lighter than this share of the average peak's weight is dropped. */
#define PK_LIGHT    0.4f
/* A symbol's slicing window: this share of the symbol about its centre. */
#define SLICE_SPAN  0.7f

struct gws {
	float re[SPEC_N], im[SPEC_N], acc[SPEC_N], tmp[SPEC_N];
	float twc[SPEC_N / 2U], tws[SPEC_N / 2U];
	float win[SPEC_N];
	/* Bit and base-4 digit reversal of the indices of SPEC_N points. */
	uint8_t rev[SPEC_N], rev4[SPEC_N];
	float wsum2;
	uint32_t win_n;
	uint32_t ntr;
	float tr[TR_MAX];
	/* The grid's blocks: mean time, phase, coherence. */
	float bt[TR_MAX / GRID_BLK1], bp[TR_MAX / GRID_BLK1], bc[TR_MAX / GRID_BLK1];
	/* The symbols' mean frequencies on the grid (sym_all()). */
	float sym[SYM_MAX];
};

struct meas {
	/* Hz against the stream's centre: the 90 % band's middle and width, the strongest bin. */
	float centre, bw, peak;
	/* Power a sample: the signal above the noise, the noise over the stream's band. */
	float sig, noise;
	/* Share of the signal's power within two bins of the strongest one. */
	float conc;
	/* Hz a bin. */
	float bin;
};

struct env {
	/* Mean power a sample, the squared coefficient of variation of the power, the largest
	 * power smoothed over the envelope's window (steps() fills these). */
	float mean, cv2, pmax;
	/* The smoothed power's two levels (Otsu), their separation (between-class variance over
	 * the total), the lower level's share of the samples. */
	float lo, hi, sep, wlo;
};

struct peak {
	/* Position (bins, 0 .. FH_N), weight. */
	float pos, wt;
};

struct grid {
	/* Samples a symbol, the first boundary (boundaries at tau + k t), share of transitions on
	 * the grid. */
	float t, tau, q;
};

struct ctx {
	struct gws *ws;
	const int16_t *iq;
	int16_t *step;
	/* The symbols' mean frequencies on the grid (sym_all()), room for sym_max. */
	float *sym;
	uint32_t sym_max;
	uint32_t n;
	float rate;
	struct meas m;
	/* Results: class, grid, deviation and centre (Hz against the stream's centre). */
	uint8_t mod;
	struct grid g;
	bool have_grid;
	float dev_hz, centre_hz;
	/* Bits: the record, the most it takes. */
	struct dec_generic_out *out;
	uint32_t cap;
};

static void *align8(void *pointer)
{
	return (void *)(((uintptr_t)pointer + 7U) & ~(uintptr_t)7U);
}

static size_t al8(size_t bytes)
{
	return (bytes + 7U) & ~(size_t)7U;
}

/* A sample's power (up to 2^31: unsigned). */
static inline uint32_t pw(const int16_t *iq_pairs, uint32_t k)
{
	int32_t i = iq_pairs[2U * k], q = iq_pairs[2U * k + 1U];

	return (uint32_t)(i * i) + (uint32_t)(q * q);
}

/*
 * A sample's power over 2^PW_SHIFT: the running sums of up to LAG_MAX of them stay within 32 bits
 * (whose conversion to float is an instruction; a 64-bit one is a library call on the P4).
 */
#define PW_SHIFT 6U
static inline uint32_t pws(const int16_t *iq_pairs, uint32_t k)
{
	return pw(iq_pairs, k) >> PW_SHIFT;
}

/* A sum of binary angles back to -32768 .. 32767. */
static inline int32_t wrap16(int32_t angle_sum)
{
	return ((angle_sum + 32768) & 0xFFFF) - 32768;
}

/* Floor, ceiling and nearest integer of a float well within int32, without a library call. */
static inline int32_t ifloor(float value)
{
	int32_t i = (int32_t)value;

	return (float)i > value ? i - 1 : i;
}

static inline int32_t iceil(float value)
{
	int32_t i = (int32_t)value;

	return (float)i < value ? i + 1 : i;
}

static inline int32_t iround(float value)
{
	return ifloor(value + 0.5f);
}

/*
 * cos and sin of tau u (u in turns) within 2e-4: polynomials about 0 after folding into a
 * quarter turn either side. Enough for the grid's circular means, cheaper than cosf(), sinf().
 */
static void sincos_turn(float turns, float *cos_out, float *sin_out)
{
	float angle, angle_squared, k = 1.0f;

	turns -= (float)iround(turns);
	if (turns > 0.25f) {
		turns = 0.5f - turns;
		k = -1.0f;
	} else if (turns < -0.25f) {
		turns = -0.5f - turns;
		k = -1.0f;
	}
	angle = ESP_SDR_TAU_F * turns;
	angle_squared = angle * angle;
	*sin_out =
		angle * (1.0f - angle_squared * (1.0f / 6.0f) *
					(1.0f - angle_squared * (1.0f / 20.0f) *
							(1.0f - angle_squared * (1.0f / 42.0f))));
	*cos_out =
		k *
		(1.0f -
		 angle_squared * 0.5f *
			 (1.0f - angle_squared * (1.0f / 12.0f) *
					 (1.0f - angle_squared * (1.0f / 30.0f) *
							 (1.0f - angle_squared * (1.0f / 56.0f)))));
}

static inline float sh(const float *acc, uint32_t length, uint32_t j)
{
	return acc[(j + length / 2U) & (length - 1U)];
}

/* The k-th smallest of values[0 .. count) (reorders values). */
static float kth(float *values, uint32_t count, uint32_t k)
{
	int32_t low = 0, high = (int32_t)count - 1, rank_signed = (int32_t)k;

	while (low < high) {
		float pivot = values[(low + high) / 2];
		int32_t i = low, j = high;

		while (i <= j) {
			while (values[i] < pivot) {
				i++;
			}
			while (values[j] > pivot) {
				j--;
			}
			if (i <= j) {
				float swap = values[i];

				values[i] = values[j];
				values[j] = swap;
				i++;
				j--;
			}
		}
		if (rank_signed <= j) {
			high = j;
		} else if (rank_signed >= i) {
			low = i;
		} else {
			break;
		}
	}
	return values[rank_signed];
}

/* ---- spectrum ---- */

/* cos(tau k / SPEC_N) for k = 0 .. SPEC_N / 4: a quarter wave (65 cosf() calls cost a short
 * burst's analysis some 10 % on the P4). */
static const float qwave[SPEC_N / 4U + 1U] = {
	1.0f, 0.999698819f, 0.998795456f, 0.997290457f, 0.995184727f, 0.992479535f, 0.98917651f,
	0.985277642f, 0.98078528f, 0.97570213f, 0.970031253f, 0.963776066f, 0.956940336f,
	0.949528181f, 0.941544065f, 0.932992799f, 0.923879533f, 0.914209756f, 0.903989293f,
	0.893224301f, 0.881921264f, 0.870086991f, 0.85772861f, 0.844853565f, 0.831469612f,
	0.817584813f, 0.803207531f, 0.788346428f, 0.773010453f, 0.757208847f, 0.740951125f,
	0.724247083f, 0.707106781f, 0.689540545f, 0.671558955f, 0.653172843f, 0.634393284f,
	0.615231591f, 0.595699304f, 0.575808191f, 0.555570233f, 0.53499762f, 0.514102744f,
	0.492898192f, 0.471396737f, 0.44961133f, 0.427555093f, 0.405241314f, 0.382683432f,
	0.359895037f, 0.336889853f, 0.31368174f, 0.290284677f, 0.266712757f, 0.24298018f,
	0.21910124f, 0.195090322f, 0.170961889f, 0.146730474f, 0.122410675f, 0.0980171403f,
	0.0735645636f, 0.0490676743f, 0.0245412285f, 0.0f
};
_Static_assert(SPEC_N == 256U, "qwave is the quarter wave of 256 points");

/* The transform's twiddles (esp_sdr_fft_twiddles()'s for SPEC_N) from the quarter wave, by
 * symmetry. */
static void twiddles(struct gws *work)
{
	const float *q = qwave;

	for (uint32_t k = 0; k < SPEC_N / 2U; k++) {
		work->twc[k] = k <= SPEC_N / 4U ? q[k] : -q[SPEC_N / 2U - k];
		work->tws[k] = -(k <= SPEC_N / 4U ? q[SPEC_N / 4U - k] : q[k - SPEC_N / 4U]);
	}
	/* The reversals by recurrence: k's from k / 2's (k / 4's) and its last bit (digit). */
	work->rev[0] = 0U;
	work->rev4[0] = 0U;
	for (uint32_t k = 1; k < SPEC_N; k++) {
		work->rev[k] = (uint8_t)((work->rev[k >> 1] >> 1) | ((k & 1U) * (SPEC_N / 2U)));
		work->rev4[k] = (uint8_t)((work->rev4[k >> 2] >> 2) | ((k & 3U) * (SPEC_N / 4U)));
	}
	work->win_n = 0U;
}

/* The twiddle W^m = exp(-j tau m / SPEC_N) for m below 3 SPEC_N / 4. */
static inline void tw(const struct gws *work, uint32_t index, float *out_re, float *out_im)
{
	if (index < SPEC_N / 2U) {
		*out_re = work->twc[index];
		*out_im = work->tws[index];
	} else {
		*out_re = -work->twc[index - SPEC_N / 2U];
		*out_im = -work->tws[index - SPEC_N / 2U];
	}
}

/*
 * fft() for l a power of four (16, 64, SPEC_N), radix 4, the inputs in base-4 digit-reversed
 * order: three complex multiplications for four points where radix 2 takes four, half the
 * passes; the first stage without multiplications.
 */
static void fft4(struct gws *work, uint32_t length)
{
	float *real = work->re, *imag = work->im;

	for (uint32_t len = 4U; len <= length; len <<= 2) {
		uint32_t q = len >> 2, step = SPEC_N / len;

		for (uint32_t k = 0; k < q; k++) {
			float w1r = 1.0f, w1i = 0.0f, w2r = 1.0f, w2i = 0.0f, w3r = 1.0f,
			      w3i = 0.0f;

			if (k > 0U) {
				tw(work, k * step, &w1r, &w1i);
				tw(work, 2U * k * step, &w2r, &w2i);
				tw(work, 3U * k * step, &w3r, &w3i);
			}
			for (uint32_t i = k; i < length; i += len) {
				float a0r = real[i], a0i = imag[i];
				float a1r = real[i + q] * w1r - imag[i + q] * w1i;
				float a1i = real[i + q] * w1i + imag[i + q] * w1r;
				float a2r = real[i + 2U * q] * w2r - imag[i + 2U * q] * w2i;
				float a2i = real[i + 2U * q] * w2i + imag[i + 2U * q] * w2r;
				float a3r = real[i + 3U * q] * w3r - imag[i + 3U * q] * w3i;
				float a3i = real[i + 3U * q] * w3i + imag[i + 3U * q] * w3r;
				float b0r = a0r + a2r, b0i = a0i + a2i, b1r = a0r - a2r,
				      b1i = a0i - a2i;
				float b2r = a1r + a3r, b2i = a1i + a3i, b3r = a1r - a3r,
				      b3i = a1i - a3i;

				real[i] = b0r + b2r;
				imag[i] = b0i + b2i;
				real[i + 2U * q] = b0r - b2r;
				imag[i + 2U * q] = b0i - b2i;
				/* b1 -+ j b3 */
				real[i + q] = b1r + b3i;
				imag[i + q] = b1i - b3r;
				real[i + 3U * q] = b1r - b3i;
				imag[i + 3U * q] = b1i + b3r;
			}
		}
	}
}

/*
 * The forward transform of ws->re, ws->im in place (esp_sdr_fft()'s, @p length points, a power of
 * two from 4 to SPEC_N), the inputs in bit-reversed order (spectrum() loads them so), the output in
 * natural order: radix 2, the first two stages without multiplications (twiddles 1 and -j), the
 * twiddles loaded once a stage and index.
 */
static void fft(struct gws *work, uint32_t length)
{
	float *real = work->re, *imag = work->im;

	for (uint32_t i = 0; i < length; i += 4U) {
		float a_re = real[i] + real[i + 1U], a_im = imag[i] + imag[i + 1U];
		float b_re = real[i] - real[i + 1U], b_im = imag[i] - imag[i + 1U];
		float c_re = real[i + 2U] + real[i + 3U], c_im = imag[i + 2U] + imag[i + 3U];
		float d_re = real[i + 2U] - real[i + 3U], d_im = imag[i + 2U] - imag[i + 3U];

		real[i] = a_re + c_re;
		imag[i] = a_im + c_im;
		real[i + 2U] = a_re - c_re;
		imag[i + 2U] = a_im - c_im;
		real[i + 1U] = b_re + d_im;
		imag[i + 1U] = b_im - d_re;
		real[i + 3U] = b_re - d_im;
		imag[i + 3U] = b_im + d_re;
	}
	for (uint32_t len = 8U; len <= length; len <<= 1) {
		uint32_t half = len >> 1, step = SPEC_N / len;

		for (uint32_t k = 0; k < half; k++) {
			float tw_re = work->twc[k * step], tw_im = work->tws[k * step];

			for (uint32_t lower = k; lower < length; lower += len) {
				uint32_t upper = lower + half;
				float prod_re = real[upper] * tw_re - imag[upper] * tw_im,
				      prod_im = real[upper] * tw_im + imag[upper] * tw_re;

				real[upper] = real[lower] - prod_re;
				imag[upper] = imag[lower] - prod_im;
				real[lower] += prod_re;
				imag[lower] += prod_im;
			}
		}
	}
}

/* A sample as the spectrum of @p kind takes it: itself, its square, or its fourth power over its
 * power. */
static inline __attribute__((always_inline)) void spectrum_kind(int kind, float *x_re, float *x_im)
{
	float power, swap;

	if (kind <= 0) {
		return;
	}
	power = *x_re * *x_re + *x_im * *x_im;
	swap = *x_re * *x_re - *x_im * *x_im;
	*x_im = 2.0f * *x_re * *x_im;
	*x_re = swap;
	if (kind > 1) {
		swap = power > 0.0f ? 1.0f / power : 0.0f;
		power = (*x_re * *x_re - *x_im * *x_im) * swap;
		*x_im = 2.0f * *x_re * *x_im * swap;
		*x_re = power;
	}
}

/*
 * The mean power spectrum of iq[0 .. n) in ws->acc, natural order, its bins summing to the mean
 * power a sample: up to @p maxsegs Hann windowed segments spread over the stream, as many as
 * cover it. @p kind 0: the samples; 1: their squares; 2: their fourth powers over their
 * power (the lines of BPSK and QPSK). Returns the points (0: too short), the segments in *segs.
 */
static uint32_t spectrum(struct gws *work, const int16_t *iq_pairs, uint32_t sample_count, int kind,
			 uint32_t maxsegs, uint32_t *segs)
{
	uint32_t length = SPEC_N, segments, shift = 0U, j;
	float norm;
	bool radix4;

	while (length > sample_count && length > SPEC_MIN) {
		length >>= 1;
	}
	if (length > sample_count) {
		return 0U;
	}
	if (work->win_n != length) {
		work->wsum2 = 0.0f;
		/* Hann, 0.5 - 0.5 cos(tau k / l), the cosine from the twiddles. */
		for (uint32_t k = 0; k < length; k++) {
			uint32_t index = k * (SPEC_N / length);

			work->win[k] = 0.5f - 0.5f * (index < SPEC_N / 2U
							      ? work->twc[index]
							      : -work->twc[index - SPEC_N / 2U]);
			work->wsum2 += work->win[k] * work->win[k];
		}
		work->win_n = length;
	}
	/* Segments enough to cover the whole stream (spread over it beyond SPEC_SEGS). */
	segments = (sample_count + length - 1U) / length;
	if (segments > maxsegs) {
		segments = maxsegs;
	}
	while ((SPEC_N >> shift) > length) {
		shift++;
	}
	/* Radix 4 for a power of four (SPEC_N is one: shift even). */
	radix4 = (shift & 1U) == 0U;
	memset(work->acc, 0, sizeof(work->acc[0]) * length);
	for (uint32_t segment = 0; segment < segments; segment++) {
		uint32_t start = segments > 1U ? (uint32_t)((uint64_t)(sample_count - length) *
							    segment / (segments - 1U))
					       : (sample_count - length) / 2U;
		const int16_t *segment_iq = iq_pairs + 2U * start;

		for (uint32_t k = 0; k < length; k++) {
			float x_re = segment_iq[2U * k], x_im = segment_iq[2U * k + 1U];

			spectrum_kind(kind, &x_re, &x_im);
			/* Into the order fft4() or fft() takes. */
			j = radix4 ? work->rev4[k] >> shift : work->rev[k] >> shift;
			work->re[j] = work->win[k] * x_re;
			work->im[j] = work->win[k] * x_im;
		}
		if (radix4) {
			fft4(work, length);
		} else {
			fft(work, length);
		}
		for (uint32_t k = 0; k < length; k++) {
			work->acc[k] += work->re[k] * work->re[k] + work->im[k] * work->im[k];
		}
	}
	norm = 1.0f / ((float)segments * (float)length * work->wsum2);
	for (uint32_t k = 0; k < length; k++) {
		work->acc[k] *= norm;
	}
	*segs = segments;
	return length;
}

/* The 25th percentile of the mean of @p segs unit exponentials (Wilson and Hilferty). */
static float q25(uint32_t segs)
{
	float term = 1.0f / (9.0f * (float)segs);
	float root = 1.0f - term - 0.6745f * sqrtf(term);

	return root * root * root;
}

/* Parabolic interpolation of a peak at the middle of three values: the offset, -0.5 .. 0.5. */
static float parabola(float left, float mid, float right)
{
	float curvature = left - 2.0f * mid + right;

	return curvature < 0.0f ? 0.5f * (left - right) / curvature : 0.0f;
}

/*
 * Centre, bandwidth, signal and noise of a stream at @p rate from its spectrum. The noise per
 * bin: the corrected 25th percentile of the central three quarters of the band (a refined
 * stream's half-band stages lower it towards the band's edges), or the share of @p floor (power
 * a sample, 0 unknown) when it comes out above twice that (a signal filling the band). The
 * signal: what stands above it, of a refined stream in the central three quarters only; its
 * centre and width the band of its middle 90 %. False when the stream is too short.
 */
static bool measure(struct gws *work, const int16_t *iq_pairs, uint32_t sample_count, float rate,
		    float floor, bool refined, struct meas *meas_out)
{
	uint32_t segs, length = spectrum(work, iq_pairs, sample_count, 0, SPEC_SEGS, &segs),
		       core_start, core_end, band_start, band_end, cnt = 0U, peak_bin = 0U;
	float noise_bin, tot = 0.0f, cum = 0.0f, pct05 = -1.0f, pct95 = -1.0f, best = -1.0f,
			 core_sum = 0.0f;

	memset(meas_out, 0, sizeof(*meas_out));
	if (length == 0U) {
		return false;
	}
	meas_out->bin = rate / (float)length;
	core_start = length / 8U;
	core_end = length - length / 8U;
	for (uint32_t j = core_start; j < core_end; j++) {
		work->tmp[cnt++] = sh(work->acc, length, j);
	}
	noise_bin = kth(work->tmp, cnt, cnt / 4U) / q25(segs);
	if (floor > 0.0f && noise_bin > 2.0f * floor / (float)length) {
		noise_bin = floor / (float)length;
	}
	meas_out->noise = noise_bin * (float)length;
	band_start = refined ? core_start : 0U;
	band_end = refined ? core_end : length;
	for (uint32_t j = band_start; j < band_end; j++) {
		tot += sh(work->acc, length, j) - noise_bin;
	}
	if (!(tot > 0.0f)) {
		return true;
	}
	meas_out->sig = tot;
	for (uint32_t j = band_start; j < band_end; j++) {
		float excess = sh(work->acc, length, j) - noise_bin;

		if (pct05 < 0.0f && cum + excess >= 0.05f * tot) {
			pct05 = (float)j - 0.5f + (0.05f * tot - cum) / excess;
		}
		if (pct95 < 0.0f && cum + excess >= 0.95f * tot) {
			pct95 = (float)j - 0.5f + (0.95f * tot - cum) / excess;
		}
		cum += excess;
		if (excess > best) {
			best = excess;
			peak_bin = j;
		}
	}
	if (pct05 < 0.0f || pct95 < pct05) {
		return true;
	}
	meas_out->centre = (0.5f * (pct05 + pct95) - (float)(length / 2U)) * meas_out->bin;
	meas_out->bw = (pct95 - pct05) * meas_out->bin;
	for (uint32_t j = peak_bin >= band_start + 2U ? peak_bin - 2U : band_start;
	     j <= peak_bin + 2U && j < band_end; j++) {
		core_sum += sh(work->acc, length, j) - noise_bin;
	}
	meas_out->conc = core_sum / tot;
	meas_out->peak = (float)peak_bin - (float)(length / 2U);
	if (peak_bin > 0U && peak_bin + 1U < length) {
		meas_out->peak += parabola(sh(work->acc, length, peak_bin - 1U),
					   sh(work->acc, length, peak_bin),
					   sh(work->acc, length, peak_bin + 1U));
	}
	meas_out->peak *= meas_out->bin;
	return true;
}

/* The strongest line of the last spectrum (frequency, Hz) and its share of the power. */
static float line(const struct gws *work, uint32_t length, float rate, float *freq)
{
	uint32_t peak_bin = 0U;
	float tot = 0.0f, best = -1.0f, offset;

	for (uint32_t j = 0; j < length; j++) {
		float power = sh(work->acc, length, j);

		tot += power;
		if (power > best) {
			best = power;
			peak_bin = j;
		}
	}
	if (!(tot > 0.0f) || peak_bin == 0U || peak_bin + 1U >= length) {
		*freq = 0.0f;
		return 0.0f;
	}
	offset = parabola(sh(work->acc, length, peak_bin - 1U), best,
			  sh(work->acc, length, peak_bin + 1U));
	*freq = ((float)peak_bin + offset - (float)(length / 2U)) * rate / (float)length;
	return (sh(work->acc, length, peak_bin - 1U) + best +
		sh(work->acc, length, peak_bin + 1U)) /
	       tot;
}

/* ---- the loud part ---- */

/*
 * The loud part [*start_io, *end_io) shrunk to where the envelope (a TRIM_WIN window) stands a
 * quarter of the way from the floor to the part's mean power (the edge a quarter window in), when
 * the part is clearly above the floor.
 */
static void trim(const int16_t *iq_pairs, float floor, uint32_t *start_io, uint32_t *end_io)
{
	uint32_t start = *start_io, end = *end_io, new_start = start, new_end = end, run;
	bool found_start = false, found_end = false;
	uint64_t sum = 0U;
	float mean = 0.0f, thr;

	if (!(floor > 0.0f) || end - start < 4U * TRIM_WIN) {
		return;
	}
	for (uint32_t k = start; k < end; k++) {
		sum += pw(iq_pairs, k);
	}
	mean = (float)sum / (float)(end - start);
	if (mean < 2.0f * floor) {
		return;
	}
	/* On the window's sum of the powers over 2^PW_SHIFT. */
	thr = (floor + 0.25f * (mean - floor)) * (float)TRIM_WIN / (float)(1U << PW_SHIFT);
	run = 0U;
	for (uint32_t k = start; k < end; k++) {
		run += pws(iq_pairs, k);
		if (k >= start + TRIM_WIN) {
			run -= pws(iq_pairs, k - TRIM_WIN);
		}
		if (k + 1U >= start + TRIM_WIN && (float)run >= thr) {
			/* A quarter of the window holds the signal: a sharp edge lies there. */
			new_start = k + 1U - TRIM_WIN / 4U;
			found_start = true;
			break;
		}
	}
	run = 0U;
	for (uint32_t k = end; k-- > start;) {
		run += pws(iq_pairs, k);
		if (k + TRIM_WIN < end) {
			run -= pws(iq_pairs, k + TRIM_WIN);
		}
		if (k + TRIM_WIN <= end && (float)run >= thr) {
			new_end = k + TRIM_WIN / 4U;
			found_end = true;
			break;
		}
	}
	if (found_start && found_end && new_end >= new_start + 2U * TRIM_WIN) {
		*start_io = new_start;
		*end_io = new_end;
	}
}

/* ---- features of the final stream ---- */

/*
 * The phase steps less @p centre (binary angles a sample: the frequency about the centre) and,
 * in the same pass, the power's statistics for envelope(): its mean, its squared coefficient of
 * variation, its largest mean over @p win_len consecutive samples.
 */
static void steps(const int16_t *iq_pairs, uint32_t sample_count, int32_t centre, uint32_t win_len,
		  int16_t *step_out, struct env *env_out)
{
	float sum_power = 0.0f, sum_square = 0.0f;
	uint32_t run = 0U, rmax = 0U;

	memset(env_out, 0, sizeof(*env_out));
	for (uint32_t k = 0; k < sample_count; k++) {
		uint32_t power_int = pw(iq_pairs, k);
		float power_f = (float)power_int;

		sum_power += power_f;
		sum_square += power_f * power_f;
		run += power_int >> PW_SHIFT;
		if (k >= win_len) {
			run -= pws(iq_pairs, k - win_len);
		}
		if (k + 1U >= win_len && run > rmax) {
			rmax = run;
		}
		step_out[k] =
			k == 0U ? 0
				: (int16_t)wrap16(dec_step(iq_pairs[2U * k - 2U],
							   iq_pairs[2U * k - 1U], iq_pairs[2U * k],
							   iq_pairs[2U * k + 1U]) -
						  centre);
	}
	if (sample_count > 0U) {
		env_out->mean = sum_power / (float)sample_count;
		env_out->cv2 = env_out->mean > 0.0f
				       ? sum_square / (float)sample_count /
							 (env_out->mean * env_out->mean) -
						 1.0f
				       : 0.0f;
	}
	env_out->pmax = (float)rmax * (float)(1U << PW_SHIFT);
}

/* The median of histogram bins [first_bin, end_bin), in bins (interpolated within the bin). */
static float hmedian(const float *hist, uint32_t first_bin, uint32_t end_bin)
{
	float tot = 0.0f, cum = 0.0f;

	for (uint32_t i = first_bin; i < end_bin; i++) {
		tot += hist[i];
	}
	for (uint32_t i = first_bin; i < end_bin; i++) {
		if (hist[i] > 0.0f && cum + hist[i] >= 0.5f * tot) {
			return (float)i + (0.5f * tot - cum) / hist[i];
		}
		cum += hist[i];
	}
	return (float)first_bin;
}

/*
 * The two-level split (Otsu) of the power smoothed over @p win_len samples: the histogram over
 * [0, env_io->pmax) that steps() measured.
 */
static void envelope(const int16_t *iq_pairs, uint32_t sample_count, uint32_t win_len,
		     struct env *env_io)
{
	float hist[EH_N], pmax = env_io->pmax, scale, mean_total = 0.0f, var_total = 0.0f,
			  best = 0.0f;
	float count_low = 0.0f, mass_low = 0.0f, cnt = 0.0f;
	uint32_t split = 1U, run = 0U;

	env_io->lo = 0.0f;
	env_io->hi = 0.0f;
	env_io->sep = 0.0f;
	env_io->wlo = 0.0f;
	if (sample_count == 0U || !(pmax > 0.0f)) {
		return;
	}
	scale = (float)EH_N / (pmax * 1.0001f);
	memset(hist, 0, sizeof(hist));
	run = 0U;
	scale *= (float)(1U << PW_SHIFT);
	for (uint32_t k = 0; k < sample_count; k++) {
		run += pws(iq_pairs, k);
		if (k >= win_len) {
			run -= pws(iq_pairs, k - win_len);
		}
		if (k + 1U >= win_len) {
			hist[(uint32_t)((float)run * scale)] += 1.0f;
			cnt += 1.0f;
		}
	}
	scale /= (float)(1U << PW_SHIFT);
	for (uint32_t i = 0; i < EH_N; i++) {
		mean_total += hist[i] * ((float)i + 0.5f);
	}
	mean_total /= cnt;
	for (uint32_t i = 0; i < EH_N; i++) {
		float dev = (float)i + 0.5f - mean_total;

		var_total += hist[i] * dev * dev;
	}
	var_total /= cnt;
	for (uint32_t cand = 1; cand < EH_N; cand++) {
		float weight_low, weight_high, mu0, mu1, between_var;

		count_low += hist[cand - 1U];
		mass_low += hist[cand - 1U] * ((float)cand - 0.5f);
		weight_low = count_low / cnt;
		weight_high = 1.0f - weight_low;
		if (count_low <= 0.0f || weight_high <= 0.0f) {
			continue;
		}
		mu0 = mass_low / count_low;
		mu1 = (mean_total * cnt - mass_low) / (cnt - count_low);
		between_var = weight_low * weight_high * (mu1 - mu0) * (mu1 - mu0);
		if (between_var > best) {
			best = between_var;
			split = cand;
			env_io->wlo = weight_low;
		}
	}
	env_io->sep = var_total > 0.0f ? best / var_total : 0.0f;
	/* The levels: each class's median (the samples smoothed across an edge are few). */
	env_io->lo = hmedian(hist, 0U, split) / (scale * (float)win_len);
	env_io->hi = hmedian(hist, split, EH_N) / (scale * (float)win_len);
}

/* Histogram of the phase steps over a lag of @p lag samples, weighted by the samples' power. */
static void fhist(const int16_t *iq_pairs, const int16_t *phase_steps, uint32_t sample_count,
		  uint32_t lag, float *hist_out)
{
	int32_t run = 0;

	memset(hist_out, 0, sizeof(hist_out[0]) * FH_N);
	for (uint32_t k = 1; k < sample_count; k++) {
		run += phase_steps[k];
		if (k > lag) {
			run -= phase_steps[k - lag];
		}
		if (k >= lag) {
			uint32_t bin = (uint32_t)(wrap16(run) + 32768) >> FH_SHIFT;

			hist_out[bin] +=
				0.5f * ((float)pw(iq_pairs, k) + (float)pw(iq_pairs, k - lag));
		}
	}
}

/* @p hist smoothed by @p passes of a (1 2 1) kernel into @p smooth: its largest value. */
static float peaks_smooth(const float *hist, unsigned int passes, float *smooth)
{
	float prev_smooth[FH_N], gmax = 0.0f;

	memcpy(smooth, hist, sizeof(prev_smooth));
	for (unsigned int pass = 0; pass < passes; pass++) {
		memcpy(prev_smooth, smooth, sizeof(prev_smooth));
		for (unsigned int i = 0; i < FH_N; i++) {
			float left = prev_smooth[i > 0U ? i - 1U : i];
			float right = prev_smooth[i + 1U < FH_N ? i + 1U : i];

			smooth[i] = 0.25f * left + 0.5f * prev_smooth[i] + 0.25f * right;
		}
	}
	for (unsigned int i = 0; i < FH_N; i++) {
		gmax = smooth[i] > gmax ? smooth[i] : gmax;
	}
	return gmax;
}

/*
 * Merges the first pair of neighbouring maxima @p idx[0 .. *peak_count) without a valley between
 * them into the higher one. True when it merged one.
 */
static bool peaks_merge_one(const float *smooth, unsigned int *idx, unsigned int *peak_count)
{
	for (unsigned int k = 0; k + 1U < *peak_count; k++) {
		unsigned int first = idx[k], second = idx[k + 1U];
		float valley = smooth[first];
		float lower = smooth[first] < smooth[second] ? smooth[first] : smooth[second];
		unsigned int drop;

		for (unsigned int i = first; i <= second; i++) {
			valley = smooth[i] < valley ? smooth[i] : valley;
		}
		if (valley <= PK_VALLEY * lower) {
			continue;
		}
		drop = smooth[first] < smooth[second] ? k : k + 1U;
		for (unsigned int i = drop; i + 1U < *peak_count; i++) {
			idx[i] = idx[i + 1U];
		}
		(*peak_count)--;
		return true;
	}
	return false;
}

/* The weight of the peak @p k of @p idx: @p hist from the valley below it to the valley above. */
static float peak_weight(const float *hist, const float *smooth, const unsigned int *idx,
			 unsigned int k, unsigned int peak_count)
{
	unsigned int low_bin = k > 0U ? idx[k - 1U] : 0U;
	unsigned int high_bin = k + 1U < peak_count ? idx[k + 1U] : FH_N - 1U;
	float weight = 0.0f;

	for (unsigned int j = low_bin; j < idx[k]; j++) {
		if (smooth[j] < smooth[low_bin]) {
			low_bin = j;
		}
	}
	for (unsigned int j = idx[k]; j <= high_bin; j++) {
		if (smooth[j] < smooth[high_bin]) {
			high_bin = j;
		}
	}
	for (unsigned int j = low_bin; j <= high_bin; j++) {
		weight += hist[j];
	}
	return weight;
}

/*
 * Peaks of a histogram of FH_N bins, in order: local maxima of the histogram smoothed by
 * @p passes of a (1 2 1) kernel, merged without a valley between them, the light ones dropped.
 * Returns their count (up to PK_MAX).
 */
static unsigned int fpeaks(const float *hist, unsigned int passes, struct peak *peaks_out)
{
	float smooth[FH_N], gmax, wsum = 0.0f;
	unsigned int idx[FH_N], peak_count = 0U, out = 0U;

	gmax = peaks_smooth(hist, passes, smooth);
	if (!(gmax > 0.0f)) {
		return 0U;
	}
	for (unsigned int i = 1; i + 1U < FH_N; i++) {
		if (smooth[i] > smooth[i - 1U] && smooth[i] >= smooth[i + 1U] &&
		    smooth[i] >= PK_REL * gmax) {
			idx[peak_count++] = i;
		}
	}
	/* Neighbours without a valley between them are one peak, the higher one. */
	while (peak_count > 1U && peaks_merge_one(smooth, idx, &peak_count)) {
	}
	for (unsigned int k = 0; k < peak_count && out < PK_MAX; k++) {
		unsigned int i = idx[k];

		peaks_out[out].pos = (float)i + 0.5f +
				     parabola(smooth[i - 1U], smooth[i], smooth[i + 1U]);
		peaks_out[out].wt = peak_weight(hist, smooth, idx, k, peak_count);
		out++;
	}
	/* Peaks far lighter than the average one are noise or transitions: dropped. */
	peak_count = out;
	out = 0U;
	for (unsigned int k = 0; k < peak_count; k++) {
		wsum += peaks_out[k].wt;
	}
	for (unsigned int k = 0; k < peak_count; k++) {
		if (peaks_out[k].wt >= PK_LIGHT * wsum / (float)peak_count) {
			peaks_out[out++] = peaks_out[k];
		}
	}
	return out;
}

/* ---- transitions and the symbol grid ---- */

static void tr_add(struct gws *work, float time)
{
	if (work->ntr < TR_MAX) {
		work->tr[work->ntr++] = time;
	}
}

/* Pairs of transitions closer than @p dmin (noise crossing back and forth) are dropped. */
static void tr_clean(struct gws *work, float dmin)
{
	uint32_t kept = 0U;

	for (uint32_t i = 0; i < work->ntr; i++) {
		if (kept > 0U && work->tr[i] - work->tr[kept - 1U] < dmin) {
			kept--;
			continue;
		}
		work->tr[kept++] = work->tr[i];
	}
	work->ntr = kept;
}

/*
 * Transitions of a value v[k] about 0 with hysteresis: a crossing counts once the value has
 * passed @p hyst on the other side; its time is the interpolated zero crossing less @p delay.
 */
struct xing {
	int state;
	bool have;
	float prev, tz, delay, hyst;
};

static inline void xing_put(struct gws *work, struct xing *xing, uint32_t k, float value)
{
	if (xing->have && (value >= 0.0f) != (xing->prev >= 0.0f)) {
		xing->tz = (float)k - 1.0f + xing->prev / (xing->prev - value);
	}
	if (xing->state >= 0 && value < -xing->hyst) {
		if (xing->state > 0) {
			tr_add(work, xing->tz - xing->delay);
		}
		xing->state = -1;
	} else if (xing->state <= 0 && value > xing->hyst) {
		if (xing->state < 0) {
			tr_add(work, xing->tz - xing->delay);
		}
		xing->state = 1;
	}
	xing->prev = value;
	xing->have = true;
}

/*
 * Sign changes of the frequency against @p centre: the phase steps over a lag of @p lag (binary
 * angles over lag, as @p centre and @p hyst) summed over w lags, a triangular window of 2 w - 1
 * steps whose noise is that of w lags' (the phase's at both ends, averaged over w samples).
 */
static void tr_freq(struct gws *work, const int16_t *phase_steps, uint32_t sample_count,
		    uint32_t lag, float centre, float hyst)
{
	struct xing xing = {.delay = (float)lag - 0.5f, .hyst = hyst * (float)lag};
	int32_t run = 0, run2 = 0, ring[LAG_MAX];
	uint32_t lags = 0U, ring_index = 0U;

	work->ntr = 0U;
	for (uint32_t k = 1; k < sample_count; k++) {
		run += phase_steps[k];
		if (k > lag) {
			run -= phase_steps[k - lag];
		}
		if (k >= lag) {
			int32_t lag_sum = wrap16(run);

			run2 += lag_sum - (lags >= lag ? ring[ring_index] : 0);
			ring[ring_index] = lag_sum;
			ring_index = ring_index + 1U == lag ? 0U : ring_index + 1U;
			if (++lags >= lag) {
				xing_put(work, &xing, k, (float)run2 - centre * (float)lag);
			}
		}
	}
	tr_clean(work, 0.75f * (float)lag);
}

/* Crossings of the power smoothed over @p win_len samples through @p mid. */
static void tr_env(struct gws *work, const int16_t *iq_pairs, uint32_t sample_count,
		   uint32_t win_len, float mid, float hyst)
{
	struct xing xing = {.delay = 0.5f * (float)(win_len - 1U), .hyst = hyst};
	const float scale = (float)(1U << PW_SHIFT) / (float)win_len;
	uint32_t run = 0U;

	work->ntr = 0U;
	for (uint32_t k = 0; k < sample_count; k++) {
		run += pws(iq_pairs, k);
		if (k >= win_len) {
			run -= pws(iq_pairs, k - win_len);
		}
		if (k + 1U >= win_len) {
			xing_put(work, &xing, k, (float)run * scale - mid);
		}
	}
	tr_clean(work, (float)win_len);
}

/*
 * Phase steps: runs of samples whose phase step over a lag of @p lag, less the drift (binary angle
 * a sample), in magnitude and summed over w lags (a triangular window, as tr_freq()) exceeds
 * @p thr lag; a run's time is its middle less lag - 1/2.
 */
static void tr_phase(struct gws *work, const int16_t *phase_steps, uint32_t sample_count,
		     uint32_t lag, float drift, int32_t thr)
{
	int32_t run = 0, run2 = 0, ring[LAG_MAX], drift_steps = (int32_t)lrintf(drift * (float)lag);
	uint32_t first = 0U, lags = 0U, ring_index = 0U;
	bool inside = false;

	work->ntr = 0U;
	for (uint32_t k = 1; k < sample_count; k++) {
		bool active = false;

		run += phase_steps[k];
		if (k > lag) {
			run -= phase_steps[k - lag];
		}
		if (k >= lag) {
			int32_t lag_sum = wrap16(run - drift_steps);

			/* Magnitudes: a step of pi wraps to either sign. */
			lag_sum = lag_sum < 0 ? -lag_sum : lag_sum;
			run2 += lag_sum - (lags >= lag ? ring[ring_index] : 0);
			ring[ring_index] = lag_sum;
			ring_index = ring_index + 1U == lag ? 0U : ring_index + 1U;
			active = ++lags >= lag && run2 > thr * (int32_t)lag;
		}
		if (active && !inside) {
			first = k;
		} else if (!active && inside) {
			tr_add(work, 0.5f * (float)(first + k - 1U) - (float)lag + 0.5f);
		}
		inside = active;
	}
	tr_clean(work, (float)lag);
}

/* Transitions within a quarter period of the grid a + k t. */
static uint32_t grid_on(const struct gws *work, float period, float origin)
{
	uint32_t on_grid = 0U;

	for (uint32_t i = 0; i < work->ntr; i++) {
		float k = (float)iround((work->tr[i] - origin) / period);

		if (fabsf(work->tr[i] - origin - k * period) < 0.25f * period) {
			on_grid++;
		}
	}
	return on_grid;
}

/*
 * Period and phase against a period @p period: the transitions' phases 2 pi t_i / t drift by
 * 2 pi eps a symbol when the period is t (1 + eps). Their circular means over blocks of @p blk
 * transitions (noise and stray transitions averaged), unwrapped from block to block (a drift
 * below pi a block), and a line through them in time (weights the blocks' coherence) give the
 * corrected period *period_out and the first boundary *origin_out (boundaries at
 * *origin_out + k *period_out).
 */
static bool grid_phase(struct gws *work, float period, uint32_t blk, float *period_out,
		       float *origin_out)
{
	float weight_sum = 0.0f, time_sum = 0.0f, phase_sum = 0.0f, stt = 0.0f, stp = 0.0f,
	      prev = 0.0f, unw = 0.0f;
	float *block_time = work->bt, *block_phase = work->bp, *block_weight = work->bc, slope;
	uint32_t ntr = work->ntr, block_count = 0U;

	for (uint32_t block_first = 0; block_first < ntr && block_count < TR_MAX / GRID_BLK1;
	     block_first += blk) {
		uint32_t block_end = block_first + blk <= ntr ? block_first + blk : ntr;
		float cos_sum = 0.0f, sin_sum = 0.0f, time_total = 0.0f;

		if (block_end - block_first < (blk + 1U) / 2U && block_count > 0U) {
			break;
		}
		for (uint32_t i = block_first; i < block_end; i++) {
			float cos_i, sin_i;

			sincos_turn((work->tr[i] - work->tr[0]) / period, &cos_i, &sin_i);
			cos_sum += cos_i;
			sin_sum += sin_i;
			time_total += work->tr[i] - work->tr[0];
		}
		block_time[block_count] = time_total / (float)(block_end - block_first);
		block_phase[block_count] = atan2f(sin_sum, cos_sum);
		block_weight[block_count] = sqrtf(cos_sum * cos_sum + sin_sum * sin_sum) /
					    (float)(block_end - block_first);
		block_count++;
	}
	for (uint32_t block = 0; block < block_count; block++) {
		float delta = block_phase[block] - prev;

		delta -= ESP_SDR_TAU_F * (float)iround(delta / ESP_SDR_TAU_F);
		unw = block == 0U ? block_phase[0] : unw + delta;
		prev = block_phase[block];
		block_phase[block] = unw;
		weight_sum += block_weight[block];
		time_sum += block_weight[block] * block_time[block];
		phase_sum += block_weight[block] * unw;
	}
	if (!(weight_sum > 0.0f)) {
		return false;
	}
	time_sum /= weight_sum;
	phase_sum /= weight_sum;
	for (uint32_t block = 0; block < block_count; block++) {
		stt += block_weight[block] * (block_time[block] - time_sum) *
		       (block_time[block] - time_sum);
		stp += block_weight[block] * (block_time[block] - time_sum) *
		       (block_phase[block] - phase_sum);
	}
	slope = stt > 0.0f ? stp / stt : 0.0f;
	*period_out = period * (1.0f + slope * period / ESP_SDR_TAU_F);
	*origin_out = work->tr[0] + (phase_sum - slope * time_sum) / ESP_SDR_TAU_F * period;
	return *period_out > 0.0f;
}

/*
 * A first period in *period_out: the highest cluster of the intervals between consecutive
 * transitions (at least @p tmin samples) in a histogram over four times their median. False
 * without five such intervals.
 */
static bool grid_cluster(struct gws *work, float tmin, float *period_out)
{
	float interval_hist[LH_N], med, bin, best = 0.0f;
	uint32_t ntr = work->ntr, cnt = 0U;
	unsigned int peak_bin = 0U;

	for (uint32_t i = 1; i < ntr && cnt < SPEC_N; i++) {
		float interval = work->tr[i] - work->tr[i - 1U];

		if (interval >= tmin) {
			work->tmp[cnt++] = interval;
		}
	}
	if (cnt < 5U) {
		return false;
	}
	med = kth(work->tmp, cnt, cnt / 2U);
	bin = 4.0f * med / (float)LH_N;
	memset(interval_hist, 0, sizeof(interval_hist));
	for (uint32_t i = 1; i < ntr; i++) {
		float interval = work->tr[i] - work->tr[i - 1U];

		if (interval >= tmin && interval < 4.0f * med) {
			interval_hist[(uint32_t)(interval / bin)] += 1.0f;
		}
	}
	/* Smoothed over five bins (1 2 3 2 1): the highest cluster. */
	for (unsigned int i = 0; i < LH_N; i++) {
		float smoothed = 3.0f * interval_hist[i];

		smoothed += i >= 1U ? 2.0f * interval_hist[i - 1U] : 0.0f;
		smoothed += i >= 2U ? interval_hist[i - 2U] : 0.0f;
		smoothed += i + 1U < LH_N ? 2.0f * interval_hist[i + 1U] : 0.0f;
		smoothed += i + 2U < LH_N ? interval_hist[i + 2U] : 0.0f;
		if (smoothed > best) {
			best = smoothed;
			peak_bin = i;
		}
	}
	*period_out = ((float)peak_bin + 0.5f) * bin;
	return true;
}

/*
 * The period @p period refined into *period0_out: the mean of the intervals within 15 % of it,
 * its half when intervals of half that length are many too (any one of them for @p clean
 * transitions); then the intervals of one to four periods. False without enough of them.
 */
static bool grid_refine(const struct gws *work, float period, float tmin, bool clean,
			float *period0_out)
{
	uint32_t ntr = work->ntr;
	float period0 = 0.0f, num, den;

	for (int pass = 0; pass < 2; pass++) {
		/* The cluster's mean interval, within 15 % of period; half of it if that one is
		 * full. */
		float half_count = 0.0f;

		num = 0.0f;
		den = 0.0f;
		for (uint32_t i = 1; i < ntr; i++) {
			float interval = work->tr[i] - work->tr[i - 1U];

			if (interval > 0.85f * period && interval < 1.15f * period) {
				num += interval;
				den += 1.0f;
			} else if (interval > 0.425f * period && interval < 0.575f * period &&
				   interval >= tmin) {
				half_count += 1.0f;
			}
		}
		if (den < 2.0f) {
			return false;
		}
		period0 = num / den;
		if (half_count < (clean ? 1.0f : fmaxf(3.0f, 0.3f * den))) {
			break;
		}
		period = 0.5f * period0;
	}
	/* Intervals of one to four periods. */
	for (int pass = 0; pass < 2; pass++) {
		num = 0.0f;
		den = 0.0f;
		for (uint32_t i = 1; i < ntr; i++) {
			float interval = work->tr[i] - work->tr[i - 1U];
			float multiple = (float)iround(interval / period0);

			if (multiple >= 1.0f && multiple <= 4.0f &&
			    fabsf(interval / period0 - multiple) < 0.3f) {
				num += interval;
				den += multiple;
			}
		}
		if (den < 3.0f) {
			return false;
		}
		period0 = num / den;
	}
	*period0_out = period0;
	return true;
}

/*
 * Least squares through all the transitions on the grid (*period, *origin), the others left
 * out, twice. False when too few lie on it or the period falls below half of @p tmin.
 */
static bool grid_squares(const struct gws *work, float tmin, float *period, float *origin)
{
	uint32_t ntr = work->ntr;

	for (int pass = 0; pass < 2; pass++) {
		float mean_index = 0.0f, mean_time = 0.0f, sxx = 0.0f, sxy = 0.0f, kept = 0.0f;

		for (uint32_t i = 0; i < ntr; i++) {
			float k = (float)iround((work->tr[i] - *origin) / *period);

			if (fabsf(work->tr[i] - *origin - k * *period) < 0.3f * *period) {
				mean_index += k;
				mean_time += work->tr[i];
				kept += 1.0f;
			}
		}
		if (kept < 3.0f) {
			return false;
		}
		mean_index /= kept;
		mean_time /= kept;
		for (uint32_t i = 0; i < ntr; i++) {
			float k = (float)iround((work->tr[i] - *origin) / *period);

			if (fabsf(work->tr[i] - *origin - k * *period) < 0.3f * *period) {
				sxx += (k - mean_index) * (k - mean_index);
				sxy += (k - mean_index) * (work->tr[i] - mean_time);
			}
		}
		if (!(sxx > 0.0f)) {
			return false;
		}
		*period = sxy / sxx;
		*origin = mean_time - *period * mean_index;
		if (!(*period >= 0.5f * tmin)) {
			return false;
		}
	}
	return true;
}

/*
 * The largest period the transitions keep: twice *period when nine in ten of them fall on
 * every other symbol (the origin moves to the odd ones when they are the many).
 */
static void grid_double(const struct gws *work, float *period, float *origin)
{
	uint32_t even_count = 0U, odd_count = 0U;

	for (uint32_t i = 0; i < work->ntr; i++) {
		int32_t k = iround((work->tr[i] - *origin) / *period);

		if (fabsf(work->tr[i] - *origin - (float)k * *period) < 0.25f * *period) {
			if (k % 2 != 0) {
				odd_count++;
			} else {
				even_count++;
			}
		}
	}
	if (even_count + odd_count >= 12U &&
	    (10U * even_count >= 9U * (even_count + odd_count) ||
	     10U * odd_count >= 9U * (even_count + odd_count))) {
		*origin += odd_count > even_count ? *period : 0.0f;
		*period *= 2.0f;
	}
}

/*
 * The symbol grid through the transitions. A first period: the highest cluster of the intervals
 * between consecutive transitions (at least @p tmin samples) in a histogram over four times
 * their median, or half of it when intervals of half that length are many too (any one of them
 * for @p clean transitions: the smallest cluster); the intervals of one to four periods refine
 * it. The transitions' phase against that period, averaged over blocks and unwrapped from block
 * to block, drifts with the period's error: a line through it corrects period and phase over the
 * whole burst (the line of the transition signal at the symbol rate, located). A least-squares
 * fit through the transitions on that grid, and the check that the period is neither twice nor
 * half the one they keep, end it; the share of transitions on the grid is its quality. False
 * without GRID_MIN transitions.
 */
static bool grid_fit(struct gws *work, float tmin, bool clean, struct grid *grid_out)
{
	float period0, period, origin;
	uint32_t ntr = work->ntr, on_grid;

	memset(grid_out, 0, sizeof(*grid_out));
	if (ntr < GRID_MIN) {
		return false;
	}
	if (tmin < 1.0f) {
		tmin = 1.0f;
	}
	if (!grid_cluster(work, tmin, &period) ||
	    !grid_refine(work, period, tmin, clean, &period0)) {
		return false;
	}
	/* The phase's drift: coarse over short blocks (an error of a few percent), then fine. */
	if (!grid_phase(work, period0, GRID_BLK1, &period, &origin) ||
	    !grid_phase(work, period, GRID_BLK2, &period, &origin)) {
		return false;
	}
	/* Then least squares through all the transitions on that grid, the others left out. */
	if (!grid_squares(work, tmin, &period, &origin)) {
		return false;
	}
	/* The largest period the transitions keep (twice the one found, if they sit on every
	 * other). */
	grid_double(work, &period, &origin);
	/* The smallest: half of it when that holds a tenth more of them (three at least; one for
	 * clean edges or when it holds all of fewer than 16). */
	on_grid = grid_on(work, period, origin);
	if (period >= 2.0f * tmin) {
		uint32_t half = grid_on(work, 0.5f * period, origin);

		/* Of few transitions, one at a half period that all the others allow is enough. */
		if (half >= on_grid + (clean ? 1U : (ntr >= 30U ? ntr / 10U : 3U)) ||
		    (ntr < 16U && half == ntr && on_grid < ntr)) {
			period *= 0.5f;
			on_grid = half;
		}
	}
	grid_out->t = period;
	grid_out->tau = origin - (float)ifloor(origin / period) * period;
	grid_out->q = (float)on_grid / (float)ntr;
	return true;
}

/* ---- slicing ---- */

static void put_bit(struct ctx *ctx, bool bit)
{
	uint32_t i = ctx->out->hdr.nbits;

	if (i >= ctx->cap) {
		return;
	}
	if (bit) {
		ctx->out->bits[i / 8U] |= (uint8_t)(0x80U >> (i % 8U));
	}
	ctx->out->hdr.nbits = i + 1U;
}

static void drop_bits(struct ctx *ctx)
{
	memset(ctx->out->bits, 0, sizeof(ctx->out->bits));
	ctx->out->hdr.nbits = 0U;
}

/*
 * The slicing window of symbol @p k on the grid: samples [*first, *last] within SLICE_SPAN of a
 * symbol about its centre (the nearest sample when none is), within [0, n). False when it falls
 * outside.
 */
static bool sym_win(const struct ctx *ctx, int32_t k, int32_t *first, int32_t *last)
{
	float mid = ctx->g.tau + ((float)k + 0.5f) * ctx->g.t, half = 0.5f * SLICE_SPAN * ctx->g.t;

	*first = iceil(mid - half);
	*last = ifloor(mid + half);
	if (*last < *first) {
		*first = ifloor(mid + 0.5f);
		*last = *first;
	}
	return *first >= 0 && *last < (int32_t)ctx->n;
}

/* The first symbol index whose window can lie within the stream. */
static int32_t sym_first(const struct ctx *ctx)
{
	return ifloor(-ctx->g.tau / ctx->g.t) - 1;
}

/*
 * Symbol @p k's mean frequency (binary angle a sample) in *freq_out: the mean of the phase steps
 * within SLICE_SPAN of a symbol about its centre (step i is the frequency at i - 1/2; the nearest
 * one when none is). Returns 1, 0 when the window falls before the stream, -1 when past its end.
 */
static int sym_freq(const struct ctx *ctx, int32_t k, float *freq_out)
{
	float mid = ctx->g.tau + ((float)k + 0.5f) * ctx->g.t, half = 0.5f * SLICE_SPAN * ctx->g.t;
	int32_t first = iceil(mid - half + 0.5f), last = ifloor(mid + half + 0.5f);
	int32_t sum = 0;

	if (last < first) {
		first = ifloor(mid + 1.0f);
		last = first;
	}
	if (last >= (int32_t)ctx->n) {
		return -1;
	}
	if (first < 1) {
		return 0;
	}
	for (int32_t i = first; i <= last; i++) {
		sum += ctx->step[i];
	}
	*freq_out = (float)sum / (float)(last - first + 1);
	return 1;
}

/* Every symbol's mean frequency (sym_freq()) on the grid into ctx->sym, in order: their count. */
static uint32_t sym_all(const struct ctx *ctx)
{
	uint32_t count = 0U;
	float freq;
	int status;

	for (int32_t k = sym_first(ctx);
	     count < ctx->sym_max && (status = sym_freq(ctx, k, &freq)) >= 0; k++) {
		if (status > 0) {
			ctx->sym[count++] = freq;
		}
	}
	return count;
}

/*
 * FSK and MSK: the mean frequency of each of the @p syms symbols (ctx->sym, binary angle a sample)
 * against @p centre; @p levels 2 or 4 (4FSK: tones at +-dev and +-dev / 3, Gray coded as sign,
 * inner). Returns the share of symbols too near a threshold to tell.
 */
static float slice_fsk(struct ctx *ctx, uint32_t syms, unsigned int levels, float centre, float dev)
{
	uint32_t bad = 0U;

	for (uint32_t k = 0; k < syms; k++) {
		float freq = ctx->sym[k] - centre;

		if (levels == 4U) {
			float abs_freq = fabsf(freq);

			if (abs_freq < 0.2f * dev ||
			    fabsf(abs_freq - 2.0f / 3.0f * dev) < 0.13f * dev) {
				bad++;
			}
			put_bit(ctx, freq > 0.0f);
			put_bit(ctx, abs_freq < 2.0f / 3.0f * dev);
		} else {
			if (fabsf(freq) < 0.3f * dev) {
				bad++;
			}
			put_bit(ctx, freq > 0.0f);
		}
	}
	return syms > 0U ? (float)bad / (float)syms : 1.0f;
}

/*
 * OOK: each window's mean power against the middle of @p low_level and @p high_level. Returns the
 * share of symbols near it.
 */
static float slice_ook(struct ctx *ctx, float low_level, float high_level)
{
	float mid = 0.5f * (low_level + high_level), band = 0.2f * (high_level - low_level);
	uint32_t syms = 0U, bad = 0U;

	for (int32_t k = sym_first(ctx);; k++) {
		int32_t first, last;
		float power = 0.0f;

		if (!sym_win(ctx, k, &first, &last)) {
			if (last >= (int32_t)ctx->n) {
				break;
			}
			continue;
		}
		for (int32_t i = first; i <= last; i++) {
			power += (float)pw(ctx->iq, (uint32_t)i);
		}
		power /= (float)(last - first + 1);
		syms++;
		if (fabsf(power - mid) < band) {
			bad++;
		}
		put_bit(ctx, power > mid);
	}
	return syms > 0U ? (float)bad / (float)syms : 1.0f;
}

/*
 * BPSK and QPSK, differentially: each window's sum against the previous one's, less the drift
 * (radians a sample) over a symbol; @p order 2 (DBPSK: 1 for a phase step near pi) or 4 (DQPSK:
 * steps of 0, pi / 2, pi, -pi / 2 as 00, 01, 11, 10). Returns the share of steps off the
 * constellation by more than a quarter of its spacing, or of windows whose sum is weak (below
 * 0.6 of the mean magnitude: a window across a phase step, the grid off), the larger.
 */
static float slice_psk(struct ctx *ctx, unsigned int order, float drift)
{
	const float spacing = ESP_SDR_TAU_F / (float)order;
	float prev_re = 0.0f, prev_im = 0.0f, rot_re = cosf(drift * ctx->g.t),
	      rot_im = -sinf(drift * ctx->g.t);
	float mag = 0.0f, mag2;
	uint32_t syms = 0U, bad = 0U, wins = 0U, weak = 0U;
	bool have = false;
	int32_t first_symbol = sym_first(ctx), first, last;

	/* The windows' mean magnitude first. */
	for (int32_t k = first_symbol;; k++) {
		float sum_re = 0.0f, sum_im = 0.0f;

		if (!sym_win(ctx, k, &first, &last)) {
			if (last >= (int32_t)ctx->n) {
				break;
			}
			continue;
		}
		for (int32_t i = first; i <= last; i++) {
			sum_re += (float)ctx->iq[2 * i];
			sum_im += (float)ctx->iq[2 * i + 1];
		}
		mag += sqrtf(sum_re * sum_re + sum_im * sum_im) / (float)(last - first + 1);
		wins++;
	}
	if (wins == 0U) {
		return 1.0f;
	}
	mag = 0.6f * mag / (float)wins;
	mag2 = mag * mag;

	for (int32_t k = first_symbol;; k++) {
		float sum_re = 0.0f, sum_im = 0.0f, length;

		if (!sym_win(ctx, k, &first, &last)) {
			if (last >= (int32_t)ctx->n) {
				break;
			}
			continue;
		}
		for (int32_t i = first; i <= last; i++) {
			sum_re += (float)ctx->iq[2 * i];
			sum_im += (float)ctx->iq[2 * i + 1];
		}
		length = (float)(last - first + 1);
		if (sum_re * sum_re + sum_im * sum_im < mag2 * length * length) {
			weak++;
		}
		if (have) {
			/* z conj(previous), turned back by the drift over a symbol. */
			float prod_re = sum_re * prev_re + sum_im * prev_im,
			      prod_im = sum_im * prev_re - sum_re * prev_im;
			float turned_re = prod_re * rot_re - prod_im * rot_im,
			      turned_im = prod_re * rot_im + prod_im * rot_re;
			float ang = atan2f(turned_im, turned_re);
			int quadrant = (int)iround(ang / spacing);
			float q = (float)quadrant;

			syms++;
			if (fabsf(ang - q * spacing) > 0.25f * spacing) {
				bad++;
			}
			if (order == 2U) {
				put_bit(ctx, quadrant != 0);
			} else {
				quadrant = quadrant == -2 ? 2 : quadrant;
				put_bit(ctx, quadrant == 2 || quadrant == -1);
				put_bit(ctx, quadrant == 2 || quadrant == 1);
			}
		}
		prev_re = sum_re;
		prev_im = sum_im;
		have = true;
	}
	if (syms == 0U) {
		return 1.0f;
	}
	return fmaxf((float)bad / (float)syms, (float)weak / (float)wins);
}

/*
 * Adds the frequency steps about the boundary between the symbols @p prev and @p sym (signs) to
 * *edge (the quarter symbols next to it) and *mid (those about the symbols' centres).
 */
static inline __attribute__((always_inline)) void sharp_boundary(const struct ctx *ctx,
								 float boundary, int prev, int sym,
								 float centre, float *edge,
								 float *mid)
{
	float period = ctx->g.t;

	for (int32_t i = iceil(boundary - 0.625f * period + 0.5f);
	     (float)i - 0.5f < boundary + 0.625f * period; i++) {
		/* step[i] is the frequency at i - 0.5. */
		float phase_pos = ((float)i - 0.5f - boundary) / period;
		float dev = (float)ctx->step[i] - centre;

		if (phase_pos >= -0.375f && phase_pos < -0.125f) {
			*edge += (float)prev * dev;
		} else if (phase_pos >= 0.125f && phase_pos < 0.375f) {
			*edge += (float)sym * dev;
		} else if (phase_pos >= -0.625f && phase_pos < -0.375f) {
			*mid += (float)prev * dev;
		} else if (phase_pos >= 0.375f && phase_pos < 0.625f) {
			*mid += (float)sym * dev;
		}
	}
}

/*
 * The frequency's shape where the symbol changes: its mean over the quarter symbols next to the
 * boundary (an eighth to three eighths of a symbol from it, both sides) against its mean over
 * the quarter symbols about the two symbols' centres, signed by the symbols. Near 1 for
 * rectangular frequency pulses (MSK), about 0.7 for Gaussian ones of BT 0.5 (BLE's GFSK).
 */
static float sharpness(const struct ctx *ctx, float centre)
{
	float period = ctx->g.t, edge = 0.0f, mid = 0.0f, freq;
	int prev = 0, status;

	for (int32_t k = sym_first(ctx); (status = sym_freq(ctx, k, &freq)) >= 0; k++) {
		float boundary = ctx->g.tau + (float)k * period;
		int sym = freq > centre ? 1 : -1;

		if (status == 0) {
			prev = 0;
			continue;
		}
		if (prev != 0 && sym != prev && boundary - 0.625f * period >= 1.0f &&
		    boundary + 0.625f * period < (float)ctx->n - 1.0f) {
			sharp_boundary(ctx, boundary, prev, sym, centre, &edge, &mid);
		}
		prev = sym;
	}
	return mid > 0.0f ? edge / mid : 0.0f;
}

/* ---- classification ---- */

/* Transitions on the symbol grid at least (more of few: grid_ok()), symbols too near a
 * threshold at most. */
#define GRID_Q     0.7f
#define EYE_BAD    0.2f
/*
 * Signal to noise ratio (power) of the smoothed envelope from which an OOK burst's edges count
 * as clean: no stray transitions, and the midpoint crossings of a keyed carrier fall on the
 * symbol grid (an FSK's or PSK's sign changes between unequal levels need not).
 */
#define GRID_CLEAN 30.0f
/* Symbols a stream holds at least for a symbol rate and bits. */
#define GRID_SYMS  16.0f
/* FSK: neighbouring tones' separation over the sum of their spreads at least, plus EYE_FEW over
 * the root of the smaller tone's symbols. */
#define EYE_SEP    1.6f
#define EYE_FEW    2.5f
/* OOK: the levels' separation, the high level over the low one at least. */
#define OOK_SEP    0.8f
#define OOK_RATIO  5.0f
/* CW: share of the signal's power about the strongest bin, bandwidth in bins at most. */
#define CW_CONC    0.85f
#define CW_BINS    6.0f
/* WIDEBAND: the power's squared coefficient of variation at least (Gaussian noise: 1). */
#define WIDE_CV2   0.8f
/* The squared (fourth power) samples' line share for BPSK (QPSK); their spectra's segments. */
#define LINE_BPSK  0.35f
#define LINE_QPSK  0.3f
#define LINE_SEGS  4U
/*
 * MSK: the modulation index from the symbols' mean frequencies (flat over an MSK symbol; a
 * Gaussian pulse's intersymbol interference lowers it, BLE's GFSK measures 0.41 to 0.46) and
 * the sharpness of the frequency steps (MSK 0.88 to 1.08, BLE's GFSK 0.53 to 0.90 at 10 dB).
 */
#define MSK_H_LO   0.475f
#define MSK_H_HI   0.56f
#define MSK_SHARP  0.8f

/*
 * The envelope's smoothing, samples: what brings the power's noise within a tenth of the signal
 * (none at a high signal to noise ratio), up to a third of the shortest symbol the bandwidth
 * allows.
 */
static uint32_t env_win(const struct ctx *ctx)
{
	float limit = ctx->m.bw > 0.0f ? ctx->rate / (3.0f * ctx->m.bw) : 1.0f;
	float need = ctx->m.sig > 0.0f ? 200.0f * ctx->m.noise / ctx->m.sig : limit;

	limit = need < limit ? need : limit;
	return limit < 1.0f ? 1U : (limit > (float)LAG_MAX ? LAG_MAX : (uint32_t)limit);
}

/* The share of symbols too near a threshold tolerated: less of a short burst. */
static float eye_bad(const struct ctx *ctx)
{
	return (float)ctx->n < 50.0f * ctx->g.t ? 0.5f * EYE_BAD : EYE_BAD;
}

/*
 * A grid's quality suffices: GRID_Q of its transitions (more of fewer: 0.85 of fewer than 64, all
 * but one of fewer than 16), and GRID_SYMS symbols in the stream at least.
 */
static bool grid_ok(const struct ctx *ctx)
{
	uint32_t ntr = ctx->ws->ntr;
	float q = ctx->g.q;

	return (ntr >= 64U ? q >= GRID_Q
			   : (ntr >= 16U ? q >= 0.85f : q * (float)ntr >= (float)ntr - 1.5f)) &&
	       (float)ctx->n >= GRID_SYMS * ctx->g.t;
}

/* The frequency's lag: about a third of the shortest symbol the bandwidth allows. */
static uint32_t freq_lag(const struct ctx *ctx)
{
	float limit = ctx->m.bw > 0.0f ? ctx->rate / (3.0f * ctx->m.bw) + 0.5f : 1.0f;

	return limit < 1.0f ? 1U : (limit > (float)LAG_MAX ? LAG_MAX : (uint32_t)limit);
}

static bool try_ook(struct ctx *ctx, const struct env *env, uint32_t win_len)
{
	float mid = 0.5f * (env->lo + env->hi), head = 0.0f, tail = 0.0f;
	uint32_t edge = win_len + 2U < ctx->n / 4U ? win_len + 2U : ctx->n / 4U, inner;
	bool clean;

	tr_env(ctx->ws, ctx->iq, ctx->n, win_len, mid, 0.2f * (env->hi - env->lo));
	/* A gap within: transitions besides the burst's own edges (noise left at its ends). */
	for (uint32_t k = 0; k < edge; k++) {
		head += (float)pw(ctx->iq, k);
		tail += (float)pw(ctx->iq, ctx->n - 1U - k);
	}
	inner = ctx->ws->ntr;
	inner -= inner > 0U && head < mid * (float)edge ? 1U : 0U;
	inner -= inner > 0U && tail < mid * (float)edge ? 1U : 0U;
	if (inner < 2U) {
		return false;
	}
	ctx->mod = PCAP_MOD_OOK;
	ctx->centre_hz = ctx->m.peak;
	clean = ctx->m.sig * (float)win_len >= GRID_CLEAN * ctx->m.noise;
	if (!grid_fit(ctx->ws, (float)win_len, clean, &ctx->g) || !grid_ok(ctx)) {
		return true;
	}
	ctx->have_grid = true;
	if (slice_ook(ctx, env->lo, env->hi) > eye_bad(ctx)) {
		drop_bits(ctx);
		ctx->have_grid = false;
	}
	return true;
}

/* FSK's tones: positions, spreads and symbol counts of the two or four of them. */
struct tones {
	float pos[PK_MAX], spread[PK_MAX], count[PK_MAX];
	unsigned int n;
};

/*
 * Transitions about the spectrum's centre, over a lag of two samples at least (at two samples a
 * symbol a lone symbol keeps half its swing); about the mean frequency (@p mean, binary angle
 * over @p lag) when they make no grid. Sets ctx->have_grid.
 */
static bool fsk_find_grid(struct ctx *ctx, float dev, float mean, uint32_t lag)
{
	uint32_t lag_used = lag < 2U ? 2U : lag;

	for (int attempt = 0; attempt < 2; attempt++) {
		float ref = attempt == 0 ? 0.0f : mean / (float)lag;

		tr_freq(ctx->ws, ctx->step, ctx->n, lag_used, ref * (float)lag_used,
			0.3f * dev * (float)lag_used / (float)lag);
		ctx->have_grid =
			grid_fit(ctx->ws, 0.75f * (float)lag_used, false, &ctx->g) && grid_ok(ctx);
		if (ctx->have_grid) {
			break;
		}
	}
	return ctx->have_grid;
}

/*
 * The tones of the @p symbol_count symbols' mean frequencies (ctx->sym) about @p centre: the
 * peaks of their histogram over +-2.5 times their RMS about the centre (four tones +-1.9
 * deviations), each tone then the mean of the symbols nearer to its peak than to the others.
 * False unless two or four tones of three symbols at least are there.
 */
static bool fsk_find_tones(const struct ctx *ctx, float centre, uint32_t symbol_count,
			   struct tones *tones)
{
	float hist[FH_N], span = 0.0f, sum[PK_MAX];
	struct peak peaks[PK_MAX];

	for (uint32_t k = 0; k < symbol_count; k++) {
		span += (ctx->sym[k] - centre) * (ctx->sym[k] - centre);
	}
	if (!(span > 0.0f)) {
		return false;
	}
	span = 2.5f * sqrtf(span / (float)symbol_count);
	memset(hist, 0, sizeof(hist));
	for (uint32_t k = 0; k < symbol_count; k++) {
		float scaled = ((ctx->sym[k] - centre) / span + 1.0f) * 0.5f * (float)FH_N;

		scaled = scaled < 0.0f
				 ? 0.0f
				 : (scaled > (float)FH_N - 1.0f ? (float)FH_N - 1.0f : scaled);
		hist[(uint32_t)scaled] += 1.0f;
	}
	/* A few hundred symbols: smoothed more than the samples' histogram. */
	tones->n = fpeaks(hist, 3U, peaks);
	if (tones->n != 2U && tones->n != 4U) {
		return false;
	}
	for (unsigned int j = 0; j < tones->n; j++) {
		tones->pos[j] = centre + (peaks[j].pos / (float)FH_N * 2.0f - 1.0f) * span;
		sum[j] = 0.0f;
		tones->spread[j] = 0.0f;
		tones->count[j] = 0.0f;
	}
	for (uint32_t k = 0; k < symbol_count; k++) {
		float freq = ctx->sym[k];
		unsigned int j = 0U;

		while (j + 1U < tones->n && freq > 0.5f * (tones->pos[j] + tones->pos[j + 1U])) {
			j++;
		}
		sum[j] += freq;
		tones->spread[j] += freq * freq;
		tones->count[j] += 1.0f;
	}
	for (unsigned int j = 0; j < tones->n; j++) {
		/* Three symbols a tone at least. */
		if (tones->count[j] < 3.0f) {
			return false;
		}
		tones->pos[j] = sum[j] / tones->count[j];
		tones->spread[j] = sqrtf(fmaxf(tones->spread[j] / tones->count[j] -
						       tones->pos[j] * tones->pos[j],
					       0.0f));
	}
	return true;
}

/*
 * The eye open: neighbouring tones apart by EYE_SEP times their spreads (a unimodal spread cut
 * in two is apart by 1.3), more for few symbols (the spreads' own uncertainty); four tones also
 * evenly spaced.
 */
static bool fsk_eye_open(const struct tones *tones)
{
	for (unsigned int j = 0; j + 1U < tones->n; j++) {
		float few = fminf(tones->count[j], tones->count[j + 1U]);

		if (tones->pos[j + 1U] - tones->pos[j] <
		    (EYE_SEP + EYE_FEW / sqrtf(few)) * (tones->spread[j] + tones->spread[j + 1U])) {
			return false;
		}
	}
	if (tones->n == 4U) {
		float gap1 = tones->pos[1] - tones->pos[0], gap2 = tones->pos[2] - tones->pos[1];
		float gap3 = tones->pos[3] - tones->pos[2];
		float gap_mean = (gap1 + gap2 + gap3) / 3.0f;

		if (fabsf(gap1 - gap_mean) > 0.4f * gap_mean ||
		    fabsf(gap2 - gap_mean) > 0.4f * gap_mean ||
		    fabsf(gap3 - gap_mean) > 0.4f * gap_mean) {
			return false;
		}
	}
	return true;
}

/*
 * FSK: the transitions are the frequency's sign changes (about the spectrum's centre, else the
 * mean frequency @p mean) over the lag @p lag; @p centre and @p dev, binary angles over lag about
 * the spectrum's centre, are the tones' first guess (the deviation sets the hysteresis). On the
 * transitions' grid the histogram of the symbols' mean frequencies tells the tones, two or four,
 * the eye open between them. UNKNOWN without a grid or an open eye.
 */
static void try_fsk(struct ctx *ctx, float centre, float dev, float mean, uint32_t lag)
{
	float tone_lo, tone_hi, symbol_rate, mod_index;
	struct tones tones;
	uint32_t symbol_count;

	ctx->mod = PCAP_MOD_UNKNOWN;
	/* Without a symbol grid the tones are not told apart (a 4FSK's merge in pairs). */
	if (!fsk_find_grid(ctx, dev, mean, lag)) {
		return;
	}
	/* Per sample from here on. */
	centre /= (float)lag;
	symbol_count = sym_all(ctx);
	if (!fsk_find_tones(ctx, centre, symbol_count, &tones) || !fsk_eye_open(&tones)) {
		ctx->have_grid = false;
		return;
	}
	tone_lo = tones.pos[0];
	tone_hi = tones.pos[tones.n - 1U];
	centre = 0.5f * (tone_lo + tone_hi);
	dev = 0.5f * (tone_hi - tone_lo);
	ctx->centre_hz = ctx->m.centre + centre * ctx->rate / 65536.0f;
	ctx->dev_hz = dev * ctx->rate / 65536.0f;
	ctx->mod = tones.n == 4U ? PCAP_MOD_4FSK : PCAP_MOD_2FSK;
	symbol_rate = ctx->rate / ctx->g.t;
	mod_index = 2.0f * ctx->dev_hz / symbol_rate;
	if (tones.n == 2U && mod_index >= MSK_H_LO && mod_index <= MSK_H_HI && ctx->g.t >= 3.0f &&
	    sharpness(ctx, centre) >= MSK_SHARP) {
		ctx->mod = PCAP_MOD_MSK;
	}
	if (slice_fsk(ctx, symbol_count, tones.n, centre, dev) > eye_bad(ctx)) {
		drop_bits(ctx);
		ctx->have_grid = false;
		ctx->mod = PCAP_MOD_UNKNOWN;
	}
}

static bool try_psk(struct ctx *ctx, uint32_t lag0)
{
	unsigned int order = 2U;
	uint32_t segs, length, lag_phase;
	float line_freq, q, carrier;

	length = spectrum(ctx->ws, ctx->iq, ctx->n, 1, LINE_SEGS, &segs);
	if (length == 0U) {
		return false;
	}
	q = line(ctx->ws, length, ctx->rate, &line_freq);
	carrier = 0.5f * line_freq;
	if (q < LINE_BPSK) {
		length = spectrum(ctx->ws, ctx->iq, ctx->n, 2, LINE_SEGS, &segs);
		q = line(ctx->ws, length, ctx->rate, &line_freq);
		if (q < LINE_QPSK) {
			return false;
		}
		order = 4U;
		carrier = 0.25f * line_freq;
	}
	/* The carrier the line gives lies at the spectrum's centre (MSK's lines do not). */
	if (fabsf(carrier - ctx->m.centre) > 0.2f * ctx->m.bw + ctx->m.bin) {
		return false;
	}
	/* Without a symbol grid a line alone does not tell PSK: UNKNOWN. */
	ctx->centre_hz = carrier;
	lag_phase = lag0 / 2U < 2U ? 2U : lag0 / 2U;
	tr_phase(ctx->ws, ctx->step, ctx->n, lag_phase,
		 65536.0f * (carrier - ctx->m.centre) / ctx->rate, order == 2U ? 16384 : 8192);
	/* Three samples a symbol at least: the steps' detector does not resolve fewer. */
	if (!grid_fit(ctx->ws, (float)lag_phase, false, &ctx->g) || !grid_ok(ctx) ||
	    ctx->g.t < 3.0f) {
		return true;
	}
	ctx->mod = order == 2U ? PCAP_MOD_BPSK : PCAP_MOD_QPSK;
	ctx->have_grid = true;
	if (slice_psk(ctx, order, ESP_SDR_TAU_F * carrier / ctx->rate) > eye_bad(ctx)) {
		drop_bits(ctx);
		ctx->have_grid = false;
		ctx->mod = PCAP_MOD_UNKNOWN;
	}
	return true;
}

/* Signal to noise ratio (power) of a measured spectrum, 0 without a signal. */
static float meas_snr(const struct meas *meas, float rate)
{
	return meas->sig > 0.0f
		       ? meas->sig / (meas->noise * fmaxf(meas->bw, 3.0f * meas->bin) / rate)
		       : 0.0f;
}

/*
 * The weight, mean and second moment of a frequency histogram, in binary angles over the lag
 * about the spectrum's centre (the mean 0 for an empty one).
 */
static void hist_moments(const float *hist, float *weight, float *mean, float *second)
{
	*weight = 0.0f;
	*mean = 0.0f;
	*second = 0.0f;
	for (unsigned int i = 0; i < FH_N; i++) {
		float offset = ((float)i + 0.5f) * (float)(1U << FH_SHIFT) - 32768.0f;

		*weight += hist[i];
		*mean += hist[i] * offset;
		*second += hist[i] * offset * offset;
	}
	*mean = *weight > 0.0f ? *mean / *weight : 0.0f;
}

static void classify(struct ctx *ctx)
{
	float hist[FH_N], pos[PK_MAX], hist_weight, hist_mean, hist_second;
	struct peak peaks[PK_MAX];
	struct env env;
	uint32_t win_len, lag;
	unsigned int peak_count;
	bool keyed;

	ctx->mod = PCAP_MOD_UNKNOWN;
	ctx->centre_hz = ctx->m.centre;
	if (ctx->n < SPEC_MIN || meas_snr(&ctx->m, ctx->rate) < SNR_MIN) {
		/* Nothing clearly above the noise: no centre, no bandwidth. */
		ctx->centre_hz = 0.0f;
		ctx->m.bw = 0.0f;
		return;
	}
	win_len = env_win(ctx);
	if (win_len > ctx->n / 4U) {
		win_len = ctx->n / 4U > 0U ? ctx->n / 4U : 1U;
	}
	/* The frequency about the spectrum's centre from here on (no lag wraps for an offset). */
	steps(ctx->iq, ctx->n, (int32_t)lrintf(65536.0f * ctx->m.centre / ctx->rate), win_len,
	      ctx->step, &env);
	envelope(ctx->iq, ctx->n, win_len, &env);
	keyed = env.sep >= OOK_SEP && env.wlo >= 0.05f && env.wlo <= 0.95f &&
		env.hi >= OOK_RATIO * env.lo;
	/* The low level near the noise. */
	if (keyed && env.lo <= 3.0f * ctx->m.noise + 0.1f * env.hi && try_ook(ctx, &env, win_len)) {
		return;
	}
	lag = freq_lag(ctx);
	fhist(ctx->iq, ctx->step, ctx->n, lag, hist);
	peak_count = fpeaks(hist, 1U, peaks);
	if (ctx->m.conc >= CW_CONC && ctx->m.bw <= CW_BINS * ctx->m.bin && !keyed &&
	    peak_count <= 1U) {
		ctx->mod = PCAP_MOD_CW;
		ctx->centre_hz = ctx->m.peak;
		return;
	}
	/* Binary angles over the lag, about the spectrum's centre: the peaks; the histogram's mean
	 * and spread. */
	for (unsigned int i = 0; i < peak_count; i++) {
		pos[i] = peaks[i].pos * (float)(1U << FH_SHIFT) - 32768.0f;
	}
	hist_moments(hist, &hist_weight, &hist_mean, &hist_second);
	/* Two to four tones placed about the centre. */
	if (peak_count >= 2U && peak_count <= 4U) {
		float mid = 0.5f * (pos[0] + pos[peak_count - 1U]),
		      half = 0.5f * (pos[peak_count - 1U] - pos[0]);
		float weight_low = peaks[0].wt, weight_high = peaks[peak_count - 1U].wt;

		if (fabsf(mid) <= 0.35f * half &&
		    fminf(weight_low, weight_high) >= 0.15f * fmaxf(weight_low, weight_high)) {
			try_fsk(ctx, mid, half, hist_mean, lag);
			return;
		}
	}
	/* One frequency at the centre: a PSK's carrier line (a keyed carrier has one too). */
	if (peak_count == 1U && fabsf(pos[0]) < 8192.0f && !keyed && try_psk(ctx, lag)) {
		return;
	}
	/* No carrier line: FSK whose tones the samples' histogram does not show apart (few
	 * samples a symbol, noise), the deviation from the frequency's spread. */
	if (!keyed) {
		if (hist_weight > 0.0f &&
		    hist_second > 4.0f * (float)(1U << (2U * FH_SHIFT)) * hist_weight) {
			try_fsk(ctx, 0.0f, sqrtf(hist_second / hist_weight), hist_mean, lag);
			if (ctx->mod != PCAP_MOD_UNKNOWN) {
				return;
			}
		}
	}
	/* Noise-like: the power's spread that of Gaussian noise (a constant envelope at the
	 * least signal to noise ratio required has 0.75). */
	if (ctx->m.bw >= 0.5f * ctx->rate && ctx->m.sig >= ctx->m.noise && env.sep < OOK_SEP &&
	    env.cv2 > WIDE_CV2) {
		ctx->mod = PCAP_MOD_WIDEBAND;
	}
}

/* ---- the decoder ---- */

static uint16_t map_flags(uint16_t burst_flags)
{
	static const uint16_t map[][2] = {
		{BURST_F_TRUNCATED, PCAP_BF_TRUNCATED},
		{BURST_F_WIDEBAND, PCAP_BF_WIDEBAND},
		{BURST_F_TRANSIENT, PCAP_BF_TRANSIENT},
		{BURST_F_NEIGHBOUR, PCAP_BF_NEIGHBOUR},
		{BURST_F_DROPPED, PCAP_BF_DROPPED},
		{BURST_F_CLIPPED, PCAP_BF_CLIPPED},
		{BURST_F_CUT, PCAP_BF_CUT},
		{BURST_F_HOLE, PCAP_BF_HOLE},
	};
	uint16_t pcap_flags = 0U;

	for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
		if ((burst_flags & map[i][0]) != 0U) {
			pcap_flags |= map[i][1];
		}
	}
	return pcap_flags;
}

size_t dec_generic_scratch(uint32_t sample_count)
{
	return 8U + al8(sizeof(struct gws)) + al8(refine_scratch(sample_count)) +
	       al8(4U * ((size_t)sample_count / 2U + 1U)) + al8(2U * (size_t)sample_count + 2U);
}

/* The header fields of a burst that hold whatever its samples are. */
static void hdr_init(struct pcap_burst_hdr *hdr, const struct burst *burst)
{
	hdr->freq_hz = burst->freq_hz;
	hdr->flags = map_flags(burst->flags);
	hdr->rx_gain = burst->gain;
	hdr->channel = (uint8_t)burst->chan;
	hdr->channels = (uint8_t)burst->channels;
	hdr->floor_dbfs_x10 = dec_dbfs_x10(burst->floor);
	hdr->sample_rate_hz = burst->rate_hz;
	hdr->modulation = PCAP_MOD_UNKNOWN;
}

/* Metadata only (a wideband record's): what the burst's own figures give. */
static void hdr_metadata_only(struct dec_generic_out *out, const struct burst *burst)
{
	struct pcap_burst_hdr *hdr = &out->hdr;

	if ((burst->flags & BURST_F_WIDEBAND) != 0U) {
		hdr->modulation = PCAP_MOD_WIDEBAND;
	}
	hdr->power_dbfs_x10 = dec_dbfs_x10(burst->power);
	hdr->peak_dbfs_x10 = hdr->power_dbfs_x10;
	if (burst->rate_hz > 0U && burst->loud_to >= burst->loud_from) {
		hdr->duration_us = (uint32_t)((float)(burst->loud_to - burst->loud_from + 1U) *
						      1e6f / (float)burst->rate_hz +
					      0.5f);
	}
	out->start = burst->loud_from;
}

/*
 * The loud part of @p burst (loud_to is its last sample), trimmed to the envelope: [*start, *end)
 * and the header's start, duration, mean and peak power.
 */
static void loud_part(const struct burst *burst, struct dec_generic_out *out, uint32_t *start,
		      uint32_t *end)
{
	struct pcap_burst_hdr *hdr = &out->hdr;
	uint32_t peak = 0U;
	uint64_t sum = 0U;

	*start = burst->loud_from < burst->n ? burst->loud_from : burst->n - 1U;
	*end = (burst->loud_to < burst->n ? burst->loud_to : burst->n - 1U) + 1U;
	if (*end <= *start) {
		*start = 0U;
		*end = burst->n;
	}
	trim(burst->iq, burst->floor, start, end);
	for (uint32_t k = *start; k < *end; k++) {
		uint32_t power = pw(burst->iq, k);

		sum += power;
		peak = power > peak ? power : peak;
	}
	out->start = *start;
	hdr->duration_us = (uint32_t)((float)(*end - *start) * 1e6f / (float)burst->rate_hz + 0.5f);
	hdr->power_dbfs_x10 = dec_dbfs_x10((float)sum / (float)(*end - *start));
	hdr->peak_dbfs_x10 = dec_dbfs_x10((float)peak);
}

/* The memory the refinement works in: stages' scratch and the refined stream. */
struct refine_mem {
	void *scratch;
	size_t scratch_len;
	int16_t *samples;
};

/*
 * Measure @p cur, refine it while the signal is narrow enough, measure again: *meas is the last
 * measurement, @p cur the stream it belongs to.
 */
static void measure_refine(struct gws *work, struct burst *cur, struct meas *meas,
			   const struct refine_mem *mem)
{
	uint32_t total = 1U;
	bool refined = false;

	for (;;) {
		unsigned int decim;
		float floor_before, off;

		if (!measure(work, cur->iq, cur->n, (float)cur->rate_hz, cur->floor, refined,
			     meas) ||
		    !(meas->sig > 0.0f) || !(meas->bw > 0.0f)) {
			break;
		}
		if (meas_snr(meas, (float)cur->rate_hz) < SNR_MIN) {
			break;
		}
		decim = refine_decim(cur->rate_hz, (uint32_t)meas->bw);
		while (decim > 1U &&
		       (total * decim > REFINE_DECIM_MAX || cur->n / decim < REFINE_KEEP)) {
			decim /= 2U;
		}
		floor_before = cur->floor;
		off = (float)lrintf(meas->centre);
		if (decim < 2U || refine_run(cur, (int32_t)off, decim, mem->samples, mem->scratch,
					     mem->scratch_len, cur) != 0) {
			break;
		}
		total *= decim;
		refined = true;
		/*
		 * No further refinement can follow and the bins coarsen little: the measurement
		 * carried over to the refined stream rather than repeated (the spectra are a short
		 * burst's main cost): the signal passes, the noise as the floor does.
		 */
		if (decim <= 4U && (2U * total > REFINE_DECIM_MAX || cur->n / 2U < REFINE_KEEP)) {
			meas->centre -= off;
			meas->peak -= off;
			meas->noise *= floor_before > 0.0f ? cur->floor / floor_before
							   : 1.0f / (float)decim;
			break;
		}
	}
}

/* The header fields the classification gives, and the bits dropped when it found no stream. */
static void hdr_classified(struct ctx *ctx, const struct burst *cur, const struct burst *burst)
{
	struct pcap_burst_hdr *hdr = &ctx->out->hdr;

	hdr->modulation = ctx->mod;
	hdr->sample_rate_hz = cur->rate_hz;
	hdr->bandwidth_hz = ctx->m.bw > 0.0f ? (uint32_t)(ctx->m.bw + 0.5f) : 0U;
	hdr->offset_hz = (int32_t)((int64_t)cur->freq_hz - (int64_t)burst->freq_hz) +
			 (int32_t)lrintf(ctx->centre_hz);
	if (ctx->have_grid && ctx->g.t > 0.0f) {
		hdr->symbol_rate = (uint32_t)(ctx->rate / ctx->g.t + 0.5f);
	}
	if (ctx->mod == PCAP_MOD_2FSK || ctx->mod == PCAP_MOD_4FSK || ctx->mod == PCAP_MOD_MSK) {
		hdr->deviation_hz = (uint32_t)(ctx->dev_hz + 0.5f);
	}
	if (ctx->mod == PCAP_MOD_UNKNOWN || ctx->mod == PCAP_MOD_WIDEBAND ||
	    ctx->mod == PCAP_MOD_CW) {
		drop_bits(ctx);
		hdr->symbol_rate = 0U;
	}
	if (hdr->nbits > 0U) {
		hdr->flags |= PCAP_BF_BITS;
	}
}

int dec_generic_run(const struct burst *burst, const struct dec_generic_cfg *cfg, void *scratch,
		    size_t scratch_len, struct dec_generic_out *out)
{
	struct burst cur;
	struct gws *work;
	struct ctx ctx;
	struct refine_mem mem;
	uint8_t *cursor;
	uint32_t start, end;

	if (burst == NULL || out == NULL) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	hdr_init(&out->hdr, burst);
	if (burst->n == 0U || burst->iq == NULL || burst->rate_hz == 0U) {
		hdr_metadata_only(out, burst);
		return 0;
	}
	if (scratch == NULL || scratch_len < dec_generic_scratch(burst->n)) {
		return -ENOMEM;
	}
	cursor = align8(scratch);
	work = (struct gws *)cursor;
	cursor += al8(sizeof(struct gws));
	mem.scratch = cursor;
	mem.scratch_len = al8(refine_scratch(burst->n));
	cursor += mem.scratch_len;
	mem.samples = (int16_t *)cursor;
	cursor += al8(4U * ((size_t)burst->n / 2U + 1U));
	memset(&ctx, 0, sizeof(ctx));
	ctx.sym = work->sym;
	ctx.sym_max = SYM_MAX;
	ctx.step = (int16_t *)cursor;
	ctx.ws = work;
	ctx.out = out;
	ctx.cap = PCAP_BURST_BITS_MAX;
	if (cfg != NULL && cfg->max_bits > 0U && cfg->max_bits < PCAP_BURST_BITS_MAX) {
		ctx.cap = cfg->max_bits;
	}

	loud_part(burst, out, &start, &end);
	twiddles(work);
	cur = *burst;
	cur.iq = burst->iq + 2U * start;
	cur.n = end - start;
	if (cfg != NULL && cfg->max_samples > 0U && cur.n > cfg->max_samples) {
		cur.n = cfg->max_samples;
	}
	cur.loud_from = 0U;
	cur.loud_to = cur.n - 1U;
	measure_refine(work, &cur, &ctx.m, &mem);

	ctx.iq = cur.iq;
	ctx.n = cur.n;
	ctx.rate = (float)cur.rate_hz;
	classify(&ctx);
	hdr_classified(&ctx, &cur, burst);
	return 0;
}
