/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The mode machine of the half duplex image: which of the receive mode, the transmit mode and neither
 * the board is in, and what the one thread that owns the transitions (mode.c) has to do next. Plain C,
 * no Zephyr, so the unit test (tests/unit/vrt_49_2) feeds it events on the host.
 *
 *   idle  nothing runs in TCM groups 1 and 2
 *   rx    the receive threads (ring consumer, sender) exist and the ring runs; there is a subscriber
 *   tx    the DAC engine plays groups 1 and 2, the receive mode is gone
 *
 * The control code only reports facts and asks (vrt_mode_event()); the owner asks what to do
 * (vrt_mode_next()), does it, and reports how it went (vrt_mode_done()). Levels, not edges: whatever
 * order the events come in, the next action leads toward the same target:
 *
 *   a transmit start is asked          -> tx (the receive mode is stopped first)
 *   no run, a subscriber, rx enabled   -> rx
 *   anything else                      -> idle
 *
 * The receive mode lives while a subscriber does (the transmit mode needs none: the injector of the
 * shell runs without one), so a subscriber that leaves ends the receive threads and one that comes
 * starts them. A transmit run that ends with the subscriber still there goes back to rx.
 */

#ifndef VRT_MODE_H_
#define VRT_MODE_H_

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

enum vrt_mode_state { VRT_MODE_IDLE, VRT_MODE_RX, VRT_MODE_TX };

enum vrt_mode_ev {
	/** A subscriber is there (a new one, or a takeover). */
	VRT_EV_SUB,
	/** The subscriber is gone (VRTX, silence, its address went). */
	VRT_EV_UNSUB,
	/** `vrt rx start` / `vrt rx stop`: the receive mode may exist. */
	VRT_EV_RX_ENABLE,
	VRT_EV_RX_DISABLE,
	/** A transmit run is asked for: refused at once (-EBUSY) while one goes on or is asked. */
	VRT_EV_TX_REQ,
	/** The stream reports the end of the run (in the tx state only). */
	VRT_EV_TX_DONE,
	/** Try again what failed (a receive start that failed, a stop that did not complete). */
	VRT_EV_RETRY,
};

enum vrt_mode_act {
	VRT_ACT_NONE,
	/** Make the receive threads and start the ring. */
	VRT_ACT_RX_START,
	/** Stop the ring, end the threads, wait until groups 1 and 2 are nobody's. */
	VRT_ACT_RX_STOP,
	/** Start the transmit run that was asked for. */
	VRT_ACT_TX_START,
	/** The run ended: wait for the stream to be idle, give groups 1 and 2 back. */
	VRT_ACT_TX_FINISH,
};

struct vrt_mode {
	enum vrt_mode_state state;
	bool sub, rx_enabled;
	/** A transmit start is asked and not yet done; the result of the last one is in tx_ret. */
	bool tx_req;
	int tx_ret;
	/** The run ended (the event came), the cleanup is to do. */
	bool tx_done;
	/**
	 * The last receive start, receive stop or run cleanup failed: nothing is tried again before VRT_EV_RETRY (the
	 * owner sends it now and then) or, for a start, a new subscriber.
	 */
	bool rx_failed, stop_failed, fin_failed;
	/**
	 * The receive mode is shown but does not run (a stop that failed part way, or a start that could not be undone):
	 * it is stopped again, whatever the subscriber wants, and started afresh when it is still wanted.
	 */
	bool rx_dead;
	uint32_t rx_starts, rx_stops, rx_fails, tx_starts, tx_fails, tx_ends, stray;
};

void vrt_mode_init(struct vrt_mode *mode);

/** 0, or -EBUSY for VRT_EV_TX_REQ when a run is asked or goes on, -EINVAL for VRT_EV_TX_DONE outside the tx state. */
int vrt_mode_event(struct vrt_mode *mode, enum vrt_mode_ev event);

/**
 * The owner gives up on a transmit request that nobody has started (the caller's wait ran out): true if it
 * was still queued and is cancelled (the caller is answered -ETIMEDOUT), false if it was already taken.
 */
bool vrt_mode_cancel_tx(struct vrt_mode *mode);

/** The result a failed RX_START reports when the threads were started and could not be ended again. */
#define VRT_ERR_PARTIAL (-EIO)

/** What the owner does next (VRT_ACT_NONE: nothing, wait for an event). */
enum vrt_mode_act vrt_mode_next(const struct vrt_mode *mode);

/** The owner did `act`: ret 0 or -errno. */
void vrt_mode_done(struct vrt_mode *mode, enum vrt_mode_act act, int ret);

/** The receive mode is wanted: a subscriber, enabled, and no transmit run asked. */
bool vrt_mode_want_rx(const struct vrt_mode *mode);

const char *vrt_mode_name(enum vrt_mode_state state);

#endif /* VRT_MODE_H_ */
