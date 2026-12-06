/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The channelizer's prototype low pass (esdr_pfb.h).
 */

#include <math.h>

#include <esp_sdr/esp_sdr_dsp.h>

#include <esp_sdr/esdr_pfb.h>

void esdr_pfb_proto(float *taps, unsigned int channels, unsigned int taps_per_branch,
		    float stop_db, float gain)
{
	const unsigned int length_taps = channels * taps_per_branch;
	const float beta = esp_sdr_kaiser_beta(stop_db), i0b = esp_sdr_bessel_i0f(beta);
	const float mid = 0.5f * (float)(length_taps - 1U), span = 2.0f / (float)(length_taps - 1U);
	double sum = 0.0;

	/* One half, mirrored: length_taps is even, so the offset from the centre is never 0. */
	for (unsigned int tap_index = 0; tap_index < length_taps / 2U; tap_index++) {
		float off = (float)tap_index - mid;
		float arg = (ESP_SDR_TAU_F / 2.0f) * off / (float)channels;
		float ratio = off * span;

		taps[tap_index] = sinf(arg) / arg *
				  esp_sdr_bessel_i0f(beta * sqrtf(fmaxf(1.0f - ratio * ratio, 0.0f))) /
				  i0b;
		taps[length_taps - 1U - tap_index] = taps[tap_index];
		sum += 2.0 * (double)taps[tap_index];
	}
	for (unsigned int tap_index = 0; tap_index < length_taps; tap_index++) {
		taps[tap_index] = (float)((double)taps[tap_index] * (double)gain / sum);
	}
}
