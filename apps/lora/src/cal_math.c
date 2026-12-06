/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <errno.h>
#include <math.h>

#include "cal_math.h"

void lora_cal_stats(const float *cfo_hz, size_t count, struct lora_cal_stats *out)
{
	double sum = 0.0, sum_sq = 0.0;

	*out = (struct lora_cal_stats){.n = (uint32_t)count};
	if (count == 0U) {
		return;
	}
	out->min_hz = out->max_hz = (double)cfo_hz[0];
	for (size_t i = 0; i < count; i++) {
		sum += (double)cfo_hz[i];
		out->min_hz = fmin(out->min_hz, (double)cfo_hz[i]);
		out->max_hz = fmax(out->max_hz, (double)cfo_hz[i]);
	}
	out->mean_hz = sum / (double)count;
	if (count > 1U) {
		for (size_t i = 0; i < count; i++) {
			double delta = (double)cfo_hz[i] - out->mean_hz;

			sum_sq += delta * delta;
		}
		out->sd_hz = sqrt(sum_sq / (double)(count - 1U));
	}
}

int lora_cal_spread_ok(const struct lora_cal_stats *stats, uint32_t lo_hz)
{
	return lo_hz != 0U && stats->sd_hz * 1e9 / (double)lo_hz <= (double)LORA_CAL_SD_MAX_PPB;
}

int lora_cal_new_ppb(int32_t old_ppb, double mean_cfo_hz, uint32_t lo_hz, int32_t max_ppb,
		     int32_t *new_ppb)
{
	double ppb;

	if (lo_hz == 0U) {
		return -EINVAL;
	}
	ppb = (double)old_ppb - mean_cfo_hz * 1e9 / (double)lo_hz;
	if (ppb < -(double)max_ppb - 0.5 || ppb > (double)max_ppb + 0.5) {
		return -ERANGE;
	}
	*new_ppb = (int32_t)lround(ppb);
	return 0;
}
