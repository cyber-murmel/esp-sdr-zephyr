/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Software 802.15.4 2.4 GHz O-QPSK PHY (portable C, no Zephyr deps).
 * Assumes 4 MS/s interleaved int16 I/Q (2 samples per chip, 2 Mchip/s).
 *
 * RX: MSK-style discriminator -> hard chips -> 32-chip correlation, per
 * receiver instance (struct ieee154_phy_rx); the original API runs one
 * static instance.
 * TX: reference modulator (also used to calibrate MSK_MASK, see below).
 */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/ieee154_phy.h>

/* CALIBRATE: one of 0, 0x55555555, 0xAAAAAAAA, 0xFFFFFFFF.
 * Modulate a frame with ieee154_phy_modulate(), feed it to
 * ieee154_phy_rx_block() and pick the mask that decodes. Then confirm on a
 * real over-the-air capture. */
#ifndef MSK_MASK
#define MSK_MASK     0xAAAAAAAAu  /* see test_calibration_noiseless */
#endif
#define SYNC_MAX_ERR 6    /* chip errors allowed when hunting preamble */
#define DATA_MAX_ERR 10   /* chip errors allowed per data symbol */
#define MAX_PSDU     IEEE154_PHY_PSDU_MAX

static uint32_t chips_raw[16]; /* c0 = MSB */
static uint32_t chips_msk[16]; /* as seen by the discriminator */

/* The discriminator measures the phase step over one chip period, i.e. the
 * DIFFERENCE of adjacent chips (MSK), not the chip itself:
 *   d_k = c_k ^ c_(k+1) ^ parity(k)  (^ global inversion, both in MSK_MASK)
 * The 32nd bit of a symbol depends on the next symbol's first chip, so it is
 * masked out of every comparison. */
#define DMASK 0xFFFFFFFEu

/* SWAR population count: cores without a popcount instruction otherwise call libgcc. */
static inline int popcount32(uint32_t value)
{
	value = value - ((value >> 1) & 0x55555555u);
	value = (value & 0x33333333u) + ((value >> 2) & 0x33333333u);
	value = (value + (value >> 4)) & 0x0f0f0f0fu;
	return (int)((value * 0x01010101u) >> 24);
}

/* Bits set per byte, for the preamble test. */
#define P2(n) n, n + 1, n + 1, n + 2
#define P4(n) P2(n), P2(n + 1), P2(n + 1), P2(n + 2)
#define P6(n) P4(n), P4(n + 1), P4(n + 1), P4(n + 2)
static const uint8_t pop8[256] = {P6(0), P6(1), P6(1), P6(2)};

/* popcount(x) <= SYNC_MAX_ERR; noise usually fails on the first two bytes. */
static inline int sync_close(uint32_t xor_word)
{
	unsigned int bit_errors = pop8[xor_word & 0xffu] + pop8[(xor_word >> 8) & 0xffu];

	if (bit_errors > SYNC_MAX_ERR) {
		return 0;
	}
	bit_errors += pop8[(xor_word >> 16) & 0xffu];
	if (bit_errors > SYNC_MAX_ERR) {
		return 0;
	}
	return bit_errors + pop8[xor_word >> 24] <= SYNC_MAX_ERR;
}

static inline uint32_t ror32(uint32_t value, int count_bits)
{
	count_bits &= 31;
	return count_bits ? (value >> count_bits) | (value << (32 - count_bits)) : value;
}

void ieee154_phy_init(void)
{
	/* 11011001110000110101001000101110 */
	const uint32_t symbol0_chips = 0xD9C3522Eu;

	for (int k = 0; k < 8; k++) {
		chips_raw[k] = ror32(symbol0_chips, 4 * k);            /* shift 4 chips/symbol */
		chips_raw[k + 8] = chips_raw[k] ^ 0x55555555u; /* invert odd chips */
	}
	for (int k = 0; k < 16; k++) {
		chips_msk[k] = (chips_raw[k] ^ (chips_raw[k] << 1) ^ MSK_MASK) & DMASK;
	}
}

/*
 * The FCS: CRC-16/KERMIT (polynomial 0x1021 reflected, initial 0), four bits a step from the
 * remainders of the 16 nibbles: a quarter of the bitwise loop's steps and no RAM.
 */
static const uint16_t crc16_nibble[16] = {
	0x0000, 0x1081, 0x2102, 0x3183, 0x4204, 0x5285, 0x6306, 0x7387,
	0x8408, 0x9489, 0xa50a, 0xb58b, 0xc60c, 0xd68d, 0xe70e, 0xf78f,
};

ESP_SDR_CODE(EVENT, crc16)
static uint16_t crc16(const uint8_t *data, int length_bytes)
{
	uint16_t crc = 0;

	while (length_bytes--) {
		crc ^= *data++;
		crc = (crc >> 4) ^ crc16_nibble[crc & 15];
		crc = (crc >> 4) ^ crc16_nibble[crc & 15];
	}
	return crc;
}

/* ---------------------------------------------------------------- RX */

/* Tracker states; ST_HUNT is 0 so that a zeroed receiver is idle. */
enum { ST_HUNT, ST_PREAMBLE, ST_SFD2, ST_PHR, ST_PSDU };

/* The receiver behind the original API. */
static struct ieee154_phy_rx g_rx;

void ieee154_phy_set_hdr_cb_i(struct ieee154_phy_rx *receiver, ieee154_phy_hdr_cb_t callback, void *user)
{
	receiver->hdr_cb = callback;
	receiver->hdr_user = user;
}

void ieee154_phy_set_rx_cb_i(struct ieee154_phy_rx *receiver, ieee154_phy_frame_cb_t callback, void *user)
{
	receiver->cb = callback;
	receiver->user = user;
}

void ieee154_phy_set_all_cb_i(struct ieee154_phy_rx *receiver, ieee154_phy_all_cb_t callback, void *user)
{
	receiver->all_cb = callback;
	receiver->all_user = user;
}

void ieee154_phy_set_hdr_cb(ieee154_phy_hdr_cb_t callback, void *user)
{
	ieee154_phy_set_hdr_cb_i(&g_rx, callback, user);
}

void ieee154_phy_set_rx_cb(ieee154_phy_frame_cb_t callback, void *user)
{
	ieee154_phy_set_rx_cb_i(&g_rx, callback, user);
}

/*
 * Symbol k + 8 is symbol k with its odd chips inverted, so the discriminator sees the complement:
 * chips_msk[k + 8] == ~chips_msk[k] & DMASK, and its errors are 31 less those of k. Half the
 * popcounts, the same winner, ties to the lowest symbol as before.
 */
ESP_SDR_CODE(SAMPLE, match)
static int match(uint32_t window, int *err)
{
	int best = 0, best_errors = 33, errors[8];

	for (int k = 0; k < 8; k++) {
		errors[k] = popcount32((window ^ chips_msk[k]) & DMASK);
		if (errors[k] < best_errors) {
			best_errors = errors[k];
			best = k;
		}
	}
	for (int k = 0; k < 8; k++) {
		if (31 - errors[k] < best_errors) {
			best_errors = 31 - errors[k];
			best = k + 8;
		}
	}
	*err = best_errors;
	return best;
}

static void trk_reset(struct ieee154_phy_trk *trk)
{
	trk->st = ST_HUNT;
	trk->run = 0;
}

/*
 * A complete PSDU in tracker trk: the FCS decides who gets it. A good frame goes to both
 * callbacks and stops the sibling tracker (the other sampling phase) delivering it again; a bad
 * one goes to the all-frames callback only, once: both trackers may complete it, a sample or two
 * apart (a good copy from the sibling still follows: ieee154_phy_all_cb_t).
 */
ESP_SDR_CODE(EVENT, frame_done)
static void frame_done(struct ieee154_phy_rx *receiver, struct ieee154_phy_trk *trk)
{
	struct ieee154_phy_trk *sib = trk == &receiver->trk[0] ? &receiver->trk[1] : &receiver->trk[0];
	uint16_t fcs = trk->buf[trk->len - 2] | (trk->buf[trk->len - 1] << 8);
	int avg = trk->err_sum / trk->nsym;
	int lqi = 255 - avg * 25;

	lqi = lqi < 0 ? 0 : lqi;
	receiver->frame_start = receiver->pos - IEEE154_PHY_FRAME_SAMPLES(trk->len);
	if (crc16(trk->buf, trk->len - 2) == fcs) {
		receiver->counts.fcs_good++;
		if (receiver->cb) {
			receiver->cb(trk->buf, trk->len, lqi, receiver->user);
		}
		if (receiver->all_cb) {
			receiver->all_cb(trk->buf, trk->len, lqi, true, receiver->all_user);
		}
		/* Only on success: stop the sibling phase tracker delivering it twice. */
		trk_reset(sib);
		return;
	}
	receiver->counts.fcs_bad++;
	if (receiver->all_cb) {
		int32_t distance_samples = (int32_t)(receiver->pos - receiver->bad_end);

		if (!receiver->bad_seen || distance_samples > IEEE154_PHY_DUP_SAMPLES || distance_samples < -IEEE154_PHY_DUP_SAMPLES) {
			receiver->bad_seen = true;
			receiver->bad_end = receiver->pos;
			receiver->all_cb(trk->buf, trk->len, lqi, false, receiver->all_user);
		}
	}
}

/* A hunting tracker's preamble chip: count the run of zero symbols, start the preamble at 4. */
static inline __attribute__((always_inline)) void trk_hunt_chip(struct ieee154_phy_rx *receiver,
								struct ieee154_phy_trk *trk)
{
	if (popcount32((trk->win ^ chips_msk[0]) & DMASK) > SYNC_MAX_ERR) {
		return;
	}
	trk->run = (trk->run && trk->nchip - trk->anchor == 32) ? trk->run + 1 : 1;
	trk->anchor = trk->nchip;
	if (trk->run > receiver->run_max) {
		receiver->run_max = trk->run;
	}
	if (trk->run >= 4) {
		trk->st = ST_PREAMBLE;
		receiver->counts.preamble++;
	}
}

/* The PHR symbol that completes the length byte: start the PSDU, or drop a too short frame. */
static inline __attribute__((always_inline)) void trk_take_phr(struct ieee154_phy_rx *receiver,
							       struct ieee154_phy_trk *trk,
							       uint8_t byte)
{
	trk->len = byte & 0x7F;
	if (trk->len < 5) {   /* shortest legal frame is an ACK */
		receiver->counts.short_phr++;
		trk_reset(trk);
		return;
	}
	receiver->counts.psdu++;
	trk->pos = 0;
	trk->st = ST_PSDU;
	/* A symbol is 32 chips, 64 samples at 2 per chip; a byte two symbols. */
	trk->end_pos = receiver->pos + 128U * trk->len;
	trk->hdr_want = receiver->hdr_cb != NULL &&
			receiver->hdr_cb(trk->buf, 0, trk->len, trk->end_pos, receiver->hdr_user);
}

/* A PSDU byte: offer the header to the hook, deliver the frame at its last byte. */
static inline __attribute__((always_inline)) void trk_take_psdu_byte(struct ieee154_phy_rx *receiver,
								     struct ieee154_phy_trk *trk,
								     uint8_t byte)
{
	trk->buf[trk->pos++] = byte;
	if (trk->hdr_want && trk->pos < trk->len) {
		trk->hdr_want = receiver->hdr_cb(trk->buf, trk->pos, trk->len, trk->end_pos,
						 receiver->hdr_user);
	}
	if (trk->pos == trk->len) {
		frame_done(receiver, trk);
		trk_reset(trk);
	}
}

/* PHR, then PSDU symbols; the low nibble comes first. */
static inline __attribute__((always_inline)) void trk_take_symbol(struct ieee154_phy_rx *receiver,
								  struct ieee154_phy_trk *trk,
								  int symbol, int errors)
{
	trk->err_sum += errors;
	trk->nsym++;
	if (!trk->nib_have) {
		trk->nib_lo = symbol;
		trk->nib_have = 1;
		return;
	}
	uint8_t byte = trk->nib_lo | (uint8_t)(symbol << 4);

	trk->nib_have = 0;
	if (trk->st == ST_PHR) {
		trk_take_phr(receiver, trk, byte);
	} else {
		trk_take_psdu_byte(receiver, trk, byte);
	}
}

/*
 * Everything but a preamble miss while hunting: trk->win and trk->nchip already
 * hold the new chip (ieee154_phy_rx_block_i() keeps the common case inline).
 */
ESP_SDR_CODE(SAMPLE, trk_chip_slow)
static __attribute__((noinline)) void trk_chip_slow(struct ieee154_phy_rx *receiver,
						    struct ieee154_phy_trk *trk)
{
	if (trk->st == ST_HUNT) {
		trk_hunt_chip(receiver, trk);
		return;
	}

	if (trk->nchip - trk->anchor < 32) {
		return; /* not at a symbol boundary yet */
	}
	trk->anchor = trk->nchip;

	int err;
	int symbol = match(trk->win, &err);

	/*
	 * Also in the PSDU, whose length the PHR gave: going on with the best match there turned
	 * the drops into bad FCSs and delivered no more frames (C6 to S3, 2026-11-15).
	 */
	if (err > DATA_MAX_ERR) {
		if (trk->st >= ST_PHR) {
			receiver->counts.drop_frame++;
		} else {
			receiver->counts.drop_shr++;
		}
		trk_reset(trk);
		return;
	}

	switch (trk->st) {
	case ST_PREAMBLE:      /* more zero symbols, then SFD 0xA7 (7 then A) */
		if (symbol == 7) {
			trk->st = ST_SFD2;
		} else if (symbol != 0) {
			receiver->counts.drop_shr++;
			trk_reset(trk);
		}
		break;
	case ST_SFD2:
		if (symbol == 10) {
			trk->st = ST_PHR;
			trk->nib_have = 0;
			trk->err_sum = 0;
			trk->nsym = 0;
			receiver->counts.sfd++;
		} else {
			receiver->counts.drop_shr++;
			trk_reset(trk);
		}
		break;
	default:
		trk_take_symbol(receiver, trk, symbol, err);
		break;
	}
}

uint32_t ieee154_phy_rx_position_i(const struct ieee154_phy_rx *receiver)
{
	return receiver->pos;
}

uint8_t ieee154_phy_rx_preamble_run_i(const struct ieee154_phy_rx *receiver)
{
	return receiver->run_max;
}

void ieee154_phy_rx_counts_i(const struct ieee154_phy_rx *receiver, struct ieee154_phy_counts *counts_out)
{
	*counts_out = receiver->counts;
}

void ieee154_phy_rx_counts_clear_i(struct ieee154_phy_rx *receiver)
{
	memset(&receiver->counts, 0, sizeof(receiver->counts));
}

uint32_t ieee154_phy_rx_frame_start_i(const struct ieee154_phy_rx *receiver)
{
	return receiver->frame_start;
}

void ieee154_phy_rx_reset_i(struct ieee154_phy_rx *receiver)
{
	trk_reset(&receiver->trk[0]);
	trk_reset(&receiver->trk[1]);
	receiver->pi1 = receiver->pq1 = receiver->pi2 = receiver->pq2 = 0;
	receiver->bad_seen = false;
	receiver->run_max = 0;
}

void ieee154_phy_rx_init(struct ieee154_phy_rx *receiver)
{
	memset(receiver, 0, sizeof(*receiver));
	ieee154_phy_rx_reset_i(receiver);
}

uint32_t ieee154_phy_rx_position(void)
{
	return ieee154_phy_rx_position_i(&g_rx);
}

uint32_t ieee154_phy_rx_frame_start(void)
{
	return ieee154_phy_rx_frame_start_i(&g_rx);
}

void ieee154_phy_rx_counts(struct ieee154_phy_counts *counts_out)
{
	ieee154_phy_rx_counts_i(&g_rx, counts_out);
}

void ieee154_phy_rx_counts_clear(void)
{
	ieee154_phy_rx_counts_clear_i(&g_rx);
}

void ieee154_phy_rx_reset(void)
{
	ieee154_phy_rx_reset_i(&g_rx);
}

uint32_t ieee154_phy_chips(int sym)
{
	return chips_raw[sym & 0xF];
}

/*
 * Both trackers hunting, some 99.8 % of the samples: the discriminator and the sync test alone,
 * from an even sample, the state in registers. Inside the loop below, with the frame path's state
 * live, a pair took some 92 instructions, 16 of them stack traffic. As RX_STEP does it, bit for
 * bit. The sync test looks at chips 1 to 31 in other bytes than sync_close() (the sum is the same):
 * no mask. Takes up to @p pairs pairs or up to the first hit, the last sample taken; returns the
 * samples taken and sets *hit to the hit's tracker (0 or 1), or -1.
 */
struct hunt_st {
	int32_t dci, dcq, i1, q1, i2, q2;
	uint32_t w0, w1;
};

static inline int hunt_close(uint32_t xor_word)
{
	unsigned int bit_errors = pop8[(xor_word >> 1) & 0xffu] + pop8[(xor_word >> 9) & 0xffu];

	if (bit_errors > SYNC_MAX_ERR) {
		return 0;
	}
	/*
	 * Some 77 % of noise ends above, so no more before it: else GCC works out the other bytes
	 * ahead of the test, and the registers they take push the history onto the stack.
	 */
	__asm__ volatile("" : "+r"(xor_word));
	bit_errors += pop8[(xor_word >> 17) & 0xffu];
	if (bit_errors > SYNC_MAX_ERR) {
		return 0;
	}
	return bit_errors + pop8[xor_word >> 25] <= SYNC_MAX_ERR;
}

#define HUNT_STEP(w_, pi_, pq_, xi_, xq_)                                                     \
	do {                                                                                 \
		dci += ((xi_) * 256 - dci) >> 8;                                             \
		dcq += ((xq_) * 256 - dcq) >> 8;                                             \
		xi_ -= dci >> 8;                                                             \
		xq_ -= dcq >> 8;                                                             \
		phase_step = (xq_) * (pi_) - (xi_) * (pq_);                                           \
		pi_ = xi_;                                                                   \
		pq_ = xq_;                                                                   \
		w_ = (w_ << 1) | (uint32_t)(phase_step > 0);                                          \
	} while (0)

ESP_SDR_CODE(SAMPLE, hunt_pairs)
static __attribute__((noinline, optimize("O2"))) size_t hunt_pairs(struct hunt_st *state,
								   const int16_t *samples_iq,
								   size_t pairs, int *hit)
{
	int32_t dci = state->dci, dcq = state->dcq;
	/* Two samples back of the pair's first (a) and second (b): the same tracker's last. */
	int32_t prev_a_i = state->i2, prev_a_q = state->q2, prev_b_i = state->i1, prev_b_q = state->q1;
	uint32_t win_even = state->w0, win_odd = state->w1;
	const uint32_t ref = chips_msk[0];
	const int16_t *cursor = samples_iq, *const end = samples_iq + 4U * pairs;
	int hit_trk = -1;

	while (cursor != end) {
		int32_t x_i = cursor[0], x_q = cursor[1], phase_step;

		HUNT_STEP(win_even, prev_a_i, prev_a_q, x_i, x_q);
		if (hunt_close(win_even ^ ref)) {
			hit_trk = 0;
			cursor += 2;
			break;
		}
		x_i = cursor[2];
		x_q = cursor[3];
		HUNT_STEP(win_odd, prev_b_i, prev_b_q, x_i, x_q);
		cursor += 4;
		if (hunt_close(win_odd ^ ref)) {
			hit_trk = 1;
			break;
		}
	}
	state->dci = dci;
	state->dcq = dcq;
	if (hit_trk == 0) {
		state->i1 = prev_a_i;
		state->q1 = prev_a_q;
		state->i2 = prev_b_i;
		state->q2 = prev_b_q;
	} else {
		state->i1 = prev_b_i;
		state->q1 = prev_b_q;
		state->i2 = prev_a_i;
		state->q2 = prev_a_q;
	}
	state->w0 = win_even;
	state->w1 = win_odd;
	*hit = hit_trk;
	return (size_t)(cursor - samples_iq) / 2U;
}

/*
 * samples_iq: interleaved I,Q int16 at 4 MS/s. Call with consecutive blocks.
 * Even samples (from n_total) go to tracker 0, odd ones to tracker 1. The
 * state lives in locals (builds without strict aliasing would reload it
 * after every store), chip counts are derived from the sample index, and
 * only a preamble hit or a frame in progress leaves the inline path. The
 * instance is one pointer, loaded once; the loop writes it only on that path.
 */
#define RX_STEP(w_, s_, a_, trk, cnt)                                                         \
	do {                                                                                 \
		int32_t x_i = samples_iq[2 * k], x_q = samples_iq[2 * k + 1], phase_step;                               \
                                                                                             \
		/* Track DC only while idle: MSK has energy near DC. */                      \
		if (hunting) {                                                               \
			dci += (x_i * 256 - dci) >> 8;                                        \
			dcq += (x_q * 256 - dcq) >> 8;                                        \
		}                                                                            \
		x_i -= dci >> 8;                                                              \
		x_q -= dcq >> 8;                                                              \
		/* Im(x[n] * conj(x[n-2])): sign = phase step over one chip */             \
		phase_step = x_q * i_prev2 - x_i * q_prev2;                                                       \
		i_prev2 = i_prev1; q_prev2 = q_prev1;                                                            \
		i_prev1 = x_i; q_prev1 = x_q;                                                            \
		w_ = (w_ << 1) | (uint32_t)(phase_step > 0);                                          \
		/* Hunting: a preamble chip match; in a frame: a symbol boundary. */      \
		if ((s_) == ST_HUNT ? sync_close((w_ ^ ref) & DMASK)                        \
				    : (uint32_t)(cnt) - (a_) >= 32U) {                       \
			(trk)->win = w_;                                                       \
			(trk)->nchip = (cnt);                                                  \
			receiver->pos = samples_before + (uint32_t)k + 1U;                                     \
			trk_chip_slow(receiver, trk);                                                \
			state_even = trk_even->st;                                                         \
			state_odd = trk_odd->st;                                                         \
			anchor_even = trk_even->anchor;                                                     \
			anchor_odd = trk_odd->anchor;                                                     \
			hunting = state_even == ST_HUNT && state_odd == ST_HUNT;                            \
		}                                                                            \
	} while (0)

ESP_SDR_CODE(SAMPLE, ieee154_phy_rx_block_i)
void ieee154_phy_rx_block_i(struct ieee154_phy_rx *receiver, const int16_t *samples_iq, size_t count_samples)
{
	int32_t dci = receiver->dc_i, dcq = receiver->dc_q, i_prev1 = receiver->pi1, q_prev1 = receiver->pq1, i_prev2 = receiver->pi2,
		q_prev2 = receiver->pq2;
	const uint32_t samples_before = receiver->n_total;
	struct ieee154_phy_trk *trk_even = &receiver->trk[samples_before & 1], *trk_odd = &receiver->trk[(samples_before + 1) & 1];
	uint32_t win_even = trk_even->win, win_odd = trk_odd->win, nchip_even = trk_even->nchip, nchip_odd = trk_odd->nchip;
	uint8_t state_even = trk_even->st, state_odd = trk_odd->st;
	uint32_t anchor_even = trk_even->anchor, anchor_odd = trk_odd->anchor;
	int hunting = state_even == ST_HUNT && state_odd == ST_HUNT;
	const uint32_t ref = chips_msk[0];
	size_t k = 0;

	receiver->pos = samples_before;

	/* Sample k goes to trk_even for even k: chip count nchip_even + k / 2 + 1 after it. */
	while (k < count_samples) {
		if ((k & 1U) != 0U) {
			RX_STEP(win_odd, state_odd, anchor_odd, trk_odd, nchip_odd + (uint32_t)k / 2U + 1U);
			k++;
			continue;
		}
		if (hunting && k + 1 < count_samples) {
			struct hunt_st hunt_state = {dci, dcq, i_prev1, q_prev1, i_prev2, q_prev2, win_even, win_odd};
			int hit;

			k += hunt_pairs(&hunt_state, &samples_iq[2 * k], (count_samples - k) / 2U, &hit);
			dci = hunt_state.dci;
			dcq = hunt_state.dcq;
			i_prev1 = hunt_state.i1;
			q_prev1 = hunt_state.q1;
			i_prev2 = hunt_state.i2;
			q_prev2 = hunt_state.q2;
			win_even = hunt_state.w0;
			win_odd = hunt_state.w1;
			if (hit >= 0) {
				/* As RX_STEP's hit, for the last sample taken. */
				struct ieee154_phy_trk *hit_trk = hit == 0 ? trk_even : trk_odd;
				const size_t j = k - 1U;

				hit_trk->win = hit == 0 ? win_even : win_odd;
				hit_trk->nchip = (hit == 0 ? nchip_even : nchip_odd) + (uint32_t)j / 2U + 1U;
				receiver->pos = samples_before + (uint32_t)j + 1U;
				trk_chip_slow(receiver, hit_trk);
				state_even = trk_even->st;
				state_odd = trk_odd->st;
				anchor_even = trk_even->anchor;
				anchor_odd = trk_odd->anchor;
				hunting = state_even == ST_HUNT && state_odd == ST_HUNT;
			}
			continue;
		}
		/* A frame in a tracker: pairs through RX_STEP until both hunt again. */
		RX_STEP(win_even, state_even, anchor_even, trk_even, nchip_even + (uint32_t)k / 2U + 1U);
		k++;
		for (; k + 1 < count_samples && !hunting; k++) {
			RX_STEP(win_odd, state_odd, anchor_odd, trk_odd, nchip_odd + (uint32_t)k / 2U + 1U);
			k++;
			RX_STEP(win_even, state_even, anchor_even, trk_even, nchip_even + (uint32_t)k / 2U + 1U);
		}
	}
	trk_even->win = win_even;
	trk_even->nchip = nchip_even + (uint32_t)(count_samples + 1) / 2U;
	trk_odd->win = win_odd;
	trk_odd->nchip = nchip_odd + (uint32_t)count_samples / 2U;
	receiver->dc_i = dci;
	receiver->dc_q = dcq;
	receiver->pi1 = i_prev1;
	receiver->pq1 = q_prev1;
	receiver->pi2 = i_prev2;
	receiver->pq2 = q_prev2;
	receiver->n_total = samples_before + (uint32_t)count_samples;
}

void ieee154_phy_rx_block(const int16_t *samples_iq, size_t count_samples)
{
	ieee154_phy_rx_block_i(&g_rx, samples_iq, count_samples);
}

/* ---------------------------------------------------------------- TX */

/* Half-sine pulse over 2 chips = 4 samples (x1000) */
static const int16_t half_sine[4] = { 0, 707, 1000, 707 };

/* One chip's half-sine pulse, added to its rail (I for even chips, Q for odd ones). */
static void modulate_chip(int16_t *rail, size_t chip_position, int signed_amp)
{
	for (int pulse_sample = 0; pulse_sample < 4; pulse_sample++) {
		rail[2 * (2 * chip_position + pulse_sample)] +=
			(int16_t)(signed_amp * half_sine[pulse_sample] / 1000);
	}
}

/*
 * Modulate SHR + PHR + psdu (psdu must already include the 2-byte FCS).
 * Returns number of complex samples written to out (interleaved I,Q),
 * or 0 if out is too small. Even chips -> I, odd chips -> Q, Q delayed
 * by one chip (2 samples), which is the O-QPSK offset.
 */
size_t ieee154_phy_modulate(const uint8_t *psdu, uint8_t len, int16_t amp, int16_t *out,
			    size_t max_samples)
{
	size_t nbytes = 6 + len;
	size_t nchips = nbytes * 2 * 32;
	size_t count_samples = 2 * nchips + 4;

	if (count_samples > max_samples) {
		return 0;
	}
	memset(out, 0, count_samples * 2 * sizeof(int16_t));

	size_t k = 0;

	for (size_t byte_index = 0; byte_index < nbytes; byte_index++) {
		uint8_t byte_value = byte_index < 4 ? 0x00 : byte_index == 4 ? 0xA7 :
			    byte_index == 5 ? len : psdu[byte_index - 6];

		for (int nib = 0; nib < 2; nib++) {
			uint32_t chips_word = chips_raw[(byte_value >> (4 * nib)) & 0xF];

			for (int chip_index = 0; chip_index < 32; chip_index++, k++) {
				bool chip_set = ((chips_word >> (31 - chip_index)) & 1) != 0;

				modulate_chip(out + (k & 1), k, chip_set ? amp : -amp);
			}
		}
	}
	return count_samples;
}

/* Append FCS (little endian) to buf[0..length_bytes-1]; returns new length. */
size_t ieee154_phy_append_fcs(uint8_t *buf, size_t length_bytes)
{
	uint16_t crc = crc16(buf, length_bytes);

	buf[length_bytes] = crc & 0xFF;
	buf[length_bytes + 1] = crc >> 8;
	return length_bytes + 2;
}
