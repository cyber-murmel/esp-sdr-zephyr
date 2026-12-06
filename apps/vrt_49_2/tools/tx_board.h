/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A model of the board for the sender's tests (tests/host/vrt_49_2/test_tx.c on a virtual clock, tx_fake.c on a real
 * one): a play index advancing at the sample rate, two windows of `group` words, the credit rule
 * of doc/dev/txs.md (credit = end of the open window + depth; before the first packet only the
 * first window's end), packets placed into the open window by index, underruns when a window is
 * closed short, a restart index. Time is a parameter, in ns. Not the real jitter cursor (no
 * reordering, holes or duplicates), only what the sender's pacing depends on.
 */

#ifndef TX_BOARD_H_
#define TX_BOARD_H_

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "tx_proto.h"

#define TBM_WQ 512U

struct tbm {
	uint32_t rate_msps, npw, group, depth, pnr, session;
	int64_t start_delay_ns, drift_ppm;
	uint64_t base;              /* index of the first word of the first window */
	bool started, run, closed;  /* started: a data word was seen */
	int64_t t0;                 /* time of play == base */
	uint64_t lo, hi, cursor;
	uint32_t underruns, status_seq;
	uint64_t lost, late, far, placed, unfilled;
	struct {
		uint64_t idx;
		uint32_t n;
	} wq[TBM_WQ];
	uint32_t nwq;
};

/**
 * The most words of credit depth the model holds for packets of pkt_words. What a sender puts beyond
 * the open window (its credit is the window's end + depth) waits in a queue of TBM_WQ entries, one
 * a packet: ceil(depth / pkt_words) of them and the one the window's end splits. A packet that finds
 * the queue full is dropped (far), a hole that shows as lost words and underruns although the sender
 * kept to the depth the model told it. So a deeper depth is clamped (tbm_depth_fit()), two entries
 * stay free: 510 packets of 702 words (iq8), 510 of 351 (w32), at any rate.
 */
static inline uint32_t tbm_depth_max(uint32_t pkt_words)
{
	return (TBM_WQ - 2U) * pkt_words;
}

/**
 * What a data socket of sock_bytes (SO_RCVBUF as getsockopt() says it, the kernel's doubled value) holds of the sender's
 * catch-up: at the start and after a late wake it sends up to the credit at once, the first window + depth, and a receiver
 * that is not running meanwhile finds those packets in the socket, each charged TBM_SKB_BYTES. More is dropped in the
 * kernel (a hole in the stream, lost words): a net.core.rmem_max of 212992 (the default; a CI runner) holds 166 packets,
 * a depth of 100 packets of 702 words and the first window need 147, the same depth in w32 packets (351 words) 293.
 * 4 << 20 asked for with an rmem_max of 8 << 20 holds 3277. 0: unknown, no limit.
 */
#define TBM_SKB_BYTES 2560U
static inline uint32_t tbm_depth_max_sock(uint32_t sock_bytes, uint32_t group, uint32_t pkt_words)
{
	uint64_t pkts = sock_bytes / TBM_SKB_BYTES, lead = (uint64_t)group + 4096U; /* + the first index, 3510 */
	uint64_t words = pkts > 2U ? (pkts - 2U) * pkt_words : 0U;

	return sock_bytes == 0U ? UINT32_MAX : words > lead ? (uint32_t)(words - lead) : 0U;
}

/**
 * The depth to run the model with: depth words as asked, cut to what the wait queue (tbm_depth_max()) and the data
 * socket (tbm_depth_max_sock()) hold, but not under floor (the real board's depth: the asker had that anyway). why
 * says what cut it, NULL when nothing did.
 */
static inline uint32_t tbm_depth_fit(uint64_t depth, uint32_t pkt_words, uint32_t sock_bytes, uint32_t group,
				     uint32_t floor, const char **why)
{
	uint64_t q = tbm_depth_max(pkt_words), samples = tbm_depth_max_sock(sock_bytes, group, pkt_words);
	uint64_t fit = depth;

	*why = NULL;
	if (fit > q) {
		fit = q;
		*why = "the model board queues";
	}
	if (samples < floor) {
		samples = floor;
	}
	if (fit > samples) {
		fit = samples;
		*why = "the data socket holds (net.core.rmem_max)";
	}
	return (uint32_t)fit;
}

static inline void tbm_init(struct tbm *board, uint32_t rate_msps, uint32_t group, uint32_t depth,
			    uint64_t first, int64_t start_delay_ns)
{
	memset(board, 0, sizeof(*board));
	board->rate_msps = rate_msps;
	board->npw = 1000U / rate_msps;
	board->group = group;
	board->depth = depth;
	board->pnr = 300U;
	board->session = 0x5d5d1234U;
	board->start_delay_ns = start_delay_ns;
	board->base = first;
	board->lo = first;
	board->hi = first + group;
	board->cursor = first;
}

static inline uint64_t tbm_play(const struct tbm *board, int64_t now)
{
	int64_t end_ns;

	if (!board->run || now <= board->t0) {
		return board->base;
	}
	end_ns = now - board->t0;
	end_ns = end_ns * (1000000 + board->drift_ppm) / 1000000; /* the board's clock runs drift_ppm fast */
	return board->base + (uint64_t)end_ns / board->npw;
}

static inline void tbm_place(struct tbm *board, uint64_t idx, uint32_t count);

static inline void tbm_flush_wait(struct tbm *board)
{
	uint32_t k = board->nwq;

	board->nwq = 0;
	for (uint32_t i = 0; i < k; i++) {
		uint64_t idx = board->wq[i].idx;
		uint32_t count = board->wq[i].n;

		tbm_place(board, idx, count);
	}
}

static inline void tbm_place(struct tbm *board, uint64_t idx, uint32_t count)
{
	while (count != 0U) {
		uint64_t wlo = board->closed ? board->hi : board->lo;
		uint32_t take;

		if (idx + count <= wlo) {
			board->late += count;
			return;
		}
		if (idx < wlo) {
			board->late += wlo - idx;
			count -= (uint32_t)(wlo - idx);
			idx = wlo;
		}
		if (idx >= board->hi + board->depth) {
			board->far += count;
			return;
		}
		if (idx >= board->hi) {
			if (board->nwq < TBM_WQ) {
				board->wq[board->nwq].idx = idx;
				board->wq[board->nwq].n = count;
				board->nwq++;
			} else {
				board->far += count;
			}
			return;
		}
		take = (uint32_t)(board->hi - idx < count ? board->hi - idx : count);
		if (idx > board->cursor) {
			board->lost += idx - board->cursor;
			board->cursor = idx;
		}
		if (idx + take > board->cursor) {
			board->placed += idx + take - board->cursor;
			board->cursor = idx + take;
		}
		idx += take;
		count -= take;
	}
}

static inline void tbm_close(struct tbm *board)
{
	if (board->cursor < board->hi) {
		if (board->started) {
			board->underruns++;
		}
		board->unfilled += board->hi - board->cursor;
		board->cursor = board->hi;
	}
	board->closed = true;
}

/** Do what is due at now: start the engine, close and flip the windows. Not called while the CPU stalls. */
static inline void tbm_advance(struct tbm *board, int64_t now)
{
	if (!board->run) {
		if (board->started && board->cursor >= board->hi) {
			board->run = true;
			board->t0 = now + board->start_delay_ns;
			board->lo = board->hi;
			board->hi += board->group;
			board->cursor = board->lo;
			tbm_flush_wait(board);
		}
		return;
	}
	for (;;) {
		uint64_t play = tbm_play(board, now);

		if (!board->closed && play + board->pnr >= board->lo) {
			tbm_close(board);
		}
		if (play < board->lo) {
			break;
		}
		if (!board->closed) {
			tbm_close(board);
		}
		board->lo = board->hi;
		board->hi += board->group;
		board->cursor = board->lo;
		board->closed = false;
		tbm_flush_wait(board);
	}
}

/** When tbm_advance() has to run next (INT64_MAX: when a packet comes). */
static inline int64_t tbm_deadline(const struct tbm *board)
{
	if (!board->run) {
		return INT64_MAX;
	}
	/* the elapsed time at which tbm_play() reaches the word, with the drift: rounded up */
	{
		int64_t words = (int64_t)(board->closed ? board->lo : board->lo - board->pnr) - (int64_t)board->base;
		int64_t need = words * (int64_t)board->npw;

		return board->t0 + (need * 1000000 + 1000000 + board->drift_ppm - 1) / (1000000 + board->drift_ppm);
	}
}

/** A data packet of n words at idx arrives (tbm_advance() was called for now). */
static inline void tbm_packet(struct tbm *board, int64_t now, uint64_t idx, uint32_t count)
{
	board->started = true;
	tbm_place(board, idx, count);
	tbm_advance(board, now);
}

static inline void tbm_status(struct tbm *board, int64_t now, struct txp_st *message)
{
	struct txp_status *status = &message->status;

	memset(message, 0, sizeof(*message));
	message->seq = board->status_seq++;
	status->session = board->session;
	status->play = tbm_play(board, now);
	status->contig = board->cursor;
	status->credit = board->started ? board->hi + board->depth : board->hi;
	status->restart = board->closed ? board->hi : board->cursor;
	status->underruns = board->underruns;
	status->lost = board->lost;
	status->late = board->late;
	message->flags = board->run && now >= board->t0 ? TXP_ST_RUNNING : 0U;
}

#endif /* TX_BOARD_H_ */
