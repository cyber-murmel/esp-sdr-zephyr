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
static inline float lora_roundf(float x)
{
	return x + (x < 0.0f ? -0.5f : 0.5f);
}

/* Round to nearest even without a library call (|x| < 2^22): the float adder does it. */
static inline float lora_rintf(float x)
{
	const float big = 8388608.0f;
	float y = x >= 0.0f ? (x + big) - big : (x - big) + big;

	return y;
}

/* 1 / x for a positive normal float without the division of the ROM (about 100 cycles a call): the
 * exponent trick and three Newton steps (relative error below 1e-7); lora_recipf2: two steps (2e-4),
 * for the interpolated bin and the noise power. */
static inline float lora_recipf2(float x)
{
	union {
		float f;
		uint32_t u;
	} v = { .f = x };
	float r;

	v.u = 0x7EF311C7U - v.u;
	r = v.f;
	r = r * (2.0f - x * r);
	r = r * (2.0f - x * r);
	return r;
}

static inline float lora_recipf(float x)
{
	union {
		float f;
		uint32_t u;
	} v = { .f = x };
	float r;

	v.u = 0x7EF311C7U - v.u;
	r = v.f;
	r = r * (2.0f - x * r);
	r = r * (2.0f - x * r);
	r = r * (2.0f - x * r);
	return r;
}

/* sin of an angle in [-2 pi, 2 pi] in float (error below 1e-6), no library. */
static inline float lora_sinf(float x)
{
	const float pi = 3.14159265f, tau = 6.28318531f, hpi = 1.57079633f;
	float x2;

	if (x > pi) {
		x -= tau;
	} else if (x < -pi) {
		x += tau;
	}
	if (x > hpi) {
		x = pi - x;
	} else if (x < -hpi) {
		x = -pi - x;
	}
	x2 = x * x;
	return x * (1.0f + x2 * (-1.6666667e-1f + x2 * (8.3333333e-3f + x2 * (-1.9841270e-4f +
		    x2 * (2.7557319e-6f + x2 * -2.5052108e-8f)))));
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
static inline int16_t lora_sat16(int32_t v)
{
	int32_t r;

	__asm__("clamps %0, %1, 15" : "=a"(r) : "a"(v));
	return (int16_t)r;
}
#else
static inline int16_t lora_sat16(int32_t v)
{
	return v > 32767 ? 32767 : (v < -32768 ? -32768 : (int16_t)v);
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
static inline void lora_cs(const int16_t *tab, uint32_t ph, int32_t *c, int32_t *s)
{
	uint32_t i = (ph + (1U << 21)) >> 22;

	*c = tab[i & (LORA_COS_N - 1)];
	*s = tab[(i - 256U) & (LORA_COS_N - 1)];
}

/* Tap table: (phases + 1) x nt Q15 taps of the Kaiser (beta 8) windowed sinc, cutoff fc BW
 * (0.5: BW / 2), half width hw chips, for the fractional positions f / phases of the output
 * instant. */
static inline void lora_taps_init(int16_t *taps, double r, uint32_t nt, uint32_t ld, uint32_t phases,
				  double hw, double fc, double off)
{
	const float beta = 8.0f;
	const double i0b = (double)esp_sdr_bessel_i0f(beta);

	for (uint32_t f = 0; f <= phases; f++) {
		double fq = off + (double)f / phases;

		for (uint32_t n = 0; n < nt; n++) {
			double tt = (n - fq) / r;
			double a = 1.0 - (tt / hw) * (tt / hw);
			double w = 0.0, h;
			long q;

			if (fabs(tt) < hw) {
				w = (double)esp_sdr_bessel_i0f((float)((double)beta * sqrt(a < 0 ? 0 : a))) / i0b;
			}
			h = 2.0 * fc * esp_sdr_sinc(2.0 * fc * tt) * w / r;
			q = lrint(h * 32768.0);
			taps[f * ld + n] = (int16_t)(q > 32767 ? 32767 : (q < -32768 ? -32768 : q));
		}
		for (uint32_t n = nt; n < ld; n++) {
			taps[f * ld + n] = 0;
		}
	}
}

/* The bit reversal of the low 8 bits, for lora_bitrev(): two lookups instead of about 25 instructions.
 * One definition (lora_phy.c): read only, in the flash cache like the other tables of the library. */
extern const uint8_t lora_brt[256];

static inline __attribute__((always_inline)) uint32_t lora_bitrev(uint32_t v, uint32_t bits)
{
	/* the reversal over 16 bits (bits <= 16), then the top bits; 17 to 32 bits by halves */
	if (bits <= 16U) {
		const uint32_t r = ((uint32_t)lora_brt[v & 0xFFU] << 8) | lora_brt[(v >> 8) & 0xFFU];

		return bits == 0U ? 0U : r >> (16U - bits);
	}
	v = ((uint32_t)lora_brt[v & 0xFFU] << 24) | ((uint32_t)lora_brt[(v >> 8) & 0xFFU] << 16) |
	    ((uint32_t)lora_brt[(v >> 16) & 0xFFU] << 8) | lora_brt[v >> 24];
	return v >> (32U - bits);
}

#ifdef LORA_FFT_DIF
/* The esp-dsp table: cos, sin of 2 pi r / n for entry i < n / 2, r = i bit reversed over
 * log2(n) - 1 bits (as apps/link/src/ofdm.c builds it); group g of a stage reads entry g. */
static inline void lora_tw_init(int16_t *tw, uint32_t n)
{
	uint32_t bits = 31U - (uint32_t)__builtin_clz(n);

	for (uint32_t i = 0; i < n / 2; i++) {
		uint32_t r = lora_bitrev(i, bits - 1U);

		tw[2 * i] = (int16_t)lrint(32767.0 * cos(ESP_SDR_TAU * r / n));
		tw[2 * i + 1] = (int16_t)lrint(32767.0 * sin(ESP_SDR_TAU * r / n));
	}
}
#else
static inline void lora_tw_init(int16_t *tw, uint32_t n)
{
	for (uint32_t j = 0; j < n / 2; j++) {
		tw[2 * j] = (int16_t)lrint(32767.0 * cos(ESP_SDR_TAU * j / n));
		tw[2 * j + 1] = (int16_t)lrint(-32767.0 * sin(ESP_SDR_TAU * j / n));
	}
}
#endif

/* Chirp phase of chip k in units of 1/(2N) cycle: k (k - N) / (2N) mod 1, as the reference's
 * ph = -k/2 + k^2 / (2N). */
static inline void lora_chirp_init(uint16_t *ch, uint32_t n)
{
	for (uint32_t k = 0; k < n; k++) {
		int64_t v = (int64_t)k * ((int64_t)k - (int64_t)n);

		v %= (int64_t)(2 * n);
		if (v < 0) {
			v += 2 * n;
		}
		ch[k] = (uint16_t)v;
	}
}

/*
 * Radix 2 decimation in time FFT of n int16 complex points (interleaved), the input in bit
 * reversed order, scaled by 1/2 per stage (rounded), so the output is the DFT / n.
 */
static inline void lora_fft_i16(int16_t *x, uint32_t n, const int16_t *tw)
{
	for (uint32_t m = 2; m <= n; m <<= 1) {
		uint32_t half = m >> 1, step = n / m;

		for (uint32_t k = 0; k < n; k += m) {
			for (uint32_t j = 0; j < half; j++) {
				int32_t wr = tw[2 * j * step], wi = tw[2 * j * step + 1];
				int16_t *a = &x[2 * (k + j)], *b = &x[2 * (k + j + half)];
				int32_t tr = ((int32_t)b[0] * wr - (int32_t)b[1] * wi + 16384) >> 15;
				int32_t ti = ((int32_t)b[0] * wi + (int32_t)b[1] * wr + 16384) >> 15;
				int32_t ur = a[0], ui = a[1];

				a[0] = lora_sat16((ur + tr + 1) >> 1);
				a[1] = lora_sat16((ui + ti + 1) >> 1);
				b[0] = lora_sat16((ur - tr + 1) >> 1);
				b[1] = lora_sat16((ui - ti + 1) >> 1);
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
static inline void lora_fft_dif_i16(int16_t *x, uint32_t n, const int16_t *tw)
{
	for (uint32_t half = n / 2, groups = 1; half > 0; half >>= 1, groups <<= 1) {
		for (uint32_t g = 0; g < groups; g++) {
			int32_t wr = tw[2 * g], wi = tw[2 * g + 1];

			for (uint32_t i = 0; i < half; i++) {
				int16_t *a = &x[2 * (2 * g * half + i)], *b = a + 2 * half;
				int32_t tr = ((int32_t)b[0] * wr + (int32_t)b[1] * wi + 16384 * LORA_FFT_RND) >> 15;
				int32_t ti = ((int32_t)b[1] * wr - (int32_t)b[0] * wi + 16384 * LORA_FFT_RND) >> 15;
				int32_t ur = a[0], ui = a[1];

				a[0] = lora_sat16((ur + tr + LORA_FFT_RND) >> 1);
				a[1] = lora_sat16((ui + ti + LORA_FFT_RND) >> 1);
				b[0] = lora_sat16((ur - tr + LORA_FFT_RND) >> 1);
				b[1] = lora_sat16((ui - ti + LORA_FFT_RND) >> 1);
			}
		}
	}
}
#endif

#if defined(LORA_PHY_PIE_FFT)
/* lora_fft_pie.c: the vector unit enabled, interrupts off for the transform. x is 16 byte
 * aligned. */
void lora_fft_pie(int16_t *x, uint32_t n, const int16_t *tw);
/* The same inside lora_pie_begin()/lora_pie_end() (the vector unit is on and interrupts are off already). */
void lora_fft_pie_held(int16_t *x, uint32_t n, const int16_t *tw);
#endif

static inline void lora_fft(int16_t *x, uint32_t n, const int16_t *tw)
{
#if defined(LORA_PHY_PIE_FFT)
	lora_fft_pie(x, n, tw);
#elif defined(LORA_FFT_DIF_EMU)
	lora_fft_dif_i16(x, n, tw);
#else
	lora_fft_i16(x, n, tw);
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
static inline void lora_hb_one(const int16_t *e, const int16_t *o, const int16_t *tab, int16_t *y)
{
	for (uint32_t c = 0; c < 2U; c++) {
		int32_t acc = tab[12] * (int32_t)o[4U + c];

		for (uint32_t k = 0; k < 12U; k++) {
			acc += tab[k] * (int32_t)e[2U * (k + 1U) + c];
		}
		acc >>= 15;
		y[c] = (int16_t)(acc > 32767 ? 32767 : (acc < -32768 ? -32768 : acc));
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
static __attribute__((noinline)) void lora_win_edge(const struct lora_win *w, int16_t *tmp,
						    int64_t bk, uint32_t pos)
{
	for (uint32_t i = 0; i < w->nt; i++) {
		int64_t a = bk + i;

		if (a < 0 || a >= (int64_t)w->n_in) {
			tmp[2 * i] = 0;
			tmp[2 * i + 1] = 0;
		} else {
			uint32_t pp = pos + i;

			if (pp >= w->cap) {
				pp -= w->cap;
			}
			tmp[2 * i] = w->ring_i[pp];
			tmp[2 * i + 1] = w->ring_q[pp];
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
static inline void lora_wdot_ring(const struct lora_win *w, uint32_t base, const int16_t *row,
				  uint32_t cn, int16_t *zi, int16_t *zq)
{
	const uint32_t cap = w->cap, nt = w->nt;

	if (base + cn + nt <= cap) {
		lora_pie_wdot(w->ring_i + base, w->ring_q + base, row, cn, zi, zq);
	} else {
		const uint32_t left = cap - base; /* samples before the wrap */
		const uint32_t ka = left >= nt ? (left - nt + 1U) & ~7U : 0U;
		uint32_t kb = (left + 7U) & ~7U;

		if (kb > cn) {
			kb = cn;
		}
		if (ka > 0U) {
			lora_pie_wdot(w->ring_i + base, w->ring_q + base, row, ka, zi, zq);
		}
		if (kb > ka) {
			int16_t ti[64] __attribute__((aligned(16))), tq[64] __attribute__((aligned(16)));
			const uint32_t m = kb - ka, len = m + nt + 16U;

			for (uint32_t j = 0; j < len && j < 64U; j++) {
				uint32_t idx = base + ka + j;

				idx = idx >= cap ? idx - cap : idx;
				ti[j] = w->ring_i[idx];
				tq[j] = w->ring_q[idx];
			}
			lora_pie_wdot(ti, tq, row, m, zi + ka, zq + ka);
		}
		if (cn > kb) {
			lora_pie_wdot(w->ring_i + (base + kb - cap), w->ring_q + (base + kb - cap), row,
				      cn - kb, zi + kb, zq + kb);
		}
	}
}
#endif

/*
 * Window of one symbol: resample the stream from sample position ip + fq / 2^32 (chip 0) to the
 * chip rate, dechirp (up: against an upchirp) with the carrier offset ramp, FFT into out (n
 * complex int16; with LORA_FFT_DIF bin k is stored at its bit reversed index, else at k; bin k is
 * chip rate frequency k / n). Samples before 0 and from n_in on are zero. No double here: the
 * position is an integer sample and a Q32 fraction, the steps along the window are added up.
 */
static inline void lora_window_q(const struct lora_win *w, int64_t ip, uint32_t fq, bool up,
				 float cfo_hz, int16_t *out)
{
	const uint32_t n = w->n, nt = w->nt, cap = w->cap;
	const uint32_t step_f = (uint32_t)w->step_q, hwr_f = (uint32_t)w->hwr_q;
	const int32_t step_i = (int32_t)(w->step_q >> 32), hwr_i = (int32_t)(w->hwr_q >> 32);
	uint32_t dphi = cfo_hz == 0.0f ? 0U
		: (uint32_t)(int32_t)lora_roundf(-cfo_hz / w->bw_f * 4294967296.0f);
	const uint32_t shift = 31U - w->sf;
	int16_t tmp[2 * LORA_WIN_MAX_TAPS];
	/* t = fq - hwr + k step, as an integer and a Q32 fraction */
	uint32_t tf = fq - hwr_f;
	int32_t ti = (int32_t)(fq < hwr_f ? -1 : 0) - hwr_i;
	uint32_t pos, ph_ramp = 0;
	int64_t base0 = ip + ti;
	/* last chip's integer position, for the whole window in range test */
	int64_t tlast = ((int64_t)fq - w->hwr_q) + (int64_t)(n - 1U) * w->step_q;
	int64_t blast = ip + (tlast >> 32);
	bool all_in = base0 >= 0 && blast + (int64_t)nt <= (int64_t)w->n_in;
	int32_t prev = ti;
	uint32_t rev = 0;

	LORA_PROF_ENTER(1); /* LORA_PROF_WIN */

	if ((uint64_t)base0 >> 32 == 0U) {
		/* the 64 bit remainder is a library call of a few hundred cycles; this is the common case */
		pos = (uint32_t)base0 % cap;
	} else {
		int64_t m = base0 % (int64_t)cap;

		pos = (uint32_t)(m < 0 ? m + cap : m);
	}
#if defined(LORA_PHY_PIE_KERN) && defined(LORA_FFT_DIF)
	if ((dphi == 0U || w->rcc != NULL) && all_in && n + nt + 24U <= cap) {
		/* The whole window in the ring, no ramp: the interpolation has one phase (the chip step
		 * is 1), a filter over the ring; then the dechirp by a table. Vector kernels, in
		 * chunks so that interrupts are not off for long. */
		int16_t row[40] __attribute__((aligned(16)));
		const uint32_t fi = (tf > 0xFFFFFFFFU - (1U << 24)) ? 128U : (tf + (1U << 24)) >> 25;
		const int16_t *h = w->taps + (size_t)fi * w->ld;

		/* A window on a whole chip (phase 0, the detect state's): the ring is the chip stream, the
		 * dechirp reads it in place (no interpolation: 12 cycles a chip less) if it does not wrap. */
		const bool raw = fi == 0U && w->delta0 && pos + (uint32_t)hwr_i + n <= cap;

		if (!raw) {
			memset(row, 0, sizeof(row));
			for (uint32_t i = 0; i < nt; i++) {
				row[8U + i] = h[i];
			}
		}
		bool fft_done = false;

		for (uint32_t c0 = 0; c0 < n; c0 += LORA_WIN_ZCH) {
			const uint32_t cn = n - c0 < LORA_WIN_ZCH ? n - c0 : LORA_WIN_ZCH;
			unsigned int key = lora_pie_begin();

			if (raw) {
				const uint32_t src = pos + (uint32_t)hwr_i + c0;

				lora_pie_dechirp_u(w->ring_i + src, w->ring_q + src,
						   (dphi ? w->rcc : w->cc) + c0,
						   (dphi ? w->rcs : w->cs) + c0, out + 2U * c0,
						   cn | (up ? 0x80000000U : 0U));
			} else {
				lora_wdot_ring(w, pos + c0 >= cap ? pos + c0 - cap : pos + c0, row, cn,
					       w->zi, w->zq);
				lora_pie_dechirp(w->zi, w->zq, (dphi ? w->rcc : w->cc) + c0,
						 (dphi ? w->rcs : w->cs) + c0, out + 2U * c0,
						 cn | (up ? 0x80000000U : 0U));
			}
#if defined(LORA_PHY_PIE_FFT)
			if (c0 + cn >= n) {
				/* the last chunk: the FFT under the same lock (a lock and the unit's enable less) */
				LORA_PROF_LEAVE();
				LORA_PROF_ENTER(2); /* LORA_PROF_FFT */
				lora_fft_pie_held(out, n, w->tw);
				lora_pie_end(key);
				fft_done = true;
				break;
			}
#endif
			lora_pie_end(key);
			if (w->yield != NULL && c0 + cn < n) {
				w->yield(w->yield_ctx);
			}
		}
		if (fft_done) {
			LORA_PROF_LEAVE();
		} else {
			LORA_PROF_LEAVE();
			LORA_PROF_ENTER(2); /* LORA_PROF_FFT */
			lora_fft(out, n, w->tw);
			LORA_PROF_LEAVE();
		}
		/* The dechirp floors its products (mean -1/2 each): the sum of two of them is a constant
		 * -1 in the real part of every chip (up) or the imaginary part (down), and the FFT, scaled
		 * by 1/n, puts it into bin 0 (stored first) as -1: put it back, or bin 0 is favoured by
		 * a LSB in noise. */
		if (up) {
			out[0] = lora_sat16((int32_t)out[0] + 1);
		} else {
			out[1] = lora_sat16((int32_t)out[1] + 1);
		}
		/* A big FFT is a stretch of its own: drain the input ring (out is not touched by it). */
		if (w->yield != NULL && n >= LORA_YIELD_FFT_MIN_N) {
			w->yield(w->yield_ctx);
		}
		return;
	}
#endif
	for (uint32_t k = 0; k < n; k++) {
		uint32_t fi = (tf + (1U << 24)) >> 25; /* 0..128 */
		/* the +2^24 can carry out of 32 bits: then the phase is 128 of this integer position */
		const int16_t *h;
		int32_t ar = 16384, ai = 16384;
		int32_t zr, zi, c, sn, dr, di;
		uint32_t ph;

		if (tf > 0xFFFFFFFFU - (1U << 24)) {
			fi = 128U;
		}
		h = w->taps + (size_t)fi * w->ld;
		pos += (uint32_t)(ti - prev);
		while (pos >= cap) {
			pos -= cap;
		}
		prev = ti;
		if (all_in && pos + nt <= cap) {
			const int16_t *si = w->ring_i + pos, *sq = w->ring_q + pos;

			for (uint32_t i = 0; i < nt; i++) {
				ar += (int32_t)si[i] * h[i];
				ai += (int32_t)sq[i] * h[i];
			}
		} else {
			lora_win_edge(w, tmp, ip + ti, pos);
			for (uint32_t i = 0; i < nt; i++) {
				ar += (int32_t)tmp[2 * i] * h[i];
				ai += (int32_t)tmp[2 * i + 1] * h[i];
			}
		}
		zr = lora_sat16(ar >> 15);
		zi = lora_sat16(ai >> 15);
		if (fi == 0U && w->delta0) {
			/* the identity: the vector path above reads the ring itself */
			const bool in = all_in && pos + nt <= cap;

			zr = in ? w->ring_i[pos + (uint32_t)hwr_i] : tmp[2 * hwr_i];
			zi = in ? w->ring_q[pos + (uint32_t)hwr_i] : tmp[2 * hwr_i + 1];
		}

		ph = (uint32_t)w->chirp[k] << shift;
		ph = (up ? 0U - ph : ph) + ph_ramp;
		ph_ramp += dphi;
		lora_cs(w->cos_tab, ph, &c, &sn);
		dr = lora_sat16((zr * c - zi * sn + 16384) >> 15);
		di = lora_sat16((zr * sn + zi * c + 16384) >> 15);
#ifdef LORA_FFT_DIF
		out[2 * k] = (int16_t)dr;
		out[2 * k + 1] = (int16_t)di;
#else
		out[2 * rev] = (int16_t)dr;
		out[2 * rev + 1] = (int16_t)di;

		/* bit reversed counter */
		{
			uint32_t m = n >> 1;

			while (m && (rev & m)) {
				rev ^= m;
				m >>= 1;
			}
			rev |= m;
		}
#endif
		{
			uint32_t nf = tf + step_f;

			ti += step_i + (int32_t)(nf < tf);
			tf = nf;
		}
		if (w->yield != NULL && (k & (LORA_WIN_ZCH - 1U)) == LORA_WIN_ZCH - 1U && k + 1U < n) {
			w->yield(w->yield_ctx);
		}
	}
	(void)rev;
	LORA_PROF_LEAVE();
	LORA_PROF_ENTER(2); /* LORA_PROF_FFT */
	lora_fft(out, n, w->tw);
	LORA_PROF_LEAVE();
	if (w->yield != NULL && n >= LORA_YIELD_FFT_MIN_N) {
		w->yield(w->yield_ctx);
	}
}

/* The same for a position in chips as a double (the states that are not per symbol). */
static inline void lora_window(const struct lora_win *w, double p0, bool up, float cfo_hz,
			       int16_t *out)
{
	double ipd = floor(p0);
	int64_t fq = (int64_t)((p0 - ipd) * 4294967296.0);

	if (fq >= 4294967296LL) {
		fq = 4294967295LL;
	}
	lora_window_q(w, (int64_t)ipd, (uint32_t)fq, up, cfo_hz, out);
}

/* Peak of a spectrum: bin as float (interpolated from the two neighbours), power, noise power
 * per bin (mean of the others without the 5 around the peak). */
struct lora_peak {
	float bin, pk, noise;
	float terr; /* timing error in chips, unbiased for every symbol, see lora_ref timing_err */
};

static inline uint32_t lora_pow(const int16_t *x, uint32_t k)
{
	int32_t a = x[2 * k], b = x[2 * k + 1];

	return (uint32_t)(a * a) + (uint32_t)(b * b);
}

/* Below this many bins the scalar scan (12 cycles a bin) beats the vector pass (its exact second pass of a
 * 32 bin block is 600 cycles). */
#define LORA_PKV_MIN_N 128U

/* single precision only (the LX7 FPU has no double). x is the FFT output: natural order, or with
 * LORA_FFT_DIF bit reversed (bin k at lora_bitrev(k)); the peak is the first maximum in storage
 * order (with DIF not always the lowest k: ties are a clipped spectrum, a loss anyway). */
static inline void lora_peak_find_t(const int16_t *x, uint32_t n, bool want_terr, float need,
				    struct lora_peak *o)
{
	uint64_t sum = 0;
#if defined(LORA_PHY_PIE_KERN)
	bool pie_sum_ok = true;
	uint64_t vr = 0;
	bool vdone = false;
	uint32_t vidx = 0;
	bool vi_done = false;
#endif
	uint32_t best = 0, bk = 0;
	float delta = 0.0f, den2;
	float dr, di, nr, ni;
	uint32_t km, kp;
	uint64_t excl = 0;
	uint32_t x_km, x_kp, x_bk;
#ifdef LORA_FFT_DIF
	const uint32_t bits = 31U - (uint32_t)__builtin_clz(n);
#define LORA_POS(k) lora_bitrev((k), bits)
#else
#define LORA_POS(k) (k)
#endif

#if defined(LORA_PHY_PIE_KERN)
	{
		unsigned int key = lora_pie_begin();
		uint32_t s = lora_pie_powsum(x, n);

		/* the detect state (need > 0) takes the bin of the strongest coarse power: one vector pass */
		if (need > 0.0f && s != 0U && s < 0x7FFFFFFFU && (n & 7U) == 0U) {
			vidx = lora_pie_pkidx(x, n, s);
			vi_done = true;
		} else if (s != 0U && s < 0x7FFFFFFFU && (n & 31U) == 0U && n >= LORA_PKV_MIN_N) {
			/* the strongest bin by the vector coarse pass (the scalar scan below is 12 cycles a bin) */
			vr = lora_pie_pkscanv(x, n, s);
			vdone = true;
		}
		lora_pie_end(key);
		sum = s;
		if (s == 0x7FFFFFFFU) {
			/* saturated: the loop below adds it up exactly (a strong peak) */
			sum = 0;
			pie_sum_ok = false;
		}
	}
#endif
	/*
	 * The strongest bin: the first of equal powers in storage order wins (with the bit reversed
	 * storage of the DIF FFT that is not always the lowest bin; equal powers of two bins are a
	 * clipped spectrum, a loss anyway). The power is capped at 2^31 - 1.
	 */
#if defined(LORA_PHY_PIE_KERN)
	{
		uint64_t r;

		if (vi_done) {
			const uint32_t p = lora_pow(x, vidx);

			r = (uint64_t)(p > 0x7FFFFFFFU ? 0x7FFFFFFFU : p) | ((uint64_t)vidx << 32);
		} else {
			r = vdone ? vr : lora_pie_pkscan(x, n);
		}

		best = (uint32_t)r;
		bk = (uint32_t)(r >> 32);
		if (!pie_sum_ok) {
			for (uint32_t j = 0; j < n; j++) {
				sum += lora_pow(x, j);
			}
		}
	}
#else
	{
		uint32_t bp = 0;
		int32_t bj = 0;

		for (uint32_t j = 0; j < n; j++) {
			const int32_t a = x[2U * j], b = x[2U * j + 1U];
			uint32_t p = (uint32_t)(a * a) + (uint32_t)(b * b);
			int32_t d;

			sum += p;
			p = p > 0x7FFFFFFFU ? 0x7FFFFFFFU : p;
			d = (int32_t)(bp - p);
			bj = d < 0 ? (int32_t)j : bj;
			bp = d < 0 ? p : bp;
		}
		best = bp;
		bk = (uint32_t)bj;
	}
#endif
#ifdef LORA_FFT_DIF
	/* bk is a storage index here; the natural bin */
	{
		uint32_t nat = lora_bitrev(bk, bits);

		x_bk = bk;
		bk = nat;
	}
#else
	x_bk = bk;
#endif
	km = (bk + n - 1) & (n - 1);
	kp = (bk + 1) & (n - 1);
	x_km = LORA_POS(km);
	x_kp = LORA_POS(kp);
	/* the peak and its 4 neighbours (n >= 8): the three known positions and the two outer ones */
	excl = (uint64_t)lora_pow(x, x_bk) + lora_pow(x, x_km) + lora_pow(x, x_kp) +
	       lora_pow(x, LORA_POS((bk + 2U) & (n - 1U))) + lora_pow(x, LORA_POS((bk + n - 2U) & (n - 1U)));
	o->pk = (float)best;
	{
		const uint64_t rest = sum - excl;

		/* 32 bit conversions are the cheap ones: the sum without the peak is below 2^32 in all but the
		 * loudest spectra */
		o->noise = ((rest >> 32) ? (float)rest : (float)(uint32_t)rest) * lora_recipf2((float)(n - 5));
	}
	if (need > 0.0f && !(o->noise > 0.0f && o->pk >= 0.99f * need * o->noise)) {
		/* the detect state: not a preamble symbol, nobody reads the bin or the timing error */
		o->bin = 0.0f;
		o->terr = 0.0f;
		return;
	}
	dr = (float)(2 * x[2 * x_bk] - x[2 * x_km] - x[2 * x_kp]);
	di = (float)(2 * x[2 * x_bk + 1] - x[2 * x_km + 1] - x[2 * x_kp + 1]);
	nr = (float)(x[2 * x_km] - x[2 * x_kp]);
	ni = (float)(x[2 * x_km + 1] - x[2 * x_kp + 1]);
	den2 = dr * dr + di * di;
	if (den2 > 0.0f) {
		delta = (nr * dr + ni * di) * lora_recipf2(den2);
		delta = delta > 0.5f ? 0.5f : (delta < -0.5f ? -0.5f : delta);
	}
	/* A timing error eps moves the peak by cos(2 pi k / N) eps only and the neighbour sum by
	 * Im((X[k-1] + X[k+1]) / X[k]) = -2 sin(2 pi k / N) eps: the inverse variance weighted
	 * combination is unbiased for every symbol. */
	o->terr = 0.0f;
	if (want_terr && (x[2 * x_bk] != 0 || x[2 * x_bk + 1] != 0)) {
		float xr = (float)x[2 * x_bk], xi = (float)x[2 * x_bk + 1], m2 = xr * xr + xi * xi;
		float sr = (float)(x[2 * x_km] + x[2 * x_kp]), si = (float)(x[2 * x_km + 1] + x[2 * x_kp + 1]);
		float dr2 = (float)(x[2 * x_km] - x[2 * x_kp]), di2 = (float)(x[2 * x_km + 1] - x[2 * x_kp + 1]);
		const float rm = lora_recipf(m2);
		float u = (dr2 * xr + di2 * xi) * (0.5f * rm), v = (si * xr - sr * xi) * rm;
		float phi = 6.2831853f * (float)bk * lora_recipf((float)n);
		float sn = lora_sinf(phi);
		float cs = lora_sinf(phi + 1.57079633f > 6.28318531f ? phi - 4.71238898f : phi + 1.57079633f);

		o->terr = (cs * u - sn * v) * lora_recipf(1.0f + sn * sn);
	}
	o->bin = (float)bk + delta;
	if (o->bin < 0.0f) {
		o->bin += (float)n;
	}
	if (o->bin >= (float)n) {
		o->bin -= (float)n;
	}
#undef LORA_POS
}

/* The same with the timing error (a payload symbol's tracker); the other states leave it out: the
 * sines and the divisions are a third of the peak search at SF5. */
static inline void lora_peak_find(const int16_t *x, uint32_t n, struct lora_peak *o)
{
	lora_peak_find_t(x, n, true, 0.0f, o);
}

#endif /* LORA_DSP_H_ */
