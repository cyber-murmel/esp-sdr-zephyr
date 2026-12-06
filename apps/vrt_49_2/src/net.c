/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The network side of the half duplex image: UDP port 4992 for both directions, from the transmit-only predecessor of this app (tx_net.c)
 * and the receive-only one (ctl.c). Four parts:
 *
 * - The control port (CONFIG_APP_VRT_PORT, the control thread vrt_ctl, CPU 0, flash): one bind, one receive
 *   path through the stack (net_context, the source MAC from the frame), one cookie protocol, one subscriber for
 *   both directions. vrt_disp.c decides what a datagram is and what it does (VRTS/VRTT/VRTX, TXGO/TXEN/TXPG, a
 *   VITA command packet); this file is its effects: the subscriber's records, the replies, the pings, the
 *   transmit session's start and stop. The receive mode's start and stop belong to the mode owner (mode.c):
 *   a subscriber or a transmit request is reported to it, nothing here touches the ring or the DAC.
 * - Replies and statuses go out as prepared frames (dwmac_send_frames(), no net_pkt) from `slots`, which are in
 *   group 3, so both modes use them: group 1 (the receive mode's frames of VITA acknowledges and contexts,
 *   rx_send.c) is the DAC's in a transmit run.
 * - The receive hook (tx_hook, interrupt, CPU 0, IRAM): a frame for our MAC, IPv4 or IPv6, UDP to port 4994
 *   (TX_PORT), from the subscriber's address and port, with the session's stream ID in the VITA header, goes to
 *   tx_stream_put() and is ours; every other frame is the stack's. A frame for port 4994 that does not match is
 *   dropped here, not given to the stack (it would answer each with an ICMP port unreachable, at the packet
 *   rate of a sender that has not noticed the end), counted by reason. While no run takes data, the matching
 *   frames are dropped and counted too.
 * - The status thread (tx_stat, CPU 0, the lowest priority, spinning while a subscriber exists): TXST on
 *   every flip and every 250 us while a run exists, TXPO for each ping, from a prebuilt Ethernet, IP and UDP
 *   header, the record read raw from the stream's snapshot and copied into the packet.
 *
 * Who owns what: the hook's state `hk` is written by the control thread only while `hk.accept` is 0.
 * The subscriber and the run are the control thread's (under `plk` for the cookie protocol); the status
 * thread reads the template under `tlk`. The end of a run comes from the stream's control thread
 * (net_done) through atomics.
 *
 * NO AUTHENTICATION: the cookie shows that a host can receive at its address, nothing more. For a LAN; do not
 * expose the port. Datagrams are taken from unicast hosts on a connected prefix or link-local, to a unicast
 * address of the interface (CONFIG_APP_VRT_ALLOW_OFFLINK lifts the first).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/ethernet/eth_dwmac_fast.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_context.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/net_pkt.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/atomic.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/util/cycles.h>

#include "ctlproto.h"
#include "mode.h"
#include "net.h"
#include "netframe.h"
#include "vrt_app.h"
#include "vrt_cmd.h"
#include "vrt_disp.h"
#if defined(CONFIG_APP_VRT_TX)
#include "tx_filter.h"
#include "tx_proto.h"
#include "tx_sess.h"
#include "tx_shell.h"
#include "tx_stream.h"
#include "tx_tone.h"
#include "txs_flip.h"
#include "txs_limits.h"
#endif

LOG_MODULE_DECLARE(vrt, LOG_LEVEL_INF);

extern bool esp_sdr_ready;

#define SILENT_MS (CONFIG_APP_VRT_SILENT_S * 1000)
#define SLOTS     6U
#define PINGS     4U
#define CTL_Q_MSGS 8U
/* The status thread wakes every kernel tick (CONFIG_SYS_CLOCK_TICKS_PER_SEC 10000: 100 us) and sends a
 * status when a flip published one, or ST_TICKS (200 us) after the last; after the end the ENDED status
 * every ENDED_TICKS (20 ms) until the subscription goes. Ticks, not the CPU's cycle counter
 * (esp_sdr_cycles(): 32 bit, wraps in 13 s at 320 MHz). k_cycle_get_32() is the 16 MHz system timer:
 * it wraps in 268 s. */
#define US_TICKS(us) ((us) * CONFIG_SYS_CLOCK_TICKS_PER_SEC / 1000000U)
BUILD_ASSERT(CONFIG_SYS_CLOCK_TICKS_PER_SEC == 10000, "the status thread's 100 us wake needs the 10 kHz tick (prj.conf)");
#define WAKE_TICKS  US_TICKS(100U)
#define ST_TICKS    US_TICKS(200U)
#define ENDED_TICKS US_TICKS(20000U)
#define ST_PRIO     6 /* above the net threads (8), the control thread (10) and the shell (13); it sleeps */
#define CTL_PRIO    10
#define MAX_ARM_MIN   120U
/* RF: the gate asks as for a tone at the edge of the band (k 175 of 351 is the Nyquist frequency): the sender's
 * samples are not clipped, so any of them may be there */
#define RF_K 175U
/* the longest run a TXGO may ask for, as the shell's */
#define MAX_RUN_S 3600U

enum { RUN_NONE, RUN_ON, RUN_ENDED };

#if defined(CONFIG_APP_VRT_TX)
/* ---- the hook's state: small, in group 0, read in the interrupt ---- */

static struct {
	atomic_t accept; /* a run takes data; `f` is written only while this is 0 */
	struct txf_state f;
	uintptr_t last_buf;
	uint32_t offered, matched, idle, bad_src, bad_sid, bad_len, refused;
} hk;

_Static_assert(TXF_PORT == TX_PORT, "the filter's port is the stream's");

/* Receive interrupt, every good frame. Not ours: the stack's (false). A frame to our UDP port: ours, the
 * packet is handed to the stream or dropped here (tx_filter.h says which). */
static ESP_SDR_CODE(EVENT, tx_hook) bool tx_hook(const struct device *dev,
						 const struct dwmac_rx_frame *frame, void *user)
{
	uint16_t off, vlen;

	ARG_UNUSED(dev);
	ARG_UNUSED(user);
	hk.offered++;
	hk.last_buf = (uintptr_t)frame->buf;
	switch (txf_classify(&hk.f, atomic_get(&hk.accept) != 0, frame->data, frame->len, &off, &vlen)) {
	case TXF_STACK:
		return false;
	case TXF_LEN:
		hk.bad_len++;
		break;
	case TXF_IDLE:
		hk.idle++;
		break;
	case TXF_SRC:
		hk.bad_src++;
		break;
	case TXF_SID:
		hk.bad_sid++;
		break;
	case TXF_TAKE:
		/* a buffer the stream holds counts as in flight until it is released */
		tx_stream_inflight_add(1);
		if (tx_stream_put(frame->buf, (uint16_t)(frame->data - frame->buf->data) + off, vlen)) {
			hk.matched++;
			return true;
		}
		tx_stream_inflight_add(-1);
		hk.refused++;
		break;
	}
	net_buf_unref(frame->buf);
	return true;
}

uint32_t tx_hook_offered(void)
{
	return hk.offered;
}

uintptr_t tx_last_rx_buf(void)
{
	return hk.last_buf;
}
#endif /* CONFIG_APP_VRT_TX */

/* ---- the control side, in group 3 ---- */

struct ctlmsg {
	struct peer p;
	uint16_t len;
	uint8_t data[VRT_DISP_MSG_MAX];
	uint64_t ns; /* the board's clock when it came to the stack */
};

/* The MAC is done with a frame when it calls slot_done() with &busy */
struct slot {
	atomic_t busy;
	uint8_t hdr[NF_HDR_MAX + 2U] __aligned(4);
	/* the longest message that goes through: a status is 76 bytes, an acknowledge of a VITA command with every
	 * identifier and error field up to 76 too (tests/unit/vrt_49_2, test_cmd.c); a longer one is refused */
	uint8_t body[VRT_CMD_ACK_BYTES] __aligned(4);
};

#if defined(CONFIG_APP_VRT_TX)
struct ping {
	uint32_t seq;
	uint64_t t_ns, b_ns;
};
#endif

static struct {
	uint8_t mac[6]; /* ours */
	struct peer sub;
	struct slot slots[SLOTS];
#if defined(CONFIG_APP_VRT_TX)
	struct nf_tmpl tmpl; /* the status' header, for the subscriber */
	bool tmpl_ok;
	struct ping pings[PINGS];
	/* what the control thread knows about the run */
	uint32_t stream_id;
	bool rf;
	/* statistics of the status thread */
	uint32_t pong_busy;
	uint32_t st_sent, st_busy, st_fail_r, st_fail_q, st_on_flip, st_cyc_max, st_cyc_n, pong_sent;
	/* from the stream publishing the record after a flip to that status being queued, in us */
	uint32_t fl_max_us;
	uint64_t fl_sum_us;
	/* cycles of a status by part (sums, and the worst whole one): header, record, seal, queue */
	uint64_t c_hdr, c_rec, c_seal, c_q, st_cyc_sum;
	bool rf_cut;
	uint32_t seq;
#endif
	uint16_t ip_id;
} net ESP_SDR_DATA_F(STATE, net, NOINIT);

/* The dispatcher's state (the cookie protocol with its budgets, the transmit session, the counters) and the
 * control path's counters: cold, written by the control thread and the receive thread of the network on CPU 0
 * only, not by an interrupt or a DMA: PSRAM, made at the start (net_init()). */
static struct {
	struct vrt_disp disp;
	uint32_t dropped, rejected, rf_stops, no_slot;
	uint32_t drop_read, drop_budget, drop_full; /* dropped, by where */
} cold ESP_SDR_DATA_F(BULK, cold, NOINIT);

#if defined(CONFIG_APP_VRT_TX)
static atomic_t live;      /* a subscriber */
static atomic_t run_state; /* RUN_* */
static atomic_t ended_req; /* net_done() ran: the control thread tells the session */
static atomic_t ended_id;  /* the stream ID of the run it ran for (its status record has it; 0: never published) */
static atomic_t owned;     /* the run belongs to the subscriber: its end is reported (to a new one it is not) */
static atomic_t ping_head, ping_tail;
static atomic_t run_gen;   /* counts the runs started: the status thread starts its per run statistics over */
static uint32_t run_cyc;   /* k_cycle_get_32() before the run's start (written before run_gen rises) */
static atomic_t arm_until_s, arm_gen, sub_gen; /* arm_gen: the subscriber (sub_gen) the arming is for, 0: none */
static uint32_t arm_left_s(void);
static struct k_spinlock tlk, rlk;
static bool starting, done_early; /* under rlk: op_start() is between the transmit start and the end of run_state */
static struct k_sem st_wake ESP_SDR_DATA_F(STATE, st_wake, NOINIT);
static struct k_thread st_thread ESP_SDR_DATA_F(STATE, st_thread, NOINIT);
static K_THREAD_STACK_DEFINE(st_stack, 1280);
#endif

static struct k_mutex plk ESP_SDR_DATA_F(STATE, plk, NOINIT);
static struct k_msgq ctl_q ESP_SDR_DATA_F(STATE, ctl_q, NOINIT);
/* the queue's buffer: plain data of the control path, PSRAM */
static char ctl_q_buf[CTL_Q_MSGS * sizeof(struct ctlmsg)] __aligned(4) ESP_SDR_DATA_F(BULK, ctl_q_buf, NOINIT);
static struct k_thread ctl_thread ESP_SDR_DATA_F(STATE, ctl_thread, NOINIT);

/* In group 3, not zeroed at boot: `tx net` before net_init() (main waits for the network config first) reads
 * their stack_info */
static int net_threads_zero(void)
{
	memset(&ctl_thread, 0, sizeof(ctl_thread));
#if defined(CONFIG_APP_VRT_TX)
	memset(&st_thread, 0, sizeof(st_thread));
#endif
	return 0;
}
SYS_INIT(net_threads_zero, POST_KERNEL, 0);
/* the control thread: cold, its stack in PSRAM (place.h) */
ESP_SDR_STACK_DEFINE(ctl_stack, 4096);

static const struct device *eth_dev;
static struct net_if *iface;

static uint64_t now_ns(void)
{
	return k_cyc_to_ns_floor64(k_cycle_get_64());
}

/* ---- sending: a slot holds the header and the body until the MAC is done with them ---- */

static ESP_SDR_CODE(EVENT, slot_done) void slot_done(void *arg)
{
	atomic_clear((atomic_t *)arg);
}

static struct slot *slot_get(void)
{
	for (unsigned int k = 0; k < SLOTS; k++) {
		if (atomic_cas(&net.slots[k].busy, 0, 1)) {
			return &net.slots[k];
		}
	}
	return NULL;
}

/* The slot's header holds the template's bytes and its body `len` bytes: seal and queue. */
static int slot_send(struct slot *slot, struct nf_tmpl *tmpl, size_t len)
{
	struct dwmac_tx_frame frame;

	nf_seal(tmpl, slot->hdr, 0, slot->body, len);
	frame = (struct dwmac_tx_frame){.b1 = slot->hdr, .l1 = tmpl->len, .b2 = slot->body, .l2 = (uint16_t)len,
				    .done = slot_done, .arg = &slot->busy};
	if (dwmac_send_frames(eth_dev, &frame, 1) != 1) {
		atomic_clear(&slot->busy);
		return -EAGAIN;
	}
	return 0;
}

/* A datagram to a host that sent one (the peer's MAC is from its frame): control replies. */
int net_reply(const struct peer *destination, const void *payload, size_t len)
{
	struct nf_tmpl tmpl;
	struct slot *slot;

	if (len > sizeof(slot->body)) {
		return -EMSGSIZE;
	}
	slot = slot_get();
	if (slot == NULL) {
		cold.no_slot++;
		return -EBUSY;
	}
	nf_tmpl_init(&tmpl, destination->v6, destination->mac, net.mac, destination->local, destination->addr, CONFIG_APP_VRT_PORT, destination->port);
	memcpy(slot->hdr, tmpl.b, tmpl.len);
	memcpy(slot->body, payload, len);
	return slot_send(slot, &tmpl, len);
}

/* ---- statuses and pongs, and their thread ---- */

#if defined(CONFIG_APP_VRT_TX)
/* A status or a pong: the subscriber's template, copied. */
static struct slot *slot_for_sub(struct nf_tmpl *tmpl)
{
	struct slot *slot = slot_get();
	k_spinlock_key_t key;
	bool accepted;

	if (slot == NULL) {
		return NULL;
	}
	key = k_spin_lock(&tlk);
	accepted = net.tmpl_ok;
	if (accepted) {
		*tmpl = net.tmpl;
	}
	k_spin_unlock(&tlk, key);
	if (!accepted) {
		atomic_clear(&slot->busy);
		return NULL;
	}
	tmpl->id = net.ip_id;
	memcpy(slot->hdr, tmpl->b, tmpl->len);
	return slot;
}

/* Seal the frame in the slot and queue it: *cycles_seal the cycles of the seal, *queue_cycles those of the queueing. */
static int slot_send_timed(struct slot *slot, struct nf_tmpl *tmpl, size_t len, uint32_t *cycles_seal, uint32_t *queue_cycles)
{
	struct dwmac_tx_frame frame;
	const uint32_t start_cycles = esp_sdr_cycles();
	uint32_t end_cycles;

	nf_seal(tmpl, slot->hdr, 0, slot->body, len);
	end_cycles = esp_sdr_cycles();
	frame = (struct dwmac_tx_frame){.b1 = slot->hdr, .l1 = tmpl->len, .b2 = slot->body, .l2 = (uint16_t)len,
				    .done = slot_done, .arg = &slot->busy};
	if (dwmac_send_frames(eth_dev, &frame, 1) != 1) {
		atomic_clear(&slot->busy);
		*cycles_seal = end_cycles - start_cycles;
		*queue_cycles = esp_sdr_cycles() - end_cycles;
		return -EAGAIN;
	}
	*cycles_seal = end_cycles - start_cycles;
	*queue_cycles = esp_sdr_cycles() - end_cycles;
	return 0;
}

/* One status; its parts in cycles are added to the statistics (header, record, seal, queue). */
static bool send_status(void)
{
	struct nf_tmpl tmpl;
	uint32_t flags = 0U, c_hdr, c_rec, c_seal, c_q;
	const uint32_t start_cycles = esp_sdr_cycles();
	struct slot *slot = slot_for_sub(&tmpl);
	uint32_t end_cycles = esp_sdr_cycles();

	if (slot == NULL) {
		net.st_busy++;
		return false;
	}
	c_hdr = end_cycles - start_cycles;
	memcpy(slot->body, "TXST", 4);
	txp_put32(slot->body + 4, net.seq++);
	if (!tx_stream_status_raw(slot->body + 8)) {
		atomic_clear(&slot->busy);
		net.st_fail_r++;
		return false;
	}
	c_rec = esp_sdr_cycles() - end_cycles;
	{
		const int state = (int)atomic_get(&run_state);

		/* RF is on from the chain's start, before the engine plays (an RF run in its prestart) */
		if (state == RUN_ON && net.rf) {
			flags |= TXP_ST_RF;
		}
		if (tx_stream_ready()) {
			flags |= TXP_ST_RUNNING;
		}
		if (state == RUN_ENDED) {
			flags = TXP_ST_ENDED;
		}
	}
	txp_put32(slot->body + 72, flags);
	if (slot_send_timed(slot, &tmpl, TXP_ST_BYTES, &c_seal, &c_q) != 0) {
		net.st_fail_q++;
		return false;
	}
	net.ip_id = tmpl.id;
	net.st_sent++;
	net.c_hdr += c_hdr;
	net.c_rec += c_rec;
	net.c_seal += c_seal;
	net.c_q += c_q;
	{
		const uint32_t total_cycles = c_hdr + c_rec + c_seal + c_q;

		net.st_cyc_sum += total_cycles;
		net.st_cyc_n++;
		net.st_cyc_max = MAX(net.st_cyc_max, total_cycles);
	}
	return true;
}

static void send_pong(const struct ping *ping)
{
	struct nf_tmpl tmpl;
	struct slot *slot = slot_for_sub(&tmpl);
	struct txp_ping message = {.seq = ping->seq, .t_ns = ping->t_ns, .b_ns = ping->b_ns};

	if (slot == NULL) {
		net.pong_busy++;
		return;
	}
	(void)txp_po_put(slot->body, sizeof(slot->body), &message);
	if (slot_send(slot, &tmpl, TXP_PO_BYTES) == 0) {
		net.ip_id = tmpl.id;
		net.pong_sent++;
	}
}

/* ---- the status thread ---- */

/* A stamp from before this run's start is a stale one: not counted. The cycle counter (16 MHz) wraps
 * in 268 s: the stamp must lie between the start and now (modulo 2^32); a run more than 67 s old has
 * no stale stamp left, the flip counter was started over with it. */
static ALWAYS_INLINE void note_flip_latency(uint32_t start_cyc)
{
	const uint32_t flip_cycles = tx_stream_flip_ts(), nowc = k_cycle_get_32();

	if ((uint32_t)(flip_cycles - start_cyc) <= (uint32_t)(nowc - start_cyc) ||
	    (uint32_t)(nowc - start_cyc) > 0x40000000U) {
		const uint32_t microseconds = k_cyc_to_us_floor32(nowc - flip_cycles);

		net.st_on_flip++;
		net.fl_sum_us += microseconds;
		net.fl_max_us = MAX(net.fl_max_us, microseconds);
	}
}

/* While a run is on: a status per flip, else one per ST_TICKS. */
static ALWAYS_INLINE void status_poll(int64_t now, int64_t *last, uint32_t *flips)
{
	const uint32_t flip_count = tx_stream_flips();

	mode_tx_poll();
	const bool flip = flip_count != *flips;

	if (!flip && now - *last < ST_TICKS) {
		return;
	}
	*flips = flip_count;
	*last = now;
	if (send_status() && flip) {
		note_flip_latency(run_cyc);
	}
}

/* Above the shell and the network threads, asleep between its wakes (a spinning thread of that priority would
 * starve them; at the lowest it was preempted for up to a millisecond). It wakes on an absolute tick, every
 * WAKE_TICKS (100 us), and polls the stream's flip counter then: a k_sem_give() from the flip thread on CPU 1
 * would take the scheduler's global lock and send an interrupt, and the flips are not to wait for either. A ping
 * wakes it at once. After the end it wakes every ENDED_TICKS. */
static void st_entry(void *p1, void *p2, void *p3)
{
	int64_t last = 0, ended_last = 0, next = k_uptime_ticks() + WAKE_TICKS;
	uint32_t flips = 0U;
	atomic_val_t gen = 0;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		int64_t now;
		int state = (int)atomic_get(&run_state);

		if (atomic_get(&live) == 0) {
			(void)k_sem_take(&st_wake, K_MSEC(100));
			next = k_uptime_ticks() + WAKE_TICKS;
			continue;
		}
		if (state == RUN_ON) {
			(void)k_sem_take(&st_wake, K_TIMEOUT_ABS_TICKS(next));
		} else {
			(void)k_sem_take(&st_wake, state == RUN_ENDED ? K_TICKS(ENDED_TICKS) : K_MSEC(50));
		}
		now = k_uptime_ticks();
		if (now >= next) {
			next += WAKE_TICKS;
			if (next <= now) {
				next = now + WAKE_TICKS;
			}
		}
		/* the pings first: the host's round trip is the least of them */
		while (atomic_get(&ping_tail) != atomic_get(&ping_head)) {
			const atomic_val_t tail = atomic_get(&ping_tail);

			send_pong(&net.pings[tail % PINGS]);
			atomic_set(&ping_tail, tail + 1);
		}
		state = (int)atomic_get(&run_state);
		if (state == RUN_ON && atomic_get(&run_gen) != gen) {
			/* a new run: its flip counter starts at 0 and the flip-to-status figures are its own, not the
			 * last run's (a stamp from before this run's start gave 19.8 s at most) */
			gen = atomic_get(&run_gen);
			flips = tx_stream_flips();
			net.st_on_flip = 0U;
			net.fl_sum_us = 0U;
			net.fl_max_us = 0U;
		}
		if (state == RUN_ON) {
			status_poll(now, &last, &flips);
		} else if (state == RUN_ENDED && now - ended_last >= ENDED_TICKS) {
			ended_last = now;
			(void)send_status();
		}
	}
}
#endif /* CONFIG_APP_VRT_TX */

/* ---- the control thread ---- */

static bool addr_local_ok(const struct peer *peer)
{
	struct net_if *i = NULL;

	if (peer->v6) {
		return net_if_ipv6_addr_lookup((struct net_in6_addr *)peer->local, &i) != NULL && i == iface;
	}
	return net_if_ipv4_addr_lookup((struct net_in_addr *)peer->local, &i) != NULL && i == iface;
}

static bool peer_valid(const struct peer *peer)
{
	bool all_zero_mac = true;

	for (int k = 0; k < 6; k++) {
		all_zero_mac &= peer->mac[k] == 0U;
	}
	if ((peer->mac[0] & 1U) != 0U || all_zero_mac || peer->port == 0U) {
		return false;
	}
	if (peer->v6) {
		struct net_in6_addr *address = (struct net_in6_addr *)peer->addr;

		if (net_ipv6_is_addr_mcast(address) || net_ipv6_is_addr_unspecified(address)) {
			return false;
		}
		if (!IS_ENABLED(CONFIG_APP_VRT_ALLOW_OFFLINK) && !net_ipv6_is_ll_addr(address) &&
		    net_if_ipv6_prefix_lookup(iface, address, 64) == NULL) {
			return false;
		}
	} else {
		struct net_in_addr *address = (struct net_in_addr *)peer->addr;

		if (net_ipv4_is_addr_mcast(address) || net_ipv4_is_addr_bcast(iface, address) ||
		    net_ipv4_is_addr_unspecified(address)) {
			return false;
		}
		if (!IS_ENABLED(CONFIG_APP_VRT_ALLOW_OFFLINK) && !net_ipv4_is_ll_addr(address) &&
		    !net_if_ipv4_addr_mask_cmp(iface, address)) {
			return false;
		}
	}
	return addr_local_ok(peer);
}

/* Called by the RX thread: copy out what is needed, give the packet back. */
static void recv_cb(struct net_context *ctx, struct net_pkt *pkt, union net_ip_header *ip_header,
		    union net_proto_header *proto_hdr, int status, void *user)
{
	struct ctlmsg message;
	struct net_linkaddr *link_address;
	size_t len;
	bool accepted;
	const int64_t now = k_uptime_get();

	ARG_UNUSED(ctx);
	ARG_UNUSED(user);
	if (pkt == NULL) {
		return;
	}
	message.ns = now_ns();
	if (status != 0) {
		goto out;
	}
	memset(&message.p, 0, sizeof(message.p));
	message.p.v6 = net_pkt_family(pkt) == NET_AF_INET6;
	if (message.p.v6) {
		memcpy(message.p.addr, ip_header->ipv6->src, 16);
		memcpy(message.p.local, ip_header->ipv6->dst, 16);
	} else {
		memcpy(message.p.addr, ip_header->ipv4->src, 4);
		memcpy(message.p.local, ip_header->ipv4->dst, 4);
	}
	message.p.port = net_ntohs(proto_hdr->udp->src_port);
	link_address = net_pkt_lladdr_src(pkt);
	if (link_address->len != 6U) {
		goto out;
	}
	memcpy(message.p.mac, link_address->addr, 6);
	if (!peer_valid(&message.p)) {
		cold.rejected++;
		goto out;
	}
	len = net_pkt_remaining_data(pkt);
	if (len < 4U || len > VRT_DISP_MSG_MAX || net_pkt_read(pkt, message.data, len) != 0) {
		cold.dropped++;
		cold.drop_read++;
		goto out;
	}
	/* what is not worth queueing is dropped here: a source over its budget, a runt */
	k_mutex_lock(&plk, K_FOREVER);
	accepted = vrt_disp_admit(&cold.disp, &message.p, message.data, len, now);
	k_mutex_unlock(&plk);
	if (!accepted) {
		cold.dropped++;
		cold.drop_budget++;
		goto out;
	}
	message.len = (uint16_t)len;
	if (k_msgq_put(&ctl_q, &message, K_NO_WAIT) != 0) {
		cold.dropped++;
		cold.drop_full++;
	}
out:
	net_pkt_unref(pkt);
}

static int open_ctx(net_sa_family_t family)
{
	struct net_context *ctx;
	int ret = net_context_get(family, NET_SOCK_DGRAM, NET_IPPROTO_UDP, &ctx);

	if (ret != 0) {
		return ret;
	}
	if (family == NET_AF_INET6) {
		struct net_sockaddr_in6 address = {.sin6_family = NET_AF_INET6, .sin6_port = net_htons(CONFIG_APP_VRT_PORT)};

		ret = net_context_bind(ctx, (struct net_sockaddr *)&address, sizeof(address));
	} else {
		struct net_sockaddr_in address = {.sin_family = NET_AF_INET, .sin_port = net_htons(CONFIG_APP_VRT_PORT)};

		ret = net_context_bind(ctx, (struct net_sockaddr *)&address, sizeof(address));
	}
	if (ret == 0) {
		ret = net_context_recv(ctx, recv_cb, K_NO_WAIT, NULL);
	}
	return ret;
}

static void log_peer(const char *what, const struct peer *peer)
{
	char text[NET_INET6_ADDRSTRLEN];

	(void)net_addr_ntop(peer->v6 ? NET_AF_INET6 : NET_AF_INET, peer->addr, text, sizeof(text));
	LOG_INF("%s %s port %u", what, text, peer->port);
}

bool net_query_ok(const struct peer *peer)
{
	bool accepted;

	k_mutex_lock(&plk, K_FOREVER);
	accepted = ctl_proto_query_ok(&cold.disp.proto, peer, k_uptime_get());
	k_mutex_unlock(&plk);
	return accepted;
}

bool net_dry_ok(const struct peer *peer)
{
	bool accepted;

	k_mutex_lock(&plk, K_FOREVER);
	accepted = ctl_proto_dry_ok(&cold.disp.proto, peer, k_uptime_get());
	k_mutex_unlock(&plk);
	return accepted;
}

#if defined(CONFIG_APP_VRT_TX)
/* ---- the run ---- */

/* The run takes no more data; a running stream drains (or, before its engine started, ends). */
static void run_end_request(void)
{
	atomic_set(&hk.accept, 0);
	if (atomic_get(&run_state) == RUN_ON) {
		(void)tx_stream_stop(false);
	}
}

/* The stream's control thread, at the end of a run. A run that ends before op_start() has finished
 * (starting) is told to it. */
static void net_done(const struct tx_stats *stats)
{
	k_spinlock_key_t key;

	atomic_set(&hk.accept, 0);
	tx_shell_done(stats);
	key = k_spin_lock(&rlk);
	atomic_set(&ended_id, (atomic_val_t)stats->status.session);
	if (starting) {
		done_early = true;
	} else {
		atomic_set(&run_state, atomic_get(&owned) != 0 ? RUN_ENDED : RUN_NONE);
		atomic_set(&ended_req, 1);
	}
	k_spin_unlock(&rlk, key);
}

static bool op_rf_ok(void *ctx, uint8_t rate)
{
	ARG_UNUSED(ctx);
	/* the carrier of tx init: the run retunes to it, the LO may be at the receive frequency now. The mode owner asks
	 * again when the run starts (a `tx init` in between) */
	return tx_net_armed_s() != 0U && tx_shell_inited() && esp_sdr_ready && tx_shell_rf_ok(RF_K, rate);
}

/* Nothing of the session changes until the stream has started: a refused start leaves the last run as it was. */
static int op_start(void *ctx, const struct txp_go *go_message, uint32_t id, bool rf_enabled)
{
	const bool verify = (go_message->flags & TXP_GO_VERIFY) != 0U;
	struct tx_cfg config = {.src = TX_SRC_NET, .stream_id = id, .msps = go_message->rate_msps, .rf_k = RF_K,
			   .seconds = MIN(go_message->seconds != 0U ? go_message->seconds : MAX_RUN_S, MAX_RUN_S), .rf = rf_enabled,
			   .verify = verify, .fmt = go_message->fmt == TXP_FMT_IQ8 ? TXS_FMT_IQ8 : TXS_FMT_WORD32};
	const struct peer *peer = &net.sub;
	k_spinlock_key_t key;
	int ret;

	ARG_UNUSED(ctx);
	if (IS_ENABLED(CONFIG_APP_VRT_TX_INJECT)) {
		/* the injector build has two receive buffers less: the hold of tx_hold.h does not fit */
		return -ENOTSUP;
	}
	tx_shell_cfg(&config);
	if (verify) {
		/* the bank is read back against the board's own tone: vrt_tx --source board sends it; the tables are
		 * set and the run started under the tone lock, so a `tx tone` cannot set others in between */
		tx_tone_lock();
		if (tx_stream_active()) {
			tx_tone_unlock();
			return -EBUSY;
		}
		tx_tone_set(TXTG_K, TXTG_AMP);
	}
	key = k_spin_lock(&rlk);
	starting = true;
	done_early = false;
	k_spin_unlock(&rlk, key);
	run_cyc = k_cycle_get_32();
	ret = mode_tx_start(&config, net_done);
	if (verify) {
		tx_tone_unlock();
	}
	key = k_spin_lock(&rlk);
	starting = false;
	if (ret != 0) {
		/* the end of the last run (still tearing down: -EBUSY) came while this start looked: it is that run's */
		if (done_early) {
			atomic_set(&run_state, atomic_get(&owned) != 0 ? RUN_ENDED : RUN_NONE);
			atomic_set(&ended_req, 1);
			done_early = false;
		}
		k_spin_unlock(&rlk, key);
		return ret;
	}
	/* what the hook compares with (it takes nothing yet) */
	memset(hk.f.src, 0, sizeof(hk.f.src));
	memset(hk.f.dst, 0, sizeof(hk.f.dst));
	hk.f.v6 = peer->v6;
	memcpy(hk.f.src, peer->addr, peer->v6 ? 16 : 4);
	memcpy(hk.f.dst, peer->local, peer->v6 ? 16 : 4);
	hk.f.sport = peer->port;
	txp_put32(hk.f.sid, id);
	net.stream_id = id;
	net.rf = rf_enabled;
	net.rf_cut = false;
	atomic_inc(&run_gen);
	atomic_set(&owned, 1);
	if (done_early) {
		atomic_set(&run_state, RUN_ENDED);
		atomic_set(&ended_req, 1);
	} else {
		atomic_set(&run_state, RUN_ON);
		atomic_set(&hk.accept, 1);
	}
	k_spin_unlock(&rlk, key);
	return 0;
}

static void op_stop(void *ctx)
{
	ARG_UNUSED(ctx);
	run_end_request();
}
#endif /* CONFIG_APP_VRT_TX */


#if defined(CONFIG_APP_VRT_TX)
static uint32_t op_rand(void *ctx)
{
	ARG_UNUSED(ctx);
	return sys_rand32_get();
}

static bool op_supported(void *ctx)
{
	ARG_UNUSED(ctx);
	/* the injector build has two receive buffers fewer than the hold of tx_hold.h: no run from the network */
	return !IS_ENABLED(CONFIG_APP_VRT_TX_INJECT);
}

static const struct tx_sess_ops sess_ops = {.supported = op_supported, .rf_ok = op_rf_ok, .start = op_start,
					    .stop = op_stop, .rand32 = op_rand};
#else
/* One core only, or built without the transmit mode: every TXGO is answered with TXP_UNSUPPORTED */
static bool op_rf_ok(void *ctx, uint8_t rate)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(rate);
	return false;
}

static int op_start(void *ctx, const struct txp_go *request, uint32_t id, bool rf_on)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(request);
	ARG_UNUSED(id);
	ARG_UNUSED(rf_on);
	return -ENOTSUP;
}

static void op_stop(void *ctx)
{
	ARG_UNUSED(ctx);
}

static uint32_t op_rand(void *ctx)
{
	ARG_UNUSED(ctx);
	return sys_rand32_get();
}

static bool op_supported(void *ctx)
{
	ARG_UNUSED(ctx);
	return false;
}

static const struct tx_sess_ops sess_ops = {.supported = op_supported, .rf_ok = op_rf_ok, .start = op_start,
					    .stop = op_stop, .rand32 = op_rand};
#endif

/* ---- the subscriber ---- */

#if defined(CONFIG_APP_VRT_TX)
/* The subscriber is gone or replaced (control thread, `plk` held): nothing of its run goes on. */
static void sub_off(void)
{
	k_spinlock_key_t key;

	run_end_request();
	/* the arming was for this subscriber */
	tx_net_disarm();
	atomic_set(&owned, 0);
	if (atomic_get(&run_state) == RUN_ENDED) {
		atomic_set(&run_state, RUN_NONE);
	}
	key = k_spin_lock(&tlk);
	net.tmpl_ok = false;
	k_spin_unlock(&tlk, key);
	atomic_set(&live, 0);
	tx_sess_reset(&cold.disp.sess);
}

static void sub_on(const struct peer *peer)
{
	k_spinlock_key_t key;
	struct nf_tmpl tmpl;

	const atomic_val_t gen = atomic_inc(&sub_gen) + 1;

	ARG_UNUSED(gen);
	/* an arming is for the subscriber that was there when it was typed: a new one needs `tx arm` again */
	tx_net_disarm();
	nf_tmpl_init(&tmpl, peer->v6, peer->mac, net.mac, peer->local, peer->addr, CONFIG_APP_VRT_PORT, peer->port);
	key = k_spin_lock(&tlk);
	net.tmpl = tmpl;
	net.tmpl_ok = true;
	k_spin_unlock(&tlk, key);
	atomic_set(&live, 1);
	k_sem_give(&st_wake);
}
#endif

/* The receive mode's records of the subscriber (rx_send.c). The ring itself is the mode owner's. */
static void rx_sub(const struct ctl_out *out, const struct peer *peer, bool fresh)
{
	struct peer subscriber = *peer;

	subscriber.nocsum = IS_ENABLED(CONFIG_APP_VRT_V6_ZERO_CSUM) && peer->v6 && out->nocsum;
	if (rxs_subscribe(&subscriber) && fresh) {
		/* the packets fill the MTU of this kind of address: a different size restarts the ring */
		if (cells.pl != 0U && (rxs_payload_bytes() != cells.pl ||
				       cells.sum_on != rx_cells_sum_wanted())) {
			radio_replan();
		}
	}
}

/* The protocol decided (under `plk`): apply it. */
static void d_sub_event(void *ctx, const struct ctl_out *out, const struct peer *peer, const char *why)
{
	ARG_UNUSED(ctx);
	switch (out->evt) {
	case CTL_EVT_SUBSCRIBED:
	case CTL_EVT_TAKEOVER:
#if defined(CONFIG_APP_VRT_TX)
		if (atomic_get(&live) != 0) {
			/* whatever the old subscriber runs ends: a transmit run drains */
			sub_off();
		}
		net.sub = *peer;
		sub_on(peer);
#endif
		rx_sub(out, peer, true);
		mode_sub(true);
		log_peer(out->evt == CTL_EVT_TAKEOVER ? "subscriber replaced by" : "subscriber", peer);
		break;
	case CTL_EVT_RENEWED:
		/* the cookie covers the MAC and the addresses, so only the flag can differ */
		rx_sub(out, peer, false);
		break;
	case CTL_EVT_STOPPED:
		if (why != NULL) {
			if (why[0] == 's') {
				LOG_INF("no renewal for %d s: stream stopped", CONFIG_APP_VRT_SILENT_S);
			} else {
				LOG_WRN("the address of the stream is gone: stopped");
			}
		} else {
			log_peer("stop from", peer);
		}
#if defined(CONFIG_APP_VRT_TX)
		sub_off();
#endif
		rxs_unsubscribe();
		mode_sub(false);
		break;
	default:
		break;
	}
}

static int d_send(void *ctx, const struct peer *destination, const void *payload, size_t len)
{
	ARG_UNUSED(ctx);
	return net_reply(destination, payload, len);
}

static void d_lock(void *ctx)
{
	ARG_UNUSED(ctx);
	k_mutex_lock(&plk, K_FOREVER);
}

static void d_unlock(void *ctx)
{
	ARG_UNUSED(ctx);
	k_mutex_unlock(&plk);
}

#if defined(CONFIG_APP_VRT_TX)
/* The stream's report of the end of its run, into the session (control thread). */
static void sync_ended(void)
{
	if (atomic_cas(&ended_req, 1, 0)) {
		const uint32_t id = (uint32_t)atomic_get(&ended_id);

		/* the end of an earlier run is not the end of this one */
		if (id == 0U || id == net.stream_id) {
			tx_sess_ended(&cold.disp.sess);
		}
	}
}

static void d_sync(void *ctx)
{
	ARG_UNUSED(ctx);
	sync_ended();
}

static int d_ping(void *ctx, const struct txp_ping *ping, uint64_t b_ns)
{
	const atomic_val_t head = atomic_get(&ping_head);

	ARG_UNUSED(ctx);
	if (head - atomic_get(&ping_tail) >= (atomic_val_t)PINGS) {
		return -ENOBUFS;
	}
	net.pings[head % PINGS] = (struct ping){.seq = ping->seq, .t_ns = ping->t_ns, .b_ns = b_ns};
	atomic_set(&ping_head, head + 1);
	k_sem_give(&st_wake);
	return 0;
}

static void d_go_done(void *ctx, const struct txp_go *go_message, const struct txp_ak *ack)
{
	ARG_UNUSED(ctx);
	if (ack->code == TXP_OK) {
		LOG_INF("run: %u MS/s %s%s, stream ID 0x%08x", go_message->rate_msps, go_message->fmt == TXP_FMT_IQ8 ? "iq8" : "w32",
			ack->flags != 0U ? ", RF" : "", ack->stream_id);
	} else {
		LOG_INF("run refused: code %u", ack->code);
	}
}
#else
static void d_sync(void *ctx)
{
	ARG_UNUSED(ctx);
}

static int d_ping(void *ctx, const struct txp_ping *ping, uint64_t b_ns)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(ping);
	ARG_UNUSED(b_ns);
	return -ENOTSUP;
}

static void d_go_done(void *ctx, const struct txp_go *request, const struct txp_ak *answer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(request);
	LOG_INF("run refused: code %u (this image does not transmit)", answer->code);
}
#endif

static void d_command(void *ctx, const struct peer *peer, const uint8_t *data, size_t len, bool is_sub)
{
	ARG_UNUSED(ctx);
	rx_cmd(peer, data, len, is_sub);
}

static const struct vrt_disp_ops dops = {.lock = d_lock, .unlock = d_unlock, .sub_event = d_sub_event,
					 .send = d_send, .sync = d_sync, .ping = d_ping, .command = d_command,
					 .tx = &sess_ops, .go_done = d_go_done};

/* Every pass of the control thread: the 5 s silence, a lost address, the end of a run, the arming. */
static void periodic(void)
{
	vrt_disp_tick(&cold.disp, &dops, NULL, k_uptime_get(),
		      !cold.disp.proto.live || addr_local_ok(&cold.disp.proto.sub));
#if defined(CONFIG_APP_VRT_TX)
	/* an RF run does not outlive the arming */
	if (atomic_get(&run_state) == RUN_ON && net.rf && !net.rf_cut && tx_net_armed_s() == 0U) {
		LOG_WRN("disarmed or the arming ran out: the RF run drains");
		net.rf_cut = true;
		cold.rf_stops++;
		run_end_request();
	}
#endif
}

static void ctl_entry(void *p1, void *p2, void *p3)
{
	struct ctlmsg message;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		k_timeout_t wait = K_MSEC(100);

		/* Silence is credited at receipt (ctl_proto_heard()), so the drain only keeps the tick's view fresh.
		 * It is bounded (the first message and what is queued behind it, at most CTL_Q_MSGS), so that
		 * periodic() runs at least once per CTL_Q_MSGS messages however steady the inflow. */
		if (k_msgq_get(&ctl_q, &message, wait) == 0) {
			uint32_t left = MIN(k_msgq_num_used_get(&ctl_q), CTL_Q_MSGS - 1U);

			do {
				vrt_disp_msg(&cold.disp, &dops, NULL, &message.p, message.data, message.len, message.ns, k_uptime_get());
			} while (left-- > 0U && k_msgq_get(&ctl_q, &message, K_NO_WAIT) == 0);
		}
		periodic();
	}
}

#if defined(CONFIG_APP_VRT_TX)
/* ---- arming, init, report ---- */

/* The arming belongs to one subscriber: `tx arm` with a subscriber is for that one, without it for the next
 * one that subscribes; a takeover, a new subscriber or the end of the subscription disarms. */
/* Under plk, so that a takeover cannot come between the look at the subscriber and the arming. */
int tx_net_arm(const struct shell *sh, uint32_t minutes)
{
	struct peer peer;
	char addr[NET_INET6_ADDRSTRLEN] = "-";

	k_mutex_lock(&plk, K_FOREVER);
	if (atomic_get(&live) == 0) {
		k_mutex_unlock(&plk);
		shell_error(sh, "tx arm: no subscriber (start vrt_tx --rf first: it waits for the arming)");
		return -ENOENT;
	}
	peer = net.sub;
	atomic_set(&arm_gen, atomic_get(&sub_gen));
	atomic_set(&arm_until_s, (atomic_val_t)((uint32_t)(k_uptime_get() / 1000) +
						MIN(minutes, MAX_ARM_MIN) * 60U));
	k_mutex_unlock(&plk);
	(void)net_addr_ntop(peer.v6 ? NET_AF_INET6 : NET_AF_INET, peer.addr, addr, sizeof(addr));
	shell_print(sh, "tx arm: armed for %u minutes for the subscriber %s port %u, MAC %02x:%02x:%02x:%02x:%02x:%02x"
		    " (a takeover, a new subscriber or the end of the subscription disarms)", MIN(minutes, MAX_ARM_MIN),
		    addr, peer.port, peer.mac[0], peer.mac[1], peer.mac[2], peer.mac[3], peer.mac[4], peer.mac[5]);
	return 0;
}

void tx_net_disarm(void)
{
	atomic_set(&arm_until_s, 0);
	atomic_set(&arm_gen, 0);
}

static uint32_t arm_left_s(void)
{
	const uint32_t until = (uint32_t)atomic_get(&arm_until_s), now = (uint32_t)(k_uptime_get() / 1000);

	return until > now ? until - now : 0U;
}

/* seconds left of an arming that is for the current subscriber */
uint32_t tx_net_armed_s(void)
{
	return atomic_get(&live) != 0 && atomic_get(&arm_gen) == atomic_get(&sub_gen) ? arm_left_s() : 0U;
}
#endif /* CONFIG_APP_VRT_TX */

int net_init(const struct device *eth, struct net_if *netif)
{
	uint8_t key[16];
	k_tid_t thread;
	int ret;

	eth_dev = eth;
	iface = netif;
	memset(&net, 0, sizeof(net));
	memcpy(net.mac, net_if_get_link_addr(netif)->addr, 6);
	k_mutex_init(&plk);
	k_msgq_init(&ctl_q, ctl_q_buf, sizeof(struct ctlmsg), CTL_Q_MSGS);
	sys_rand_get(key, sizeof(key));
	memset(&cold, 0, sizeof(cold));
#if defined(CONFIG_APP_VRT_TX)
	vrt_disp_init(&cold.disp, key, (uint32_t)net_if_get_by_iface(netif), SILENT_MS, TX_BUFFERS, TXS_GROUP_WORDS);
	memcpy(hk.f.mac, net.mac, 6);
	atomic_set(&live, 0);
	atomic_set(&run_state, RUN_NONE);
	atomic_set(&owned, 0);
	k_sem_init(&st_wake, 0, 1);
#else
	vrt_disp_init(&cold.disp, key, (uint32_t)net_if_get_by_iface(netif), SILENT_MS, 0U, 0U);
#endif
	/* IPv6 first: the host tools try it first, and the stack's connection slots are few (CONFIG_NET_MAX_CONN) */
	ret = open_ctx(NET_AF_INET6);
	if (ret != 0) {
		LOG_ERR("IPv6 control port: %d", ret);
	}
	ret = open_ctx(NET_AF_INET);
	if (ret != 0) {
		LOG_ERR("IPv4 control port: %d", ret);
	}
	thread = k_thread_create(&ctl_thread, ctl_stack, K_THREAD_STACK_SIZEOF(ctl_stack), ctl_entry, NULL, NULL,
			    NULL, CTL_PRIO, 0, K_FOREVER);
	k_thread_name_set(thread, "vrt_ctl");
	VRT_PIN(thread, 0);
	k_thread_start(thread);
#if defined(CONFIG_APP_VRT_TX)
	thread = k_thread_create(&st_thread, st_stack, K_THREAD_STACK_SIZEOF(st_stack), st_entry, NULL, NULL, NULL,
			    ST_PRIO, 0, K_FOREVER);
	k_thread_name_set(thread, "tx_stat");
	VRT_PIN(thread, 0);
	k_thread_start(thread);
	ret = dwmac_rx_hook_set(eth, tx_hook, NULL, NULL);
	if (ret != 0) {
		LOG_ERR("receive hook: %d", ret);
	}
	LOG_INF("VITA 49.2 commands and transmit control on UDP %d, stream ID 0x%08x, transmit samples on UDP %u",
		CONFIG_APP_VRT_PORT, CONFIG_APP_VRT_STREAM_ID, TX_PORT);
#else
	ret = 0;
	LOG_INF("VITA 49.2 commands on UDP %d, stream ID 0x%08x (receive only)", CONFIG_APP_VRT_PORT,
		CONFIG_APP_VRT_STREAM_ID);
#endif
	return ret;
}

void net_print(const struct shell *sh)
{
	const struct vrt_disp_stats *stats = &cold.disp.st;
	size_t control_unused_bytes = 0U;

	shell_print(sh, "net: control: %u messages (dropped %u: %u unreadable, %u over the budget, %u queue full; rejected %u, "
		    "runts %u, not understood %u), VRT replies %u, VITA commands %u, no slot %u", stats->msgs, cold.dropped,
		    cold.drop_read, cold.drop_budget, cold.drop_full, cold.rejected, stats->runts, stats->bad, stats->vrt_reply,
		    stats->commands, cold.no_slot);
	shell_print(sh, "net: TXGO %u (%u ok, %u refused, %u not the subscriber), TXEN %u, pings %u (no room %u), RF runs cut %u",
		    stats->tx_go, stats->go_ok, stats->go_refused, stats->go_not_sub, stats->tx_en, stats->ping, stats->ping_drop, cold.rf_stops);
	if (ctl_thread.stack_info.size != 0U) {
		(void)k_thread_stack_space_get(&ctl_thread, &control_unused_bytes);
	}
	shell_print(sh, "net: stack bytes never used: control thread %u of %u", (unsigned int)control_unused_bytes,
		    (unsigned int)K_THREAD_STACK_SIZEOF(ctl_stack));
}

#if defined(CONFIG_APP_VRT_TX)
void tx_net_print(const struct shell *sh)
{
	static const char *const states[] = {"no run", "run", "ended"};
	size_t control_unused_bytes = 0U, stream_unused_bytes = 0U;
	char addr[NET_INET6_ADDRSTRLEN] = "-";
	const struct peer *peer = &net.sub;
	const int state = (int)atomic_get(&run_state);
	const uint32_t armed = tx_net_armed_s(), count = MAX(net.st_cyc_n, 1U);
	struct tx_stats stats;

	if (atomic_get(&live) != 0) {
		(void)net_addr_ntop(peer->v6 ? NET_AF_INET6 : NET_AF_INET, peer->addr, addr, sizeof(addr));
	}
	tx_stream_stats(&stats);
	shell_print(sh, "tx net: subscriber %s port %u, %s, stream ID 0x%08x, RF %s, %s", addr,
		    atomic_get(&live) != 0 ? peer->port : 0U, states[MIN(state, 2)], net.stream_id,
		    net.rf && state != RUN_NONE ? "on" : "off", armed != 0U ? "armed for this subscriber" : "not armed");
	if (armed != 0U) {
		shell_print(sh, "tx net: %u s of the arming left", armed);
	}
	shell_print(sh, "tx net: kernel of the last run %s (net runs take PIE when built, else fast; "
		    "`tx kern` overrides); verify: read back %llu words, %llu wrong, %llu zero",
		    stats.kern != NULL ? stats.kern : "-", (unsigned long long)stats.ver_words,
		    (unsigned long long)stats.ver_bad, (unsigned long long)stats.ver_zero);
	shell_print(sh, "tx net: hook: offered %u frames, matched %u (to the stream), dropped for: no run %u, "
		    "source %u, stream ID %u, length %u, stream busy %u; accepting %d", hk.offered, hk.matched,
		    hk.idle, hk.bad_src, hk.bad_sid, hk.bad_len, hk.refused, (int)atomic_get(&hk.accept));
	shell_print(sh, "tx net: control: TXGO %u (%u ok, %u refused, %u not the subscriber), TXEN %u, pings %u (answered "
		    "%u, no room %u, no slot %u), RF runs cut %u", cold.disp.st.tx_go, cold.disp.st.go_ok,
		    cold.disp.st.go_refused, cold.disp.st.go_not_sub, cold.disp.st.tx_en, cold.disp.st.ping,
		    net.pong_sent, cold.disp.st.ping_drop, net.pong_busy, cold.rf_stops);
	shell_print(sh, "tx net: statuses sent %u in all (%u at a flip in this run), no slot %u, record not read %u, not queued %u",
		    net.st_sent, net.st_on_flip, net.st_busy, net.st_fail_r, net.st_fail_q);
	shell_print(sh, "tx net: status cycles on average %u: header %u, record %u, seal %u, queue %u; worst %u "
		    "(wall clock: an interrupt in between counts)", (uint32_t)(net.st_cyc_sum / count),
		    (uint32_t)(net.c_hdr / count), (uint32_t)(net.c_rec / count), (uint32_t)(net.c_seal / count),
		    (uint32_t)(net.c_q / count), net.st_cyc_max);
	if (ctl_thread.stack_info.size != 0U) {
		(void)k_thread_stack_space_get(&ctl_thread, &control_unused_bytes);
		(void)k_thread_stack_space_get(&st_thread, &stream_unused_bytes);
	}
	shell_print(sh, "tx net: flip to status sent (the record published after it, queued): %u us on average, %u us at most, over %u",
		    net.st_on_flip != 0U ? (uint32_t)(net.fl_sum_us / net.st_on_flip) : 0U, net.fl_max_us, net.st_on_flip);
	shell_print(sh, "tx net: stack bytes never used: control thread %u of %u, status thread %u of %u",
		    (unsigned int)control_unused_bytes, (unsigned int)K_THREAD_STACK_SIZEOF(ctl_stack), (unsigned int)stream_unused_bytes,
		    (unsigned int)K_THREAD_STACK_SIZEOF(st_stack));
}
#endif /* CONFIG_APP_VRT_TX */
