/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ZNP dispatcher: see include/zigbee/znp.h.
 */
#include <string.h>

#include <zigbee/znp.h>

#include "znp_priv.h"

static void send_frame(struct znp *znp, const struct mt_frame *frame)
{
	uint8_t wire[MT_MAX_WIRE];
	size_t wire_len = mt_encode(frame, wire);

	k_mutex_lock(&znp->tx_lock, K_FOREVER);
	znp->cfg.tx(znp->cfg.user, wire, wire_len);
	k_mutex_unlock(&znp->tx_lock);
}

static void rpc_error(struct znp *znp, const struct mt_frame *req, enum mt_rpc_error err)
{
	struct mt_frame frame = {.type = MT_SRSP, .sub = MT_RPC_ERROR, .cmd = 0, .len = 3};

	frame.data[0] = err;
	frame.data[1] = (uint8_t)((req->type << 5) | req->sub);
	frame.data[2] = req->cmd;
	send_frame(znp, &frame);
}

static void flush_deferred(struct znp *znp)
{
	for (uint8_t i = 0; i < znp->ndeferred; i++) {
		znp_send_areq(znp, znp->deferred[i].sub, znp->deferred[i].cmd, znp->deferred[i].data,
			      znp->deferred[i].len);
	}
	znp->ndeferred = 0;
}

static void dispatch_one(struct znp *znp, const struct mt_frame *req)
{
	znp_handler_t handler = req->sub < MT_SUBSYS_COUNT ? znp->handler[req->sub] : NULL;

	if (req->type == MT_AREQ) {
		/*
		 * SYS_RESET_REQ is the one AREQ a host sends. Handlers of other commands write an
		 * SRSP and have none to write to.
		 */
		if (handler != NULL && req->sub == MT_SYS && req->cmd == 0x00U) {
			(void)handler(znp, req, NULL);
		}
		return;
	}
	if (req->type != MT_SREQ) {
		return;
	}
	if (handler == NULL) {
		rpc_error(znp, req, MT_ERR_SUBSYSTEM);
		return;
	}

	struct mt_frame *rsp = &znp->rsp;
	int err;

	rsp->type = MT_SRSP;
	rsp->sub = req->sub;
	rsp->cmd = req->cmd;
	rsp->len = 0;
	err = handler(znp, req, rsp);
	if (err != 0) {
		rpc_error(znp, req, (enum mt_rpc_error)err);
	} else {
		send_frame(znp, rsp);
	}
}

static void dispatch(struct znp *znp, const struct mt_frame *req)
{
	znp->dispatching = k_current_get();
	znp->ndeferred = 0;
	dispatch_one(znp, req);
	znp->dispatching = NULL;
	flush_deferred(znp);
}

void znp_init(struct znp *znp, const struct znp_config *cfg)
{
	memset(znp, 0, sizeof(*znp));
	znp->cfg = *cfg;
	znp->tx_power = 20;
	k_mutex_init(&znp->tx_lock);
	mt_parser_init(&znp->parser);
	znp_register(znp, MT_SYS, znp_sys_handler);
	znp_register(znp, MT_UTIL, znp_util_handler);
}

/* The MT capability bit of a subsystem. */
static uint16_t caps_bit(enum mt_subsys sub)
{
	switch (sub) {
	case MT_ZGP:
		return BIT(9);
	case MT_APP_CNF:
		return BIT(10);
	case MT_RPC_ERROR:
		return 0;
	default:
		return sub >= MT_SYS && sub <= MT_APP ? BIT(sub - 1) : 0;
	}
}

void znp_register(struct znp *znp, enum mt_subsys sub, znp_handler_t handler)
{
	znp->handler[sub] = handler;
	znp->caps |= caps_bit(sub);
}

void znp_rx(struct znp *znp, const uint8_t *buf, size_t len)
{
	while (len-- > 0U) {
		if (mt_parser_feed(&znp->parser, *buf++) == MT_FEED_FRAME) {
			dispatch(znp, &znp->parser.frame);
		}
	}
}

void znp_rx_idle(struct znp *znp)
{
	mt_parser_reset(&znp->parser);
}

void znp_send_areq(struct znp *znp, enum mt_subsys sub, uint8_t cmd, const void *data, uint8_t len)
{
	struct mt_frame frame = {.type = MT_AREQ, .sub = sub, .cmd = cmd, .len = len};

	memcpy(frame.data, data, len);
	send_frame(znp, &frame);
}

void znp_send_areq_after(struct znp *znp, enum mt_subsys sub, uint8_t cmd, const void *data,
			 uint8_t len)
{
	if (znp->dispatching == k_current_get() && znp->ndeferred < ZNP_DEFER_MAX &&
	    len <= ZNP_DEFER_DATA) {
		struct znp_deferred *deferred = &znp->deferred[znp->ndeferred++];

		deferred->sub = sub;
		deferred->cmd = cmd;
		deferred->len = len;
		memcpy(deferred->data, data, len);
		return;
	}
	znp_send_areq(znp, sub, cmd, data, len);
}

void znp_send_reset_ind(struct znp *znp, enum znp_reset_reason reason)
{
	const uint8_t data[] = {reason, ZNP_TRANSPORT_REV, ZNP_PRODUCT_ID, ZNP_VERSION_MAJOR,
			     ZNP_VERSION_MINOR, ZNP_VERSION_MAINT};

	znp_send_areq(znp, MT_SYS, 0x80, data, sizeof(data));
}
