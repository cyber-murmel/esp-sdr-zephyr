/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What the fixed-point bank (zsdr_pfbq.c) and the tests' float reference bank (zsdr_pfb_ref.c)
 * share beyond zsdr_pfb.h: the FFT's plan and input order, and the detector's floor rules.
 */

#ifndef ZSDR_PFB_IMPL_H_
#define ZSDR_PFB_IMPL_H_

#include <stddef.h>
#include <stdint.h>

#include <zsdr/zsdr_pfb.h>

/*
 * Detector: floor follower over quiet blocks; a quiet block this many times below the floor
 * replaces it (10 dB: noise of a right floor does not get there, even in a block of B / 2
 * frames); blocks loud in a row before a channel relearns.
 */
#define DET_FOLLOW  64.0f
#define DET_SNAP    10.0f
#define DET_RELEARN 2048U

/* Radices in stage order, the largest first: stage 1 runs without twiddles. */
static inline unsigned int zsdr_pfb_plan(unsigned int channels, uint8_t radix[4])
{
	static const uint8_t tab[][5] = {
		{16, 4, 4, 0, 0}, {20, 5, 4, 0, 0}, {32, 4, 4, 2, 0},
		{40, 5, 4, 2, 0}, {64, 4, 4, 4, 0}, {80, 5, 4, 4, 0},
	};

	for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); i++) {
		if (tab[i][0] == channels) {
			unsigned int stage_count = 0;

			for (; stage_count < 4U && tab[i][stage_count + 1U] != 0U; stage_count++) {
				radix[stage_count] = tab[i][stage_count + 1U];
			}
			return stage_count;
		}
	}
	return 0;
}

/* Twiddles of stage @p stage_index (complex): column j = 1 .. span - 1, then q = 1 .. radix - 1. */
static inline size_t zsdr_pfb_tw_count(const uint8_t *radix, unsigned int stage_index)
{
	size_t span = 1;

	for (unsigned int i = 0; i < stage_index; i++) {
		span *= radix[i];
	}
	return (span - 1U) * (radix[stage_index] - 1U);
}

/* Where natural input i sits for the stages: the last stage's digit is the most significant. */
static inline unsigned int zsdr_pfb_digit_rev(const uint8_t *radix, unsigned int stages,
					      unsigned int i)
{
	unsigned int span[4], pos = 0;

	span[0] = 1;
	for (unsigned int stage_index = 1; stage_index < stages; stage_index++) {
		span[stage_index] = span[stage_index - 1U] * radix[stage_index - 1U];
	}
	for (unsigned int stage_index = stages; stage_index-- > 0U;) {
		pos += (i % radix[stage_index]) * span[stage_index];
		i /= radix[stage_index];
	}
	return pos;
}

/* The lower quartile of a channel's learning blocks (sorts them). */
static inline float zsdr_det_lower_quartile(float *values)
{
	for (unsigned int i = 1; i < ZSDR_DET_LEARN; i++) {
		float value = values[i];
		unsigned int j = i;

		for (; j > 0U && values[j - 1U] > value; j--) {
			values[j] = values[j - 1U];
		}
		values[j] = value;
	}
	return values[ZSDR_DET_LEARN / 4U];
}

#endif /* ZSDR_PFB_IMPL_H_ */
