/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * apps/vrt_49_2/src/vrt_disp.c with the cookie protocol, the transmit session and the mode machine under
 * it: one subscriber owns the board in both directions, a second host is told it is busy (VRTB to its VRTS,
 * the TXAK code "not the subscriber" to its TXGO), the explicit takeover VRTT replaces the subscriber
 * whatever it runs. Two hosts, one board, the owner's loop simulated.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "ctlproto.h"
#include "tx_proto.h"
#include "vrt_disp.h"
#include "vrt_mode.h"

#define SILENT_MS 5000
#define T0 100000

static const uint8_t KEY[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

static struct {
	struct vrt_disp d;
	struct vrt_mode m;
	/* what the ops saw */
	unsigned int locks, unlocks, depth, syncs, starts, stops, drains, pings, commands;
	int start_ret, ping_ret;
	/* the image cannot transmit at all; the owner's actions that fail (VRT_ACT_NONE: none) */
	bool unsupported;
	enum vrt_mode_act fail_act;
	int fail_ret;
	bool cmd_sub;
	char acts[32];
	size_t nacts;
	struct {
		uint8_t data[40];
		size_t len;
		struct peer to;
	} sent[8];
	unsigned int nsent;
	const char *why;
	struct txp_ak last_ak;
	bool have_ak;
} e;

static struct peer mkpeer(uint8_t id, uint16_t port)
{
	struct peer p = {.v6 = false, .port = port};

	p.mac[0] = 0x02;
	p.mac[5] = id;
	p.addr[0] = 192;
	p.addr[1] = 168;
	p.addr[2] = 1;
	p.addr[3] = id;
	p.local[0] = 192;
	p.local[1] = 168;
	p.local[2] = 1;
	p.local[3] = 100;
	return p;
}

/* the owner's loop: every action works; the actions are logged */
static void pump(void)
{
	for (int i = 0; i < 8; i++) {
		const enum vrt_mode_act a = vrt_mode_next(&e.m);

		if (a == VRT_ACT_NONE) {
			return;
		}
		if (e.nacts < sizeof(e.acts) - 1U) {
			e.acts[e.nacts++] = "-RrTF"[a];
			e.acts[e.nacts] = '\0';
		}
		vrt_mode_done(&e.m, a, e.fail_act == a ? e.fail_ret : 0);
	}
	zassert_unreachable("the owner loops");
}

static void f_lock(void *ctx)
{
	ARG_UNUSED(ctx);
	zassert_equal(e.depth, 0U, "no recursion");
	e.depth++;
	e.locks++;
}

static void f_unlock(void *ctx)
{
	ARG_UNUSED(ctx);
	zassert_equal(e.depth, 1U);
	e.depth--;
	e.unlocks++;
}

static void f_sub_event(void *ctx, const struct ctl_out *o, const struct peer *p, const char *why)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(p);
	zassert_equal(e.depth, 1U, "the subscription's effects are under the lock");
	e.why = why;
	switch (o->evt) {
	case CTL_EVT_SUBSCRIBED:
		vrt_mode_event(&e.m, VRT_EV_SUB);
		break;
	case CTL_EVT_TAKEOVER:
		if (e.m.state == VRT_MODE_TX) {
			e.drains++; /* the run drains, as the application's sub_off() does */
		}
		vrt_mode_event(&e.m, VRT_EV_SUB);
		break;
	case CTL_EVT_STOPPED:
		if (e.m.state == VRT_MODE_TX) {
			e.drains++;
		}
		vrt_mode_event(&e.m, VRT_EV_UNSUB);
		break;
	default:
		break;
	}
}

static int f_send(void *ctx, const struct peer *to, const void *payload, size_t len)
{
	ARG_UNUSED(ctx);
	zassert_true(e.nsent < ARRAY_SIZE(e.sent));
	zassert_true(len <= sizeof(e.sent[0].data));
	memcpy(e.sent[e.nsent].data, payload, len);
	e.sent[e.nsent].len = len;
	e.sent[e.nsent].to = *to;
	e.nsent++;
	if (len == TXP_AK_BYTES) {
		txp_ak_get(&e.last_ak, payload, len);
		e.have_ak = true;
	}
	return 0;
}

static void f_sync(void *ctx)
{
	ARG_UNUSED(ctx);
	e.syncs++;
}

static int f_ping(void *ctx, const struct txp_ping *pg, uint64_t b_ns)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(pg);
	ARG_UNUSED(b_ns);
	e.pings++;
	return e.ping_ret;
}

static void f_command(void *ctx, const struct peer *p, const uint8_t *d, size_t len, bool is_sub)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(p);
	ARG_UNUSED(d);
	ARG_UNUSED(len);
	e.commands++;
	e.cmd_sub = is_sub;
}

/* the application's TX ops: a start asks the mode machine and the owner does it */
static bool f_supported(void *ctx)
{
	ARG_UNUSED(ctx);
	return !e.unsupported;
}

static bool f_rf_ok(void *ctx, uint8_t rate)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(rate);
	return false;
}

static int f_start(void *ctx, const struct txp_go *go, uint32_t id, bool rf)
{
	int ret;

	ARG_UNUSED(ctx);
	ARG_UNUSED(go);
	ARG_UNUSED(id);
	ARG_UNUSED(rf);
	e.starts++;
	if (e.start_ret != 0) {
		return e.start_ret;
	}
	ret = vrt_mode_event(&e.m, VRT_EV_TX_REQ);
	if (ret == 0) {
		pump();
		ret = e.m.tx_ret;
	}
	return ret;
}

static void f_stop(void *ctx)
{
	ARG_UNUSED(ctx);
	e.stops++;
}

static uint32_t f_rand(void *ctx)
{
	ARG_UNUSED(ctx);
	return 0xabcd0001U;
}

static const struct tx_sess_ops tx_ops = {.supported = f_supported, .rf_ok = f_rf_ok, .start = f_start, .stop = f_stop, .rand32 = f_rand};
static const struct vrt_disp_ops ops = {.lock = f_lock, .unlock = f_unlock, .sub_event = f_sub_event,
					.send = f_send, .sync = f_sync, .ping = f_ping, .command = f_command,
					.tx = &tx_ops};

static void before(void *unused)
{
	ARG_UNUSED(unused);
	memset(&e, 0, sizeof(e));
	vrt_disp_init(&e.d, KEY, 2, SILENT_MS, 12U, 32768U);
	vrt_mode_init(&e.m);
}

ZTEST_SUITE(vrt_disp, NULL, NULL, before, NULL, NULL);

static void cookie_of(const struct peer *p, int64_t now, uint8_t out[8])
{
	ctl_proto_cookie(&e.d.proto, p, (uint32_t)(now / CTL_EPOCH_MS), out);
}

static void say(const struct peer *p, const void *d, size_t len, int64_t now)
{
	e.nsent = 0;
	e.have_ak = false;
	vrt_disp_msg(&e.d, &ops, NULL, p, d, len, 5U, now);
	zassert_equal(e.depth, 0U, "the lock is released");
}

static void vrt(const struct peer *p, const char *magic, bool cookie, int64_t now)
{
	uint8_t m[12];

	memcpy(m, magic, 4);
	if (cookie) {
		cookie_of(p, now, m + 4);
	}
	say(p, m, cookie ? 12U : 4U, now);
}

static void txgo_f(const struct peer *p, uint32_t nonce, uint16_t flags, int64_t now)
{
	struct txp_go g = {.rate_msps = 20, .fmt = TXP_FMT_IQ8, .flags = flags, .seconds = 3, .nonce = nonce};
	uint8_t m[TXP_GO_BYTES];

	cookie_of(p, now, g.cookie);
	zassert_equal(txp_go_put(m, sizeof(m), &g), (int)TXP_GO_BYTES);
	say(p, m, sizeof(m), now);
}

static void txgo(const struct peer *p, uint32_t nonce, int64_t now)
{
	txgo_f(p, nonce, 0, now);
}

static void txen(const struct peer *p, uint32_t nonce, int64_t now)
{
	struct txp_en g = {.nonce = nonce};
	uint8_t m[TXP_EN_BYTES];

	cookie_of(p, now, g.cookie);
	zassert_equal(txp_en_put(m, sizeof(m), &g), (int)TXP_EN_BYTES);
	say(p, m, sizeof(m), now);
}

static void txpg(const struct peer *p, uint32_t seq, int64_t now)
{
	struct txp_ping g = {.seq = seq, .t_ns = 77U};
	uint8_t m[TXP_PG_BYTES];

	cookie_of(p, now, g.cookie);
	zassert_equal(txp_pg_put(m, sizeof(m), &g), (int)TXP_PG_BYTES);
	say(p, m, sizeof(m), now);
}

static void subscribe(const struct peer *p, int64_t now)
{
	vrt(p, "VRTS", false, now);
	zassert_mem_equal(e.sent[0].data, "VRTC", 4);
	vrt(p, "VRTS", true, now);
	zassert_mem_equal(e.sent[0].data, "VRTK", 4);
}

ZTEST(vrt_disp, test_classify)
{
	uint8_t m[40] = {0};

	zassert_equal(vrt_disp_classify((const uint8_t *)"VRTS", 4), VRT_CLASS_PROTO);
	zassert_equal(vrt_disp_classify((const uint8_t *)"TXGO", 4), VRT_CLASS_PROTO, "the length is part of the kind");
	memcpy(m, "TXGO", 4);
	zassert_equal(vrt_disp_classify(m, TXP_GO_BYTES), VRT_CLASS_TXGO);
	memcpy(m, "TXEN", 4);
	zassert_equal(vrt_disp_classify(m, TXP_EN_BYTES), VRT_CLASS_TXEN);
	memcpy(m, "TXPG", 4);
	zassert_equal(vrt_disp_classify(m, TXP_PG_BYTES), VRT_CLASS_TXPG);
	/* the board's own messages and a VITA command are the protocol's to sort */
	memcpy(m, "TXAK", 4);
	zassert_equal(vrt_disp_classify(m, TXP_AK_BYTES), VRT_CLASS_PROTO);
	m[0] = 0x60;
	zassert_equal(vrt_disp_classify(m, 32), VRT_CLASS_PROTO);
}

ZTEST(vrt_disp, test_the_subscriber_owns_the_board_for_receive)
{
	const struct peer a = mkpeer(5, 5000), b = mkpeer(6, 5001);

	subscribe(&a, T0);
	pump();
	zassert_str_equal(e.acts, "R");
	zassert_equal(e.m.state, VRT_MODE_RX);
	/* another socket: VRTB, whatever it asks, the mode is not touched */
	vrt(&b, "VRTS", false, T0);
	zassert_mem_equal(e.sent[0].data, "VRTC", 4, "a hello gets a cookie, no state");
	vrt(&b, "VRTS", true, T0);
	zassert_equal(e.nsent, 1U);
	zassert_mem_equal(e.sent[0].data, "VRTB", 4);
	zassert_equal(e.sent[0].len, 4U);
	zassert_mem_equal(&e.sent[0].to, &b, sizeof(b));
	vrt(&b, "VRTX", true, T0);
	zassert_equal(e.nsent, 0U, "a stop from a stranger does nothing");
	zassert_equal(e.m.state, VRT_MODE_RX);
	zassert_true(e.m.sub);
}

ZTEST(vrt_disp, test_transmit_from_another_socket_is_refused_while_a_host_receives)
{
	const struct peer a = mkpeer(5, 5000), b = mkpeer(6, 5001);

	subscribe(&a, T0);
	pump();
	/* B has a good cookie and is not the subscriber: not the subscriber, nothing starts, the receive mode runs on */
	txgo(&b, 41, T0);
	zassert_true(e.have_ak);
	zassert_equal(e.last_ak.code, TXP_NOT_SUB);
	zassert_equal(e.last_ak.nonce, 41U);
	zassert_equal(e.starts, 0U);
	zassert_equal(e.m.state, VRT_MODE_RX);
	txen(&b, 42, T0);
	zassert_equal(e.last_ak.code, TXP_NOT_SUB);
	zassert_equal(e.stops, 0U);
	/* its pings are nobody's */
	txpg(&b, 1, T0);
	zassert_equal(e.pings, 0U);
	zassert_equal(e.d.st.go_not_sub, 1U);
	/* a TXGO without a valid cookie is not even answered */
	{
		struct txp_go g = {.rate_msps = 20, .fmt = TXP_FMT_IQ8, .seconds = 3, .nonce = 9};
		uint8_t m[TXP_GO_BYTES];

		txp_go_put(m, sizeof(m), &g);
		say(&b, m, sizeof(m), T0);
		zassert_equal(e.nsent, 0U);
	}
}

ZTEST(vrt_disp, test_one_socket_receive_transmit_receive)
{
	const struct peer a = mkpeer(5, 5000);

	subscribe(&a, T0);
	pump();
	zassert_str_equal(e.acts, "R");
	/* the subscriber's TXGO: the receive mode stops, the run starts */
	txgo(&a, 1, T0 + 100);
	zassert_equal(e.last_ak.code, TXP_OK);
	zassert_equal(e.last_ak.stream_id, 0xabcd0001U);
	zassert_equal(e.m.state, VRT_MODE_TX);
	zassert_str_equal(e.acts, "RrT");
	/* the subscriber's renewals and pings go on in the run */
	vrt(&a, "VRTS", true, T0 + 200);
	zassert_equal(e.nsent, 0U);
	txpg(&a, 7, T0 + 200);
	zassert_equal(e.pings, 1U);
	/* TXEN: the session stops the run; the stream reports its end; the board goes back to the receive mode */
	txen(&a, 2, T0 + 300);
	zassert_equal(e.last_ak.code, TXP_OK);
	zassert_equal(e.stops, 1U);
	vrt_mode_event(&e.m, VRT_EV_TX_DONE);
	pump();
	zassert_str_equal(e.acts, "RrTFR");
	zassert_equal(e.m.state, VRT_MODE_RX, "the subscription is still live");
	/* and again, with a new nonce: the second run */
	e.d.sess.running = false; /* the application's sync() does it from the stream's report */
	txgo(&a, 3, T0 + 400);
	zassert_equal(e.last_ak.code, TXP_OK);
	zassert_equal(e.m.state, VRT_MODE_TX);
}

ZTEST(vrt_disp, test_receive_from_another_socket_is_refused_during_a_run)
{
	const struct peer a = mkpeer(5, 5000), b = mkpeer(6, 5001);

	subscribe(&a, T0);
	pump();
	txgo(&a, 1, T0);
	zassert_equal(e.m.state, VRT_MODE_TX);
	/* B asks for the stream during A's run: busy; nothing of the run or the mode changes */
	vrt(&b, "VRTS", true, T0 + 10);
	zassert_mem_equal(e.sent[0].data, "VRTB", 4);
	zassert_equal(e.m.state, VRT_MODE_TX);
	zassert_equal(e.drains, 0U);
	/* and its TXGO: not the subscriber, and a second run would be busy anyway */
	txgo(&b, 5, T0 + 10);
	zassert_equal(e.last_ak.code, TXP_NOT_SUB);
	/* the subscriber's own second TXGO with another nonce: busy */
	txgo(&a, 6, T0 + 10);
	zassert_equal(e.last_ak.code, TXP_BUSY);
	zassert_equal(e.starts, 1U);
	/* the run ends: still A's board, still VRTB for B */
	txen(&a, 2, T0 + 20);
	vrt_mode_event(&e.m, VRT_EV_TX_DONE);
	pump();
	zassert_equal(e.m.state, VRT_MODE_RX);
	vrt(&b, "VRTS", true, T0 + 30);
	zassert_mem_equal(e.sent[0].data, "VRTB", 4);
}

ZTEST(vrt_disp, test_takeover_replaces_the_subscriber_and_drains_its_run)
{
	const struct peer a = mkpeer(5, 5000), b = mkpeer(6, 5001);

	subscribe(&a, T0);
	pump();
	txgo(&a, 1, T0);
	zassert_equal(e.m.state, VRT_MODE_TX);
	vrt(&b, "VRTT", true, T0 + 50);
	zassert_mem_equal(e.sent[0].data, "VRTK", 4, "the takeover is answered like a subscription");
	zassert_equal(e.drains, 1U, "A's run is drained");
	zassert_true(ctl_peer_same(&e.d.proto.sub, &b));
	/* A's messages are a stranger's now */
	txpg(&a, 3, T0 + 60);
	zassert_equal(e.pings, 0U);
	txgo(&a, 9, T0 + 60);
	zassert_equal(e.last_ak.code, TXP_NOT_SUB);
	/* the run ends; B is the subscriber, the receive mode is B's */
	vrt_mode_event(&e.m, VRT_EV_TX_DONE);
	pump();
	zassert_equal(e.m.state, VRT_MODE_RX);
	zassert_true(e.m.sub);
}

ZTEST(vrt_disp, test_stop_silence_and_address_end_what_runs)
{
	const struct peer a = mkpeer(5, 5000), b = mkpeer(6, 5001);

	/* VRTX in the receive mode */
	subscribe(&a, T0);
	pump();
	vrt(&a, "VRTX", true, T0 + 10);
	pump();
	zassert_equal(e.m.state, VRT_MODE_IDLE);
	/* VRTX in a run: it drains, then nothing runs */
	subscribe(&a, T0 + 20);
	pump();
	txgo(&a, 1, T0 + 30);
	vrt(&a, "VRTX", true, T0 + 40);
	zassert_equal(e.drains, 1U);
	vrt_mode_event(&e.m, VRT_EV_TX_DONE);
	pump();
	zassert_equal(e.m.state, VRT_MODE_IDLE);
	/* silence: five seconds without a renewal */
	subscribe(&b, T0 + 100);
	pump();
	zassert_equal(e.m.state, VRT_MODE_RX);
	vrt_disp_tick(&e.d, &ops, NULL, T0 + 100 + SILENT_MS, true);
	zassert_true(e.m.sub, "five seconds exactly are not yet silence");
	vrt_disp_tick(&e.d, &ops, NULL, T0 + 100 + SILENT_MS + 1, true);
	zassert_false(e.m.sub);
	zassert_str_equal(e.why, "silence");
	pump();
	zassert_equal(e.m.state, VRT_MODE_IDLE);
	/* an address that went (a new DHCP lease) */
	subscribe(&a, T0 + 200);
	pump();
	vrt_disp_tick(&e.d, &ops, NULL, T0 + 300, false);
	zassert_str_equal(e.why, "address");
	zassert_false(e.m.sub);
	zassert_false(e.d.proto.live);
	pump();
	zassert_equal(e.m.state, VRT_MODE_IDLE);
	zassert_equal(e.depth, 0U);
}

static void renew(const struct peer *p, const char *magic, size_t len, int64_t now, bool *adm)
{
	uint8_t m[13] = {0};
	bool r;

	memcpy(m, magic, 4);
	cookie_of(p, now, m + 4);
	r = vrt_disp_admit(&e.d, p, m, len, now);
	if (adm != NULL) {
		*adm = r;
	}
}

ZTEST(vrt_disp, test_a_renewal_seen_only_by_admit_keeps_the_subscription)
{
	const struct peer a = mkpeer(5, 5000);

	subscribe(&a, T0);
	pump();
	renew(&a, "VRTS", 12, T0 + 4000, NULL);
	zassert_equal(e.d.proto.last_ms, T0 + 4000);
	vrt_disp_tick(&e.d, &ops, NULL, T0 + 4000 + SILENT_MS, true);
	zassert_true(e.m.sub, "five seconds exactly after the heard renewal are not yet silence");
	vrt_disp_tick(&e.d, &ops, NULL, T0 + 4000 + SILENT_MS + 1, true);
	zassert_false(e.m.sub);
	zassert_str_equal(e.why, "silence");
}

ZTEST(vrt_disp, test_admit_credits_only_a_renewal_of_the_subscriber)
{
	const struct peer a = mkpeer(5, 5000), other_port = mkpeer(5, 5001);
	uint8_t m[12];

	subscribe(&a, T0);
	pump();
	/* a wrong cookie */
	memcpy(m, "VRTS", 4);
	cookie_of(&a, T0 + 3000, m + 4);
	m[4] ^= 0xffU;
	vrt_disp_admit(&e.d, &a, m, sizeof(m), T0 + 3000);
	zassert_equal(e.d.proto.last_ms, T0);
	/* another port */
	renew(&other_port, "VRTS", 12, T0 + 3500, NULL);
	zassert_equal(e.d.proto.last_ms, T0);
	/* VRTX (stop) is not a renewal */
	renew(&a, "VRTX", 12, T0 + 3600, NULL);
	zassert_equal(e.d.proto.last_ms, T0);
	/* a runt and a bare VRTS */
	memcpy(m, "VRTS", 4);
	vrt_disp_admit(&e.d, &a, m, 4, T0 + 3700);
	zassert_equal(e.d.proto.last_ms, T0);
	/* blocked: not extended */
	e.d.proto.blocked = true;
	renew(&a, "VRTS", 12, T0 + 3800, NULL);
	zassert_equal(e.d.proto.last_ms, T0);
	e.d.proto.blocked = false;
	/* VRTT from the subscriber itself, and the 13-byte form, are credited */
	renew(&a, "VRTT", 12, T0 + 3900, NULL);
	zassert_equal(e.d.proto.last_ms, T0 + 3900);
	renew(&a, "VRTS", 13, T0 + 4000, NULL);
	zassert_equal(e.d.proto.last_ms, T0 + 4000);
	/* the subscription expires and is not revived by a renewal seen at receipt */
	vrt_disp_tick(&e.d, &ops, NULL, T0 + 4000 + SILENT_MS + 1, true);
	zassert_false(e.d.proto.live);
	renew(&a, "VRTS", 12, T0 + 4000 + SILENT_MS + 2, NULL);
	zassert_false(e.d.proto.live);
	zassert_equal(e.d.proto.last_ms, T0 + 4000);
}

ZTEST(vrt_disp, test_a_renewal_refused_by_the_budget_still_counts)
{
	const struct peer a = mkpeer(5, 5000);
	uint8_t junk[8] = "VRTZ";
	bool adm = true;

	subscribe(&a, T0);
	pump();
	for (unsigned int i = 0; i < 100U; i++) {
		vrt_disp_admit(&e.d, &a, junk, sizeof(junk), T0 + 4000);
	}
	renew(&a, "VRTS", 12, T0 + 4100, &adm);
	zassert_false(adm, "the budget refuses it");
	zassert_equal(e.d.proto.last_ms, T0 + 4100);
}

ZTEST(vrt_disp, test_last_ms_never_moves_backwards)
{
	const struct peer a = mkpeer(5, 5000);

	subscribe(&a, T0);
	pump();
	renew(&a, "VRTS", 12, T0 + 4000, NULL);
	zassert_equal(e.d.proto.last_ms, T0 + 4000);
	vrt(&a, "VRTS", true, T0 + 3500);
	zassert_equal(e.d.proto.last_ms, T0 + 4000);
}

ZTEST(vrt_disp, test_budgets)
{
	const struct peer a = mkpeer(5, 5000), b = mkpeer(6, 5001);
	uint8_t m[TXP_PG_BYTES] = {0};
	unsigned int ok = 0;

	subscribe(&a, T0);
	memcpy(m, "TXPG", 4);
	/* the subscriber's pings have 3000 a second, the others the protocol's 20 */
	for (unsigned int i = 0; i < 3100U; i++) {
		ok += vrt_disp_admit(&e.d, &a, m, sizeof(m), T0 + 1000);
	}
	zassert_equal(ok, 3000U);
	zassert_true(vrt_disp_admit(&e.d, &a, m, sizeof(m), T0 + 2000), "the next second");
	ok = 0;
	for (unsigned int i = 0; i < 100U; i++) {
		ok += vrt_disp_admit(&e.d, &b, m, sizeof(m), T0 + 1000);
	}
	zassert_equal(ok, 20U, "a stranger's TX messages are budgeted like any datagram");
	/* a runt */
	zassert_false(vrt_disp_admit(&e.d, &a, m, 3, T0 + 3000));
	zassert_equal(e.d.st.runts, 1U);
}

ZTEST(vrt_disp, test_ping_queue_full_is_counted)
{
	const struct peer a = mkpeer(5, 5000);

	subscribe(&a, T0);
	e.ping_ret = -ENOBUFS;
	txpg(&a, 1, T0);
	zassert_equal(e.pings, 1U);
	zassert_equal(e.d.st.ping_drop, 1U);
}

ZTEST(vrt_disp, test_vita_commands_say_who_sent_them)
{
	const struct peer a = mkpeer(5, 5000), b = mkpeer(6, 5001);
	uint8_t cmd[16] = {0x60, 0, 0, 4};

	subscribe(&a, T0);
	say(&a, cmd, sizeof(cmd), T0 + 1);
	zassert_equal(e.commands, 1U);
	zassert_true(e.cmd_sub);
	say(&b, cmd, sizeof(cmd), T0 + 1);
	zassert_equal(e.commands, 2U);
	zassert_false(e.cmd_sub, "a command of another host: the handler may answer a query only");
	/* noise is counted, not handled */
	{
		const uint8_t noise[8] = {'x', 'y', 0, 0, 0, 0, 0, 0};

		say(&a, noise, sizeof(noise), T0 + 2);
		zassert_equal(e.commands, 2U);
		zassert_equal(e.d.st.bad, 1U);
	}
}

ZTEST(vrt_disp, test_an_image_that_cannot_transmit_says_so_to_every_txgo)
{
	const struct peer a = mkpeer(5, 5000);

	subscribe(&a, T0);
	pump();
	e.unsupported = true;
	/* with RF asked the RF gate would say 5: unsupported comes first; so it does for a bad rate and a retried nonce */
	txgo_f(&a, 1, TXP_GO_RF, T0);
	zassert_equal(e.last_ak.code, TXP_UNSUPPORTED);
	zassert_equal(e.last_ak.nonce, 1U);
	txgo_f(&a, 1, TXP_GO_RF, T0);
	zassert_equal(e.last_ak.code, TXP_UNSUPPORTED);
	txgo_f(&a, 2, 0x8000U, T0);
	zassert_equal(e.last_ak.code, TXP_UNSUPPORTED, "not bad flags");
	txgo_f(&a, 3, 0, T0);
	zassert_equal(e.last_ak.code, TXP_UNSUPPORTED);
	zassert_equal(e.starts, 0U, "nothing was asked of the mode owner");
	zassert_equal(e.m.state, VRT_MODE_RX, "the receive mode goes on");
	/* a start that says -ENOTSUP is the same code; a busy stream is busy, anything else no resource */
	e.unsupported = false;
	e.start_ret = -ENOTSUP;
	txgo(&a, 4, T0);
	zassert_equal(e.last_ak.code, TXP_UNSUPPORTED);
	e.start_ret = -EBUSY;
	txgo(&a, 5, T0);
	zassert_equal(e.last_ak.code, TXP_BUSY);
	e.start_ret = -ENODEV;
	txgo(&a, 6, T0);
	zassert_equal(e.last_ak.code, TXP_NO_RESOURCE);
}

ZTEST(vrt_disp, test_a_start_the_rf_gate_refuses_is_answered_rf_refused)
{
	const struct peer a = mkpeer(5, 5000);

	subscribe(&a, T0);
	pump();
	/* the gate said no at the run start (a tx init changed the carrier since the TXGO was accepted): -EACCES */
	e.start_ret = -EACCES;
	txgo(&a, 1, T0);
	zassert_equal(e.last_ak.code, TXP_RF_REFUSED);
}

ZTEST(vrt_disp, test_a_receive_that_does_not_stop_refuses_the_run_and_recovers)
{
	const struct peer a = mkpeer(5, 5000);

	subscribe(&a, T0);
	pump();
	zassert_equal(e.m.state, VRT_MODE_RX);
	/* the owner could not stop the ring or drain the MAC: groups 1 and 2 are not handed over, the host hears busy */
	e.fail_act = VRT_ACT_RX_STOP;
	e.fail_ret = -EBUSY;
	txgo(&a, 1, T0);
	zassert_equal(e.last_ak.code, TXP_BUSY);
	zassert_equal(e.m.state, VRT_MODE_RX, "not a transmit mode on memory that is not ours");
	zassert_true(e.m.stop_failed && e.m.rx_dead, "shown, but dead and not forgotten");
	zassert_equal(e.m.tx_fails, 1U);
	/* the owner's retry: the stop works now, and the subscriber is still there: a receive mode afresh */
	e.fail_act = VRT_ACT_NONE;
	e.nacts = 0;
	e.acts[0] = '\0';
	vrt_mode_event(&e.m, VRT_EV_RETRY);
	pump();
	zassert_str_equal(e.acts, "rR");
	zassert_equal(e.m.state, VRT_MODE_RX);
	zassert_false(e.m.rx_dead || e.m.stop_failed);
	/* and the next TXGO goes through */
	e.d.sess.running = false;
	txgo(&a, 2, T0 + 10);
	zassert_equal(e.last_ak.code, TXP_OK);
	zassert_equal(e.m.state, VRT_MODE_TX);
}
