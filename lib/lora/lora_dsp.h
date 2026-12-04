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
				  double hw, double fc)
{
	const float beta = 8.0f;
	const double i0b = (double)esp_sdr_bessel_i0f(beta);

	for (uint32_t f = 0; f <= phases; f++) {
		double fq = hw * r + (double)f / phases;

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

/* FFT twiddles exp(-j 2 pi j / n), j < n / 2, interleaved cos, -sin, Q15. */
static inline uint32_t lora_bitrev(uint32_t v, uint32_t bits)
{
	/* the 32 bit reversal by swaps of halves, then the top bits */
	v = ((v >> 1) & 0x55555555U) | ((v & 0x55555555U) << 1);
	v = ((v >> 2) & 0x33333333U) | ((v & 0x33333333U) << 2);
	v = ((v >> 4) & 0x0F0F0F0FU) | ((v & 0x0F0F0F0FU) << 4);
	v = ((v >> 8) & 0x00FF00FFU) | ((v & 0x00FF00FFU) << 8);
	v = (v >> 16) | (v << 16);
	return bits == 0U ? 0U : v >> (32U - bits);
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
/* The esp-dsp kernel's algorithm in C: natural order in, bit reversed out, scaled by 1/2 per
 * stage, group g of a stage uses table entry g (forward transform: b times conj(w)). */
static inline void lora_fft_dif_i16(int16_t *x, uint32_t n, const int16_t *tw)
{
	for (uint32_t half = n / 2, groups = 1; half > 0; half >>= 1, groups <<= 1) {
		for (uint32_t g = 0; g < groups; g++) {
			int32_t wr = tw[2 * g], wi = tw[2 * g + 1];

			for (uint32_t i = 0; i < half; i++) {
				int16_t *a = &x[2 * (2 * g * half + i)], *b = a + 2 * half;
				int32_t tr = ((int32_t)b[0] * wr + (int32_t)b[1] * wi + 16384) >> 15;
				int32_t ti = ((int32_t)b[1] * wr - (int32_t)b[0] * wi + 16384) >> 15;
				int32_t ur = a[0], ui = a[1];

				a[0] = lora_sat16((ur + tr + 1) >> 1);
				a[1] = lora_sat16((ui + ti + 1) >> 1);
				b[0] = lora_sat16((ur - tr + 1) >> 1);
				b[1] = lora_sat16((ui - ti + 1) >> 1);
			}
		}
	}
}
#endif

#if defined(LORA_PHY_PIE_FFT)
/* lora_fft_pie.c: the vector unit enabled, interrupts off for the transform. x is 16 byte
 * aligned. */
void lora_fft_pie(int16_t *x, uint32_t n, const int16_t *tw);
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

#if defined(LORA_PHY_PIE_KERN)
/* lora_pie.S (the vector unit, interrupts off between begin and end), see there. */
#if !defined(LORA_PHY_PIE_HOST)
unsigned int lora_pie_begin(void);
void lora_pie_end(unsigned int key);
#endif
void lora_pie_rs(const int16_t *xi, const int16_t *xq, const int16_t *h, uint32_t nvec, int16_t *oi,
		 int16_t *oq);
/* lora_pie_rs_n's job: items ix | fi << 16 (the history index, the tap phase). */
struct lora_pie_rsn {
	const uint32_t *items;
	uint32_t n;
	const int16_t *hbi, *hbq, *taps;
	uint32_t nvec;
	int16_t *oi, *oq;
};
void lora_pie_rs_n(const struct lora_pie_rsn *job);
/* lora_pie_fe's job. */
struct lora_pie_fe_job {
	const int16_t *iq;
	uint32_t blocks;
	int16_t *hbi, *hbq;
	uint32_t flags; /* bit 0: invert Q, bit 1: rotate */
	uint32_t ph, ph_step; /* the first block's phase, the step of a block (8 samples) */
	const int16_t *cos_tab;
	const int16_t *consts; /* XLP, XLN, KI, KQ, G, C8, S8: 8 int16 each, 16 byte aligned */
};
void lora_pie_fe(const struct lora_pie_fe_job *job);
/* The sum of re^2 + im^2 over n bins of an interleaved int16 spectrum (16 byte aligned, n a
 * multiple of 4), exact up to 2^31 - 1 and that beyond; within lora_pie_begin(). */
uint32_t lora_pie_powsum(const int16_t *x, uint32_t n);
void lora_pie_wdot(const int16_t *xi, const int16_t *xq, const int16_t *row, uint32_t n,
		   int16_t *zi, int16_t *zq);
void lora_pie_dechirp(const int16_t *zi, const int16_t *zq, const int16_t *cc, const int16_t *cs,
		      int16_t *out, uint32_t n_up);

/* lora_pie_model.c: each kernel in C, bit for bit (`slora pietest` compares them on the board). */
void lora_pie_rs_model(const int16_t *xi, const int16_t *xq, const int16_t *h, uint32_t nvec,
		       int16_t *oi, int16_t *oq);
void lora_pie_rs_n_model(const struct lora_pie_rsn *job);
void lora_pie_wdot_model(const int16_t *xi, const int16_t *xq, const int16_t *row, uint32_t n,
			 int16_t *zi, int16_t *zq);
void lora_pie_dechirp_model(const int16_t *zi, const int16_t *zq, const int16_t *cc,
			    const int16_t *cs, int16_t *out, uint32_t n_up);
void lora_pie_fe_model(const struct lora_pie_fe_job *job);
uint32_t lora_pie_powsum_model(const int16_t *x, uint32_t n);

#if defined(LORA_PHY_PIE_HOST)
/* The host: the models in place of the kernels (no vector unit, nothing to switch off). */
#define lora_pie_rs lora_pie_rs_model
#define lora_pie_rs_n lora_pie_rs_n_model
#define lora_pie_wdot lora_pie_wdot_model
#define lora_pie_dechirp lora_pie_dechirp_model
#define lora_pie_fe lora_pie_fe_model
#define lora_pie_powsum lora_pie_powsum_model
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
	int16_t *zi, *zq;	/* scratch planes, n each */
	const int16_t *cc, *cs;	/* the chirp's cos and sin, Q15, n each */
	const int16_t *rcc, *rcs; /* up only: the same with the ramp of cfo_hz in them, or NULL */
	uint32_t cap;		/* ring size in samples */
	uint64_t n_in;		/* samples written so far */
	uint32_t sf;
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

	{
		int64_t m = base0 % (int64_t)cap;

		pos = (uint32_t)(m < 0 ? m + cap : m);
	}
#if defined(LORA_PHY_PIE_KERN) && defined(LORA_FFT_DIF)
	if ((dphi == 0U || (up && w->rcc != NULL)) && all_in && pos + n + nt <= cap) {
		/* The whole window in the ring, no ramp: the interpolation has one phase (the chip step
		 * is 1), a filter over the ring; then the dechirp by a table. Vector kernels, in
		 * chunks so that interrupts are not off for long. */
		int16_t row[40] __attribute__((aligned(16)));
		const uint32_t fi = (tf > 0xFFFFFFFFU - (1U << 24)) ? 128U : (tf + (1U << 24)) >> 25;
		const int16_t *h = w->taps + (size_t)fi * w->ld;

		memset(row, 0, sizeof(row));
		for (uint32_t i = 0; i < nt; i++) {
			row[8U + i] = h[i];
		}
		for (uint32_t c0 = 0; c0 < n; c0 += 1024U) {
			const uint32_t cn = n - c0 < 1024U ? n - c0 : 1024U;
			unsigned int key = lora_pie_begin();

			lora_pie_wdot(w->ring_i + pos + c0, w->ring_q + pos + c0, row, cn, w->zi + c0,
				      w->zq + c0);
			lora_pie_dechirp(w->zi + c0, w->zq + c0, (dphi ? w->rcc : w->cc) + c0,
					 (dphi ? w->rcs : w->cs) + c0, out + 2U * c0,
					 cn | (up ? 0x80000000U : 0U));
			lora_pie_end(key);
		}
		LORA_PROF_LEAVE();
		LORA_PROF_ENTER(2); /* LORA_PROF_FFT */
		lora_fft(out, n, w->tw);
		LORA_PROF_LEAVE();
		/* The dechirp floors its products (mean -1/2 each): the sum of two of them is a constant
		 * -1 in the real part of every chip (up) or the imaginary part (down), and the FFT, scaled
		 * by 1/n, puts it into bin 0 (stored first) as -1: put it back, or bin 0 is favoured by
		 * a LSB in noise. */
		if (up) {
			out[0] = lora_sat16((int32_t)out[0] + 1);
		} else {
			out[1] = lora_sat16((int32_t)out[1] + 1);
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
	}
	(void)rev;
	LORA_PROF_LEAVE();
	LORA_PROF_ENTER(2); /* LORA_PROF_FFT */
	lora_fft(out, n, w->tw);
	LORA_PROF_LEAVE();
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

/* single precision only (the LX7 FPU has no double). x is the FFT output: natural order, or with
 * LORA_FFT_DIF bit reversed (bin k at lora_bitrev(k)); the peak is the first (lowest k) maximum
 * either way. */
static inline void lora_peak_find_t(const int16_t *x, uint32_t n, bool want_terr, struct lora_peak *o)
{
	uint64_t sum = 0;
#if defined(LORA_PHY_PIE_KERN)
	bool pie_sum_ok = true;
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

		lora_pie_end(key);
		sum = s;
		if (s == 0x7FFFFFFFU) {
			/* saturated: the loop below adds it up exactly (a strong peak) */
			sum = 0;
			pie_sum_ok = false;
		}
	}
#endif
	for (uint32_t j = 0; j < n; j++) {
		uint32_t p = lora_pow(x, j);

#if defined(LORA_PHY_PIE_KERN)
		if (!pie_sum_ok) {
			sum += p;
		}
#else
		sum += p;
#endif
#ifdef LORA_FFT_DIF
		/* j is the storage index: bk holds it, the natural one is found at the end */
		if (p > best) {
			best = p;
			bk = j;
		} else if (p == best && lora_bitrev(j, bits) < lora_bitrev(bk, bits)) {
			bk = j;
		}
#else
		if (p > best) {
			best = p;
			bk = j;
		}
#endif
	}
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
	dr = (float)(2 * x[2 * x_bk] - x[2 * x_km] - x[2 * x_kp]);
	di = (float)(2 * x[2 * x_bk + 1] - x[2 * x_km + 1] - x[2 * x_kp + 1]);
	nr = (float)(x[2 * x_km] - x[2 * x_kp]);
	ni = (float)(x[2 * x_km + 1] - x[2 * x_kp + 1]);
	den2 = dr * dr + di * di;
	if (den2 > 0.0f) {
		delta = (nr * dr + ni * di) / den2;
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
		const float rm = 1.0f / m2;
		float u = (dr2 * xr + di2 * xi) * (0.5f * rm), v = (si * xr - sr * xi) * rm;
		float phi = 6.2831853f * (float)bk / (float)n;
		float sn = lora_sinf(phi);
		float cs = lora_sinf(phi + 1.57079633f > 6.28318531f ? phi - 4.71238898f : phi + 1.57079633f);

		o->terr = (cs * u - sn * v) / (1.0f + sn * sn);
	}
	for (int d = -2; d <= 2; d++) {
		excl += lora_pow(x, LORA_POS((bk + n + (uint32_t)d) & (n - 1)));
	}
	o->pk = (float)best;
	o->noise = (float)(sum - excl) / (float)(n - 5);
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
	lora_peak_find_t(x, n, true, o);
}

#endif /* LORA_DSP_H_ */
