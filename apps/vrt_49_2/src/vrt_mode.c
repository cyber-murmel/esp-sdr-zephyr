/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The mode machine of the half duplex image: see vrt_mode.h.
 */

#include <errno.h>
#include <string.h>

#include "vrt_mode.h"

void vrt_mode_init(struct vrt_mode *m)
{
	memset(m, 0, sizeof(*m));
	m->state = VRT_MODE_IDLE;
	m->rx_enabled = true;
}

bool vrt_mode_want_rx(const struct vrt_mode *m)
{
	return m->sub && m->rx_enabled && !m->tx_req;
}

const char *vrt_mode_name(enum vrt_mode_state s)
{
	switch (s) {
	case VRT_MODE_RX:
		return "rx";
	case VRT_MODE_TX:
		return "tx";
	default:
		return "idle";
	}
}

int vrt_mode_event(struct vrt_mode *m, enum vrt_mode_ev ev)
{
	switch (ev) {
	case VRT_EV_SUB:
		m->sub = true;
		/* a new subscriber is a new chance for a start that failed */
		m->rx_failed = false;
		break;
	case VRT_EV_UNSUB:
		m->sub = false;
		break;
	case VRT_EV_RX_ENABLE:
		m->rx_enabled = true;
		m->rx_failed = false;
		break;
	case VRT_EV_RX_DISABLE:
		m->rx_enabled = false;
		break;
	case VRT_EV_TX_REQ:
		if (m->state == VRT_MODE_TX || m->tx_req) {
			return -EBUSY;
		}
		m->tx_req = true;
		m->tx_ret = 0;
		/* a stop that failed is tried once more for it */
		m->stop_failed = false;
		break;
	case VRT_EV_TX_DONE:
		if (m->state != VRT_MODE_TX) {
			m->stray++;
			return -EINVAL;
		}
		m->tx_done = true;
		break;
	case VRT_EV_RETRY:
		m->rx_failed = false;
		m->stop_failed = false;
		m->fin_failed = false;
		break;
	}
	return 0;
}

bool vrt_mode_cancel_tx(struct vrt_mode *m)
{
	if (!m->tx_req) {
		return false;
	}
	m->tx_req = false;
	m->tx_ret = -ETIMEDOUT;
	m->tx_fails++;
	return true;
}

enum vrt_mode_act vrt_mode_next(const struct vrt_mode *m)
{
	switch (m->state) {
	case VRT_MODE_TX:
		return (m->tx_done && !m->fin_failed) ? VRT_ACT_TX_FINISH : VRT_ACT_NONE;
	case VRT_MODE_RX:
		if (m->stop_failed) {
			return VRT_ACT_NONE;
		}
		return (m->rx_dead || m->tx_req || !vrt_mode_want_rx(m)) ? VRT_ACT_RX_STOP : VRT_ACT_NONE;
	case VRT_MODE_IDLE:
	default:
		if (m->tx_req) {
			return VRT_ACT_TX_START;
		}
		return (vrt_mode_want_rx(m) && !m->rx_failed) ? VRT_ACT_RX_START : VRT_ACT_NONE;
	}
}

void vrt_mode_done(struct vrt_mode *m, enum vrt_mode_act act, int ret)
{
	switch (act) {
	case VRT_ACT_RX_START:
		if (ret == 0) {
			m->state = VRT_MODE_RX;
			m->rx_starts++;
		} else if (ret == VRT_ERR_PARTIAL) {
			/* a thread is up that could not be ended: shown as the receive mode, ended by the retries */
			m->state = VRT_MODE_RX;
			m->rx_dead = true;
			m->stop_failed = true;
			m->rx_fails++;
		} else {
			m->rx_failed = true;
			m->rx_fails++;
		}
		break;
	case VRT_ACT_RX_STOP:
		if (ret == 0) {
			m->state = VRT_MODE_IDLE;
			m->rx_dead = false;
			m->rx_stops++;
		} else {
			/* the ring, a thread or the MAC's frames are not done: groups 1 and 2 are not ours to hand over, a run
			 * is refused; the stop is tried again (it is half done: the receive mode does not run) */
			m->stop_failed = true;
			m->rx_dead = true;
			if (m->tx_req) {
				m->tx_req = false;
				m->tx_ret = ret;
				m->tx_fails++;
			}
		}
		break;
	case VRT_ACT_TX_START:
		m->tx_req = false;
		if (ret == 0) {
			m->state = VRT_MODE_TX;
			m->tx_done = false;
			m->tx_starts++;
		} else {
			m->tx_fails++;
		}
		m->tx_ret = ret;
		break;
	case VRT_ACT_TX_FINISH:
		if (ret == 0) {
			m->state = VRT_MODE_IDLE;
			m->tx_done = false;
			m->tx_ends++;
		} else {
			/* the stream is not idle: groups 1 and 2 stay the DAC's, the cleanup is tried again */
			m->fin_failed = true;
		}
		break;
	case VRT_ACT_NONE:
		break;
	}
}
