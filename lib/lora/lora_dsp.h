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

static inline int16_t lora_sat16(int32_t v)
{
	return v > 32767 ? 32767 : (v < -32768 ? -32768 : (int16_t)v);
}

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
static inline void lora_taps_init(int16_t *taps, double r, uint32_t nt, uint32_t phases, double hw,
				  double fc)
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
			taps[f * nt + n] = (int16_t)(q > 32767 ? 32767 : (q < -32768 ? -32768 : q));
		}
	}
}

/* FFT twiddles exp(-j 2 pi j / n), j < n / 2, interleaved cos, -sin, Q15. */
static inline void lora_tw_init(int16_t *tw, uint32_t n)
{
	for (uint32_t j = 0; j < n / 2; j++) {
		tw[2 * j] = (int16_t)lrint(32767.0 * cos(ESP_SDR_TAU * j / n));
		tw[2 * j + 1] = (int16_t)lrint(-32767.0 * sin(ESP_SDR_TAU * j / n));
	}
}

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
	const int16_t *ring;	/* interleaved int16 */
	uint32_t cap;		/* ring size in samples */
	uint64_t n_in;		/* samples written so far */
	uint32_t sf;
};

/*
 * Window of one symbol: resample the stream from sample position p0 (chip 0) to the chip rate,
 * dechirp (up: against an upchirp) with the carrier offset ramp, FFT into out (n complex int16,
 * bin k is chip rate frequency k / n). Samples before 0 and from n_in on are zero.
 */
static inline void lora_window(const struct lora_win *w, double p0, bool up, float cfo_hz,
			       int16_t *out)
{
	uint32_t n = w->n, nt = w->nt, cap = w->cap;
	double ipd = floor(p0);
	int64_t ip = (int64_t)ipd;
	int64_t fq = (int64_t)((p0 - ipd) * 4294967296.0);
	uint32_t dphi = (uint32_t)(int32_t)lrintf(-cfo_hz / w->bw_f * 4294967296.0f);
	int16_t tmp[2 * LORA_WIN_MAX_TAPS];
	int64_t prev = 0;
	uint32_t pos = 0, rev = 0;
	uint32_t shift = 31U - w->sf;

	if (fq >= 4294967296LL) {
		fq = 4294967295LL;
	}
	for (uint32_t k = 0; k < n; k++) {
		int64_t t = fq + (int64_t)k * w->step_q - w->hwr_q;
		int64_t bk = t >> 32;
		uint32_t fi = (uint32_t)(((t & 0xFFFFFFFFLL) + (1LL << 24)) >> 25); /* 0..128 */
		int64_t base = ip + bk;
		const int16_t *s;
		const int16_t *h = w->taps + (size_t)fi * nt;
		int32_t ar = 16384, ai = 16384;
		int32_t zr, zi, c, sn, dr, di;
		uint32_t ph;

		if (k == 0) {
			int64_t m = base % (int64_t)cap;

			pos = (uint32_t)(m < 0 ? m + cap : m);
		} else {
			pos += (uint32_t)(base - prev);
			while (pos >= cap) {
				pos -= cap;
			}
		}
		prev = base;
		if (base >= 0 && base + nt <= (int64_t)w->n_in && pos + nt <= cap) {
			s = w->ring + 2 * (size_t)pos;
		} else {
			for (uint32_t i = 0; i < nt; i++) {
				int64_t a = base + i;

				if (a < 0 || a >= (int64_t)w->n_in) {
					tmp[2 * i] = 0;
					tmp[2 * i + 1] = 0;
				} else {
					uint32_t pp = pos + i;

					if (pp >= cap) {
						pp -= cap;
					}
					tmp[2 * i] = w->ring[2 * (size_t)pp];
					tmp[2 * i + 1] = w->ring[2 * (size_t)pp + 1];
				}
			}
			s = tmp;
		}
		for (uint32_t i = 0; i < nt; i++) {
			ar += (int32_t)s[2 * i] * h[i];
			ai += (int32_t)s[2 * i + 1] * h[i];
		}
		zr = lora_sat16(ar >> 15);
		zi = lora_sat16(ai >> 15);

		ph = (uint32_t)w->chirp[k] << shift;
		ph = (up ? 0U - ph : ph) + (uint32_t)k * dphi;
		lora_cs(w->cos_tab, ph, &c, &sn);
		dr = lora_sat16((zr * c - zi * sn + 16384) >> 15);
		di = lora_sat16((zr * sn + zi * c + 16384) >> 15);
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
	}
	lora_fft_i16(out, n, w->tw);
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

/* single precision only (the LX7 FPU has no double) */
static inline void lora_peak_find(const int16_t *x, uint32_t n, struct lora_peak *o)
{
	uint64_t sum = 0;
	uint32_t best = 0, bk = 0;
	float delta = 0.0f, den2;
	float dr, di, nr, ni;
	uint32_t km, kp;
	uint64_t excl = 0;

	for (uint32_t k = 0; k < n; k++) {
		uint32_t p = lora_pow(x, k);

		sum += p;
		if (p > best) {
			best = p;
			bk = k;
		}
	}
	km = (bk + n - 1) & (n - 1);
	kp = (bk + 1) & (n - 1);
	dr = (float)(2 * x[2 * bk] - x[2 * km] - x[2 * kp]);
	di = (float)(2 * x[2 * bk + 1] - x[2 * km + 1] - x[2 * kp + 1]);
	nr = (float)(x[2 * km] - x[2 * kp]);
	ni = (float)(x[2 * km + 1] - x[2 * kp + 1]);
	den2 = dr * dr + di * di;
	if (den2 > 0.0f) {
		delta = (nr * dr + ni * di) / den2;
		delta = delta > 0.5f ? 0.5f : (delta < -0.5f ? -0.5f : delta);
	}
	/* A timing error eps moves the peak by cos(2 pi k / N) eps only and the neighbour sum by
	 * Im((X[k-1] + X[k+1]) / X[k]) = -2 sin(2 pi k / N) eps: the inverse variance weighted
	 * combination is unbiased for every symbol. */
	o->terr = 0.0f;
	if (x[2 * bk] != 0 || x[2 * bk + 1] != 0) {
		float xr = (float)x[2 * bk], xi = (float)x[2 * bk + 1], m2 = xr * xr + xi * xi;
		float sr = (float)(x[2 * km] + x[2 * kp]), si = (float)(x[2 * km + 1] + x[2 * kp + 1]);
		float dr2 = (float)(x[2 * km] - x[2 * kp]), di2 = (float)(x[2 * km + 1] - x[2 * kp + 1]);
		float u = (dr2 * xr + di2 * xi) / (2.0f * m2), v = (si * xr - sr * xi) / m2;
		float phi = 6.2831853f * (float)bk / (float)n;
		float sn = sinf(phi);

		o->terr = (cosf(phi) * u - sn * v) / (1.0f + sn * sn);
	}
	for (int d = -2; d <= 2; d++) {
		excl += lora_pow(x, (bk + n + (uint32_t)d) & (n - 1));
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
}

#endif /* LORA_DSP_H_ */
