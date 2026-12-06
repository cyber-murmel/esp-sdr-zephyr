/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The control state machine of a network run: see tx_sess.h.
 */

#include <errno.h>
#include <string.h>

#include "tx_sess.h"

/* 1404 bytes of payload: 702 iq8 samples (a sample is one DAC word) or 351 ready words */
uint32_t tx_sess_max_words(uint8_t fmt)
{
	return fmt == TXP_FMT_IQ8 ? 702U : 351U;
}

uint32_t tx_sess_depth(const struct tx_sess *session, uint8_t fmt)
{
	return (session->buffers - 2U) * tx_sess_max_words(fmt);
}

void tx_sess_init(struct tx_sess *session, uint32_t buffers, uint32_t group)
{
	memset(session, 0, sizeof(*session));
	session->buffers = buffers;
	session->group = group;
}

void tx_sess_reset(struct tx_sess *session)
{
	session->running = false;
	session->have = false;
	session->nonce = 0U;
	memset(&session->ak, 0, sizeof(session->ak));
}

void tx_sess_ended(struct tx_sess *session)
{
	session->running = false;
}

void tx_sess_go(struct tx_sess *session, const struct tx_sess_ops *ops, void *ctx, const struct txp_go *message,
		struct txp_ak *ack)
{
	enum txp_code code = txp_go_valid(message);
	const bool rf_enabled = (message->flags & TXP_GO_RF) != 0U;
	uint32_t id;
	int ret;

	memset(ack, 0, sizeof(*ack));
	ack->nonce = message->nonce;
	if (ops->supported != NULL && !ops->supported(ctx)) {
		/* an image that does not transmit says so to every TXGO, with RF asked or not */
		ack->code = TXP_UNSUPPORTED;
		return;
	}
	/* the PC resends until it hears: the same nonce gets the same answer while its run is alive; after
	 * the run ended it is a stale duplicate and starts nothing (code 7) */
	if (session->have && session->nonce == message->nonce) {
		if (session->running) {
			*ack = session->ak;
		} else {
			ack->code = TXP_NO_RESOURCE;
		}
		return;
	}
	if (code != TXP_OK) {
		ack->code = (uint16_t)code;
		return;
	}
	if (rf_enabled && !ops->rf_ok(ctx, message->rate_msps)) {
		ack->code = TXP_RF_REFUSED;
		return;
	}
	if (session->running) {
		ack->code = TXP_BUSY;
		return;
	}
	do {
		id = ops->rand32(ctx);
	} while (id == 0U);
	ret = ops->start(ctx, message, id, rf_enabled);
	if (ret != 0) {
		if (ret == -EACCES) {
			/* the gate said no at the start (a `tx init` since it was asked) */
			ack->code = TXP_RF_REFUSED;
			return;
		}
		ack->code = ret == -EBUSY ? TXP_BUSY : (ret == -ENOTSUP ? TXP_UNSUPPORTED : TXP_NO_RESOURCE);
		return;
	}
	ack->code = TXP_OK;
	ack->flags = rf_enabled ? TXP_AK_RF : 0U;
	ack->stream_id = id;
	ack->max_words = tx_sess_max_words(message->fmt);
	ack->depth = tx_sess_depth(session, message->fmt);
	ack->group = session->group;
	session->running = true;
	session->have = true;
	session->nonce = message->nonce;
	session->ak = *ack;
}

void tx_sess_en(struct tx_sess *session, const struct tx_sess_ops *ops, void *ctx, const struct txp_en *message,
		struct txp_ak *ack)
{
	memset(ack, 0, sizeof(*ack));
	ack->nonce = message->nonce;
	ack->code = TXP_OK;
	if (session->running) {
		ops->stop(ctx);
	}
}
