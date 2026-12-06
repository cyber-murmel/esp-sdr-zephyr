/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * RX_SYMBOLS block builder, see ubt_br.h.
 */

#include <string.h>

#include "ubt_br.h"

/* Samples from a symbol's decision instant to its end. */
#define SYM_HALF (GFSK_SAMPLES_PER_SYM / 2U)

static void default_stamp(void *ctx, uint32_t t_end, uint8_t *clkn_high, uint32_t *clk100ns)
{
	/* 4 MS/s samples are 2.5 units of 100 ns. */
	uint64_t t100 = (uint64_t)t_end * 5U / 2U;
	uint64_t ticks = t100 / UBT_CLK100NS_PER_CLKN;

	(void)ctx;
	*clkn_high = (uint8_t)((ticks >> 20) & 0xffU);
	*clk100ns = (uint32_t)(t100 % UBT_CLK100NS_WRAP);
}

static void block_reset(struct ubt_br *br_state)
{
	memset(br_state->pkt.data, 0, sizeof(br_state->pkt.data));
	br_state->nsym = 0;
	br_state->nreal = 0;
	br_state->pw_max = 0;
	br_state->pw_min = 255;
	br_state->pw_n = 0;
	br_state->pw_sum = 0;
}

void ubt_br_init(struct ubt_br *br_state, ubt_br_emit_fn emit, ubt_br_stamp_fn stamp, void *ctx,
		 struct ubt_rssi *rssi)
{
	memset(br_state, 0, sizeof(*br_state));
	br_state->emit = emit;
	br_state->stamp = stamp != NULL ? stamp : default_stamp;
	br_state->ctx = ctx;
	br_state->rssi = rssi;
	br_state->channel_mhz = 2441;
	block_reset(br_state);
}

void ubt_br_set_drop(struct ubt_br *br_state, uint16_t after_idle_blocks)
{
	br_state->drop_after = after_idle_blocks;
}

void ubt_br_gap(struct ubt_br *br_state)
{
	br_state->status |= DMA_OVERFLOW;
}

void ubt_br_retune(struct ubt_br *br_state, uint16_t channel_mhz)
{
	br_state->channel_mhz = channel_mhz;
	br_state->started = false;
	br_state->cs_latch = false;
	br_state->idle_run = 0;
	br_state->status |= DISCARD;
	block_reset(br_state);
	if (br_state->rssi != NULL) {
		ubt_rssi_squelch_update(br_state->rssi, channel_mhz);
	}
}

/* The block is full, its last symbol's decision instant is @p t_last. */
static void block_finish(struct ubt_br *br_state, uint32_t t_last)
{
	struct ubt_rssi *rssi = br_state->rssi;
	usb_pkt_rx *p = &br_state->pkt;
	bool idle = br_state->nreal == 0U;
	uint8_t status = br_state->status;
	int avg_pwr = br_state->pw_n != 0U ? (int)((br_state->pw_sum + br_state->pw_n / 2U) / br_state->pw_n) : 0;

	br_state->status = 0;
	br_state->blocks++;
	/* The channel's average sees every block, idle ones included: that is the noise floor. */
	if (rssi != NULL && br_state->pw_n != 0U) {
		struct ubt_rssi_blk blk;
		int32_t per = (ubt_rssi_get_cal() - 200) * 128 + UBT_RSSI_OFFSET * 256;

		blk.max = ubt_rssi_raw(br_state->pw_max);
		blk.min = ubt_rssi_raw(br_state->pw_min);
		blk.n = br_state->pw_n;
		blk.sum = (int32_t)br_state->pw_sum * 128 + (int32_t)br_state->pw_n * per;
		ubt_rssi_iir_update(rssi, br_state->channel_mhz, &blk);
	}
	if (idle) {
		br_state->idle_blocks++;
		if (br_state->idle_run < UINT16_MAX) {
			br_state->idle_run++;
		}
		if (br_state->drop_after != 0U && br_state->idle_run > br_state->drop_after) {
			br_state->dropped_blocks++;
			br_state->status |= status; /* the flags go on the next block sent */
			return;
		}
	} else {
		br_state->idle_run = 0;
	}
	p->pkt_type = BR_PACKET;
	if (rssi != NULL) {
		if (br_state->cs_latch || rssi->cs_no_squelch) {
			status |= CS_TRIGGER;
		}
		if (ubt_rssi_dbm_x2(br_state->pw_max) >= 2 * rssi->cs_cur) {
			status |= RSSI_TRIGGER;
		}
	}
	br_state->cs_latch = false;
	p->status = status;
	p->channel = (uint8_t)((br_state->channel_mhz - 2402U) & 0xffU);
	br_state->stamp(br_state->ctx, t_last + SYM_HALF, &p->clkn_high, &p->clk100ns);
	p->rssi_max = ubt_rssi_br_raw(br_state->pw_max);
	p->rssi_min = ubt_rssi_br_raw(br_state->pw_min);
	p->rssi_avg = rssi != NULL ? ubt_rssi_br_raw_from_dbm(ubt_rssi_iir_get(rssi, br_state->channel_mhz) -
							 UBT_RSSI_OFFSET)
				: ubt_rssi_br_raw((uint8_t)avg_pwr);
	p->rssi_count = (uint8_t)(br_state->pw_n > 255U ? 255U : br_state->pw_n);
	p->reserved[0] = 0;
	p->reserved[1] = 0;
	br_state->emit(br_state->ctx, p);
}

/* One slot: a symbol (real or idle) at decision instant t. */
static inline void place(struct ubt_br *br_state, uint32_t ticks, unsigned int bit, uint8_t pwr, bool real)
{
	if (bit != 0U) {
		br_state->pkt.data[br_state->nsym >> 3] |= (uint8_t)(0x80U >> (br_state->nsym & 7U));
	}
	br_state->pw_max = pwr > br_state->pw_max ? pwr : br_state->pw_max;
	br_state->pw_min = pwr < br_state->pw_min ? pwr : br_state->pw_min;
	br_state->pw_sum += pwr;
	br_state->pw_n++;
	br_state->nreal += real ? 1U : 0U;
	if (++br_state->nsym == UBT_BR_BLOCK_SYMS) {
		block_finish(br_state, ticks);
		block_reset(br_state);
	}
}

/* @p count idle slots from the next slot on. */
static void fill_idle(struct ubt_br *br_state, uint32_t count)
{
	while (count != 0U) {
		if (br_state->nsym == 0U && count >= UBT_BR_BLOCK_SYMS) {
			/* Whole blocks of idle: no per symbol work. */
			uint32_t last = br_state->t_next + UBT_BR_SLOT * (UBT_BR_BLOCK_SYMS - 1U);

			br_state->nsym = UBT_BR_BLOCK_SYMS - 1U;
			br_state->pw_n = UBT_BR_BLOCK_SYMS - 1U;
			br_state->pw_sum = (UBT_BR_BLOCK_SYMS - 1U) * br_state->idle_pwr;
			br_state->pw_max = br_state->pw_min = br_state->idle_pwr;
			place(br_state, last, 0, br_state->idle_pwr, false);
			br_state->t_next += UBT_BR_SLOT * UBT_BR_BLOCK_SYMS;
			count -= UBT_BR_BLOCK_SYMS;
			continue;
		}
		place(br_state, br_state->t_next, 0, br_state->idle_pwr, false);
		br_state->t_next += UBT_BR_SLOT;
		count--;
	}
}

void ubt_br_advance(struct ubt_br *br_state, uint32_t horizon, uint8_t idle_pwr)
{
	int32_t delta;

	br_state->idle_pwr = idle_pwr;
	if (!br_state->started) {
		/* Squelch closed from the start: the idle blocks begin here. */
		br_state->started = true;
		br_state->t_next = horizon;
		return;
	}
	delta = (int32_t)(horizon - br_state->t_next);
	if (delta >= (int32_t)UBT_BR_SLOT) {
		fill_idle(br_state, (uint32_t)delta / UBT_BR_SLOT);
	}
}

void ubt_br_push(struct ubt_br *br_state, const struct gfsk_sym *syms, size_t count)
{
	for (size_t k = 0; k < count; k++) {
		int32_t delta;

		if (!br_state->started) {
			br_state->started = true;
			br_state->cs_latch = true;
			br_state->t_next = syms[k].t;
		}
		delta = (int32_t)(syms[k].t - br_state->t_next);
		if (delta > (int32_t)SYM_HALF) {
			/* Idle slots before it: a squelched stretch that ended. */
			fill_idle(br_state, ((uint32_t)delta + SYM_HALF) / UBT_BR_SLOT);
			br_state->cs_latch = true;
		}
		place(br_state, syms[k].t, syms[k].bit, syms[k].pwr, true);
		br_state->t_next = syms[k].t + UBT_BR_SLOT;
	}
}

static bool afh_used(const uint8_t *map, unsigned int mhz)
{
	unsigned int k = mhz - 2402U;

	return (map[k / 8U] & (1U << (k % 8U))) != 0U;
}

uint16_t ubt_br_next_channel(uint8_t hop_mode, bool afh_enabled, const uint8_t afh_map[10],
			     uint16_t mhz)
{
	unsigned int used = 0;
	unsigned int channel = mhz < 2402U || mhz > 2480U ? 2402U : mhz;

	for (unsigned int k = 2402; k <= 2480U; k++) {
		used += afh_used(afh_map, k) ? 1U : 0U;
	}
	for (unsigned int count = 0; count < 79U; count++) {
		channel += 32U;
		if (channel > 2480U) {
			channel -= 79U;
		}
		if (hop_mode == HOP_AFH) {
			if (used == 79U || !afh_used(afh_map, channel)) {
				break;
			}
		} else if (used == 0U || !afh_enabled || afh_used(afh_map, channel)) {
			break;
		}
	}
	return (uint16_t)channel;
}
