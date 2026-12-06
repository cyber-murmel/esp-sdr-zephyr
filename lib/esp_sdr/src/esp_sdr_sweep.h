/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Chirp synthesis for esp_sdr_tx_sweep(), header only so the unit test
 * (tests/unit/tx_sweep) builds the same code.
 */
#ifndef ESP_SDR_SWEEP_H_
#define ESP_SDR_SWEEP_H_

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_tx.h>

/* Samples per rotation step: w is constant over a block (error dl * 4^2 / 8, below 3e-4 rad). */
#define SWEEP_BLK  4U
/* Samples between exact reseeds of w from double (bounds the float rounding of w). */
#define SWEEP_SEED 1024U
/* Samples between |z| renormalizations. */
#define SWEEP_NORM 128U

#ifndef ESP_SDR_SWEEP_TRACE
/* Test hook: sample j's z before it is quantized. */
#define ESP_SDR_SWEEP_TRACE(j, zr, zi)
#endif

/* cos, sin of angle_rad (|angle_rad| <= pi) to float accuracy: the rounding of angle_rad itself is
 * carried in low_part. */
static inline void sweep_sincos(double angle_rad, float *cos_out, float *sin_out)
{
	float high_part = (float)angle_rad, low_part = (float)(angle_rad - (double)high_part);
	float cos_high = cosf(high_part), sin_high = sinf(high_part);

	*cos_out = cos_high - sin_high * low_part;
	*sin_out = sin_high + cos_high * low_part;
}

static inline int16_t sweep_round(float value)
{
	/* Inline rounding: lroundf() is a library call and dominated the loop. */
	return (int16_t)CLAMP((int)(value + (value < 0.0f ? -0.5f : 0.5f)), -511, 511);
}

/* Up to SWEEP_BLK samples at one step w, from sample *index_inout; the C2 split of the fill loop. */
static ALWAYS_INLINE void sweep_rotate_block(volatile uint32_t *bank, size_t *index_inout,
					     size_t norm_end, float amp, float w_real, float w_imag,
					     float *z_real, float *z_imag)
{
	size_t j = *index_inout;

	for (unsigned int lane = 0; lane < SWEEP_BLK && j < norm_end; lane++, j++) {
		float z_real_next, out_i = amp * *z_real, out_q = amp * *z_imag;

		ESP_SDR_SWEEP_TRACE(j, *z_real, *z_imag);
		bank[j] = esp_sdr_tx_word(sweep_round(out_i), sweep_round(out_q));
		z_real_next = *z_real * w_real - *z_imag * w_imag;
		*z_imag = *z_real * w_imag + *z_imag * w_real;
		*z_real = z_real_next;
	}
	*index_inout = j;
}

/*
 * Fill bank[0..count) with a chirp starting at start_s (s): frequency start_hz + k start_s. Phase
 * is taken from absolute time, so segments line up across the synthesis
 * gaps. Per sample a complex rotation z *= w. w follows the chirp as
 * w = wl * exp(j psi), wl reseeded from double every SWEEP_SEED samples and
 * exp(j psi) a short polynomial (psi stays below 0.2), so nothing
 * accumulates in w; z is renormalized (first-order Newton) every SWEEP_NORM.
 */
static inline void esp_sdr_sweep_fill(volatile uint32_t *bank, size_t count, double start_s,
				      double rate_hz, double start_hz, double k, float amp)
{
	double hz_per_sample = k / rate_hz;
	double angle_start = ESP_SDR_TAU * (start_hz + k * start_s + 0.5 * hz_per_sample * SWEEP_BLK) /
			     rate_hz;
	double angle_slope = ESP_SDR_TAU * hz_per_sample / rate_hz;
	float dpsi = (float)(angle_slope * SWEEP_BLK);
	double phase_rad = fmod(ESP_SDR_TAU * (start_hz * start_s + 0.5 * k * start_s * start_s),
				ESP_SDR_TAU);
	float z_real, z_imag;
	size_t j = 0;

	sweep_sincos(phase_rad > ESP_SDR_TAU / 2 ? phase_rad - ESP_SDR_TAU : phase_rad, &z_real,
		     &z_imag);

	while (j < count) {
		size_t seed_end = MIN(count, j + SWEEP_SEED);
		double angle_rad = angle_start + angle_slope * (double)j;
		float wlr, wli, step = 0.0f;

		sweep_sincos(angle_rad > ESP_SDR_TAU / 2 ? angle_rad - ESP_SDR_TAU
				: angle_rad < -ESP_SDR_TAU / 2 ? angle_rad + ESP_SDR_TAU : angle_rad,
			     &wlr, &wli);
		while (j < seed_end) {
			size_t norm_end = MIN(seed_end, j + SWEEP_NORM);
			float norm_gain = 1.5f - 0.5f * (z_real * z_real + z_imag * z_imag);

			z_real *= norm_gain;
			z_imag *= norm_gain;
			while (j < norm_end) {
				/* A product, not a running sum: the sum's rounding would add up. */
				float psi = step * dpsi, p2 = psi * psi;
				float psi_cos = 1.0f - p2 * (0.5f - p2 * (1.0f / 24 - p2 * (1.0f / 720)));
				float psi_sin = psi * (1.0f - p2 * (1.0f / 6 - p2 * (1.0f / 120 - p2 * (1.0f / 5040))));
				float w_real = wlr * psi_cos - wli * psi_sin;
				float w_imag = wlr * psi_sin + wli * psi_cos;

				step += 1.0f;
				sweep_rotate_block(bank, &j, norm_end, amp, w_real, w_imag, &z_real,
						   &z_imag);
			}
		}
	}
}

#endif /* ESP_SDR_SWEEP_H_ */
