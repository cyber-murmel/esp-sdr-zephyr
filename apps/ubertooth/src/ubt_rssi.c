/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Ported from Project Ubertooth, firmware/bluetooth_rxtx/ubertooth_cs.c and ubertooth_rssi.c
 * (Copyright 2015 Hannes Ellinger). See ubt_rssi.h for what changed.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; see the file COPYING.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street,
 * Boston, MA 02110-1301, USA.
 */

#include <string.h>

#include <esp_sdr/esp_sdr_place.h>

#include "ubt_rssi.h"

#include "ubt_proto.h"

/* IIR weight of a new block: 3/256 as upstream's RSSI_IIR_ALPHA. */
#define RSSI_IIR_ALPHA 3
#define IIR_NONE       INT16_MIN

static int k_half_db = UBT_RSSI_K_DEFAULT;

void ubt_rssi_set_cal(int k)
{
	k_half_db = k;
}

int ubt_rssi_get_cal(void)
{
	return k_half_db;
}

int ubt_rssi_dbm_x2(uint8_t pwr)
{
	return (int)pwr - 200 + k_half_db;
}

static int8_t sat8(int value)
{
	return (int8_t)(value > INT8_MAX ? INT8_MAX : (value < INT8_MIN ? INT8_MIN : value));
}

int8_t ubt_rssi_raw(uint8_t pwr)
{
	/* Rounded to the nearest dB (floor of x + 1/2). */
	return sat8(((ubt_rssi_dbm_x2(pwr) + 1) >> 1) + UBT_RSSI_OFFSET);
}

int8_t ubt_rssi_br_to_dbm(int8_t rssi)
{
	/* models the cc2400 datasheet fig 22 for 1M as piece-wise linear */
	if (rssi < -48) {
		return -120;
	} else if (rssi <= -45) {
		return (int8_t)(6 * (rssi + 28));
	} else if (rssi <= 30) {
		return (int8_t)((99 * ((int)rssi - 62)) / 110);
	} else if (rssi <= 35) {
		return (int8_t)((60 * ((int)rssi - 35)) / 11);
	}
	return 0;
}

static int clampi(int value, int low, int high)
{
	return value < low ? low : (value > high ? high : value);
}

int8_t ubt_rssi_br_raw_from_dbm(int dbm)
{
	/* The inverse of each segment of the host's map, then the best of the neighbours. */
	const int centers[3] = {
		clampi(-28 + (dbm - (dbm < 0 ? 3 : -3)) / 6, -48, -45),
		clampi(62 + (dbm * 110 + (dbm < 0 ? -49 : 49)) / 99, -44, 30),
		clampi(35 + (dbm * 11 + (dbm < 0 ? -30 : 30)) / 60, 31, 35),
	};
	int best = centers[1], best_err = 1000;

	if (dbm <= -120) {
		return -128;
	}
	if (dbm >= 0) {
		return 36;
	}
	for (int step = 0; step < 3; step++) {
		for (int raw = centers[step] - 1; raw <= centers[step] + 1; raw++) {
			int err = ubt_rssi_br_to_dbm((int8_t)raw) - dbm;

			err = err < 0 ? -err : err;
			if (err < best_err) {
				best_err = err;
				best = raw;
			}
		}
	}
	return (int8_t)best;
}

int8_t ubt_rssi_br_raw(uint8_t pwr)
{
	return ubt_rssi_br_raw_from_dbm((ubt_rssi_dbm_x2(pwr) + 1) >> 1);
}

void ubt_rssi_blk_reset(struct ubt_rssi_blk *block)
{
	block->n = 0;
	block->sum = 0;
	block->max = INT8_MIN;
	block->min = INT8_MAX;
}

void ubt_rssi_blk_add(struct ubt_rssi_blk *block, int8_t value)
{
	block->max = value > block->max ? value : block->max;
	block->min = value < block->min ? value : block->min;
	block->sum += (int32_t)value * 256; /* scaled int math (x256) */
	if (block->n < UINT16_MAX) {
		block->n++;
	}
}

uint8_t ubt_rssi_blk_count(const struct ubt_rssi_blk *block)
{
	return (uint8_t)(block->n > 255U ? 255U : block->n);
}

int32_t ubt_rssi_blk_avg_x256(const struct ubt_rssi_blk *block)
{
	int32_t half = (int32_t)(block->n / 2U);

	if (block->n == 0U) {
		return 0;
	}
	return (block->sum + (block->sum < 0 ? -half : half)) / (int32_t)block->n;
}

void ubt_rssi_init(struct ubt_rssi *rssi)
{
	rssi->cs_no_squelch = false;
	rssi->cs_req = UBT_SQUELCH_MIN;
	rssi->cs_cur = UBT_SQUELCH_MIN;
	for (unsigned int i = 0; i < UBT_RSSI_CHANNELS; i++) {
		rssi->iir[i] = IIR_NONE;
	}
}

/* Index of a channel in the average table: slot 0 for anything outside the BR band. */
static unsigned int chan_slot(uint16_t mhz)
{
	if (mhz < 2402U || mhz > 2480U) {
		return 0;
	}
	return (unsigned int)(mhz - 2402U);
}

void ubt_rssi_set_squelch(struct ubt_rssi *rssi, int8_t req)
{
	rssi->cs_req = req;
}

int8_t ubt_rssi_get_squelch(const struct ubt_rssi *rssi)
{
	return rssi->cs_req;
}

/*
 * cs_threshold_set(): the CC2400's carrier sense threshold is in 4 dB steps, written as
 * ((level + 56) & 0xfc); the level in force is what that register value stands for.
 */
void ubt_rssi_squelch_update(struct ubt_rssi *rssi, uint16_t channel_mhz)
{
	int level;

	if (rssi->cs_req > 0) {
		/* Relative: this many dB over the channel's average. */
		level = ubt_rssi_iir_get(rssi, channel_mhz) - UBT_RSSI_OFFSET + rssi->cs_req;
	} else {
		level = rssi->cs_req;
	}
	level = level < UBT_SQUELCH_MIN ? UBT_SQUELCH_MIN : level;
	level = level > UBT_SQUELCH_MAX ? UBT_SQUELCH_MAX : level;
	rssi->cs_no_squelch = level <= UBT_SQUELCH_MIN;
	rssi->cs_cur = (int8_t)((int8_t)((level + 56) & 0xfc) - 56);
}

uint8_t ubt_rssi_squelch_pwr(const struct ubt_rssi *rssi)
{
	int power;

	if (rssi->cs_no_squelch) {
		return 0;
	}
	/* pwr = dBm_x2 + 200 - k, at least 1 (0 means no squelch to the demodulator). */
	power = 2 * rssi->cs_cur + 200 - k_half_db;
	return (uint8_t)(power < 1 ? 1 : (power > 255 ? 255 : power));
}

int ubt_rssi_squelch_raw(const struct ubt_rssi *rssi)
{
	return rssi->cs_cur + UBT_RSSI_OFFSET;
}

void ubt_rssi_iir_update(struct ubt_rssi *rssi, uint16_t channel_mhz, const struct ubt_rssi_blk *block)
{
	unsigned int i = chan_slot(channel_mhz);
	int32_t avg, acc;

	if (block->n == 0U) {
		return; /* upstream averaged 0 in: an error, not a measurement */
	}
	avg = ubt_rssi_blk_avg_x256(block);
	if (rssi->iir[i] == IIR_NONE) {
		rssi->iir[i] = (int16_t)avg;
		return;
	}
	/* IIR using scaled int math (x256) */
	acc = (int32_t)rssi->iir[i] * (256 - RSSI_IIR_ALPHA) + avg * RSSI_IIR_ALPHA;
	rssi->iir[i] = (int16_t)((acc + 128) >> 8);
}

int8_t ubt_rssi_iir_get(const struct ubt_rssi *rssi, uint16_t channel_mhz)
{
	int16_t value = rssi->iir[chan_slot(channel_mhz)];

	if (value == IIR_NONE) {
		return UBT_RSSI_NOISE_RAW;
	}
	return (int8_t)((value + 128) >> 8);
}

void ubt_floor_hist_init(struct ubt_floor_hist *hist)
{
	memset(hist, 0, sizeof(*hist));
}

ESP_SDR_CODE(SAMPLE, ubt_floor_hist_add)
void ubt_floor_hist_add(struct ubt_floor_hist *hist, uint8_t pwr)
{
	uint16_t *bin = &hist->n[pwr >> 1];

	if (*bin != UINT16_MAX) {
		(*bin)++;
		hist->total++;
	}
}

uint8_t ubt_floor_hist_get(const struct ubt_floor_hist *hist)
{
	uint32_t want = (hist->total * UBT_FLOOR_PCT + 99U) / 100U;
	uint32_t sum = 0;

	if (hist->total == 0U) {
		return 0;
	}
	for (unsigned int bin = 0; bin < UBT_FLOOR_BINS; bin++) {
		sum += hist->n[bin];
		if (sum >= want) {
			/* The bin's middle, then the offset. */
			return (uint8_t)clampi((int)(2U * bin + 1U) + UBT_FLOOR_OFFSET, 1, 255);
		}
	}
	return 255;
}

/*
 * Measured with the XIAO C6 at -15 dBm on channel 39 (2026-11-11): gains 60, 52, 44 and 36 read
 * it 0, 8.4, 17.0 and 25.2 dB lower.
 */
const uint8_t ubt_guard_gain[UBT_GUARD_LEVELS] = {60, 52, 44, 36};
const uint8_t ubt_guard_drop_x2[UBT_GUARD_LEVELS] = {0, 17, 34, 50};

const struct esp_sdr_gain_guard_cfg ubt_guard_cfg = {
	.levels = UBT_GUARD_LEVELS,
	.down_n = UBT_GUARD_DOWN_N,
	.down_ms = UBT_GUARD_DOWN_MS,
	.up_ms = UBT_GUARD_UP_MS,
	.up_max_ms = UBT_GUARD_UP_MAX_MS,
	.bounce_ms = UBT_GUARD_BOUNCE_MS,
};
