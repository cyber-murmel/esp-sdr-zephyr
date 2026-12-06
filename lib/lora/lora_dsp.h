/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Signal processing of the soft LoRa receiver, portable C, int16 data path: input conditioning,
 * the polyphase resampler with the dechirp, the radix 2 FFT, the peak search. No Zephyr
 * dependency. Float and double appear only in the table setup and in the peak interpolation.
 */

#ifndef LORA_DSP_H_
#define LORA_DSP_H_

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <esp_sdr/esp_sdr_dsp.h>

#define LORA_COS_N 1024U

#ifdef __ZEPHYR__
#include <zephyr/toolchain.h>
#endif

#ifndef ALWAYS_INLINE
#define ALWAYS_INLINE inline __attribute__((always_inline))
#endif

#ifdef LORA_PHY_PROF
void lora_prof_enter(unsigned id);
void lora_prof_leave(void);
#define LORA_PROF_ENTER(id) lora_prof_enter(id)
#define LORA_PROF_LEAVE()   lora_prof_leave()
#else
#define LORA_PROF_ENTER(id) ((void)0)
#define LORA_PROF_LEAVE()   ((void)0)
#endif

/* Round half away from zero with the float unit, no library call (|x| < 2^31). */
static inline float lora_roundf(float value)
{
	return value + (value < 0.0f ? -0.5f : 0.5f);
}

/* Round to nearest even without a library call (|x| < 2^22): the float adder does it. */
static inline float lora_rintf(float value)
{
	const float big = 8388608.0f;
	float rounded = value >= 0.0f ? (value + big) - big : (value - big) + big;

	return rounded;
}

/* 1 / x for a positive normal float without the division of the ROM (about 100 cycles a call): the
 * exponent trick and three Newton steps (relative error below 1e-7); lora_recipf2: two steps (2e-4),
 * for the interpolated bin and the noise power. */
static inline float lora_recipf2(float value)
{
	union {
		float as_float;
		uint32_t as_bits;
	} bits_view = { .as_float = value };
	float reciprocal;

	bits_view.as_bits = 0x7EF311C7U - bits_view.as_bits;
	reciprocal = bits_view.as_float;
	reciprocal = reciprocal * (2.0f - value * reciprocal);
	reciprocal = reciprocal * (2.0f - value * reciprocal);
	return reciprocal;
}

static inline float lora_recipf(float value)
{
	union {
		float as_float;
		uint32_t as_bits;
	} bits_view = { .as_float = value };
	float reciprocal;

	bits_view.as_bits = 0x7EF311C7U - bits_view.as_bits;
	reciprocal = bits_view.as_float;
	reciprocal = reciprocal * (2.0f - value * reciprocal);
	reciprocal = reciprocal * (2.0f - value * reciprocal);
	reciprocal = reciprocal * (2.0f - value * reciprocal);
	return reciprocal;
}

/* sin of an angle in [-2 pi, 2 pi] in float (error below 1e-6), no library. */
static inline float lora_sinf(float angle_rad)
{
	const float pi_rad = 3.14159265f, tau = 6.28318531f, hpi = 1.57079633f;
	float angle_squared;

	if (angle_rad > pi_rad) {
		angle_rad -= tau;
	} else if (angle_rad < -pi_rad) {
		angle_rad += tau;
	}
	if (angle_rad > hpi) {
		angle_rad = pi_rad - angle_rad;
	} else if (angle_rad < -hpi) {
		angle_rad = -pi_rad - angle_rad;
	}
	angle_squared = angle_rad * angle_rad;
	return angle_rad * (1.0f + angle_squared * (-1.6666667e-1f + angle_squared * (8.3333333e-3f + angle_squared * (-1.9841270e-4f +
		    angle_squared * (2.7557319e-6f + angle_squared * -2.5052108e-8f)))));
}

/* The int16 FFT. Three kinds: the portable decimation in time FFT (input bit reversed by the
 * window, output natural; the host), the same algorithm as the esp-dsp S3 kernel in C (natural
 * in, bit reversed out, a table in its order; LORA_FFT_DIF_EMU, to test the data layout of the
 * kernel on the host), and the kernel itself (LORA_PHY_PIE_FFT: dsps_fft2r_sc16_aes3_ on the S3's
 * vector unit, lora_fft_pie.c). With LORA_FFT_DIF the spectrum is read through the bit reversal.
 */
#if defined(LORA_PHY_PIE_FFT) || defined(LORA_FFT_DIF_EMU)
#define LORA_FFT_DIF 1
#endif

#if defined(__XTENSA__)
/* clamps: saturate to a signed 16 bit value in one instruction */
static inline int16_t lora_sat16(int32_t value)
{
	int32_t clamped;

	__asm__("clamps %0, %1, 15" : "=a"(clamped) : "a"(value));
	return (int16_t)clamped;
}
#else
static inline int16_t lora_sat16(int32_t value)
{
	return value > 32767 ? 32767 : (value < -32768 ? -32768 : (int16_t)value);
}
#endif

/* Full wave cosine table, Q15 (sine is the same table a quarter turn back). */
static inline void lora_cos_init(int16_t *tab)
{
	for (uint32_t i = 0; i < LORA_COS_N; i++) {
		tab[i] = (int16_t)lrint(32767.0 * cos(ESP_SDR_TAU * i / LORA_COS_N));
	}
}

/* exp(j 2 pi ph / 2^32) in Q15, nearest table entry. */
static inline void lora_cs(const int16_t *tab, uint32_t phase, int32_t *cos_out, int32_t *sin_out)
{
	uint32_t i = (phase + (1U << 21)) >> 22;

	*cos_out = tab[i & (LORA_COS_N - 1)];
	*sin_out = tab[(i - 256U) & (LORA_COS_N - 1)];
}

/* Tap table: (phases + 1) x nt Q15 taps of the Kaiser (beta 8) windowed sinc, cutoff fc BW
 * (0.5: BW / 2), half width hw chips, for the fractional positions f / phases of the output
 * instant. */
static inline void lora_taps_init(int16_t *taps, double samples_per_chip, uint32_t tap_count, uint32_t stride_taps, uint32_t phases,
				  double half_width_chips, double cutoff, double off)
{
	const float beta = 8.0f;
	const double i0b = (double)esp_sdr_bessel_i0f(beta);

	for (uint32_t phase_index = 0; phase_index <= phases; phase_index++) {
		double fraction = off + (double)phase_index / phases;

		for (uint32_t tap_index = 0; tap_index < tap_count; tap_index++) {
			double tap_offset = (tap_index - fraction) / samples_per_chip;
			double kaiser_arg = 1.0 - (tap_offset / half_width_chips) * (tap_offset / half_width_chips);
			double window_value = 0.0, tap_value;
			long q;

			if (fabs(tap_offset) < half_width_chips) {
				window_value = (double)esp_sdr_bessel_i0f((float)((double)beta * sqrt(kaiser_arg < 0 ? 0 : kaiser_arg))) / i0b;
			}
			tap_value = 2.0 * cutoff * esp_sdr_sinc(2.0 * cutoff * tap_offset) * window_value / samples_per_chip;
			q = lrint(tap_value * 32768.0);
			taps[phase_index * stride_taps + tap_index] = (int16_t)(q > 32767 ? 32767 : (q < -32768 ? -32768 : q));
		}
		for (uint32_t tap_index = tap_count; tap_index < stride_taps; tap_index++) {
			taps[phase_index * stride_taps + tap_index] = 0;
		}
	}
}

/* The bit reversal of the low 8 bits, for lora_bitrev(): two lookups instead of about 25 instructions.
 * One definition (lora_phy.c): read only, in the flash cache like the other tables of the library. */
extern const uint8_t lora_brt[256];

static inline __attribute__((always_inline)) uint32_t lora_bitrev(uint32_t value, uint32_t bits)
{
	/* the reversal over 16 bits (bits <= 16), then the top bits; 17 to 32 bits by halves */
	if (bits <= 16U) {
		const uint32_t reversed_low = ((uint32_t)lora_brt[value & 0xFFU] << 8) | lora_brt[(value >> 8) & 0xFFU];

		return bits == 0U ? 0U : reversed_low >> (16U - bits);
	}
	value = ((uint32_t)lora_brt[value & 0xFFU] << 24) | ((uint32_t)lora_brt[(value >> 8) & 0xFFU] << 16) |
	    ((uint32_t)lora_brt[(value >> 16) & 0xFFU] << 8) | lora_brt[value >> 24];
	return value >> (32U - bits);
}

#ifdef LORA_FFT_DIF
/* The esp-dsp table: cos, sin of 2 pi r / n for entry i < n / 2, r = i bit reversed over
 * log2(n) - 1 bits (as apps/link/src/ofdm.c builds it); group g of a stage reads entry g. */
static inline void lora_tw_init(int16_t *twiddles, uint32_t point_count)
{
	uint32_t bits = 31U - (uint32_t)__builtin_clz(point_count);

	for (uint32_t i = 0; i < point_count / 2; i++) {
		uint32_t reversed_index = lora_bitrev(i, bits - 1U);

		twiddles[2 * i] = (int16_t)lrint(32767.0 * cos(ESP_SDR_TAU * reversed_index / point_count));
		twiddles[2 * i + 1] = (int16_t)lrint(32767.0 * sin(ESP_SDR_TAU * reversed_index / point_count));
	}
}
#else
static inline void lora_tw_init(int16_t *twiddles, uint32_t point_count)
{
	for (uint32_t j = 0; j < point_count / 2; j++) {
		twiddles[2 * j] = (int16_t)lrint(32767.0 * cos(ESP_SDR_TAU * j / point_count));
		twiddles[2 * j + 1] = (int16_t)lrint(-32767.0 * sin(ESP_SDR_TAU * j / point_count));
	}
}
#endif

/* Chirp phase of chip k in units of 1/(2N) cycle: k (k - N) / (2N) mod 1, as the reference's
 * ph = -k/2 + k^2 / (2N). */
static inline void lora_chirp_init(uint16_t *chirp, uint32_t chip_count)
{
	for (uint32_t k = 0; k < chip_count; k++) {
		int64_t phase_2n = (int64_t)k * ((int64_t)k - (int64_t)chip_count);

		phase_2n %= (int64_t)(2 * chip_count);
		if (phase_2n < 0) {
			phase_2n += 2 * chip_count;
		}
		chirp[k] = (uint16_t)phase_2n;
	}
}

/*
 * Radix 2 decimation in time FFT of n int16 complex points (interleaved), the input in bit
 * reversed order, scaled by 1/2 per stage (rounded), so the output is the DFT / n.
 */
static inline void lora_fft_i16(int16_t *data, uint32_t point_count, const int16_t *twiddles)
{
	for (uint32_t span = 2; span <= point_count; span <<= 1) {
		uint32_t half = span >> 1, step = point_count / span;

		for (uint32_t k = 0; k < point_count; k += span) {
			for (uint32_t j = 0; j < half; j++) {
				int32_t twiddle_re = twiddles[2 * j * step], twiddle_im = twiddles[2 * j * step + 1];
				int16_t *top = &data[2 * (k + j)], *bottom = &data[2 * (k + j + half)];
				int32_t rotated_re = ((int32_t)bottom[0] * twiddle_re - (int32_t)bottom[1] * twiddle_im + 16384) >> 15;
				int32_t rotated_im = ((int32_t)bottom[0] * twiddle_im + (int32_t)bottom[1] * twiddle_re + 16384) >> 15;
				int32_t top_re = top[0], top_im = top[1];

				top[0] = lora_sat16((top_re + rotated_re + 1) >> 1);
				top[1] = lora_sat16((top_im + rotated_im + 1) >> 1);
				bottom[0] = lora_sat16((top_re - rotated_re + 1) >> 1);
				bottom[1] = lora_sat16((top_im - rotated_im + 1) >> 1);
			}
		}
	}
}

#if defined(LORA_FFT_DIF_EMU)
/* LORA_FFT_FLOOR: floor instead of rounding in every stage, as the S3's kernel does (the bias of
 * fft_bias_cal() in lora_phy.c), to test that on the host. */
#ifdef LORA_FFT_FLOOR
#define LORA_FFT_RND 0
#else
#define LORA_FFT_RND 1
#endif
/* The esp-dsp kernel's algorithm in C: natural order in, bit reversed out, scaled by 1/2 per
 * stage, group g of a stage uses table entry g (forward transform: b times conj(w)). */
static inline void lora_fft_dif_i16(int16_t *data, uint32_t point_count, const int16_t *twiddles)
{
	for (uint32_t half = point_count / 2, groups = 1; half > 0; half >>= 1, groups <<= 1) {
		for (uint32_t group = 0; group < groups; group++) {
			int32_t twiddle_re = twiddles[2 * group], twiddle_im = twiddles[2 * group + 1];

			for (uint32_t i = 0; i < half; i++) {
				int16_t *top = &data[2 * (2 * group * half + i)], *bottom = top + 2 * half;
				int32_t rotated_re = ((int32_t)bottom[0] * twiddle_re + (int32_t)bottom[1] * twiddle_im + 16384 * LORA_FFT_RND) >> 15;
				int32_t rotated_im = ((int32_t)bottom[1] * twiddle_re - (int32_t)bottom[0] * twiddle_im + 16384 * LORA_FFT_RND) >> 15;
				int32_t top_re = top[0], top_im = top[1];

				top[0] = lora_sat16((top_re + rotated_re + LORA_FFT_RND) >> 1);
				top[1] = lora_sat16((top_im + rotated_im + LORA_FFT_RND) >> 1);
				bottom[0] = lora_sat16((top_re - rotated_re + LORA_FFT_RND) >> 1);
				bottom[1] = lora_sat16((top_im - rotated_im + LORA_FFT_RND) >> 1);
			}
		}
	}
}
#endif

#if defined(LORA_PHY_PIE_FFT)
/* lora_fft_pie.c: the vector unit enabled, interrupts off for the transform. data is 16 byte
 * aligned. */
void lora_fft_pie(int16_t *x, uint32_t n, const int16_t *tw);
/* The same inside lora_pie_begin()/lora_pie_end() (the vector unit is on and interrupts are off already). */
void lora_fft_pie_held(int16_t *x, uint32_t n, const int16_t *tw);
#endif

static inline void lora_fft(int16_t *data, uint32_t point_count, const int16_t *twiddles)
{
#if defined(LORA_PHY_PIE_FFT)
	lora_fft_pie(data, point_count, twiddles);
#elif defined(LORA_FFT_DIF_EMU)
	lora_fft_dif_i16(data, point_count, twiddles);
#else
	lora_fft_i16(data, point_count, twiddles);
#endif
}

/*
 * The halfband decimator (lora_phy.c, kernel lora_pie_hb): 23 taps h[0..22], the nonzero ones at the
 * even indices (tab[0..11] = h[0], h[2] .. h[22]) and the centre h[11] (tab[12]). The input samples
 * (complex, I and Q interleaved) of even and of odd index are kept apart: E[p] = x[2 p], O[p] = x[2 p + 1].
 * Output m is the filter over x[2 m - 22 .. 2 m]: tab[k] E[m - 11 + k] (k < 12) and tab[12] O[m - 6]. In
 * the scratch arrays the first new even sample is at index LORA_HB_HE and the first new odd one at
 * LORA_HB_HO, so with e and o at the scratch index of output j: tab[k] e[j + 1 + k], tab[12] o[j + 2].
 * Each part is the sum floored, shifted by 15 and saturated (no rounding: the DC remover that follows
 * takes the half LSB out). The sum is exact in 32 bits: the taps' absolute sum is 51.9 k, times 32768
 * is below 2^31.
 */
#define LORA_HB_TAPS 23U
#define LORA_HB_HE   12U
#define LORA_HB_HO   8U
static inline void lora_hb_one(const int16_t *even, const int16_t *odd, const int16_t *tab, int16_t *out)
{
	for (uint32_t component = 0; component < 2U; component++) {
		int32_t acc = tab[12] * (int32_t)odd[4U + component];

		for (uint32_t k = 0; k < 12U; k++) {
			acc += tab[k] * (int32_t)even[2U * (k + 1U) + component];
		}
		acc >>= 15;
		out[component] = (int16_t)(acc > 32767 ? 32767 : (acc < -32768 ? -32768 : acc));
	}
}

#if defined(LORA_PHY_PIE_KERN)
/* lora_pie.S (the vector unit, interrupts off between begin and end), see there. */
#if !defined(LORA_PHY_PIE_HOST)
unsigned int lora_pie_begin(void);
void lora_pie_end(unsigned int key);
#endif
void lora_pie_rs(const int16_t *xi, const int16_t *xq, const int16_t *h, uint32_t nvec, int16_t *oi,
		 int16_t *oq);
/* The input history's size in samples (the planes are mirrored: 2 LORA_HBUF each; lora_pie_rs_g
 * takes the index mod 512). */
#define LORA_HBUF 512U
/*
 * lora_pie_rs_g's job: resampler outputs from position pos in steps of step, until nmax of them
 * are done or pos is past pmax (signed difference, so the span stays below 512 samples). pos and
 * n are results too.
 */
struct lora_pie_rsg {
	uint32_t pos, step; /* index mod 1024 << 22 | 22 bit fraction; in and out (pos) */
	uint32_t pmax, nmax;
	const int16_t *hbi, *hbq, *taps;
	uint32_t nvec;
	int16_t *oi, *oq;
	uint32_t n;
};
void lora_pie_rs_g(struct lora_pie_rsg *job);
/* lora_pie_fe's job. */
struct lora_pie_fe_job {
	const int16_t *iq;
	uint32_t blocks;
	int16_t *hbi, *hbq;
	uint32_t flags; /* bit 0: invert Q, bit 1: rotate */
	uint32_t ph, ph_step; /* the first block's phase, the step of a block (8 samples) */
	const int16_t *cos_tab;
	const int16_t *consts; /* XLP, XLN, KI, KQ, G, C8, S8: 8 int16 each, 16 byte aligned */
	uint32_t mirror; /* every block is stored a second time this many samples further (0: in place) */
};
void lora_pie_fe(const struct lora_pie_fe_job *job);
/*
 * lora_pie_hb's job, two steps in one call. 1: nb blocks of 8 input samples (x: interleaved I, Q, any 4
 * byte alignment, reads up to 32 bytes past the last block) are split into the 4 even and the 4 odd
 * samples of the block: the evens to e, the odds to o (16 byte aligned, 16 bytes a block). 2: ng groups
 * of 4 outputs from the scratch arrays ein and oin (16 byte aligned, the window of output 0, see
 * lora_hb_one): out (16 byte aligned) gets 4 samples, I and Q interleaved, a group. taps: lora_hb_one's
 * table, 16 byte aligned.
 */
struct lora_pie_hb_job {
	const int16_t *x;
	uint32_t nb;
	int16_t *e, *o;
	uint32_t ng;
	const int16_t *ein, *oin;
	int16_t *out;
	const int16_t *taps;
};
void lora_pie_hb(const struct lora_pie_hb_job *job);
/* n blocks of 8 samples of two planes (16 byte aligned) to the history and its mirror 512 on. */
void lora_pie_cp(const int16_t *si, const int16_t *sq, int16_t *di, int16_t *dq, uint32_t n);
/* The sum of re^2 + im^2 over n bins of an interleaved int16 spectrum (16 byte aligned, n a
 * multiple of 4), exact up to 2^31 - 1 and that beyond; within lora_pie_begin(). */
uint32_t lora_pie_powsum(const int16_t *x, uint32_t n);
/* The same result, vector coarse pass: 16 byte aligned, n a multiple of 32, 0 < sum < 2^31 - 1 the powsum. */
uint64_t lora_pie_pkscanv(const int16_t *x, uint32_t n, uint32_t sum);
uint64_t lora_pie_pkscan(const int16_t *x, uint32_t n);
/* The strongest bin by a coarse power (one vector pass, see lora_pie.S): x 16 byte aligned, n a multiple of 8,
 * 0 < sum < 2^31 - 1 the powsum. */
uint32_t lora_pie_pkidx(const int16_t *x, uint32_t n, uint32_t sum);
void lora_pie_wdot(const int16_t *xi, const int16_t *xq, const int16_t *row, uint32_t n,
		   int16_t *zi, int16_t *zq);
void lora_pie_dechirp(const int16_t *zi, const int16_t *zq, const int16_t *cc, const int16_t *cs,
		      int16_t *out, uint32_t n_up);
/* The same on samples of any 2 byte alignment (the ring in place), reading up to 8 samples past n. */
void lora_pie_dechirp_u(const int16_t *xi, const int16_t *xq, const int16_t *cc, const int16_t *cs,
			int16_t *out, uint32_t n_up);

/* lora_pie_model.c: each kernel in C, bit for bit (`slora pietest` compares them on the board). */
void lora_pie_rs_model(const int16_t *xi, const int16_t *xq, const int16_t *h, uint32_t nvec,
		       int16_t *oi, int16_t *oq);
void lora_pie_rs_g_model(struct lora_pie_rsg *job);
void lora_pie_wdot_model(const int16_t *xi, const int16_t *xq, const int16_t *row, uint32_t n,
			 int16_t *zi, int16_t *zq);
void lora_pie_dechirp_model(const int16_t *zi, const int16_t *zq, const int16_t *cc,
			    const int16_t *cs, int16_t *out, uint32_t n_up);
void lora_pie_dechirp_u_model(const int16_t *xi, const int16_t *xq, const int16_t *cc,
			      const int16_t *cs, int16_t *out, uint32_t n_up);
void lora_pie_fe_model(const struct lora_pie_fe_job *job);
void lora_pie_cp_model(const int16_t *si, const int16_t *sq, int16_t *di, int16_t *dq, uint32_t n);
void lora_pie_hb_model(const struct lora_pie_hb_job *job);
uint32_t lora_pie_powsum_model(const int16_t *x, uint32_t n);
uint64_t lora_pie_pkscan_model(const int16_t *x, uint32_t n);
uint32_t lora_pie_pkidx_model(const int16_t *x, uint32_t n, uint32_t sum);
uint64_t lora_pie_pkscanv_model(const int16_t *x, uint32_t n, uint32_t sum);

#if defined(LORA_PHY_PIE_HOST)
/* The host: the models in place of the kernels (no vector unit, nothing to switch off). */
#define lora_pie_rs lora_pie_rs_model
#define lora_pie_rs_g lora_pie_rs_g_model
#define lora_pie_wdot lora_pie_wdot_model
#define lora_pie_dechirp lora_pie_dechirp_model
#define lora_pie_dechirp_u lora_pie_dechirp_u_model
#define lora_pie_fe lora_pie_fe_model
#define lora_pie_cp lora_pie_cp_model
#define lora_pie_hb lora_pie_hb_model
#define lora_pie_powsum lora_pie_powsum_model
#define lora_pie_pkscan lora_pie_pkscan_model
#define lora_pie_pkidx lora_pie_pkidx_model
#define lora_pie_pkscanv lora_pie_pkscanv_model
static inline unsigned int lora_pie_begin(void)
{
	return 0;
}
static inline void lora_pie_end(unsigned int key)
{
	(void)key;
}
#endif
#endif

/* Taps per phase lora_window can take (the second interpolator has 14). */
#define LORA_WIN_MAX_TAPS 16U
/* Chips of a window the vector path takes in one chunk (and the size of its scratch planes). */
#define LORA_WIN_ZCH 128U
/* From this many chips on a window yields once more after its FFT (no lock held, the output stays). */
#define LORA_YIELD_FFT_MIN_N 1024U

/* Window geometry and tables of one receiver. p0 stays double: a stream position needs more than
 * 24 bits; it is used once per window. */
struct lora_win {
	uint32_t n;		/* chips = FFT size */
	uint32_t nt;		/* taps per phase */
	uint32_t phases;
	int64_t step_q;		/* samples per chip, Q32 */
	int64_t hwr_q;		/* half filter width in samples, Q32 */
	float bw_f;
	const int16_t *taps;
	const uint16_t *chirp;
	const int16_t *cos_tab;
	const int16_t *tw;
	uint32_t ld;		/* taps per phase as stored (nt rounded up to 16) */
	const int16_t *ring_i, *ring_q; /* planar int16 */
	int16_t *zi, *zq;	/* scratch planes, LORA_WIN_ZCH chips (or n if less) each */
	const int16_t *cc, *cs;	/* the chirp's cos and sin, Q15, n each */
	const int16_t *rcc, *rcs; /* the same with the ramp of cfo_hz in them (for this direction), or NULL */
	uint32_t cap;		/* ring size in samples */
	uint64_t n_in;		/* samples written so far */
	uint32_t sf;
	bool delta0;		/* the taps of phase 0 are the identity (centre tap 1, the rest 0): a window on a whole chip is the ring */
	void (*yield)(void *ctx); /* optional: called between the chunks of a window */
	void *yield_ctx;
};

/* The taps of a chip at the edge of the stream or the ring (before the start, past the end, across
 * the ring's wrap): zeros outside, the ring wrapped. Not inline: the common chip does not come here. */
static __attribute__((noinline)) void lora_win_edge(const struct lora_win *win, int16_t *tmp,
						    int64_t base_sample, uint32_t pos)
{
	for (uint32_t i = 0; i < win->nt; i++) {
		int64_t stream_pos = base_sample + i;

		if (stream_pos < 0 || stream_pos >= (int64_t)win->n_in) {
			tmp[2 * i] = 0;
			tmp[2 * i + 1] = 0;
		} else {
			uint32_t ring_pos = pos + i;

			if (ring_pos >= win->cap) {
				ring_pos -= win->cap;
			}
			tmp[2 * i] = win->ring_i[ring_pos];
			tmp[2 * i + 1] = win->ring_q[ring_pos];
		}
	}
}

/*
 * lora_pie_wdot over the chip ring for cn outputs (a multiple of 8) from ring index base < cap: the
 * outputs whose 9 taps lie in the ring before its end directly, the 8 to 24 around the wrap from a
 * small contiguous copy, those after it directly from the ring's start. (A window across the wrap was
 * the scalar path: 270 cycles a chip, a tenth of the windows.)
 */
#if defined(LORA_PHY_PIE_KERN) && defined(LORA_FFT_DIF)
static inline void lora_wdot_ring(const struct lora_win *win, uint32_t base, const int16_t *row,
				  uint32_t count, int16_t *out_i, int16_t *out_q)
{
	const uint32_t cap = win->cap, tap_count = win->nt;

	if (base + count + tap_count <= cap) {
		lora_pie_wdot(win->ring_i + base, win->ring_q + base, row, count, out_i, out_q);
	} else {
		const uint32_t left = cap - base; /* samples before the wrap */
		const uint32_t head_count = left >= tap_count ? (left - tap_count + 1U) & ~7U : 0U;
		uint32_t tail_start = (left + 7U) & ~7U;

		if (tail_start > count) {
			tail_start = count;
		}
		if (head_count > 0U) {
			lora_pie_wdot(win->ring_i + base, win->ring_q + base, row, head_count, out_i, out_q);
		}
		if (tail_start > head_count) {
			int16_t copy_i[64] __attribute__((aligned(16))), copy_q[64] __attribute__((aligned(16)));
			const uint32_t copy_count = tail_start - head_count, len = copy_count + tap_count + 16U;

			for (uint32_t j = 0; j < len && j < 64U; j++) {
				uint32_t idx = base + head_count + j;

				idx = idx >= cap ? idx - cap : idx;
				copy_i[j] = win->ring_i[idx];
				copy_q[j] = win->ring_q[idx];
			}
			lora_pie_wdot(copy_i, copy_q, row, copy_count, out_i + head_count, out_q + head_count);
		}
		if (count > tail_start) {
			lora_pie_wdot(win->ring_i + (base + tail_start - cap), win->ring_q + (base + tail_start - cap), row,
				      count - tail_start, out_i + tail_start, out_q + tail_start);
		}
	}
}
#endif

/* The window of the vector kernels: all of it lies in the ring, with no ramp or with a ramp table. */
#if defined(LORA_PHY_PIE_KERN) && defined(LORA_FFT_DIF)
static ALWAYS_INLINE void lora_window_vector(const struct lora_win *win, uint32_t pos, uint32_t tap_frac,
					     int32_t hwr_i, uint32_t dphi, bool upchirp, int16_t *out)
{
	const uint32_t chip_count = win->n, tap_count = win->nt, cap = win->cap;

	/* The whole window in the ring, no ramp: the interpolation has one phase (the chip step
	 * is 1), a filter over the ring; then the dechirp by a table. Vector kernels, in
	 * chunks so that interrupts are not off for long. */
	int16_t row[40] __attribute__((aligned(16)));
	const uint32_t phase_index = (tap_frac > 0xFFFFFFFFU - (1U << 24)) ? 128U : (tap_frac + (1U << 24)) >> 25;
	const int16_t *taps_row = win->taps + (size_t)phase_index * win->ld;

	/* A window on a whole chip (phase 0, the detect state's): the ring is the chip stream, the
	 * dechirp reads it in place (no interpolation: 12 cycles a chip less) if it does not wrap. */
	const bool raw = phase_index == 0U && win->delta0 && pos + (uint32_t)hwr_i + chip_count <= cap;

	if (!raw) {
		memset(row, 0, sizeof(row));
		for (uint32_t i = 0; i < tap_count; i++) {
			row[8U + i] = taps_row[i];
		}
	}
	bool fft_done = false;

	for (uint32_t chunk_start = 0; chunk_start < chip_count; chunk_start += LORA_WIN_ZCH) {
		const uint32_t chunk_count = chip_count - chunk_start < LORA_WIN_ZCH ? chip_count - chunk_start : LORA_WIN_ZCH;
		unsigned int key = lora_pie_begin();

		if (raw) {
			const uint32_t src = pos + (uint32_t)hwr_i + chunk_start;

			lora_pie_dechirp_u(win->ring_i + src, win->ring_q + src,
					   (dphi ? win->rcc : win->cc) + chunk_start,
					   (dphi ? win->rcs : win->cs) + chunk_start, out + 2U * chunk_start,
					   chunk_count | (upchirp ? 0x80000000U : 0U));
		} else {
			lora_wdot_ring(win, pos + chunk_start >= cap ? pos + chunk_start - cap : pos + chunk_start, row, chunk_count,
				       win->zi, win->zq);
			lora_pie_dechirp(win->zi, win->zq, (dphi ? win->rcc : win->cc) + chunk_start,
					 (dphi ? win->rcs : win->cs) + chunk_start, out + 2U * chunk_start,
					 chunk_count | (upchirp ? 0x80000000U : 0U));
		}
#if defined(LORA_PHY_PIE_FFT)
		if (chunk_start + chunk_count >= chip_count) {
			/* the last chunk: the FFT under the same lock (a lock and the unit's enable less) */
			LORA_PROF_LEAVE();
			LORA_PROF_ENTER(2); /* LORA_PROF_FFT */
			lora_fft_pie_held(out, chip_count, win->tw);
			lora_pie_end(key);
			fft_done = true;
			break;
		}
#endif
		lora_pie_end(key);
		if (win->yield != NULL && chunk_start + chunk_count < chip_count) {
			win->yield(win->yield_ctx);
		}
	}
	if (fft_done) {
		LORA_PROF_LEAVE();
	} else {
		LORA_PROF_LEAVE();
		LORA_PROF_ENTER(2); /* LORA_PROF_FFT */
		lora_fft(out, chip_count, win->tw);
		LORA_PROF_LEAVE();
	}
	/* The dechirp floors its products (mean -1/2 each): the sum of two of them is a constant
	 * -1 in the real part of every chip (up) or the imaginary part (down), and the FFT, scaled
	 * by 1/n, puts it into bin 0 (stored first) as -1: put it back, or bin 0 is favoured by
	 * a LSB in noise. */
	if (upchirp) {
		out[0] = lora_sat16((int32_t)out[0] + 1);
	} else {
		out[1] = lora_sat16((int32_t)out[1] + 1);
	}
	/* A big FFT is a stretch of its own: drain the input ring (out is not touched by it). */
	if (win->yield != NULL && chip_count >= LORA_YIELD_FFT_MIN_N) {
		win->yield(win->yield_ctx);
	}
}
#endif

/* The resampler output of one chip: the taps over the ring, or over a copy of the ring's edge in tmp. */
static ALWAYS_INLINE void lora_window_resample_chip(const struct lora_win *win, int16_t *tmp, int64_t base_sample,
						    uint32_t pos, bool all_in, const int16_t *taps_row,
						    uint32_t phase_index, int32_t *resampled_re,
						    int32_t *resampled_im)
{
	const uint32_t tap_count = win->nt, cap = win->cap;
	const int32_t hwr_i = (int32_t)(win->hwr_q >> 32);
	int32_t acc_re = 16384, acc_im = 16384;

	if (all_in && pos + tap_count <= cap) {
		const int16_t *src_i = win->ring_i + pos, *src_q = win->ring_q + pos;

		for (uint32_t i = 0; i < tap_count; i++) {
			acc_re += (int32_t)src_i[i] * taps_row[i];
			acc_im += (int32_t)src_q[i] * taps_row[i];
		}
	} else {
		lora_win_edge(win, tmp, base_sample, pos);
		for (uint32_t i = 0; i < tap_count; i++) {
			acc_re += (int32_t)tmp[2 * i] * taps_row[i];
			acc_im += (int32_t)tmp[2 * i + 1] * taps_row[i];
		}
	}
	*resampled_re = lora_sat16(acc_re >> 15);
	*resampled_im = lora_sat16(acc_im >> 15);
	if (phase_index == 0U && win->delta0) {
		/* the identity: the vector path above reads the ring itself */
		const bool in_ring = all_in && pos + tap_count <= cap;

		*resampled_re = in_ring ? win->ring_i[pos + (uint32_t)hwr_i] : tmp[2 * hwr_i];
		*resampled_im = in_ring ? win->ring_q[pos + (uint32_t)hwr_i] : tmp[2 * hwr_i + 1];
	}
}

/* The chips one by one in scalar code: the resampler taps of the chip, the dechirp, the store. */
static ALWAYS_INLINE void lora_window_scalar(const struct lora_win *win, int64_t int_pos, uint32_t tap_frac,
					     int32_t tap_int, uint32_t pos, bool all_in, bool upchirp,
					     uint32_t dphi, int16_t *out)
{
	const uint32_t chip_count = win->n, cap = win->cap;
	const uint32_t step_f = (uint32_t)win->step_q;
	const int32_t step_i = (int32_t)(win->step_q >> 32);
	const uint32_t shift = 31U - win->sf;
	int16_t tmp[2 * LORA_WIN_MAX_TAPS];
	uint32_t ph_ramp = 0;
	int32_t prev = tap_int;
	uint32_t rev = 0;

	for (uint32_t k = 0; k < chip_count; k++) {
		uint32_t phase_index = (tap_frac + (1U << 24)) >> 25; /* 0..128 */
		/* the +2^24 can carry out of 32 bits: then the phase is 128 of this integer position */
		const int16_t *taps_row;
		int32_t resampled_re, resampled_im, cos_value, sin_value, mix_re, mix_im;
		uint32_t phase;

		if (tap_frac > 0xFFFFFFFFU - (1U << 24)) {
			phase_index = 128U;
		}
		taps_row = win->taps + (size_t)phase_index * win->ld;
		pos += (uint32_t)(tap_int - prev);
		while (pos >= cap) {
			pos -= cap;
		}
		prev = tap_int;
		lora_window_resample_chip(win, tmp, int_pos + tap_int, pos, all_in, taps_row, phase_index,
					 &resampled_re, &resampled_im);

		phase = (uint32_t)win->chirp[k] << shift;
		phase = (upchirp ? 0U - phase : phase) + ph_ramp;
		ph_ramp += dphi;
		lora_cs(win->cos_tab, phase, &cos_value, &sin_value);
		mix_re = lora_sat16((resampled_re * cos_value - resampled_im * sin_value + 16384) >> 15);
		mix_im = lora_sat16((resampled_re * sin_value + resampled_im * cos_value + 16384) >> 15);
#ifdef LORA_FFT_DIF
		out[2 * k] = (int16_t)mix_re;
		out[2 * k + 1] = (int16_t)mix_im;
#else
		out[2 * rev] = (int16_t)mix_re;
		out[2 * rev + 1] = (int16_t)mix_im;

		/* bit reversed counter */
		{
			uint32_t bit = chip_count >> 1;

			while (bit && (rev & bit)) {
				rev ^= bit;
				bit >>= 1;
			}
			rev |= bit;
		}
#endif
		{
			uint32_t next_frac = tap_frac + step_f;

			tap_int += step_i + (int32_t)(next_frac < tap_frac);
			tap_frac = next_frac;
		}
		if (win->yield != NULL && (k & (LORA_WIN_ZCH - 1U)) == LORA_WIN_ZCH - 1U && k + 1U < chip_count) {
			win->yield(win->yield_ctx);
		}
	}
	(void)rev;
}

/*
 * Window of one symbol: resample the stream from sample position int_pos + frac_q32 / 2^32 (chip 0) to the
 * chip rate, dechirp (up: against an upchirp) with the carrier offset ramp, FFT into out (n
 * complex int16; with LORA_FFT_DIF bin k is stored at its bit reversed index, else at k; bin k is
 * chip rate frequency k / n). Samples before 0 and from n_in on are zero. No double here: the
 * position is an integer sample and a Q32 fraction, the steps along the window are added up.
 */
static inline void lora_window_q(const struct lora_win *win, int64_t int_pos, uint32_t frac_q32, bool upchirp,
				 float cfo_hz, int16_t *out)
{
	const uint32_t chip_count = win->n, tap_count = win->nt, cap = win->cap;
	const uint32_t hwr_f = (uint32_t)win->hwr_q;
	const int32_t hwr_i = (int32_t)(win->hwr_q >> 32);
	uint32_t dphi = cfo_hz == 0.0f ? 0U
		: (uint32_t)(int32_t)lora_roundf(-cfo_hz / win->bw_f * 4294967296.0f);
	/* t = frac_q32 - hwr_q + k step, as an integer and a Q32 fraction */
	uint32_t tap_frac = frac_q32 - hwr_f;
	int32_t tap_int = (int32_t)(frac_q32 < hwr_f ? -1 : 0) - hwr_i;
	uint32_t pos;
	int64_t base0 = int_pos + tap_int;
	/* last chip's integer position, for the whole window in range test */
	int64_t tlast = ((int64_t)frac_q32 - win->hwr_q) + (int64_t)(chip_count - 1U) * win->step_q;
	int64_t blast = int_pos + (tlast >> 32);
	bool all_in = base0 >= 0 && blast + (int64_t)tap_count <= (int64_t)win->n_in;

	LORA_PROF_ENTER(1); /* LORA_PROF_WIN */

	if ((uint64_t)base0 >> 32 == 0U) {
		/* the 64 bit remainder is a library call of a few hundred cycles; this is the common case */
		pos = (uint32_t)base0 % cap;
	} else {
		int64_t remainder = base0 % (int64_t)cap;

		pos = (uint32_t)(remainder < 0 ? remainder + cap : remainder);
	}
#if defined(LORA_PHY_PIE_KERN) && defined(LORA_FFT_DIF)
	if ((dphi == 0U || win->rcc != NULL) && all_in && chip_count + tap_count + 24U <= cap) {
		lora_window_vector(win, pos, tap_frac, hwr_i, dphi, upchirp, out);
		return;
	}
#endif
	lora_window_scalar(win, int_pos, tap_frac, tap_int, pos, all_in, upchirp, dphi, out);
	LORA_PROF_LEAVE();
	LORA_PROF_ENTER(2); /* LORA_PROF_FFT */
	lora_fft(out, chip_count, win->tw);
	LORA_PROF_LEAVE();
	if (win->yield != NULL && chip_count >= LORA_YIELD_FFT_MIN_N) {
		win->yield(win->yield_ctx);
	}
}

/* The same for a position in chips as a double (the states that are not per symbol). */
static inline void lora_window(const struct lora_win *win, double position_chips, bool upchirp, float cfo_hz,
			       int16_t *out)
{
	double ipd = floor(position_chips);
	int64_t frac_q32 = (int64_t)((position_chips - ipd) * 4294967296.0);

	if (frac_q32 >= 4294967296LL) {
		frac_q32 = 4294967295LL;
	}
	lora_window_q(win, (int64_t)ipd, (uint32_t)frac_q32, upchirp, cfo_hz, out);
}

/* Peak of a spectrum: bin as float (interpolated from the two neighbours), power, noise power
 * per bin (mean of the others without the 5 around the peak). */
struct lora_peak {
	float bin, pk, noise;
	float terr; /* timing error in chips, unbiased for every symbol, see lora_ref timing_err */
};

static inline uint32_t lora_pow(const int16_t *spectrum, uint32_t k)
{
	int32_t part_re = spectrum[2 * k], part_im = spectrum[2 * k + 1];

	return (uint32_t)(part_re * part_re) + (uint32_t)(part_im * part_im);
}

/* Below this many bins the scalar scan (12 cycles a bin) beats the vector pass (its exact second pass of a
 * 32 bin block is 600 cycles). */
#define LORA_PKV_MIN_N 128U

/* The coarse pass over all bins: the total power, the strongest bin's power (capped at 2^31 - 1) and its
 * storage index. */
struct lora_peak_scan {
	uint64_t sum;
	uint32_t best_power;
	uint32_t best_index;
};

static ALWAYS_INLINE void lora_peak_scan_bins(const int16_t *spectrum, uint32_t bin_count, float need,
					      struct lora_peak_scan *scan)
{
	uint64_t sum = 0;
	uint32_t best_power = 0, best_index = 0;
#if defined(LORA_PHY_PIE_KERN)
	bool pie_sum_ok = true;
	uint64_t vector_result = 0;
	bool vector_done = false;
	uint32_t vector_index = 0;
	bool vector_index_done = false;

	{
		unsigned int key = lora_pie_begin();
		uint32_t coarse_sum = lora_pie_powsum(spectrum, bin_count);

		/* the detect state (need > 0) takes the bin of the strongest coarse power: one vector pass */
		if (need > 0.0f && coarse_sum != 0U && coarse_sum < 0x7FFFFFFFU && (bin_count & 7U) == 0U) {
			vector_index = lora_pie_pkidx(spectrum, bin_count, coarse_sum);
			vector_index_done = true;
		} else if (coarse_sum != 0U && coarse_sum < 0x7FFFFFFFU && (bin_count & 31U) == 0U &&
			   bin_count >= LORA_PKV_MIN_N) {
			/* the strongest bin by the vector coarse pass (the scalar scan below is 12 cycles a bin) */
			vector_result = lora_pie_pkscanv(spectrum, bin_count, coarse_sum);
			vector_done = true;
		}
		lora_pie_end(key);
		sum = coarse_sum;
		if (coarse_sum == 0x7FFFFFFFU) {
			/* saturated: the loop below adds it up exactly (a strong peak) */
			sum = 0;
			pie_sum_ok = false;
		}
	}
	/*
	 * The strongest bin: the first of equal powers in storage order wins (with the bit reversed
	 * storage of the DIF FFT that is not always the lowest bin; equal powers of two bins are a
	 * clipped spectrum, a loss anyway). The power is capped at 2^31 - 1.
	 */
	{
		uint64_t scan_result;

		if (vector_index_done) {
			const uint32_t power = lora_pow(spectrum, vector_index);

			scan_result = (uint64_t)(power > 0x7FFFFFFFU ? 0x7FFFFFFFU : power) |
				      ((uint64_t)vector_index << 32);
		} else {
			scan_result = vector_done ? vector_result : lora_pie_pkscan(spectrum, bin_count);
		}

		best_power = (uint32_t)scan_result;
		best_index = (uint32_t)(scan_result >> 32);
		if (!pie_sum_ok) {
			for (uint32_t j = 0; j < bin_count; j++) {
				sum += lora_pow(spectrum, j);
			}
		}
	}
#else
	(void)need; /* only the vector arm reads it */
	{
		uint32_t running_best = 0;
		int32_t running_index = 0;

		for (uint32_t j = 0; j < bin_count; j++) {
			const int32_t part_re = spectrum[2U * j], part_im = spectrum[2U * j + 1U];
			uint32_t power = (uint32_t)(part_re * part_re) + (uint32_t)(part_im * part_im);
			int32_t power_gap;

			sum += power;
			power = power > 0x7FFFFFFFU ? 0x7FFFFFFFU : power;
			power_gap = (int32_t)(running_best - power);
			running_index = power_gap < 0 ? (int32_t)j : running_index;
			running_best = power_gap < 0 ? power : running_best;
		}
		best_power = running_best;
		best_index = (uint32_t)running_index;
	}
#endif
	scan->sum = sum;
	scan->best_power = best_power;
	scan->best_index = best_index;
}

/* The parabola through the peak and its two neighbours, as an offset in bins (-0.5 to 0.5). */
static ALWAYS_INLINE float lora_peak_interpolate(const int16_t *spectrum, uint32_t x_bk, uint32_t x_km,
						 uint32_t x_kp)
{
	float delta = 0.0f;
	const float curv_re = (float)(2 * spectrum[2 * x_bk] - spectrum[2 * x_km] - spectrum[2 * x_kp]);
	const float curv_im = (float)(2 * spectrum[2 * x_bk + 1] - spectrum[2 * x_km + 1] - spectrum[2 * x_kp + 1]);
	const float slope_re = (float)(spectrum[2 * x_km] - spectrum[2 * x_kp]);
	const float slope_im = (float)(spectrum[2 * x_km + 1] - spectrum[2 * x_kp + 1]);
	const float den2 = curv_re * curv_re + curv_im * curv_im;

	if (den2 > 0.0f) {
		delta = (slope_re * curv_re + slope_im * curv_im) * lora_recipf2(den2);
		delta = delta > 0.5f ? 0.5f : (delta < -0.5f ? -0.5f : delta);
	}
	return delta;
}

/* A timing error eps moves the peak by cos(2 pi k / N) eps only and the neighbour sum by
 * Im((X[k-1] + X[k+1]) / X[k]) = -2 sin(2 pi k / N) eps: the inverse variance weighted
 * combination is unbiased for every symbol. */
static ALWAYS_INLINE float lora_peak_timing_error(const int16_t *spectrum, uint32_t x_bk, uint32_t x_km,
						  uint32_t x_kp, uint32_t best_bin, uint32_t bin_count)
{
	float peak_re = (float)spectrum[2 * x_bk], peak_im = (float)spectrum[2 * x_bk + 1];
	float mag_squared = peak_re * peak_re + peak_im * peak_im;
	float sum_re = (float)(spectrum[2 * x_km] + spectrum[2 * x_kp]);
	float sum_im = (float)(spectrum[2 * x_km + 1] + spectrum[2 * x_kp + 1]);
	float diff_re = (float)(spectrum[2 * x_km] - spectrum[2 * x_kp]);
	float diff_im = (float)(spectrum[2 * x_km + 1] - spectrum[2 * x_kp + 1]);
	const float recip_mag = lora_recipf(mag_squared);
	float along_peak = (diff_re * peak_re + diff_im * peak_im) * (0.5f * recip_mag);
	float across_peak = (sum_im * peak_re - sum_re * peak_im) * recip_mag;
	float phi = 6.2831853f * (float)best_bin * lora_recipf((float)bin_count);
	float sin_phi = lora_sinf(phi);
	float cos_phi = lora_sinf(phi + 1.57079633f > 6.28318531f ? phi - 4.71238898f : phi + 1.57079633f);

	return (cos_phi * along_peak - sin_phi * across_peak) * lora_recipf(1.0f + sin_phi * sin_phi);
}

/* single precision only (the LX7 FPU has no double). spectrum is the FFT output: natural order, or with
 * LORA_FFT_DIF bit reversed (bin k at lora_bitrev(k)); the peak is the first maximum in storage
 * order (with DIF not always the lowest k: ties are a clipped spectrum, a loss anyway). */
static inline void lora_peak_find_t(const int16_t *spectrum, uint32_t bin_count, bool want_terr, float need,
				    struct lora_peak *peak)
{
	struct lora_peak_scan scan;
	float delta;
	uint32_t best_bin, bin_prev, bin_next;
	uint64_t excl = 0;
	uint32_t x_km, x_kp, x_bk;
#ifdef LORA_FFT_DIF
	const uint32_t bits = 31U - (uint32_t)__builtin_clz(bin_count);
#define LORA_POS(k) lora_bitrev((k), bits)
#else
#define LORA_POS(k) (k)
#endif

	lora_peak_scan_bins(spectrum, bin_count, need, &scan);
	best_bin = scan.best_index;
#ifdef LORA_FFT_DIF
	/* best_bin is a storage index here; the natural bin */
	{
		uint32_t nat = lora_bitrev(best_bin, bits);

		x_bk = best_bin;
		best_bin = nat;
	}
#else
	x_bk = best_bin;
#endif
	bin_prev = (best_bin + bin_count - 1) & (bin_count - 1);
	bin_next = (best_bin + 1) & (bin_count - 1);
	x_km = LORA_POS(bin_prev);
	x_kp = LORA_POS(bin_next);
	/* the peak and its 4 neighbours (bin_count >= 8): the three known positions and the two outer ones */
	excl = (uint64_t)lora_pow(spectrum, x_bk) + lora_pow(spectrum, x_km) + lora_pow(spectrum, x_kp) +
	       lora_pow(spectrum, LORA_POS((best_bin + 2U) & (bin_count - 1U))) +
	       lora_pow(spectrum, LORA_POS((best_bin + bin_count - 2U) & (bin_count - 1U)));
	peak->pk = (float)scan.best_power;
	{
		const uint64_t rest = scan.sum - excl;

		/* 32 bit conversions are the cheap ones: the sum without the peak is below 2^32 in all but the
		 * loudest spectra */
		peak->noise = ((rest >> 32) ? (float)rest : (float)(uint32_t)rest) *
			      lora_recipf2((float)(bin_count - 5));
	}
	if (need > 0.0f && !(peak->noise > 0.0f && peak->pk >= 0.99f * need * peak->noise)) {
		/* the detect state: not a preamble symbol, nobody reads the bin or the timing error */
		peak->bin = 0.0f;
		peak->terr = 0.0f;
		return;
	}
	delta = lora_peak_interpolate(spectrum, x_bk, x_km, x_kp);
	peak->terr = 0.0f;
	if (want_terr && (spectrum[2 * x_bk] != 0 || spectrum[2 * x_bk + 1] != 0)) {
		peak->terr = lora_peak_timing_error(spectrum, x_bk, x_km, x_kp, best_bin, bin_count);
	}
	peak->bin = (float)best_bin + delta;
	if (peak->bin < 0.0f) {
		peak->bin += (float)bin_count;
	}
	if (peak->bin >= (float)bin_count) {
		peak->bin -= (float)bin_count;
	}
#undef LORA_POS
}

/* The same with the timing error (a payload symbol's tracker); the other states leave it out: the
 * sines and the divisions are a third of the peak search at SF5. */
static inline void lora_peak_find(const int16_t *spectrum, uint32_t bin_count, struct lora_peak *peak)
{
	lora_peak_find_t(spectrum, bin_count, true, 0.0f, peak);
}

#endif /* LORA_DSP_H_ */
