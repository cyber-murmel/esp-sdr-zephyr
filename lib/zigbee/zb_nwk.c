/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The coordinator's NWK, APS and trust center runtime: network key and frame counters, secured
 * frames to and from neighbours, APS acknowledgements, link status and the delivery of the
 * network key to a joining device. No routing: only direct neighbours are reachable.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/random/random.h>

#include <zigbee/mt.h>
#include <zigbee/zb_net.h>

#include "zb_net_priv.h"

/* Frame counters are written to flash this far ahead, so a restart never reuses one. */
#define COUNTER_STEP        1024U
#define APS_ACK_TIMEOUT_MS  3000
#define LINK_STATUS_MS      15000
#define DUP_MS              8000
#define TC_FIRST_DELAY_MS   30
#define TC_TRIES            3
/* The MAC payload that holds a NWK frame. */
#define MAC_PAYLOAD_MAX     (ZB_MAC_MAX_FRAME - 9)
/* Link status: incoming and outgoing cost 1. */
#define LINK_COST           0x11
#define LINK_STATUS_ENTRIES 31
#define LINK_FIRST_LAST     (BIT(5) | BIT(6))

/* The Zigbee default global trust center link key. */
static const uint8_t default_tc_link_key[ZB_KEY_LEN] = {'Z', 'i', 'g', 'B', 'e', 'e', 'A', 'l',
							'l', 'i', 'a', 'n', 'c', 'e', '0', '9'};

void zbn_trace(struct zb_net *net, const char *fmt, ...)
{
	char msg[96];
	va_list ap;

	if (net->cb.trace == NULL) {
		return;
	}
	va_start(ap, fmt);
	(void)vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	net->cb.trace(net->cb.ctx, msg);
}

/* ------------------------------------------------------------------------------------------ */
/* Keys and counters */

void zbn_security_load(struct zb_net *net)
{
	uint8_t key_desc[ZB_KEYDESC_LEN], sec_material[ZB_SECMAT_LEN], counter_bytes[4];

	memcpy(net->tc_link_key, default_tc_link_key, ZB_KEY_LEN);
	net->keys_ok = false;
	if (znp_nv_read(net->nv, znp_nv_osal(ZB_NV_NWK_ACTIVE_KEY_INFO), 0, key_desc, sizeof(key_desc)) !=
	    (int)sizeof(key_desc)) {
		return;
	}
	net->nwk_key_seq = key_desc[0];
	memcpy(net->nwk_key, &key_desc[1], ZB_KEY_LEN);

	net->nwk_fc = 0;
	if (znp_nv_read(net->nv, zbn_exkey(ZB_NVEX_NWK_SEC_MATERIAL, 0), 0, sec_material, sizeof(sec_material)) ==
	    (int)sizeof(sec_material)) {
		net->nwk_fc = mt_get_u32(sec_material);
	}
	net->nwk_fc_limit = net->nwk_fc;

	if (znp_nv_len(net->nv, znp_nv_osal(ZB_NV_APS_FRAME_COUNTER)) != 4U) {
		memset(counter_bytes, 0, sizeof(counter_bytes));
		(void)znp_nv_set(net->nv, znp_nv_osal(ZB_NV_APS_FRAME_COUNTER), counter_bytes, sizeof(counter_bytes));
	}
	net->aps_fc = 0;
	if (znp_nv_read(net->nv, znp_nv_osal(ZB_NV_APS_FRAME_COUNTER), 0, counter_bytes, sizeof(counter_bytes)) == 4) {
		net->aps_fc = mt_get_u32(counter_bytes);
	}
	net->aps_fc_limit = net->aps_fc;

	net->nwk_seq = (uint8_t)sys_rand32_get();
	net->aps_counter = (uint8_t)sys_rand32_get();
	net->next_link_status = k_uptime_get() + 5000;
	net->keys_ok = true;
}

/* The next frame counter; the flash is written (and flushed) before the old limit is passed. */
static int next_counter(struct zb_net *net, uint32_t *counter, uint32_t *limit, struct znp_nv_key key,
			uint32_t *out)
{
	int ret = 0;

	k_mutex_lock(&net->lock, K_FOREVER);
	if (*counter >= *limit) {
		uint8_t counter_bytes[4];
		uint32_t next = *counter + COUNTER_STEP;

		mt_put_u32(counter_bytes, next);
		ret = znp_nv_write(net->nv, key, 0, counter_bytes, sizeof(counter_bytes));
		if (ret == 0) {
			ret = znp_nv_flush(net->nv);
		}
		if (ret == 0) {
			*limit = next;
		}
	}
	if (ret == 0) {
		*out = (*counter)++;
	}
	k_mutex_unlock(&net->lock);
	return ret;
}

static int next_nwk_fc(struct zb_net *net, uint32_t *out)
{
	return next_counter(net, &net->nwk_fc, &net->nwk_fc_limit, zbn_exkey(ZB_NVEX_NWK_SEC_MATERIAL, 0),
			    out);
}

static int next_aps_fc(struct zb_net *net, uint32_t *out)
{
	return next_counter(net, &net->aps_fc, &net->aps_fc_limit, znp_nv_osal(ZB_NV_APS_FRAME_COUNTER),
			    out);
}

static uint8_t take_nwk_seq(struct zb_net *net)
{
	uint8_t seq;

	k_mutex_lock(&net->lock, K_FOREVER);
	seq = net->nwk_seq++;
	k_mutex_unlock(&net->lock);
	return seq;
}

/* ------------------------------------------------------------------------------------------ */
/* Sending */

/* A NWK frame with the given payload, secured with the network key, as one MAC data frame. */
static int nwk_send(struct zb_net *net, struct zb_nwk_hdr *hdr, const uint8_t *payload, size_t plen,
		    uint16_t mac_dst, bool ack_request)
{
	uint8_t frame[MAC_PAYLOAD_MAX];
	size_t header_len, secured_len;
	uint32_t frame_counter;

	if (!net->keys_ok) {
		return -ENOTCONN;
	}
	hdr->security = true;
	hdr->proto_ver = 2;
	hdr->seq = take_nwk_seq(net);
	header_len = zb_nwk_build(hdr, frame);
	if (header_len + plen > sizeof(frame)) {
		return -EMSGSIZE;
	}
	memcpy(&frame[header_len], payload, plen);
	if (next_nwk_fc(net, &frame_counter) != 0) {
		return -EIO;
	}
	secured_len = zb_sec_protect(frame, sizeof(frame), header_len, plen, net->nwk_key, ZB_KEYID_NETWORK, net->nwk_key_seq, frame_counter,
			    net->eui);
	if (secured_len == 0U) {
		return -EMSGSIZE;
	}
	return zb_mac_send_data(net->mac, mac_dst, frame, secured_len, ack_request);
}

static uint8_t confirm_status(int result)
{
	switch (result) {
	case 0:
		return ZB_CONFIRM_OK;
	case -ENOMSG:
		return ZB_CONFIRM_MAC_NO_ACK;
	case -EAGAIN:
		return ZB_CONFIRM_CHANNEL_BUSY;
	default:
		return ZB_CONFIRM_FAILURE;
	}
}

static void confirm(struct zb_net *net, uint8_t status, uint32_t tag)
{
	if (net->cb.data_confirm != NULL) {
		net->cb.data_confirm(net->cb.ctx, status, tag);
	}
}

static struct zb_aps_wait *wait_alloc(struct zb_net *net)
{
	for (int i = 0; i < ZB_APS_WAITS; i++) {
		if (!net->waits[i].used) {
			return &net->waits[i];
		}
	}
	return NULL;
}

int zb_net_send(struct zb_net *net, const struct zb_aps_tx *aps_tx)
{
	uint8_t payload[MAC_PAYLOAD_MAX];
	struct zb_aps_hdr aps_hdr = {
		.type = ZB_APS_DATA,
		.delivery = aps_tx->broadcast ? ZB_APS_BROADCAST : ZB_APS_UNICAST,
		.ack_req = aps_tx->ack_req && !aps_tx->broadcast,
		.dst_ep = aps_tx->dst_ep,
		.src_ep = aps_tx->src_ep,
		.cluster = aps_tx->cluster,
		.profile = aps_tx->profile,
	};
	struct zb_nwk_hdr nwk_hdr = {.type = ZB_NWK_DATA, .dst = aps_tx->dst, .src = 0x0000,
				.radius = ZB_NWK_RADIUS};
	struct zb_aps_wait *wait = NULL;
	size_t payload_len;
	int ret;

	if (!net->formed || !net->keys_ok) {
		return -ENOTCONN;
	}
	if (aps_tx->len > ZB_APS_MAX_PAYLOAD) {
		return -EMSGSIZE;
	}
	k_mutex_lock(&net->lock, K_FOREVER);
	aps_hdr.counter = net->aps_counter++;
	if (aps_hdr.ack_req) {
		wait = wait_alloc(net);
		if (wait != NULL) {
			*wait = (struct zb_aps_wait){.used = true, .dst = aps_tx->dst, .counter = aps_hdr.counter,
						  .tag = aps_tx->tag,
						  .deadline = k_uptime_get() + APS_ACK_TIMEOUT_MS};
		}
	}
	k_mutex_unlock(&net->lock);
	if (aps_hdr.ack_req && wait == NULL) {
		return -ENOMEM;
	}

	payload_len = zb_aps_build(&aps_hdr, payload);
	memcpy(&payload[payload_len], aps_tx->data, aps_tx->len);
	ret = nwk_send(net, &nwk_hdr, payload, payload_len + aps_tx->len, aps_tx->broadcast ? ZB_SHORT_BROADCAST : aps_tx->dst,
		     !aps_tx->broadcast);
	if (ret != 0) {
		if (wait != NULL) {
			k_mutex_lock(&net->lock, K_FOREVER);
			wait->used = false;
			k_mutex_unlock(&net->lock);
		}
		if (aps_tx->confirm) {
			confirm(net, confirm_status(ret), aps_tx->tag);
		}
		return 0;
	}
	if (wait == NULL && aps_tx->confirm) {
		confirm(net, ZB_CONFIRM_OK, aps_tx->tag);
	}
	return 0;
}

static void send_aps_ack(struct zb_net *net, const struct zb_child *child, const struct zb_aps_hdr *request)
{
	struct zb_aps_hdr aps_hdr = {
		.type = ZB_APS_ACK,
		.dst_ep = request->src_ep,
		.src_ep = request->dst_ep,
		.cluster = request->cluster,
		.profile = request->profile,
		.counter = request->counter,
	};
	struct zb_nwk_hdr nwk_hdr = {.type = ZB_NWK_DATA, .dst = child->nwk, .src = 0x0000,
				.radius = ZB_NWK_RADIUS};
	uint8_t payload[16];
	size_t payload_len = zb_aps_build(&aps_hdr, payload);

	(void)nwk_send(net, &nwk_hdr, payload, payload_len, child->nwk, true);
}

/* ------------------------------------------------------------------------------------------ */
/* Link status and rejoin */

static void send_link_status(struct zb_net *net)
{
	struct zb_nwk_hdr nwk_hdr = {.type = ZB_NWK_COMMAND, .dst = ZB_BCAST_ROUTERS, .src = 0x0000,
				.radius = 1};
	uint8_t payload[2 + 3 * LINK_STATUS_ENTRIES];
	size_t offset = 2;
	uint8_t count = 0;

	payload[0] = ZB_NWKC_LINK_STATUS;
	for (int i = 0; i < ZB_NET_MAX_CHILDREN && count < LINK_STATUS_ENTRIES; i++) {
		const struct zb_child *child = &net->children[i];

		if (child->used && child->authorized) {
			mt_put_u16(&payload[offset], child->nwk);
			payload[offset + 2] = LINK_COST;
			offset += 3;
			count++;
		}
	}
	payload[1] = (uint8_t)(count | LINK_FIRST_LAST);
	(void)nwk_send(net, &nwk_hdr, payload, offset, ZB_SHORT_BROADCAST, false);
}

static void handle_rejoin(struct zb_net *net, struct zb_child *child)
{
	struct zb_nwk_hdr nwk_hdr = {.type = ZB_NWK_COMMAND, .dst = child->nwk, .src = 0x0000, .radius = 1};
	uint8_t payload[4] = {ZB_NWKC_REJOIN_RSP};

	mt_put_u16(&payload[1], child->nwk);
	payload[3] = 0; /* success: the device keeps its address */
	(void)nwk_send(net, &nwk_hdr, payload, sizeof(payload), child->nwk, true);
}

/* ------------------------------------------------------------------------------------------ */
/* Receiving */

static bool dup_seen(struct zb_net *net, uint16_t src, uint8_t counter)
{
	int64_t now = k_uptime_get();
	int free_slot = -1;

	for (int i = 0; i < ZB_APS_DUPS; i++) {
		if (net->dups[i].until > now && net->dups[i].src == src && net->dups[i].counter == counter) {
			return true;
		}
		if (net->dups[i].until <= now) {
			free_slot = i;
		}
	}
	if (free_slot < 0) {
		free_slot = (int)(now % ZB_APS_DUPS);
	}
	net->dups[free_slot] = (struct zb_aps_dup){.src = src, .counter = counter, .until = now + DUP_MS};
	return false;
}

static void aps_rx(struct zb_net *net, struct zb_child *child, const struct zb_nwk_hdr *nwk_hdr,
		   const uint8_t *payload, size_t len, uint8_t lqi)
{
	struct zb_aps_hdr aps_hdr;
	bool bcast = nwk_hdr->dst >= ZB_BCAST_ROUTERS;

	if (zb_aps_parse(payload, len, &aps_hdr) != 0 || aps_hdr.ext_hdr) {
		zbn_trace(net, "aps: %04x unparsable", child->nwk);
		return;
	}
	zbn_trace(net, "aps: %04x type %u ep %u->%u cluster %04x profile %04x counter %u len %u",
		  child->nwk, aps_hdr.type, aps_hdr.src_ep, aps_hdr.dst_ep, aps_hdr.cluster, aps_hdr.profile, aps_hdr.counter,
		  (unsigned int)(len - aps_hdr.len));
	switch (aps_hdr.type) {
	case ZB_APS_ACK:
		for (int i = 0; i < ZB_APS_WAITS; i++) {
			struct zb_aps_wait *wait = &net->waits[i];

			if (wait->used && wait->dst == child->nwk && wait->counter == aps_hdr.counter) {
				uint32_t tag = wait->tag;

				k_mutex_lock(&net->lock, K_FOREVER);
				wait->used = false;
				k_mutex_unlock(&net->lock);
				confirm(net, ZB_CONFIRM_OK, tag);
				return;
			}
		}
		return;
	case ZB_APS_DATA:
		break;
	default:
		return; /* APS commands (key requests and the like) are not served yet */
	}
	if (aps_hdr.security) {
		return; /* APS link key security is not applied to data here */
	}
	if (aps_hdr.ack_req && aps_hdr.delivery == ZB_APS_UNICAST && !bcast) {
		send_aps_ack(net, child, &aps_hdr);
	}
	if (dup_seen(net, child->nwk, aps_hdr.counter)) {
		return;
	}
	if (net->cb.aps_rx != NULL) {
		struct zb_aps_rx received = {
			.src = child->nwk,
			.cluster = aps_hdr.cluster,
			.profile = aps_hdr.profile,
			.src_ep = aps_hdr.src_ep,
			.dst_ep = aps_hdr.dst_ep,
			.broadcast = bcast || aps_hdr.delivery == ZB_APS_BROADCAST,
			.lqi = lqi,
			.aps_counter = aps_hdr.counter,
			.data = &payload[aps_hdr.len],
			.len = (uint8_t)(len - aps_hdr.len),
		};

		net->cb.aps_rx(net->cb.ctx, &received);
	}
}

void zbn_rx(struct zb_net *net, const struct zb_mac_hdr *mac_hdr, const uint8_t *payload, size_t len,
	    uint8_t lqi)
{
	uint8_t frame[ZB_MAC_MAX_FRAME];
	struct zb_nwk_hdr nwk_hdr;
	struct zb_sec_hdr sh;
	struct zb_child *child;
	size_t plen;

	ARG_UNUSED(mac_hdr);
	if (!net->formed || !net->keys_ok || len > sizeof(frame)) {
		return;
	}
	memcpy(frame, payload, len);
	if (zb_nwk_parse(frame, len, &nwk_hdr) != 0 || nwk_hdr.proto_ver != 2U || nwk_hdr.type > ZB_NWK_COMMAND) {
		zbn_trace(net, "nwk: not a PRO frame (%u bytes)", (unsigned int)len);
		return;
	}
	/* Without routing, only frames for this device or broadcasts are of use. */
	if (nwk_hdr.dst != 0x0000 && nwk_hdr.dst < ZB_BCAST_ROUTERS) {
		return;
	}
	if (!nwk_hdr.security || zb_sec_parse(frame, len, nwk_hdr.len, &sh) != 0 ||
	    sh.key_id != ZB_KEYID_NETWORK || sh.key_seq != net->nwk_key_seq) {
		zbn_trace(net, "nwk: %04x -> %04x unsecured or other key (type %u)", nwk_hdr.src, nwk_hdr.dst, nwk_hdr.type);
		return;
	}
	child = zbn_child_by_ext(net, sh.src);
	if (child == NULL || !child->authorized || child->nwk != nwk_hdr.src) {
		zbn_trace(net, "nwk: %04x not a joined neighbour", nwk_hdr.src);
		return;
	}
	if (child->rx_fc != 0U && sh.counter <= child->rx_fc) {
		zbn_trace(net, "nwk: %04x replay %u <= %u", nwk_hdr.src, (unsigned int)sh.counter,
			  (unsigned int)child->rx_fc);
		return; /* a replay, or a counter that went back */
	}
	if (zb_sec_open(frame, len, nwk_hdr.len, net->nwk_key, &sh, &plen) != 0) {
		zbn_trace(net, "nwk: %04x MIC failed (counter %u)", nwk_hdr.src, (unsigned int)sh.counter);
		return;
	}
	child->rx_fc = sh.counter;
	child->last_seen = k_uptime_get();

	if (nwk_hdr.type == ZB_NWK_COMMAND) {
		uint8_t cmd = plen >= 1U ? frame[nwk_hdr.len + sh.len] : 0U;

		zbn_trace(net, "nwk: %04x command %02x", nwk_hdr.src, cmd);
		if (cmd == ZB_NWKC_REJOIN_REQ) {
			handle_rejoin(net, child);
		}
		/* Link status and the rest only keep the neighbour alive for now. */
		return;
	}
	aps_rx(net, child, &nwk_hdr, &frame[nwk_hdr.len + sh.len], plen, lqi);
}

/* ------------------------------------------------------------------------------------------ */
/* Trust center */

/* APS Transport-Key (standard network key) to a joiner, secured with the key-transport key. */
static int tc_send_key(struct zb_net *net, const struct zb_child *child)
{
	struct zb_nwk_hdr nwk_hdr = {.type = ZB_NWK_DATA, .proto_ver = 2, .dst = child->nwk, .src = 0x0000,
				.radius = 1};
	uint8_t frame[MAC_PAYLOAD_MAX], ktk[ZB_KEY_LEN];
	size_t offset, secured_len;
	uint32_t frame_counter;

	if (!net->keys_ok) {
		return -ENOTCONN;
	}
	nwk_hdr.seq = take_nwk_seq(net);
	offset = zb_nwk_build(&nwk_hdr, frame); /* the NWK header: not secured, the joiner has no key yet */
	k_mutex_lock(&net->lock, K_FOREVER);
	frame[offset] = 0x21; /* APS command frame with security */
	frame[offset + 1] = net->aps_counter++;
	k_mutex_unlock(&net->lock);
	zb_aps_transport_key_payload(&frame[offset + 2], net->nwk_key, net->nwk_key_seq, child->ext, net->eui);
	zb_key_transport_key(net->tc_link_key, ktk);
	if (next_aps_fc(net, &frame_counter) != 0) {
		return -EIO;
	}
	secured_len = zb_sec_protect(&frame[offset], sizeof(frame) - offset, 2, 35, ktk, ZB_KEYID_TRANSPORT, 0, frame_counter, net->eui);
	if (secured_len == 0U) {
		return -EMSGSIZE;
	}
	return zb_mac_send_data(net->mac, child->nwk, frame, offset + secured_len, true);
}

void zbn_tc_join(struct zb_net *net, int idx)
{
	struct zb_child *child = &net->children[idx];
	int ret = -EIO;

	/* The joiner has just ACKed its association response: give it a moment to listen. */
	k_msleep(TC_FIRST_DELAY_MS);
	for (int attempt = 0; attempt < TC_TRIES && ret != 0; attempt++) {
		ret = tc_send_key(net, child);
		if (ret != 0) {
			k_msleep(100);
		}
	}
	zbn_trace(net, "tc: network key to %04x: %s (%d)", child->nwk, ret == 0 ? "sent" : "FAILED", ret);
	if (ret != 0) {
		return;
	}
	k_mutex_lock(&net->lock, K_FOREVER);
	child->authorized = true;
	child->rx_fc = 0;
	child->last_seen = k_uptime_get();
	zbn_child_persist(net, idx);
	k_mutex_unlock(&net->lock);
	if (net->cb.tc_join != NULL) {
		net->cb.tc_join(net->cb.ctx, child->nwk, child->ext, 0x0000);
	}
}

/* ------------------------------------------------------------------------------------------ */
/* Timers */

void zbn_tick(struct zb_net *net)
{
	int64_t now = k_uptime_get();

	if (!net->formed || !net->keys_ok) {
		return;
	}
	if (now >= net->next_link_status) {
		net->next_link_status = now + LINK_STATUS_MS;
		send_link_status(net);
	}
	for (int i = 0; i < ZB_APS_WAITS; i++) {
		struct zb_aps_wait *wait = &net->waits[i];

		if (wait->used && now >= wait->deadline) {
			uint32_t tag = wait->tag;

			k_mutex_lock(&net->lock, K_FOREVER);
			wait->used = false;
			k_mutex_unlock(&net->lock);
			confirm(net, ZB_CONFIRM_APS_NO_ACK, tag);
		}
	}
}
