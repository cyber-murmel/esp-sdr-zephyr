/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The dispatcher of UDP port 4992: see vrt_disp.h.
 */

#include <errno.h>
#include <string.h>

#include "vrt_disp.h"

/** The subscriber's TX messages (pings) a second. */
#define TX_MSGS_PER_S 3000U

enum vrt_class vrt_disp_classify(const uint8_t *data, size_t len)
{
	switch (txp_kind(data, len)) {
	case 'G':
		return VRT_CLASS_TXGO;
	case 'E':
		return VRT_CLASS_TXEN;
	case 'P':
		return VRT_CLASS_TXPG;
	default:
		return VRT_CLASS_PROTO;
	}
}

void vrt_disp_init(struct vrt_disp *disp, const uint8_t key[16], uint32_t ifindex, int64_t silent_ms, uint32_t buffers,
		   uint32_t group)
{
	memset(disp, 0, sizeof(*disp));
	ctl_proto_init(&disp->proto, key, ifindex, silent_ms);
	tx_sess_init(&disp->sess, buffers, group);
}

static bool is_sub(const struct vrt_disp *disp, const struct peer *peer)
{
	return disp->proto.live && ctl_peer_same(&disp->proto.sub, peer);
}

bool vrt_disp_admit(struct vrt_disp *disp, const struct peer *peer, const uint8_t *data, size_t len, int64_t now)
{
	if (len < 4U) {
		disp->st.runts++;
		return false;
	}
	if (vrt_disp_classify(data, len) == VRT_CLASS_PROTO) {
		/* a renewal counts as heard even if the budget refuses it or the queue is full */
		ctl_proto_heard(&disp->proto, peer, data, len, now);
	} else if (is_sub(disp, peer)) {
		if (now - disp->tb_win >= 1000) {
			disp->tb_win = now;
			disp->tb_cnt = 0U;
		}
		return ++disp->tb_cnt <= TX_MSGS_PER_S;
	}
	return ctl_proto_admit(&disp->proto, peer, now);
}

static void handle_tx(struct vrt_disp *disp, const struct vrt_disp_ops *ops, void *ctx, const struct peer *peer,
		      const uint8_t *data, size_t len, uint64_t time_ns, int64_t now, enum vrt_class cls)
{
	struct txp_ak ack;
	uint8_t out[TXP_AK_BYTES];
	bool sub, accepted;

	ops->sync(ctx);
	ops->lock(ctx);
	accepted = ctl_proto_cookie_ok(&disp->proto, peer, data + 4, now);
	sub = is_sub(disp, peer);
	ops->unlock(ctx);
	if (!accepted) {
		return;
	}
	if (cls == VRT_CLASS_TXPG) {
		struct txp_ping ping;

		if (!sub || txp_pg_get(&ping, data, len) != 0) {
			return;
		}
		disp->st.ping++;
		if (ops->ping(ctx, &ping, time_ns) != 0) {
			disp->st.ping_drop++;
		}
		return;
	}
	if (cls == VRT_CLASS_TXGO) {
		struct txp_go go_message;

		if (txp_go_get(&go_message, data, len) != 0) {
			return;
		}
		disp->st.tx_go++;
		if (!sub) {
			/* another host than the subscriber: busy, the same as VRTB for its VRTS */
			memset(&ack, 0, sizeof(ack));
			ack.nonce = go_message.nonce;
			ack.code = TXP_NOT_SUB;
			disp->st.go_not_sub++;
		} else {
			tx_sess_go(&disp->sess, ops->tx, ctx, &go_message, &ack);
			if (ack.code == TXP_OK) {
				disp->st.go_ok++;
			} else {
				disp->st.go_refused++;
			}
			if (ops->go_done != NULL) {
				ops->go_done(ctx, &go_message, &ack);
			}
		}
	} else {
		struct txp_en enable;

		if (txp_en_get(&enable, data, len) != 0) {
			return;
		}
		disp->st.tx_en++;
		if (!sub) {
			memset(&ack, 0, sizeof(ack));
			ack.nonce = enable.nonce;
			ack.code = TXP_NOT_SUB;
		} else {
			tx_sess_en(&disp->sess, ops->tx, ctx, &enable, &ack);
		}
	}
	(void)txp_ak_put(out, sizeof(out), &ack);
	(void)ops->send(ctx, peer, out, sizeof(out));
}

void vrt_disp_msg(struct vrt_disp *disp, const struct vrt_disp_ops *ops, void *ctx, const struct peer *peer,
		  const uint8_t *data, size_t len, uint64_t time_ns, int64_t now)
{
	const enum vrt_class cls = vrt_disp_classify(data, len);
	struct ctl_out out;

	disp->st.msgs++;
	if (cls != VRT_CLASS_PROTO) {
		handle_tx(disp, ops, ctx, peer, data, len, time_ns, now, cls);
		return;
	}
	ops->lock(ctx);
	ctl_proto_dgram(&disp->proto, peer, data, len, now, &out);
	if (out.evt != CTL_EVT_NONE) {
		ops->sub_event(ctx, &out, peer, NULL);
	}
	ops->unlock(ctx);
	if (out.act == CTL_REPLY) {
		disp->st.vrt_reply++;
		/* a VRTK that could not go is owed: the next renewal brings it */
		if (ops->send(ctx, peer, out.reply, out.reply_len) != 0 && out.reply_len == 4U && out.reply[3] == 'K') {
			disp->ack_owed = true;
			disp->ack_owed_peer = *peer;
		}
		return;
	}
	if (out.evt == CTL_EVT_RENEWED && disp->ack_owed && ctl_peer_same(&disp->ack_owed_peer, peer) &&
	    ops->send(ctx, peer, "VRTK", 4) == 0) {
		disp->ack_owed = false;
	}
	if (out.act != CTL_CMD) {
		disp->st.bad += out.evt == CTL_EVT_NONE;
		return;
	}
	disp->st.commands++;
	ops->command(ctx, peer, data, len, out.is_sub);
}

void vrt_disp_tick(struct vrt_disp *disp, const struct vrt_disp_ops *ops, void *ctx, int64_t now, bool addr_ok)
{
	struct ctl_out out = {.act = CTL_IGNORE, .evt = CTL_EVT_STOPPED};
	const char *why = NULL;

	ops->sync(ctx);
	ops->lock(ctx);
	if (ctl_proto_expire(&disp->proto, now)) {
		why = "silence";
	} else if (disp->proto.live && !addr_ok) {
		disp->proto.live = false;
		why = "address";
	}
	if (why != NULL) {
		ops->sub_event(ctx, &out, &disp->proto.sub, why);
	}
	ops->unlock(ctx);
}
