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

enum vrt_class vrt_disp_classify(const uint8_t *d, size_t len)
{
	switch (txp_kind(d, len)) {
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

void vrt_disp_init(struct vrt_disp *d, const uint8_t key[16], uint32_t ifindex, int64_t silent_ms, uint32_t buffers,
		   uint32_t group)
{
	memset(d, 0, sizeof(*d));
	ctl_proto_init(&d->proto, key, ifindex, silent_ms);
	tx_sess_init(&d->sess, buffers, group);
}

static bool is_sub(const struct vrt_disp *d, const struct peer *p)
{
	return d->proto.live && ctl_peer_same(&d->proto.sub, p);
}

bool vrt_disp_admit(struct vrt_disp *d, const struct peer *p, const uint8_t *data, size_t len, int64_t now)
{
	if (len < 4U) {
		d->st.runts++;
		return false;
	}
	if (vrt_disp_classify(data, len) == VRT_CLASS_PROTO) {
		/* a renewal counts as heard even if the budget refuses it or the queue is full */
		ctl_proto_heard(&d->proto, p, data, len, now);
	} else if (is_sub(d, p)) {
		if (now - d->tb_win >= 1000) {
			d->tb_win = now;
			d->tb_cnt = 0U;
		}
		return ++d->tb_cnt <= TX_MSGS_PER_S;
	}
	return ctl_proto_admit(&d->proto, p, now);
}

static void handle_tx(struct vrt_disp *d, const struct vrt_disp_ops *ops, void *ctx, const struct peer *p,
		      const uint8_t *data, size_t len, uint64_t ns, int64_t now, enum vrt_class cls)
{
	struct txp_ak ak;
	uint8_t out[TXP_AK_BYTES];
	bool sub, ok;

	ops->sync(ctx);
	ops->lock(ctx);
	ok = ctl_proto_cookie_ok(&d->proto, p, data + 4, now);
	sub = is_sub(d, p);
	ops->unlock(ctx);
	if (!ok) {
		return;
	}
	if (cls == VRT_CLASS_TXPG) {
		struct txp_ping pg;

		if (!sub || txp_pg_get(&pg, data, len) != 0) {
			return;
		}
		d->st.ping++;
		if (ops->ping(ctx, &pg, ns) != 0) {
			d->st.ping_drop++;
		}
		return;
	}
	if (cls == VRT_CLASS_TXGO) {
		struct txp_go go;

		if (txp_go_get(&go, data, len) != 0) {
			return;
		}
		d->st.tx_go++;
		if (!sub) {
			/* another host than the subscriber: busy, the same as VRTB for its VRTS */
			memset(&ak, 0, sizeof(ak));
			ak.nonce = go.nonce;
			ak.code = TXP_NOT_SUB;
			d->st.go_not_sub++;
		} else {
			tx_sess_go(&d->sess, ops->tx, ctx, &go, &ak);
			if (ak.code == TXP_OK) {
				d->st.go_ok++;
			} else {
				d->st.go_refused++;
			}
			if (ops->go_done != NULL) {
				ops->go_done(ctx, &go, &ak);
			}
		}
	} else {
		struct txp_en en;

		if (txp_en_get(&en, data, len) != 0) {
			return;
		}
		d->st.tx_en++;
		if (!sub) {
			memset(&ak, 0, sizeof(ak));
			ak.nonce = en.nonce;
			ak.code = TXP_NOT_SUB;
		} else {
			tx_sess_en(&d->sess, ops->tx, ctx, &en, &ak);
		}
	}
	(void)txp_ak_put(out, sizeof(out), &ak);
	(void)ops->send(ctx, p, out, sizeof(out));
}

void vrt_disp_msg(struct vrt_disp *d, const struct vrt_disp_ops *ops, void *ctx, const struct peer *p,
		  const uint8_t *data, size_t len, uint64_t ns, int64_t now)
{
	const enum vrt_class cls = vrt_disp_classify(data, len);
	struct ctl_out o;

	d->st.msgs++;
	if (cls != VRT_CLASS_PROTO) {
		handle_tx(d, ops, ctx, p, data, len, ns, now, cls);
		return;
	}
	ops->lock(ctx);
	ctl_proto_dgram(&d->proto, p, data, len, now, &o);
	if (o.evt != CTL_EVT_NONE) {
		ops->sub_event(ctx, &o, p, NULL);
	}
	ops->unlock(ctx);
	if (o.act == CTL_REPLY) {
		d->st.vrt_reply++;
		/* a VRTK that could not go is owed: the next renewal brings it */
		if (ops->send(ctx, p, o.reply, o.reply_len) != 0 && o.reply_len == 4U && o.reply[3] == 'K') {
			d->ack_owed = true;
			d->ack_owed_peer = *p;
		}
		return;
	}
	if (o.evt == CTL_EVT_RENEWED && d->ack_owed && ctl_peer_same(&d->ack_owed_peer, p) &&
	    ops->send(ctx, p, "VRTK", 4) == 0) {
		d->ack_owed = false;
	}
	if (o.act != CTL_CMD) {
		d->st.bad += o.evt == CTL_EVT_NONE;
		return;
	}
	d->st.commands++;
	ops->command(ctx, p, data, len, o.is_sub);
}

void vrt_disp_tick(struct vrt_disp *d, const struct vrt_disp_ops *ops, void *ctx, int64_t now, bool addr_ok)
{
	struct ctl_out o = {.act = CTL_IGNORE, .evt = CTL_EVT_STOPPED};
	const char *why = NULL;

	ops->sync(ctx);
	ops->lock(ctx);
	if (ctl_proto_expire(&d->proto, now)) {
		why = "silence";
	} else if (d->proto.live && !addr_ok) {
		d->proto.live = false;
		why = "address";
	}
	if (why != NULL) {
		ops->sub_event(ctx, &o, &d->proto.sub, why);
	}
	ops->unlock(ctx);
}
