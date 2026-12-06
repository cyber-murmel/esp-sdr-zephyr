/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <string.h>

#include "ctlproto.h"

#define ROTL(x, b) (uint64_t)(((x) << (b)) | ((x) >> (64 - (b))))
#define SIPROUND \
	do { \
		state0 += state1; state1 = ROTL(state1, 13); state1 ^= state0; state0 = ROTL(state0, 32); \
		state2 += state3; state3 = ROTL(state3, 16); state3 ^= state2; \
		state0 += state3; state3 = ROTL(state3, 21); state3 ^= state0; \
		state2 += state1; state1 = ROTL(state1, 17); state1 ^= state2; state2 = ROTL(state2, 32); \
	} while (0)

static uint64_t le64(const uint8_t *bytes)
{
	uint64_t value = 0;

	for (int k = 7; k >= 0; k--) {
		value = (value << 8) | bytes[k];
	}
	return value;
}

uint64_t siphash24(const uint8_t key[16], const uint8_t *input, size_t len)
{
	uint64_t key_low = le64(key), key_high = le64(key + 8);
	uint64_t state0 = 0x736f6d6570736575ULL ^ key_low, state1 = 0x646f72616e646f6dULL ^ key_high;
	uint64_t state2 = 0x6c7967656e657261ULL ^ key_low, state3 = 0x7465646279746573ULL ^ key_high;
	uint64_t length_block = (uint64_t)len << 56;
	size_t whole_bytes = len & ~(size_t)7;

	for (size_t i = 0; i < whole_bytes; i += 8) {
		uint64_t word = le64(input + i);

		state3 ^= word;
		SIPROUND;
		SIPROUND;
		state0 ^= word;
	}
	for (size_t i = 0; i < (len & 7U); i++) {
		length_block |= (uint64_t)input[whole_bytes + i] << (8U * i);
	}
	state3 ^= length_block;
	SIPROUND;
	SIPROUND;
	state0 ^= length_block;
	state2 ^= 0xff;
	SIPROUND;
	SIPROUND;
	SIPROUND;
	SIPROUND;
	return state0 ^ state1 ^ state2 ^ state3;
}

void ctl_proto_init(struct ctl_proto *proto, const uint8_t key[16], uint32_t ifindex, int64_t silent_ms)
{
	memset(proto, 0, sizeof(*proto));
	memcpy(proto->key, key, 16);
	proto->ifindex = ifindex;
	proto->silent_ms = silent_ms;
}

void ctl_proto_cookie(const struct ctl_proto *proto, const struct peer *peer, uint32_t epoch, uint8_t out[8])
{
	uint8_t input[49] = {0};
	uint64_t digest;

	input[0] = peer->v6 ? 6 : 4;
	memcpy(input + 1, peer->addr, peer->v6 ? 16 : 4);
	input[17] = (uint8_t)(peer->port >> 8);
	input[18] = (uint8_t)peer->port;
	for (int k = 0; k < 4; k++) {
		input[19 + k] = (uint8_t)(proto->ifindex >> (8 * k));
		input[23 + k] = (uint8_t)(epoch >> (8 * k));
	}
	/* the MAC the stream will go to and the address it will come from: the cookie that proves
	 * a host can receive is for these, so a renewal from another MAC is a stranger's
	 */
	memcpy(input + 27, peer->mac, 6);
	memcpy(input + 33, peer->local, 16);
	digest = siphash24(proto->key, input, sizeof(input));
	for (int k = 0; k < 8; k++) {
		out[k] = (uint8_t)(digest >> (8 * k));
	}
}

bool ctl_peer_same(const struct peer *left, const struct peer *right)
{
	/* the MAC and the board address are part of who a subscriber is: two hosts may claim one IP, and
	 * a renewal to another address of the board is not the same stream
	 */
	return left->v6 == right->v6 && left->port == right->port && memcmp(left->mac, right->mac, 6) == 0 &&
	       memcmp(left->addr, right->addr, left->v6 ? 16 : 4) == 0 &&
	       memcmp(left->local, right->local, left->v6 ? 16 : 4) == 0;
}

static bool limit(int64_t *win, uint32_t *cnt, int64_t now, uint32_t max)
{
	if (now - *win >= 1000) {
		*win = now;
		*cnt = 0;
	}
	return ++*cnt <= max;
}

static struct ctl_src *src_get(struct ctl_proto *proto, const struct peer *peer, int64_t now)
{
	struct ctl_src *lru = &proto->src[0];

	for (int k = 0; k < CTL_NSRC; k++) {
		struct ctl_src *source = &proto->src[k];

		if (source->used && source->v6 == peer->v6 && memcmp(source->addr, peer->addr, peer->v6 ? 16 : 4) == 0) {
			source->seen = now;
			return source;
		}
		if (!source->used || source->seen < lru->seen) {
			lru = source;
		}
	}
	memset(lru, 0, sizeof(*lru));
	lru->used = true;
	lru->v6 = peer->v6;
	memcpy(lru->addr, peer->addr, peer->v6 ? 16 : 4);
	lru->win = lru->seen = now;
	return lru;
}

static bool src_limit(struct ctl_src *source, int64_t now, uint32_t *cnt, uint32_t max)
{
	if (now - source->win >= 1000) {
		source->win = now;
		source->n_adm = source->n_c = source->n_q = source->n_d = 0;
	}
	return ++*cnt <= max;
}

static bool is_sub(const struct ctl_proto *proto, const struct peer *peer)
{
	return proto->live && ctl_peer_same(&proto->sub, peer);
}

/* The counters of this source: the subscriber's own for the full match, else the table's (by IP). */
static struct ctl_src *budget(struct ctl_proto *proto, const struct peer *peer, int64_t now)
{
	if (is_sub(proto, peer)) {
		if (!proto->subs.used) {
			proto->subs.used = true;
			proto->subs.win = now;
		}
		return &proto->subs;
	}
	return src_get(proto, peer, now);
}

bool ctl_proto_admit(struct ctl_proto *proto, const struct peer *peer, int64_t now)
{
	struct ctl_src *source = budget(proto, peer, now);
	bool sub = is_sub(proto, peer);

	if (!src_limit(source, now, &source->n_adm, sub ? 60U : 20U)) {
		return false;
	}
	return sub || limit(&proto->awin, &proto->acnt, now, 300U);
}

bool ctl_proto_cookie_ok(const struct ctl_proto *proto, const struct peer *peer, const uint8_t *cookie, int64_t now)
{
	uint32_t epoch = (uint32_t)(now / CTL_EPOCH_MS);
	uint8_t want[8];

	for (uint32_t candidate_epoch = epoch; ; candidate_epoch = epoch - 1U) {
		ctl_proto_cookie(proto, peer, candidate_epoch, want);
		if (memcmp(want, cookie, 8) == 0) {
			return true;
		}
		if (candidate_epoch != epoch || epoch == 0U) {
			return false;
		}
	}
}

static void reply_cookie(struct ctl_proto *proto, const struct peer *peer, int64_t now, struct ctl_out *out)
{
	/* 5 a second to a source, 100 a second in all: the subscriber's refresh is not in the 100 */
	struct ctl_src *source = budget(proto, peer, now);

	if (!src_limit(source, now, &source->n_c, 5U) || (!is_sub(proto, peer) && !limit(&proto->gwin, &proto->gcnt, now, 100U))) {
		return;
	}
	memcpy(out->reply, "VRTC", 4);
	ctl_proto_cookie(proto, peer, (uint32_t)(now / CTL_EPOCH_MS), out->reply + 4);
	out->reply_len = 12;
	out->act = CTL_REPLY;
}

void ctl_proto_dgram(struct ctl_proto *proto, const struct peer *peer, const uint8_t *data, size_t len,
		     int64_t now, struct ctl_out *out)
{
	memset(out, 0, sizeof(*out));
	out->act = CTL_IGNORE;
	if (len == 4U && memcmp(data, "VRTS", 4) == 0) {
		reply_cookie(proto, peer, now, out);
	} else if ((len == 12U || len == 13U) &&
		   (memcmp(data, "VRTS", 4) == 0 || memcmp(data, "VRTT", 4) == 0 || memcmp(data, "VRTX", 4) == 0)) {
		bool sub = memcmp(data, "VRTS", 4) == 0, take = memcmp(data, "VRTT", 4) == 0;

		if (!ctl_proto_cookie_ok(proto, peer, data + 4, now)) {
			/* a stale cookie (or a forged one): a fresh one for those who can read it */
			if (sub) {
				reply_cookie(proto, peer, now, out);
			}
		} else if (proto->blocked) {
			/* nothing */
		} else if (!sub && !take) {
			if (proto->live && ctl_peer_same(&proto->sub, peer)) {
				proto->live = false;
				out->evt = CTL_EVT_STOPPED;
			}
		} else if (proto->live && !ctl_peer_same(&proto->sub, peer) && !take) {
			memcpy(out->reply, "VRTB", 4);
			out->reply_len = 4;
			out->act = CTL_REPLY;
		} else {
			bool fresh = !proto->live || !ctl_peer_same(&proto->sub, peer);

			out->nocsum = len == 13U && (data[12] & 1U) != 0U;
			out->evt = !fresh ? CTL_EVT_RENEWED : (proto->live ? CTL_EVT_TAKEOVER : CTL_EVT_SUBSCRIBED);
			if (fresh) {
				memset(&proto->subs, 0, sizeof(proto->subs));
			}
			proto->sub = *peer;
			proto->live = true;
			out->nocsum = len == 13U && (data[12] & 1U) != 0U;
			proto->sub.nocsum = out->nocsum;
			if (fresh || now > proto->last_ms) {
				proto->last_ms = now;
			}
			if (fresh) {
				memcpy(out->reply, "VRTK", 4);
				out->reply_len = 4;
				out->act = CTL_REPLY;
			}
		}
	} else if (len >= 8U && (data[0] >> 4) == 6U && len % 4U == 0U) {
		out->act = CTL_CMD;
		out->is_sub = is_sub(proto, peer);
	}
}

void ctl_proto_heard(struct ctl_proto *proto, const struct peer *peer, const uint8_t *data, size_t len, int64_t now_ms)
{
	if ((len != 12U && len != 13U) || (memcmp(data, "VRTS", 4) != 0 && memcmp(data, "VRTT", 4) != 0)) {
		return;
	}
	if (!proto->live || proto->blocked || !ctl_peer_same(&proto->sub, peer) || !ctl_proto_cookie_ok(proto, peer, data + 4, now_ms)) {
		return;
	}
	if (now_ms > proto->last_ms) {
		proto->last_ms = now_ms;
	}
}

bool ctl_proto_expire(struct ctl_proto *proto, int64_t now)
{
	if (proto->live && now - proto->last_ms > proto->silent_ms) {
		proto->live = false;
		return true;
	}
	return false;
}

bool ctl_proto_query_ok(struct ctl_proto *proto, const struct peer *peer, int64_t now)
{
	struct ctl_src *source = budget(proto, peer, now);

	return src_limit(source, now, &source->n_q, 2U) && limit(&proto->qwin, &proto->qcnt, now, 10U);
}

bool ctl_proto_dry_ok(struct ctl_proto *proto, const struct peer *peer, int64_t now)
{
	struct ctl_src *source = budget(proto, peer, now);

	return src_limit(source, now, &source->n_d, 2U) && limit(&proto->dwin, &proto->dcnt, now, 10U);
}
