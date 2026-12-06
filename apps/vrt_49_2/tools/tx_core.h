/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The session, credit and packetizer logic of the transmit stream's sender, as a plain C core:
 * no sockets, no clocks (the caller passes CLOCK_MONOTONIC in ns), no threads, no globals, no
 * printing. vrt_tx.c is a thin command line around it; the Soapy module's VrtLink can call it from
 * C++ (the header is static inline and has no C++ trouble; see doc/dev/txs.md "Reusing the core").
 * Not thread safe: the caller serialises calls (one mutex), except txc_header(), which only the
 * thread that sends data packets calls.
 *
 * Use:
 *   txc_init(&core, rate_msps, fmt, flags, seconds, nonce, pkt_words, max_mbps);
 *   loop of the control thread:  now = clock;
 *       while ((n = txc_poll(&c, now, buf, sizeof(buf))) > 0) send(buf, n) to the control port;
 *       on a datagram from the board:  ev = txc_rx(&core, now, data, len);
 *       sleep until txc_wake(&c) or the next datagram.
 *   loop of the data thread, when txc_state(&c) == TXC_RUN:
 *       n = txc_plan(&core, now, 16, &plan);  for k < n: idx = pl.first + k * pkt_words;
 *       txc_header(&core, pkt + k * len, idx); fill the payload (pkt_words samples of stream index idx)
 *       at pkt + k * len + TXC_HDR_BYTES; send all to the data port;  sleep until pl.wake_ns.
 *   end: txc_stop(&c) (TXEN is sent by txc_poll()); TXC_DONE when the board says ENDED.
 */

#ifndef TX_CORE_H_
#define TX_CORE_H_

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "tx_pace.h"
#include "tx_proto.h"

#define TXC_HDR_BYTES 16U
#define TXC_PROBE_PONGS 100U /* pings before TXGO: D_max is known when the run starts */

enum txc_state {
	TXC_HELLO,  /* waiting for VRTC */
	TXC_SUB,    /* subscribed, probing the delay with pings */
	TXC_GO,     /* TXGO sent, waiting for TXAK */
	TXC_RUN,
	TXC_END,    /* TXEN sent, waiting for ENDED */
	TXC_DONE,
	TXC_FAILED, /* see c->fail */
};

/* txc_rx() results */
#define TXC_EV_STATUS 1U
#define TXC_EV_ACK    2U /* run accepted */
#define TXC_EV_FAIL   4U /* refused, busy, other host: c->fail, c->ak.code */
#define TXC_EV_ENDED  8U
#define TXC_EV_ARMWAIT 16U /* RF refused, not armed: the subscription stays and TXGO is retried every second */

/* c->fail, as vrt_tx's exit codes */
#define TXC_FAIL_NONE    0
#define TXC_FAIL_NOCONT  1 /* no answer */
#define TXC_FAIL_BUSY    3 /* another host (VRTB) or TXAK busy */
#define TXC_FAIL_REFUSED 4 /* TXGO refused: c->ak.code */
#define TXC_FAIL_BADACK  6 /* TXAK accepted the run but its max_words leaves no whole packet (0, or 1 for iq8): c->ak */
#define TXC_FAIL_ENDED   5 /* the board ended the run (ENDED, or not running for TXC_NOTRUN_NS), or went silent */
/* in the run: not RUNNING in the statuses for this long after it was, or no status at all */
#define TXC_NOTRUN_NS    200000000LL
#define TXC_SILENT_NS    2000000000LL

struct txc {
	struct txp_pace pace;
	enum txc_state state;
	int fail;
	uint8_t cookie[TXP_COOKIE_BYTES];
	bool have_cookie;
	uint32_t rate_msps, fmt, flags, seconds, nonce, pkt_words, sample_bytes;
	struct txp_ak ak;
	struct txp_st first_st, last_st;
	bool have_first;
	int64_t t_start, t_sub, t_ping, t_go, t_end;
	/* RF asked and refused with code 5: wait this long for `tx arm` on the board (0: fail at once) */
	int64_t arm_wait_ns, t_arm0;
	int64_t t_last_st, t_notrun; /* the last status; since when the statuses say not running (0: they say running) */
	uint32_t ping_seq, go_tries, end_tries;
	uint8_t count;
	uint32_t max_mbps;
	bool want_sub_now, stop_req;
};

static inline void txc_init(struct txc *core, uint32_t rate_msps, uint32_t fmt, uint32_t flags,
			    uint32_t seconds, uint32_t nonce, uint32_t pkt_words, uint32_t max_mbps)
{
	memset(core, 0, sizeof(*core));
	core->rate_msps = rate_msps;
	core->fmt = fmt;
	core->flags = flags;
	core->seconds = seconds;
	core->nonce = nonce;
	core->sample_bytes = fmt == TXP_FMT_IQ8 ? 2U : 4U;
	core->pkt_words = pkt_words != 0U ? pkt_words : 1404U / core->sample_bytes;
	txp_pace_init(&core->pace, rate_msps, core->pkt_words, 32768U, 0U);
	txp_pace_set_line(&core->pace, TXC_HDR_BYTES + core->pkt_words * core->sample_bytes,
			  max_mbps != 0U ? max_mbps : TXP_MAX_MBPS);
	core->max_mbps = max_mbps != 0U ? max_mbps : TXP_MAX_MBPS;
	core->state = TXC_HELLO;
	core->t_start = -1;
}

static inline enum txc_state txc_state(const struct txc *core)
{
	return core->state;
}

/** Bytes of a data packet. */
static inline uint32_t txc_packet_bytes(const struct txc *core)
{
	return TXC_HDR_BYTES + core->pkt_words * core->sample_bytes;
}

/** Write the VITA header of the packet starting at stream index idx (data thread only). */
static inline void txc_header(struct txc *core, uint8_t *out, uint64_t idx)
{
	uint32_t size = txc_packet_bytes(core) / 4U;

	txp_put32(out, 0x10100000U | ((uint32_t)(core->count++ & 0xfU) << 16) | size);
	txp_put32(out + 4, core->ak.stream_id);
	txp_put64(out + 8, idx);
}

static inline void txc_stop(struct txc *core)
{
	core->stop_req = true;
}

static inline void txc_vrts(const struct txc *core, uint8_t *out, int *len)
{
	memcpy(out, "VRTS", 4);
	if (!core->have_cookie) {
		*len = 4;
		return;
	}
	memcpy(out + 4, core->cookie, 8);
	*len = 12;
}

/**
 * The next control datagram due at now_ns, written to out (cap at least 32): returns its length, or
 * 0 when none is due (call again until 0). It is also where the state advances on time.
 */
static inline int txc_poll(struct txc *core, int64_t now, uint8_t *out, size_t cap)
{
	int len = 0;

	if (cap < 32U || core->state == TXC_DONE || core->state == TXC_FAILED) {
		return 0;
	}
	if (core->t_start < 0) {
		core->t_start = now;
	}
	if (core->state == TXC_HELLO && now - core->t_start > 5000000000LL) {
		core->state = TXC_FAILED;
		core->fail = TXC_FAIL_NOCONT;
		return 0;
	}
	if (core->state == TXC_RUN && core->t_last_st != 0 && now - core->t_last_st > TXC_SILENT_NS) {
		core->state = TXC_FAILED;
		core->fail = TXC_FAIL_ENDED;
		return 0;
	}
	if (core->stop_req && core->state == TXC_RUN) {
		core->state = TXC_END;
		core->t_end = now;
		core->end_tries = 0;
	}
	if (core->stop_req && (core->state == TXC_HELLO || core->state == TXC_SUB || core->state == TXC_GO)) {
		core->state = TXC_FAILED;
		return 0;
	}
	if (core->state == TXC_END) {
		if (core->end_tries == 0U || (now - core->t_end > 500000000LL * (int64_t)core->end_tries &&
					   core->end_tries < 6U)) {
			struct txp_en enable = {.nonce = core->nonce};

			memcpy(enable.cookie, core->cookie, 8);
			core->end_tries++;
			return txp_en_put(out, cap, &enable);
		}
		if (now - core->t_end > 3000000000LL) {
			core->state = TXC_DONE; /* the board never said ENDED */
		}
		return 0;
	}
	if (now >= core->t_sub) {
		txc_vrts(core, out, &len);
		core->t_sub = now + (core->have_cookie ? 250000000LL : 200000000LL);
		return len;
	}
	if (core->have_cookie && core->state != TXC_END && now >= core->t_ping) {
		struct txp_ping ping = {.seq = core->ping_seq++, .t_ns = (uint64_t)now};

		memcpy(ping.cookie, core->cookie, 8);
		core->t_ping = now + 5000000LL;
		return txp_pg_put(out, cap, &ping);
	}
	if (core->state == TXC_SUB && (core->pace.pongs >= TXC_PROBE_PONGS || core->ping_seq > 200)) {
		core->state = TXC_GO;
		core->t_go = now;
	}
	if (core->state == TXC_GO && now >= core->t_go) {
		struct txp_go go_message = {.rate_msps = (uint8_t)core->rate_msps, .fmt = (uint8_t)core->fmt,
				    .flags = (uint16_t)core->flags, .seconds = core->seconds, .nonce = core->nonce};

		if (core->go_tries++ >= 10U) {
			core->state = TXC_FAILED;
			core->fail = TXC_FAIL_NOCONT;
			return 0;
		}
		memcpy(go_message.cookie, core->cookie, 8);
		core->t_go = now + 300000000LL;
		return txp_go_put(out, cap, &go_message);
	}
	return 0;
}

/** When txc_poll() has something to do next (ns). */
static inline int64_t txc_wake(const struct txc *core)
{
	int64_t wake_ns = core->t_sub;

	if (core->have_cookie && core->t_ping < wake_ns) {
		wake_ns = core->t_ping;
	}
	if (core->state == TXC_GO && core->t_go < wake_ns) {
		wake_ns = core->t_go;
	}
	if (core->state == TXC_END) {
		wake_ns = core->t_end + 500000000LL * (int64_t)(core->end_tries ? core->end_tries : 1U);
	}
	return wake_ns;
}

static inline unsigned txc_fail(struct txc *core, int reason)
{
	core->state = TXC_FAILED;
	core->fail = reason;
	return TXC_EV_FAIL;
}

/* The ack of a GO: refused while the board is not armed (asked again every second), or the run's parameters. */
static inline unsigned txc_on_ack(struct txc *core, int64_t now, const struct txp_ak *ack)
{
	unsigned event = 0;

	if (ack->code == TXP_RF_REFUSED && core->arm_wait_ns > 0 && (core->flags & TXP_GO_RF) != 0U &&
	    (core->t_arm0 == 0 || now - core->t_arm0 < core->arm_wait_ns)) {
		/* not armed (or out of band): the board keeps this subscriber; ask again every second */
		if (core->t_arm0 == 0) {
			core->t_arm0 = now;
			event |= TXC_EV_ARMWAIT;
		}
		core->go_tries = 0;
		core->t_go = now + 1000000000LL;
		return event;
	}
	core->ak = *ack;
	if (ack->code != TXP_OK) {
		return txc_fail(core, ack->code == TXP_BUSY ? TXC_FAIL_BUSY : TXC_FAIL_REFUSED);
	}
	if ((core->fmt == TXP_FMT_IQ8 ? (ack->max_words & ~1U) : ack->max_words) == 0U) {
		/* a packet of no words: the sender would plan nothing (or divide by it) */
		return txc_fail(core, TXC_FAIL_BADACK);
	}
	if (core->fmt == TXP_FMT_IQ8 ? core->pkt_words > (ack->max_words & ~1U) : core->pkt_words > ack->max_words) {
		core->pkt_words = core->fmt == TXP_FMT_IQ8 ? ack->max_words & ~1U : ack->max_words;
		core->pace.pkt_words = core->pkt_words;
		txp_pace_set_line(&core->pace, txc_packet_bytes(core), core->max_mbps);
	}
	core->pace.group = ack->group;
	core->pace.depth = ack->depth;
	core->state = TXC_RUN;
	core->t_last_st = now;
	core->t_notrun = 0;
	return TXC_EV_ACK;
}

/* While running: the board ended the run (a hang, the deadman, a stop from its console), or stopped playing. */
static inline unsigned txc_check_ended(struct txc *core, int64_t now, const struct txp_st *message)
{
	if ((message->flags & TXP_ST_ENDED) != 0U) {
		return txc_fail(core, TXC_FAIL_ENDED);
	}
	if (core->have_first && (message->flags & TXP_ST_RUNNING) == 0U) {
		if (core->t_notrun == 0) {
			core->t_notrun = now;
		} else if (now - core->t_notrun > TXC_NOTRUN_NS) {
			return txc_fail(core, TXC_FAIL_ENDED);
		}
	} else {
		core->t_notrun = 0;
	}
	return 0;
}

static inline unsigned txc_on_status(struct txc *core, int64_t now, const struct txp_st *message)
{
	unsigned event = TXC_EV_STATUS;

	if (!core->have_first && (message->flags & TXP_ST_RUNNING)) {
		core->first_st = *message;
		core->have_first = true;
	}
	txp_pace_status(&core->pace, now, message);
	core->last_st = *message;
	core->t_last_st = now;
	if (core->state == TXC_RUN) {
		/* the board ended the run: do not wait */
		event |= txc_check_ended(core, now, message);
	}
	if ((message->flags & TXP_ST_ENDED) && core->state == TXC_END) {
		core->state = TXC_DONE;
		event |= TXC_EV_ENDED;
	}
	return event;
}

/** A datagram from the control port arrived at now_ns. Returns TXC_EV_* bits. */
static inline unsigned txc_rx(struct txc *core, int64_t now, const uint8_t *data, size_t len)
{
	const char kind = txp_kind(data, len);
	struct txp_ping pong;
	struct txp_ak ack;
	struct txp_st message;

	if (len == 12 && memcmp(data, "VRTC", 4) == 0) {
		memcpy(core->cookie, data + 4, 8);
		core->have_cookie = true;
		core->t_sub = now; /* subscribe at once with the cookie */
		if (core->state == TXC_HELLO) {
			core->state = TXC_SUB;
		}
	} else if (len == 4 && memcmp(data, "VRTB", 4) == 0) {
		return txc_fail(core, TXC_FAIL_BUSY);
	} else if (kind == 'O') {
		if (txp_po_get(&pong, data, len) == 0) {
			txp_pace_pong(&core->pace, now, (int64_t)pong.t_ns, (int64_t)pong.b_ns);
		}
	} else if (kind == 'A') {
		if (txp_ak_get(&ack, data, len) == 0 && ack.nonce == core->nonce && core->state == TXC_GO) {
			return txc_on_ack(core, now, &ack);
		}
	} else if (kind == 'S' && core->state >= TXC_RUN) {
		if (txp_st_get(&message, data, len) == 0) {
			return txc_on_status(core, now, &message);
		}
	}
	return 0;
}

/** What to send now: see txp_pace_plan(). Only in TXC_RUN. Returns the packets (0 if none or not running). */
static inline uint32_t txc_plan(struct txc *core, int64_t now, uint32_t max_pk, struct txp_plan *plan)
{
	if (core->state != TXC_RUN) {
		memset(plan, 0, sizeof(*plan));
		plan->wake_ns = now + 300000;
		return 0;
	}
	txp_pace_plan(&core->pace, now, max_pk, plan);
	return plan->n;
}

/** Events since the first RUNNING status: underruns, lost words, late words; and resyncs. */
struct txc_counts {
	uint32_t underruns;
	uint64_t lost, late, stale, resyncs;
};

static inline struct txc_counts txc_counts(const struct txc *core)
{
	struct txc_counts counts = {0};

	if (core->have_first) {
		counts.underruns = core->last_st.status.underruns - core->first_st.status.underruns;
		counts.lost = core->last_st.status.lost - core->first_st.status.lost;
		counts.late = core->last_st.status.late - core->first_st.status.late;
		counts.stale = core->last_st.status.stale - core->first_st.status.stale;
	}
	counts.resyncs = core->pace.resyncs;
	return counts;
}

/** True when the delays measured (status + data direction, worst) exceed what the credit depth and the line carry. */
static inline bool txc_depth_short(const struct txc *core)
{
	return core->pace.depth != 0U &&
	       txp_owd_max_ns(&core->pace) + txp_owd_stat_max_ns(&core->pace) > txp_delay_budget_ns(&core->pace);
}

#endif /* TX_CORE_H_ */
