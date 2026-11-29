/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The payload checks of the fake boards (tx_fake -B, and the half duplex fake of
 * apps/osmosdr/soapy/tests/vrt_sim.c): the data of a run is the board's own tone (tx_tone_gen.h), word k
 * of what the host sends being entry k mod 351 wherever a resync puts the stream index. That is the words
 * of one packet and their order. A whole packet that is lost or repeated does not change them (the phase is
 * the same in every packet), so the stream index is checked too: against the words received (a jump is a
 * gap, a step back a repeat) and the tone's phase against the index (a slip: after a resync or zeros).
 * Zeros after the tone (the padded end of a burst) and a packet of zeros (the host had no data) are counted
 * apart, not as wrong.
 */

#ifndef TX_CHECK_H_
#define TX_CHECK_H_

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "tx_proto.h"
#include "tx_src.h"
#include "tx_tone_gen.h"
#include "txs_wire.h"

struct txck {
	uint32_t bph;    /* the tone's phase of the next word */
	bool have_base, have_exp;
	uint64_t base_idx, exp_idx;
	uint64_t nonzero, padded, zero_pkts, gaps, dups, slips, wrong;
	int peak;
};

/** A new run: the phase and the index start again; the counts go on. */
static inline void txck_run(struct txck *c)
{
	c->bph = 0;
	c->have_base = c->have_exp = false;
}

/** The peak |I| or |Q| of a packet (iq8 counts), all checks. */
static inline void txck_peak(struct txck *c, const struct txs_wire_pkt *pk, uint32_t fmt)
{
	const int p = txsrc_peak(pk->payload, pk->words, fmt);

	c->peak = p > c->peak ? p : c->peak;
}

/** One data packet against the board's own tone and the stream index (see above). */
static inline void txck_packet(struct txck *c, uint32_t fmt, const struct txs_wire_pkt *pk)
{
	static uint8_t want[2048];
	const uint32_t sb = fmt == TXP_FMT_IQ8 ? 2U : 4U;
	uint32_t k0 = pk->words;
	bool rest_zero = true;

	for (uint32_t j = 0; j < pk->words; j++) {
		const uint32_t at = (c->bph + j) % TXTG_PERIOD;

		if (fmt == TXP_FMT_IQ8) {
			want[2U * j] = (uint8_t)txtg_i8[at];
			want[2U * j + 1U] = (uint8_t)txtg_q8[at];
		} else {
			const uint32_t w = txtg_w[at];

			want[4U * j] = (uint8_t)w;
			want[4U * j + 1U] = (uint8_t)(w >> 8);
			want[4U * j + 2U] = (uint8_t)(w >> 16);
			want[4U * j + 3U] = (uint8_t)(w >> 24);
		}
	}
	for (uint32_t j = 0; j < pk->words; j++) {
		if (k0 == pk->words && memcmp(want + (size_t)j * sb, pk->payload + (size_t)j * sb, sb) != 0) {
			k0 = j;
		}
		if (k0 != pk->words && j >= k0) {
			for (uint32_t q = 0; q < sb; q++) {
				rest_zero = rest_zero && pk->payload[(size_t)j * sb + q] == 0;
			}
		}
	}
	if (k0 == pk->words || (k0 != 0 && rest_zero)) {
		/* the stream index says where the tone should be: the phase of the first word */
		if (!c->have_base) {
			c->have_base = true;
			c->base_idx = pk->index - c->bph;
		}
		if ((uint32_t)((pk->index - c->base_idx) % TXTG_PERIOD) != c->bph) {
			c->slips++;
		}
		c->nonzero += k0;
		c->padded += pk->words - k0;
		c->bph = (c->bph + k0) % TXTG_PERIOD;
	} else if (k0 == 0 && rest_zero) {
		c->zero_pkts++;
	} else {
		c->wrong++;
	}
	/* the stream index of the packets follows the words received: a jump is a gap (a resync or a lost
	 * packet), a step back a repeated packet */
	if (c->have_exp && pk->index != c->exp_idx) {
		c->gaps++;
		c->dups += pk->index < c->exp_idx ? 1U : 0U;
	}
	c->have_exp = true;
	c->exp_idx = pk->index + pk->words;
}

#endif /* TX_CHECK_H_ */
