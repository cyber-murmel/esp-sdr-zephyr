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
static inline void txck_run(struct txck *check)
{
	check->bph = 0;
	check->have_base = check->have_exp = false;
}

/** The peak |I| or |Q| of a packet (iq8 counts), all checks. */
static inline void txck_peak(struct txck *check, const struct txs_wire_pkt *packet, uint32_t fmt)
{
	const int peak = txsrc_peak(packet->payload, packet->words, fmt);

	check->peak = peak > check->peak ? peak : check->peak;
}

/** One data packet against the board's own tone and the stream index (see above). */
static inline void txck_packet(struct txck *check, uint32_t fmt, const struct txs_wire_pkt *packet)
{
	static uint8_t want[2048];
	const uint32_t bytes = fmt == TXP_FMT_IQ8 ? 2U : 4U;
	uint32_t mismatch_index = packet->words;
	bool rest_zero = true;

	for (uint32_t j = 0; j < packet->words; j++) {
		const uint32_t position = (check->bph + j) % TXTG_PERIOD;

		if (fmt == TXP_FMT_IQ8) {
			want[2U * j] = (uint8_t)txtg_i8[position];
			want[2U * j + 1U] = (uint8_t)txtg_q8[position];
		} else {
			const uint32_t word = txtg_w[position];

			want[4U * j] = (uint8_t)word;
			want[4U * j + 1U] = (uint8_t)(word >> 8);
			want[4U * j + 2U] = (uint8_t)(word >> 16);
			want[4U * j + 3U] = (uint8_t)(word >> 24);
		}
	}
	for (uint32_t j = 0; j < packet->words; j++) {
		if (mismatch_index == packet->words && memcmp(want + (size_t)j * bytes, packet->payload + (size_t)j * bytes, bytes) != 0) {
			mismatch_index = j;
		}
		if (mismatch_index != packet->words && j >= mismatch_index) {
			for (uint32_t q = 0; q < bytes; q++) {
				rest_zero = rest_zero && packet->payload[(size_t)j * bytes + q] == 0;
			}
		}
	}
	if (mismatch_index == packet->words || (mismatch_index != 0 && rest_zero)) {
		/* the stream index says where the tone should be: the phase of the first word */
		if (!check->have_base) {
			check->have_base = true;
			check->base_idx = packet->index - check->bph;
		}
		if ((uint32_t)((packet->index - check->base_idx) % TXTG_PERIOD) != check->bph) {
			check->slips++;
		}
		check->nonzero += mismatch_index;
		check->padded += packet->words - mismatch_index;
		check->bph = (check->bph + mismatch_index) % TXTG_PERIOD;
	} else if (mismatch_index == 0 && rest_zero) {
		check->zero_pkts++;
	} else {
		check->wrong++;
	}
	/* the stream index of the packets follows the words received: a jump is a gap (a resync or a lost
	 * packet), a step back a repeated packet */
	if (check->have_exp && packet->index != check->exp_idx) {
		check->gaps++;
		check->dups += packet->index < check->exp_idx ? 1U : 0U;
	}
	check->have_exp = true;
	check->exp_idx = packet->index + packet->words;
}

#endif /* TX_CHECK_H_ */
