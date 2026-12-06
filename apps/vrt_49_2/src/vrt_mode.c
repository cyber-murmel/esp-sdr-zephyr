/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The mode machine of the half duplex image: see vrt_mode.h.
 */

#include <errno.h>
#include <string.h>

#include "vrt_mode.h"

void vrt_mode_init(struct vrt_mode *mode)
{
	memset(mode, 0, sizeof(*mode));
	mode->state = VRT_MODE_IDLE;
	mode->rx_enabled = true;
}

bool vrt_mode_want_rx(const struct vrt_mode *mode)
{
	return mode->sub && mode->rx_enabled && !mode->tx_req;
}

const char *vrt_mode_name(enum vrt_mode_state state)
{
	switch (state) {
	case VRT_MODE_RX:
		return "rx";
	case VRT_MODE_TX:
		return "tx";
	default:
		return "idle";
	}
}

int vrt_mode_event(struct vrt_mode *mode, enum vrt_mode_ev event)
{
	switch (event) {
	case VRT_EV_SUB:
		mode->sub = true;
		/* a new subscriber is a new chance for a start that failed */
		mode->rx_failed = false;
		break;
	case VRT_EV_UNSUB:
		mode->sub = false;
		break;
	case VRT_EV_RX_ENABLE:
		mode->rx_enabled = true;
		mode->rx_failed = false;
		break;
	case VRT_EV_RX_DISABLE:
		mode->rx_enabled = false;
		break;
	case VRT_EV_TX_REQ:
		if (mode->state == VRT_MODE_TX || mode->tx_req) {
			return -EBUSY;
		}
		mode->tx_req = true;
		mode->tx_ret = 0;
		/* a stop that failed is tried once more for it */
		mode->stop_failed = false;
		break;
	case VRT_EV_TX_DONE:
		if (mode->state != VRT_MODE_TX) {
			mode->stray++;
			return -EINVAL;
		}
		mode->tx_done = true;
		break;
	case VRT_EV_RETRY:
		mode->rx_failed = false;
		mode->stop_failed = false;
		mode->fin_failed = false;
		break;
	}
	return 0;
}

bool vrt_mode_cancel_tx(struct vrt_mode *mode)
{
	if (!mode->tx_req) {
		return false;
	}
	mode->tx_req = false;
	mode->tx_ret = -ETIMEDOUT;
	mode->tx_fails++;
	return true;
}

enum vrt_mode_act vrt_mode_next(const struct vrt_mode *mode)
{
	switch (mode->state) {
	case VRT_MODE_TX:
		return (mode->tx_done && !mode->fin_failed) ? VRT_ACT_TX_FINISH : VRT_ACT_NONE;
	case VRT_MODE_RX:
		if (mode->stop_failed) {
			return VRT_ACT_NONE;
		}
		return (mode->rx_dead || mode->tx_req || !vrt_mode_want_rx(mode)) ? VRT_ACT_RX_STOP : VRT_ACT_NONE;
	case VRT_MODE_IDLE:
	default:
		if (mode->tx_req) {
			return VRT_ACT_TX_START;
		}
		return (vrt_mode_want_rx(mode) && !mode->rx_failed) ? VRT_ACT_RX_START : VRT_ACT_NONE;
	}
}

void vrt_mode_done(struct vrt_mode *mode, enum vrt_mode_act act, int ret)
{
	switch (act) {
	case VRT_ACT_RX_START:
		if (ret == 0) {
			mode->state = VRT_MODE_RX;
			mode->rx_starts++;
		} else if (ret == VRT_ERR_PARTIAL) {
			/* a thread is up that could not be ended: shown as the receive mode, ended by the retries */
			mode->state = VRT_MODE_RX;
			mode->rx_dead = true;
			mode->stop_failed = true;
			mode->rx_fails++;
		} else {
			mode->rx_failed = true;
			mode->rx_fails++;
		}
		break;
	case VRT_ACT_RX_STOP:
		if (ret == 0) {
			mode->state = VRT_MODE_IDLE;
			mode->rx_dead = false;
			mode->rx_stops++;
		} else {
			/* the ring, a thread or the MAC's frames are not done: groups 1 and 2 are not ours to hand over, a run
			 * is refused; the stop is tried again (it is half done: the receive mode does not run) */
			mode->stop_failed = true;
			mode->rx_dead = true;
			if (mode->tx_req) {
				mode->tx_req = false;
				mode->tx_ret = ret;
				mode->tx_fails++;
			}
		}
		break;
	case VRT_ACT_TX_START:
		mode->tx_req = false;
		if (ret == 0) {
			mode->state = VRT_MODE_TX;
			mode->tx_done = false;
			mode->tx_starts++;
		} else {
			mode->tx_fails++;
		}
		mode->tx_ret = ret;
		break;
	case VRT_ACT_TX_FINISH:
		if (ret == 0) {
			mode->state = VRT_MODE_IDLE;
			mode->tx_done = false;
			mode->tx_ends++;
		} else {
			/* the stream is not idle: groups 1 and 2 stay the DAC's, the cleanup is tried again */
			mode->fin_failed = true;
		}
		break;
	case VRT_ACT_NONE:
		break;
	}
}
