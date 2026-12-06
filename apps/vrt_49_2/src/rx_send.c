/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * From the receive-only predecessor of this app (txpath.c, via the phase 0 spike): the sender is a thread that exists only while
 * the receive mode does, its header pool, the VITA command frames' slots and its stack are in TCM group 1
 * (the receive mode's data, esp_sdr_place.h RXMODE), and the benchmark is gone.
 *
 * The sender. It takes the finished cells (vrt_cells.h) in order and makes one frame of each:
 * Ethernet, IP, UDP and VRT headers from a template in a small buffer of its own, the cell's
 * samples and trailer behind it in place. The frames go to the MAC in batches, one descriptor
 * and two DMA buffers a frame, no net_pkt and no IP stack (dwmac_send_frames()); the MAC says
 * when the cell is free again. The stack's own traffic (ARP, ND, DHCP, ping) goes on beside it.
 *
 * Where the packets go is the subscriber's: its MAC, from the Ethernet header of the datagram that
 * asked, so there is nothing to resolve and a router in between is the next hop it came from.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/ethernet/eth_dwmac_fast.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_if.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr_diag16.h>
#include <esp_sdr/esp_sdr_place.h>

#include "mode.h"
#include "netframe.h"
#include "sum_pie.h"
#include "vrt_app.h"
#include "vrt_pkt.h"

LOG_MODULE_DECLARE(vrt, LOG_LEVEL_INF);

/* a slot is free once the MAC is done with its frame: no more frames wait than descriptors, and
 * a batch is built before it is submitted
 */
#define NHDR      (CONFIG_DWMAC_NB_TX_DESCS + CONFIG_APP_VRT_BATCH + 1)
#define HDR_SLOT  96U
#define BATCH     CONFIG_APP_VRT_BATCH
#define SENDER_STACK 3072
#define CTX_PERIOD_MS 1000

/* a frame the MAC has not reaped (coalesced interrupts) holds its cell: the cells must cover it */
BUILD_ASSERT(CONFIG_ETH_DWMAC_TX_IRQ_EVERY * 2 <= CONFIG_APP_VRT_CELLS,
	     "the transmit interrupt interval must be at most half the cells");

static struct net_if *iface;
static const struct device *eth_dev;

/* Who gets the stream, written by the control thread. */
static struct k_spinlock sub_lock;
static struct peer sub;
static bool sub_on;
static atomic_t sub_gen;
static atomic_t mtu_cap = ATOMIC_INIT(CONFIG_APP_VRT_MTU_CAP);

/* The sender's. */
static struct nf_tmpl tmpl ESP_SDR_DATA_F(RXMODE, tmpl, NOINIT);
static bool active;
static uint8_t hdr_pool[NHDR][HDR_SLOT] __aligned(64) ESP_SDR_DATA_F(RXMODE, hdr_pool, NOINIT);
static unsigned int hslot;
static bool first_frame;

/* the header slot of the next frame: wrapped here, not by the modulus of a counter that wraps */
static inline unsigned int hdr_next(void)
{
	unsigned int k = hslot;

	hslot = k + 1U == NHDR ? 0U : k + 1U;
	return k;
}
static uint8_t vcount;
static struct vrt_clock clk ESP_SDR_DATA_F(RXMODE, clk, NOINIT);
static bool clk_valid;
static uint32_t rd;
static uint32_t flush_to;
static bool flush_pending;
static bool ctx_due;
static uint32_t ctx_rate, ctx_gain_idx, ctx_run;
static uint8_t ctx_epoch;
static uint64_t ctx_freq;
static bool ctx_have;
static int64_t ctx_ms;
static uint8_t ctx_count;
/* the give-up of the ring (radio_failed()) the last failure context told, and when */
static uint32_t fail_seq = UINT32_MAX;
static int64_t fail_ms;
static struct dwmac_tx_frame pending[BATCH] ESP_SDR_DATA_F(RXMODE, pending, NOINIT);
static unsigned int npend;
static atomic_t inflight, waiting;
/*
 * Frames the MAC has (handed to dwmac_send_frames(), their completion not yet run): the part of inflight that its DMA reads
 * group 1 for. inflight also counts the frames built and held back in pending[], which the MAC does not have.
 */
static atomic_t mac_inflight;
/*
 * rxs_hold(): the check of an 80 MS/s run owns the memory the MAC reads these frames from (group 1) for a burst. hold is set for
 * it, and submitting counts the calls that are between their look at it and the end of their dwmac_send_frames().
 */
static atomic_t hold, submitting;
static struct rx_stats stats;

static K_SEM_DEFINE(work, 0, 1);
ESP_SDR_STACK_DEFINE_C(RXMODE, sender_stack, SENDER_STACK);
static struct k_thread sender_thread ESP_SDR_DATA_F2(RXMODE, sender_thread, NOINIT, ATOMIC);

/* Frames made for one-off packets: context and acknowledges. */
struct ctl_slot {
	atomic_t busy;
	uint8_t hdr[HDR_SLOT] __aligned(8);
	uint8_t body[320] __aligned(8);
};
static struct ctl_slot ctl_slots[4] ESP_SDR_DATA_F2(RXMODE, ctl_slots, NOINIT, ATOMIC);

unsigned int rxs_mtu(void)
{
	unsigned int mtu = net_if_get_mtu(iface);

	return MIN(mtu, (unsigned int)atomic_get(&mtu_cap));
}

bool rxs_zero_csum(void)
{
	k_spinlock_key_t key = k_spin_lock(&sub_lock);
	bool zero = sub.nocsum;

	k_spin_unlock(&sub_lock, key);
	return zero;
}

bool rxs_v6(void)
{
	k_spinlock_key_t key = k_spin_lock(&sub_lock);
	bool ipv6 = sub.v6;

	k_spin_unlock(&sub_lock, key);
	return ipv6;
}

uint32_t rxs_payload_bytes(void)
{
	return (uint32_t)vrt_payload_bytes(rxs_mtu(), rxs_v6());
}

void rxs_set_mtu(unsigned int mtu)
{
	atomic_set(&mtu_cap, (atomic_val_t)CLAMP(mtu, 576U, 1500U));
	if (rxs_active() && rxs_payload_bytes() != cells.pl) {
		radio_replan();
	}
}

const struct device *rxs_dev(void)
{
	return eth_dev;
}

uint32_t rxs_sub_gen(void)
{
	return (uint32_t)atomic_get(&sub_gen);
}

uint32_t rxs_underflows(void)
{
	return dwmac_tx_underflows(eth_dev);
}

void rxs_kick(void)
{
	k_sem_give(&work);
}

void rxs_context_due(void)
{
	ctx_due = true;
}

bool rxs_active(void)
{
	k_spinlock_key_t key = k_spin_lock(&sub_lock);
	bool enabled = sub_on;

	k_spin_unlock(&sub_lock, key);
	return enabled;
}

bool rxs_peer(struct peer *peer)
{
	k_spinlock_key_t key = k_spin_lock(&sub_lock);
	bool enabled = sub_on;

	*peer = sub;
	k_spin_unlock(&sub_lock, key);
	return enabled;
}

bool rxs_subscribe(const struct peer *peer)
{
	k_spinlock_key_t key = k_spin_lock(&sub_lock);
	bool changed = !sub_on || memcmp(&sub, peer, sizeof(sub)) != 0;

	if (changed) {
		sub = *peer;
		sub_on = true;
		atomic_inc(&sub_gen);
	}
	k_spin_unlock(&sub_lock, key);
	if (changed) {
		k_sem_give(&work);
	}
	return changed;
}

void rxs_unsubscribe(void)
{
	k_spinlock_key_t key = k_spin_lock(&sub_lock);
	bool was = sub_on;

	sub_on = false;
	if (was) {
		atomic_inc(&sub_gen);
	}
	k_spin_unlock(&sub_lock, key);
	k_sem_give(&work);
}

void rxs_get_stats(struct rx_stats *out)
{
	*out = stats;
	out->pie_frames = vrt_sum_pie_frames();
	stats.build_cycles = stats.build_n = stats.send_cycles = stats.send_n = 0U;
}

/* One frame of the control path: the MAC copies nothing, so the buffers stay until it is done. */
static ESP_SDR_CODE(PACED_CHUNK, ctl_done) void ctl_done(void *arg)
{
	atomic_clear(&((struct ctl_slot *)arg)->busy);
}

/*
 * Into the submitting section: true once rxs_hold() is not set (a thread waits for it to end, which it does in some 100 us; an
 * interrupt does not wait), with `submitting` raised: leave with submit_leave().
 */
static bool submit_enter(void)
{
	for (unsigned int k = 0; k < 100U; k++) {
		atomic_inc(&submitting);
		if (atomic_get(&hold) == 0) {
			return true;
		}
		atomic_dec(&submitting);
		if (k_is_in_isr()) {
			break;
		}
		k_usleep(50);
	}
	return false;
}

static inline void submit_leave(void)
{
	atomic_dec(&submitting);
}

int rxs_send_ctl(const struct peer *destination, const void *payload, size_t len)
{
	struct ctl_slot *slot = NULL;
	struct nf_tmpl template;
	struct dwmac_tx_frame frame;
	int ret = 0;

	if (len > sizeof(slot->body)) {
		return -EMSGSIZE;
	}
	if (!submit_enter()) {
		return -EAGAIN;
	}
	for (size_t k = 0; k < ARRAY_SIZE(ctl_slots); k++) {
		if (atomic_cas(&ctl_slots[k].busy, 0, 1)) {
			slot = &ctl_slots[k];
			break;
		}
	}
	if (slot == NULL) {
		submit_leave();
		return -EBUSY;
	}
	nf_tmpl_init(&template, destination->v6, destination->mac, net_if_get_link_addr(iface)->addr, destination->local, destination->addr,
		     CONFIG_APP_VRT_PORT, destination->port);
	memcpy(slot->hdr, template.b, template.len);
	memcpy(slot->body, payload, len);
	nf_seal(&template, slot->hdr, 0, slot->body, len);
	frame = (struct dwmac_tx_frame){.b1 = slot->hdr, .l1 = template.len, .b2 = slot->body,
				    .l2 = (uint16_t)len, .done = ctl_done, .arg = slot};
	if (dwmac_send_frames(eth_dev, &frame, 1) != 1) {
		atomic_clear(&slot->busy);
		stats.errors++;
		ret = -EAGAIN;
	}
	submit_leave();
	return ret;
}

/*
 * The check of an 80 MS/s run (rx_verify.c) takes group 1 from everything for the engine's burst, some 20 us: the MAC's DMA reads
 * the frames of this file from it (header pool, control slots, cells), so none may be in the MAC then and none may begin. 0: no
 * frame is submitted from now on until rxs_hold(false), and every one the MAC had has been sent and completed (frames built and held
 * back in pending[] are not the MAC's: mac_inflight); -EBUSY: the MAC did not finish in RXS_HOLD_MAX_MS, nothing is held. The frames
 * built wait, the control frames wait up to 5 ms for the end of the hold.
 */
int rxs_hold(bool enabled)
{
	if (!enabled) {
		atomic_clear(&hold);
		return 0;
	}
	atomic_set(&hold, 1);
	for (unsigned int microseconds = 0; microseconds < RXS_HOLD_MAX_MS * 1000U; microseconds += 50U) {
		if (atomic_get(&submitting) == 0 && atomic_get(&mac_inflight) == 0 && rxs_slots_busy() == 0U) {
			return 0;
		}
		k_usleep(50);
	}
	atomic_clear(&hold);
	return -EBUSY;
}

/* The MAC sent a data frame: its cell is the consumer's again. */
static ESP_SDR_CODE(PACED_CHUNK, data_done) void data_done(void *arg)
{
	vrt_cells_done(&cells, (uint32_t)(uintptr_t)arg);
	atomic_dec(&mac_inflight);
	atomic_dec(&inflight);
	if (atomic_get(&waiting) != 0) {
		k_sem_give(&work);
	}
}

static void sub_rebuild(void)
{
	struct peer peer;
	bool enabled = rxs_peer(&peer);

	active = enabled;
	vcount = 0;
	clk_valid = false;
	ctx_due = true;
	ctx_have = false;
	/* a new destination hears of a failed run at once */
	fail_seq = UINT32_MAX;
	/* cells made for the last destination go, and so do the frames not yet in the MAC */
	flush_to = (uint32_t)atomic_get(&cells.ready);
	rd = flush_to;
	flush_pending = true;
	for (unsigned int k = 0; k < npend; k++) {
		atomic_dec(&inflight);
	}
	npend = 0;
	if (enabled) {
		nf_tmpl_init(&tmpl, peer.v6, peer.mac, net_if_get_link_addr(iface)->addr, peer.local,
			     peer.addr, CONFIG_APP_VRT_PORT, peer.port);
		tmpl.zero_csum = peer.nocsum;
		LOG_INF("stream to %s port %u, packets of %u bytes", peer.v6 ? "IPv6" : "IPv4", peer.port,
			(unsigned int)vrt_payload_bytes(rxs_mtu(), peer.v6));
	}
}

static void flush_check(void)
{
	if (flush_pending && atomic_get(&inflight) == 0) {
		if ((int32_t)(flush_to - (uint32_t)atomic_get(&cells.released)) > 0) {
			atomic_set(&cells.released, (atomic_val_t)flush_to);
		}
		flush_pending = false;
	}
}

/* Make the frame of cell `rd`. */
static ESP_SDR_CODE(PACED_CHUNK, build_frame) void build_frame(struct dwmac_tx_frame *frame)
{
	const struct vrt_cell_meta *meta = vrt_cell_meta(&cells, rd);
	uint8_t *body = vrt_cell_ptr(&cells, rd);
	uint8_t *header = hdr_pool[hdr_next()];
	size_t bytes = meta->bytes;
	const unsigned int bps = vrt_bytes_per_sample(meta->rate);
	/* never at 80 MS/s: a 4 bit item wraps, nothing in the nibbles says that the value was over range (vrt_pkt.h) */
	const bool need_sum = tmpl.v6 && !tmpl.zero_csum && !meta->sum_valid;
	const bool need_clip = bps == 2U;
	uint64_t pre_sum = meta->sum;
	size_t pre_len = tmpl.v6 && meta->sum_valid ? bytes : 0U;
	bool clip;

	if (vrt_sum_pie_ok() && (need_sum || need_clip) && ((uintptr_t)body & 15U) == 0U) {
		/* self-check passed, CPU 1: one PIE pass gives the sum (IPv6 checksum) and the over-range flag of every byte */
		size_t sum_len;
		bool clip_pie;
		uint64_t sum = vrt_sum_pie_bytes(body, bytes, &sum_len, &clip_pie);

		if (need_sum) {
			pre_sum = sum;
			pre_len = sum_len;
		}
		clip = need_clip && clip_pie;
		vrt_sum_pie_count();
	} else {
		/* the cells summed the payload while they copied it (IPv6), and a strided look for the clip */
		clip = vrt_over_range(body, bytes, CONFIG_APP_VRT_CLIP_STRIDE, meta->rate);
	}

	if (!clk_valid || clk.index != meta->index || clk.rate != meta->rate) {
		/* the first packet, or after a loss: the time is the sample index's */
		vrt_clock_seek(&clk, meta->rate, meta->index);
		clk_valid = true;
	}
	vrt_put_trailer(body + bytes, vrt_trailer_word(radio_agc(), clip, meta->loss));
	memcpy(header, tmpl.b, tmpl.len);
	vrt_data_header(header + tmpl.len, CONFIG_APP_VRT_STREAM_ID, vcount++, vrt_packet_words(bytes),
			clk.sec, vrt_clock_ps(&clk));
	vrt_clock_advance(&clk, (uint32_t)(bytes / bps));
	nf_seal2(&tmpl, header, VRT_DATA_HDR_BYTES, body, bytes + VRT_TRAILER_BYTES, pre_sum, pre_len);
	*frame = (struct dwmac_tx_frame){.b1 = header,
				     .l1 = (uint16_t)(tmpl.len + VRT_DATA_HDR_BYTES),
				     .b2 = body,
				     .l2 = (uint16_t)(bytes + VRT_TRAILER_BYTES),
				     .done = data_done,
				     .arg = (void *)(uintptr_t)rd};
	stats.bytes += tmpl.len + VRT_DATA_HDR_BYTES + bytes + VRT_TRAILER_BYTES;
	rd++;
	atomic_inc(&inflight);
}

/* A context is due before this cell: after a subscription, for every new run (also when nothing
 * differs from the last), when the settings differ, once a second.
 */
static bool context_due(const struct vrt_cell_meta *meta)
{
	return ctx_due || !ctx_have || meta->run != ctx_run || meta->rate != ctx_rate ||
	       meta->freq_hz != ctx_freq || (uint32_t)(int)meta->gain != ctx_gain_idx ||
	       meta->epoch != ctx_epoch || k_uptime_get() - ctx_ms >= CTX_PERIOD_MS;
}

static bool send_context(const struct vrt_cell_meta *meta)
{
	uint32_t buf[80];
	struct vrt_clock clock;
	struct peer peer;
	int words;
	bool changed = ctx_have && (meta->rate != ctx_rate || meta->freq_hz != ctx_freq ||
				    (uint32_t)(int)meta->gain != ctx_gain_idx);

	vrt_clock_seek(&clock, meta->rate != 0U ? meta->rate : 1U, meta->index);
	words = rx_ctl_build_context(buf, ARRAY_SIZE(buf), meta->rate, meta->freq_hz, meta->gain, meta->epoch, clock.sec,
				  vrt_clock_ps(&clock), changed, ctx_count);
	if (words < 0 || !rxs_peer(&peer) || rxs_send_ctl(&peer, buf, (size_t)words * 4U) != 0) {
		/* not sent: it stays due */
		return false;
	}
	ctx_count++;
	stats.context++;
	ctx_rate = meta->rate;
	ctx_freq = meta->freq_hz;
	ctx_gain_idx = (uint32_t)(int)meta->gain;
	ctx_epoch = meta->epoch;
	ctx_run = meta->run;
	ctx_have = true;
	ctx_due = false;
	ctx_ms = k_uptime_get();
	return true;
}

/*
 * The ring gave up starting for the settings of the run (rx_radio.c): no cell will come, so no context would either.
 * The context of the failed run goes out (the Valid Data indicator enabled and clear, vrt_cmd_context_failed()) as the
 * give-up is seen, and again every CTX_PERIOD_MS while it stays so, for a host that missed it or joined later. Only
 * when nothing else is queued or ready: what flows is what the cells say.
 */
static void send_failed_context(void)
{
	uint32_t buf[80];
	struct radio_fail failure;
	struct vrt_clock clock;
	struct peer peer;
	bool fresh;
	int words;

	if (npend != 0U || vrt_cells_avail(&cells, rd) != 0U || !radio_failed(&failure)) {
		return;
	}
	fresh = failure.seq != fail_seq;
	if (!fresh && k_uptime_get() - fail_ms < CTX_PERIOD_MS) {
		return;
	}
	vrt_clock_seek(&clock, failure.rate_hz != 0U ? failure.rate_hz : 1U, failure.index);
	words = rx_ctl_build_context_failed(buf, ARRAY_SIZE(buf), failure.rate_hz, failure.freq_hz, failure.gain, failure.epoch, clock.sec,
					    vrt_clock_ps(&clock), fresh, ctx_count);
	if (words < 0 || !rxs_peer(&peer) || rxs_send_ctl(&peer, buf, (size_t)words * 4U) != 0) {
		/* not sent: it stays due */
		return;
	}
	ctx_count++;
	stats.context++;
	stats.failed_context++;
	fail_seq = failure.seq;
	fail_ms = k_uptime_get();
}

static ESP_SDR_CODE(PACED_CHUNK, send_data) void send_data(void)
{
	unsigned int count;

	uint32_t start_cycles = k_cycle_get_32(), end_cycles;

	while (npend < BATCH && vrt_cells_avail(&cells, rd) != 0U) {
		if (context_due(vrt_cell_meta(&cells, rd))) {
			/* in front of this cell: what is built goes first, so the context comes after the
			 * frames of the earlier run and before the first one of this
			 */
			if (npend != 0U) {
				break;
			}
			if (!send_context(vrt_cell_meta(&cells, rd))) {
				break;
			}
		}
		if (vrt_cell_meta(&cells, rd)->bytes > vrt_payload_bytes(rxs_mtu(), tmpl.v6)) {
			/* made for another destination or MTU: it does not fit the packets of this one */
			flush_to = (uint32_t)atomic_get(&cells.ready);
			rd = flush_to;
			flush_pending = true;
			clk_valid = false;
			stats.errors++;
			break;
		}
		build_frame(&pending[npend++]);
		stats.build_n++;
	}
	if (npend == 0U) {
		return;
	}
	end_cycles = k_cycle_get_32();
	stats.build_cycles += end_cycles - start_cycles;
	if (!submit_enter()) {
		/* the check of an 80 MS/s run (rxs_hold()) has the memory the MAC reads: the frames are built, they go after it */
		return;
	}
	/* counted before the MAC has them: a completion can run before dwmac_send_frames() returns */
	atomic_add(&mac_inflight, (atomic_val_t)npend);
	count = (unsigned int)dwmac_send_frames(eth_dev, pending, npend);
	if (count < npend) {
		atomic_sub(&mac_inflight, (atomic_val_t)(npend - count));
	}
	submit_leave();
	stats.send_cycles += k_cycle_get_32() - end_cycles;
	if (count != 0U && !first_frame) {
		first_frame = true;
		mode_stamp(MODE_T_RX_FRAME);
	}
	stats.send_n += count;
	stats.packets += count;
	if (count < npend) {
		/* no descriptor: the frames wait here, the loop looks at the subscriber and the
		 * context before it tries again, a completion wakes it
		 */
		memmove(pending, pending + count, (npend - count) * sizeof(pending[0]));
		npend -= count;
		stats.desc_waits++;
	} else {
		npend = 0;
	}
}

static void sender(void *p1, void *p2, void *p3)
{
	uint32_t gen_seen = UINT32_MAX;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	vrt_sum_pie_start();
	for (;;) {
		if (atomic_get(&vrt_rx_quit) != 0) {
			/* the mode ends: what the MAC holds is sent (each completion frees a cell), what is built is dropped */
			for (unsigned int k = 0; k < npend; k++) {
				atomic_dec(&inflight);
			}
			npend = 0;
			for (int k = 0; k < 500 && atomic_get(&inflight) != 0; k++) {
				k_msleep(1);
			}
			if (atomic_get(&inflight) != 0) {
				/* not forced to zero: the MAC still reads these cells; rxs_threads_stop() reports it and the
				 * mode owner does not hand groups 1 and 2 over until it is zero */
				LOG_WRN("sender: %ld frames not completed yet", (long)atomic_get(&inflight));
			}
			return;
		}
		atomic_set(&waiting, npend != 0U);
		if (k_sem_take(&work, npend != 0U ? K_MSEC(1) : K_MSEC(100)) != 0 &&
		    dwmac_tx_free(eth_dev) < CONFIG_DWMAC_NB_TX_DESCS - 1) {
			/* frames are queued and nothing woke us: the MAC may have stopped, start it */
			dwmac_tx_poll(eth_dev);
		}
		atomic_set(&waiting, 0);
		if ((uint32_t)atomic_get(&sub_gen) != gen_seen) {
			gen_seen = (uint32_t)atomic_get(&sub_gen);
			sub_rebuild();
		}
		flush_check();
		if (!active) {
			rd = (uint32_t)atomic_get(&cells.ready);
			flush_to = rd;
			flush_pending = true;
			continue;
		}
		send_data();
		send_failed_context();
	}
}

int rxs_init(struct net_if *i)
{
	iface = i;
	eth_dev = net_if_get_device(i);
	stats.underflow_base = dwmac_tx_underflows(eth_dev);
	/* group 1 is not zeroed at boot: the control frames' slots are used before any receive thread exists */
	rxs_slots_reset();
	return 0;
}

/* The receive mode's start: the slots and the sender's state afresh, the thread. */
int rxs_threads_start(void)
{
	memset(ctl_slots, 0, sizeof(ctl_slots));
	memset(&sender_thread, 0, sizeof(sender_thread));
	npend = 0;
	hslot = 0;
	first_frame = false;
	atomic_set(&inflight, 0);
	atomic_set(&mac_inflight, 0);
	atomic_set(&waiting, 0);
	k_sem_reset(&work);
	k_thread_create(&sender_thread, sender_stack, K_THREAD_STACK_SIZEOF(sender_stack), sender,
			NULL, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_FOREVER);
	k_thread_name_set(&sender_thread, "vrt_send");
#if defined(CONFIG_SMP) && defined(CONFIG_SCHED_CPU_MASK)
	if (CONFIG_APP_VRT_SENDER_CPU >= 0 && arch_num_cpus() > 1) {
		int ret = k_thread_cpu_pin(&sender_thread, CONFIG_APP_VRT_SENDER_CPU);

		if (ret != 0) {
			LOG_ERR("pinning the sender to CPU %d: %d", CONFIG_APP_VRT_SENDER_CPU, ret);
			vrt_sum_pie_refuse();
		}
	}
#endif
	k_thread_start(&sender_thread);
	return 0;
}

/*
 * The thread ends once vrt_rx_quit is set. 0 when it has ended and the MAC has sent everything it held (each
 * frame is made of group 1 memory until its completion), else -EBUSY: the caller tries again later, the count
 * only falls when the MAC completes frames.
 */
int rxs_threads_stop(void)
{
	k_sem_give(&work);
	if (k_thread_join(&sender_thread, K_SECONDS(3)) != 0) {
		return -EBUSY;
	}
	return atomic_get(&inflight) != 0 ? -EBUSY : 0;
}

/* The control frames' slots after a transmit run (they are in the DAC bank): all free. */
void rxs_slots_reset(void)
{
	memset(ctl_slots, 0, sizeof(ctl_slots));
}

uint32_t rxs_slots_busy(void)
{
	uint32_t count = 0U;

	for (size_t k = 0; k < ARRAY_SIZE(ctl_slots); k++) {
		count += (uint32_t)atomic_get(&ctl_slots[k].busy) != 0U;
	}
	return count;
}

void rxs_print(const struct shell *sh)
{
	shell_print(sh, "rx path: packets %u, bytes %llu, context %u, desc waits %u, errors %u, "
		    "MAC underflows %u, built %u (cycles %u), sent %u (cycles %u)", stats.packets,
		    (unsigned long long)stats.bytes, stats.context, stats.desc_waits, stats.errors,
		    dwmac_tx_underflows(eth_dev) - stats.underflow_base, stats.build_n, stats.build_cycles,
		    stats.send_n, stats.send_cycles);
}
