/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The dispatcher of UDP port 4992, without a network stack under it (so it runs on the host): one port, one
 * cookie protocol, one subscriber for both directions.
 *
 *   VRTS, VRTT, VRTX and their answers   ctlproto.h: who owns the board
 *   TXGO, TXEN, TXPG                     tx_proto.h: only from the subscriber, with its cookie
 *   anything else                        a VITA 49.2 command packet (or noise) for ctlproto.h to sort
 *
 * One subscriber owns the board in both directions: while a host is subscribed (receiving, or running a
 * transmit run), every other host gets VRTB to its VRTS and the TXAK code "not the subscriber" to its TXGO.
 * Only the explicit takeover, VRTT, replaces the subscriber, whatever it runs (the transmit run is drained
 * first, by the application's sub_event).
 *
 * The decisions are here, their effects are the application's (the ops): the lock around the protocol
 * state, the subscription's effects, the transmit session's start and stop, the reply path, the ping queue
 * and the handler of VITA commands. The unit test (tests/unit/vrt_49_2) drives it with fake ops.
 */

#ifndef VRT_DISP_H_
#define VRT_DISP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ctlproto.h"
#include "tx_proto.h"
#include "tx_sess.h"

/** The largest datagram taken: a VITA command packet. */
#define VRT_DISP_MSG_MAX 256U

enum vrt_class {
	/** VRT*, a VITA command packet, or noise: ctlproto.h sorts it. */
	VRT_CLASS_PROTO,
	VRT_CLASS_TXGO,
	VRT_CLASS_TXEN,
	VRT_CLASS_TXPG,
};

/** By magic and length. */
enum vrt_class vrt_disp_classify(const uint8_t *data, size_t len);

struct vrt_disp_ops {
	/** The lock around the cookie protocol's state (ctl_proto) and the subscriber's records. */
	void (*lock)(void *ctx);
	void (*unlock)(void *ctx);
	/**
	 * Under the lock: the protocol decided (CTL_EVT_SUBSCRIBED, _TAKEOVER, _RENEWED, _STOPPED). `why` is NULL for
	 * a message of the host, else what ended the subscription of `p` without one: "silence" or "address".
	 */
	void (*sub_event)(void *ctx, const struct ctl_out *o, const struct peer *p, const char *why);
	/** A datagram to a host that wrote to us: 0, or -errno (no slot, no descriptor). */
	int (*send)(void *ctx, const struct peer *to, const void *payload, size_t len);
	/** Before each TX message and every tick: the end of a run goes into the session (tx_sess_ended()). */
	void (*sync)(void *ctx);
	/** A ping of the subscriber, `b_ns` the board's clock when it arrived: 0, or -ENOBUFS (the queue is full). */
	int (*ping)(void *ctx, const struct txp_ping *pg, uint64_t b_ns);
	/** A VITA 49.2 command packet of `p` (`is_sub`: from the subscriber), len bytes in network order. */
	void (*command)(void *ctx, const struct peer *p, const uint8_t *d, size_t len, bool is_sub);
	/** The transmit session's ops (start, stop, RF gate, random). */
	const struct tx_sess_ops *tx;
	/** Optional: a TXGO was answered (ak->code 0: a run started). */
	void (*go_done)(void *ctx, const struct txp_go *go, const struct txp_ak *ak);
};

struct vrt_disp_stats {
	uint32_t msgs, bad, vrt_reply, tx_go, go_ok, go_refused, go_not_sub, tx_en, ping, ping_drop, commands, runts;
};

struct vrt_disp {
	struct ctl_proto proto;
	struct tx_sess sess;
	struct vrt_disp_stats st;
	bool ack_owed;
	struct peer ack_owed_peer;
	/** The subscriber's own TX messages (pings every few ms): their budget per second. */
	int64_t tb_win;
	uint32_t tb_cnt;
};

/** @param buffers, @param group the numbers TXAK carries (tx_sess_init()) */
void vrt_disp_init(struct vrt_disp *disp, const uint8_t key[16], uint32_t ifindex, int64_t silent_ms, uint32_t buffers,
		   uint32_t group);

/**
 * Before a datagram is queued (under the lock): is its source within its budget? A runt, a TX message of
 * another host, a flood: no. The subscriber's TX messages have 3000 a second of their own, every other
 * datagram the protocol's budgets (ctl_proto_admit()). A renewal of the subscriber counts as heard here
 * (ctl_proto_heard()), also when refused or when the queue is full.
 */
bool vrt_disp_admit(struct vrt_disp *disp, const struct peer *peer, const uint8_t *data, size_t len, int64_t now_ms);

/** One datagram, `ns` the board's clock when it arrived (for a ping), now_ms the uptime. */
void vrt_disp_msg(struct vrt_disp *disp, const struct vrt_disp_ops *ops, void *ctx, const struct peer *peer,
		  const uint8_t *data, size_t len, uint64_t time_ns, int64_t now_ms);

/**
 * Every pass of the control thread: the end of a run into the session, the silence of the subscriber, and the
 * address it sent to (addr_ok false: it is gone, the stream cannot go on).
 */
void vrt_disp_tick(struct vrt_disp *disp, const struct vrt_disp_ops *ops, void *ctx, int64_t now_ms, bool addr_ok);

#endif /* VRT_DISP_H_ */
