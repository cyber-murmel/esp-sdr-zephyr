/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The half-band filter of a burst (esdr_hb.h). The delay line lives in locals, not memory: this
 * runs in the link's cooperative parser, which holds up everything else while a burst goes by.
 */

#pragma GCC optimize("O3")

#include "esdr_hb.h"

uint32_t esdr_hb_block(struct esdr_hb *half_band, const uint8_t *samples, uint32_t sample_count,
		       bool wide, int16_t *out)
{
	int32_t i_tap0 = half_band->i[0], i_tap1 = half_band->i[1], i_tap2 = half_band->i[2],
		i_tap3 = half_band->i[3];
	int32_t i_tap4 = half_band->i[4], i_tap5 = half_band->i[5], i_tap6 = half_band->i[6];
	int32_t q_tap0 = half_band->q[0], q_tap1 = half_band->q[1], q_tap2 = half_band->q[2],
		q_tap3 = half_band->q[3];
	int32_t q_tap4 = half_band->q[4], q_tap5 = half_band->q[5], q_tap6 = half_band->q[6];
	uint32_t count = half_band->n;
	uint32_t made = 0;

	for (uint32_t k = 0; k < sample_count; k++) {
		i_tap6 = i_tap5;
		i_tap5 = i_tap4;
		i_tap4 = i_tap3;
		i_tap3 = i_tap2;
		i_tap2 = i_tap1;
		i_tap1 = i_tap0;
		q_tap6 = q_tap5;
		q_tap5 = q_tap4;
		q_tap4 = q_tap3;
		q_tap3 = q_tap2;
		q_tap2 = q_tap1;
		q_tap1 = q_tap0;
		if (wide) {
			i_tap0 = (int16_t)(samples[0] | (uint16_t)samples[1] << 8);
			q_tap0 = (int16_t)(samples[2] | (uint16_t)samples[3] << 8);
			samples += 4;
		} else {
			i_tap0 = (int8_t)samples[0];
			q_tap0 = (int8_t)samples[1];
			samples += 2;
		}
		if ((++count & 1U) != 0U || count < 7U) {
			continue;
		}
		*out++ = (int16_t)((16 * i_tap3 + 9 * (i_tap2 + i_tap4) - (i_tap0 + i_tap6)) / 32);
		*out++ = (int16_t)((16 * q_tap3 + 9 * (q_tap2 + q_tap4) - (q_tap0 + q_tap6)) / 32);
		made++;
	}
	half_band->i[0] = i_tap0;
	half_band->i[1] = i_tap1;
	half_band->i[2] = i_tap2;
	half_band->i[3] = i_tap3;
	half_band->i[4] = i_tap4;
	half_band->i[5] = i_tap5;
	half_band->i[6] = i_tap6;
	half_band->q[0] = q_tap0;
	half_band->q[1] = q_tap1;
	half_band->q[2] = q_tap2;
	half_band->q[3] = q_tap3;
	half_band->q[4] = q_tap4;
	half_band->q[5] = q_tap5;
	half_band->q[6] = q_tap6;
	half_band->n = count;
	return made;
}
