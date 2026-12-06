/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The arithmetic of `slora cal run` (cal.c): from the carrier offsets of received frames to the
 * crystal correction in ppb. No Zephyr dependency: tests/unit/lora_cal builds it on native_sim.
 */

#ifndef LORA_CAL_MATH_H_
#define LORA_CAL_MATH_H_

#include <stddef.h>
#include <stdint.h>

/* Most frames one run collects. */
#define LORA_CAL_MAX 64U
/* Fewest frames a run may ask for: a spread needs a few. */
#define LORA_CAL_MIN 3U
/*
 * A run is refused when the standard deviation of the frames' carrier offsets exceeds this, in
 * ppb of the LO. 1000 ppb is 2.4 kHz at 2.45 GHz. Frames of one transmitter agree to a few bins
 * (a bin is 0.4 kHz at BW 203, SF9); a larger spread means a second transmitter, a decode on
 * noise or a crystal that still moves (warm-up), and the mean says nothing then.
 */
#define LORA_CAL_SD_MAX_PPB 1000

struct lora_cal_stats {
	uint32_t n;
	double mean_hz;
	/* Sample standard deviation (n - 1), 0 for n < 2. */
	double sd_hz;
	double min_hz;
	double max_hz;
};

/* Mean, spread and range of n carrier offsets, Hz. */
void lora_cal_stats(const float *cfo_hz, size_t count, struct lora_cal_stats *out);

/* The spread is within LORA_CAL_SD_MAX_PPB at an LO of lo_hz. */
int lora_cal_spread_ok(const struct lora_cal_stats *stats, uint32_t lo_hz);

/*
 * The correction that brings the offset to zero. The offset mean_cfo_hz was measured as
 * (transmitter minus receiver LO) with old_ppb applied, so the LO sat at f (1 + e - old) for a
 * crystal error e: mean = -f (e - old), hence e = old - mean * 1e9 / f. A transmitter below the
 * LO (negative offset) raises the correction, as the receiver's LO runs high.
 * @retval 0 and *new_ppb set
 * @retval -EINVAL lo_hz is 0
 * @retval -ERANGE the result is beyond +-max_ppb
 */
int lora_cal_new_ppb(int32_t old_ppb, double mean_cfo_hz, uint32_t lo_hz, int32_t max_ppb,
		     int32_t *new_ppb);

#endif /* LORA_CAL_MATH_H_ */
