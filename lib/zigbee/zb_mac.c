/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Coordinator MAC: see include/zigbee/zb_mac.h.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/random/random.h>

#include <zigbee/zb_mac.h>

/* Unslotted CSMA-CA (802.15.4 macMinBE, macMaxBE, macMaxCSMABackoffs) and the unit backoff. */
#define CSMA_MIN_BE      3
#define CSMA_MAX_BE      5
#define CSMA_MAX_BACKOFF 4
#define UNIT_BACKOFF_US  320
/* A TX refused because a frame is in the air (-EIO) is retried this often, 0.5 ms apart. */
#define BUSY_RETRIES     8

#define ED_WINDOW_MS     16

static bool in_mac_thread(const struct zb_mac *mac)
{
	return k_current_get() == mac->tid;
}

/* Scan duration 15.36 ms * (2^exp + 1), rounded up to whole ms. */
static uint32_t scan_ms(uint8_t exp)
{
	return ((((uint32_t)1U << exp) + 1U) * 1536U + 99U) / 100U;
}

/* Vendor-defined 0..255 scale of the energy detect value: -95 dBm is 0, 3 counts per dB. */
static uint8_t ed_scale(int8_t dbm)
{
	int scaled = 3 * ((int)dbm + 95);

	return (uint8_t)CLAMP(scaled, 0, 255);
}

static void trace(struct zb_mac *mac, bool is_tx, const uint8_t *frame, size_t frame_len, uint8_t lqi, int8_t rssi)
{
	if (mac->up.trace != NULL) {
		mac->up.trace(mac->up.ctx, is_tx, frame, frame_len, lqi, rssi);
	}
}

/* One frame with unslotted CSMA-CA and, for an ACK request, the MAC's frame retries. */
static int tx_frame(struct zb_mac *mac, const uint8_t *frame, size_t frame_len, bool ack_request)
{
	int backoff_count = 0, backoff_exp = CSMA_MIN_BE, retries = 0, busy = 0;

	trace(mac, true, frame, frame_len, 0, 0);
	for (;;) {
		uint32_t delay_us = (sys_rand32_get() & ((1U << backoff_exp) - 1U)) * UNIT_BACKOFF_US;
		int ret;

		if (delay_us > 2000U) {
			k_usleep(delay_us);
		} else if (delay_us > 0U) {
			k_busy_wait(delay_us);
		}
		ret = mac->radio->tx(mac->rctx, frame, frame_len, true);
		if (ret == 0) {
			return 0;
		}
		if (ret == -EBUSY) {
			backoff_exp = MIN(backoff_exp + 1, CSMA_MAX_BE);
			if (++backoff_count > CSMA_MAX_BACKOFF) {
				mac->tx_fail++;
				return -EAGAIN;
			}
		} else if (ret == -ENOMSG && ack_request) {
			backoff_count = 0;
			backoff_exp = CSMA_MIN_BE;
			if (++retries > ZB_MAC_MAX_RETRIES) {
				mac->tx_fail++;
				return -ENOMSG;
			}
		} else if (ret == -EIO) {
			if (++busy > BUSY_RETRIES) {
				mac->tx_fail++;
				return -EIO;
			}
			k_busy_wait(500);
		} else {
			mac->tx_fail++;
			return ret;
		}
	}
}

/* Put the radio back to what the MAC is meant to do between jobs. */
static int restore_radio(struct zb_mac *mac)
{
	static const uint16_t none = 0xFFFF;
	int ret;

	if (mac->started) {
		ret = mac->radio->set_ids(mac->rctx, mac->pan, 0x0000, mac->eui);
		ret |= mac->radio->set_mode(mac->rctx, true, false);
		ret |= mac->radio->set_channel(mac->rctx, mac->channel);
	} else {
		ret = mac->radio->set_ids(mac->rctx, none, none, mac->eui);
		ret |= mac->radio->set_mode(mac->rctx, false, false);
	}
	if (mac->txpower_set) {
		ret |= mac->radio->set_txpower(mac->rctx, mac->txpower);
	}
	ret |= mac->radio->start(mac->rctx);
	return ret != 0 ? -EIO : 0;
}

static struct zb_mac_pending *pending_alloc(struct zb_mac *mac)
{
	for (int i = 0; i < ZB_MAC_PENDING_MAX; i++) {
		if (!mac->pending[i].used) {
			return &mac->pending[i];
		}
	}
	return NULL;
}

static struct zb_mac_pending *pending_find_ext(struct zb_mac *mac, const uint8_t ext[8])
{
	for (int i = 0; i < ZB_MAC_PENDING_MAX; i++) {
		struct zb_mac_pending *pending = &mac->pending[i];

		if (pending->used && pending->by_ext && memcmp(pending->ext, ext, 8) == 0) {
			return pending;
		}
	}
	return NULL;
}

static struct zb_mac_pending *pending_find_short(struct zb_mac *mac, uint16_t short_addr)
{
	for (int i = 0; i < ZB_MAC_PENDING_MAX; i++) {
		struct zb_mac_pending *pending = &mac->pending[i];

		if (pending->used && !pending->by_ext && pending->short_addr == short_addr) {
			return pending;
		}
	}
	return NULL;
}

static void pending_free(struct zb_mac_pending *pending)
{
	pending->used = false;
}

/* Drop every queued transaction; the layer above learns that its responses never went out. */
static void pending_flush(struct zb_mac *mac)
{
	for (int i = 0; i < ZB_MAC_PENDING_MAX; i++) {
		struct zb_mac_pending *pending = &mac->pending[i];

		if (pending->used && pending->assoc && mac->up.assoc_done != NULL) {
			mac->up.assoc_done(mac->up.ctx, pending->ext, pending->short_addr, false);
		}
		pending->used = false;
	}
}

static bool permit_open(const struct zb_mac *mac)
{
	return mac->permit_until == INT64_MAX || k_uptime_get() < mac->permit_until;
}

static void send_beacon(struct zb_mac *mac)
{
	uint8_t frame[ZB_MAC_MAX_FRAME];
	struct zb_beacon_info beacon = mac->bcn;
	size_t frame_len;

	beacon.permit = permit_open(mac);
	frame_len = zb_mac_build_beacon(frame, mac->bsn++, &beacon);
	(void)tx_frame(mac, frame, frame_len, false);
}

static void handle_assoc_req(struct zb_mac *mac, const struct zb_mac_hdr *hdr, const uint8_t *frame,
			     size_t frame_len)
{
	struct zb_mac_pending *pending;
	uint16_t short_addr = 0xFFFF;
	uint8_t status, cap;

	if (hdr->src_mode != ZB_ADDR_EXT || frame_len < (size_t)hdr->len + 2U) {
		return;
	}
	/* Addressed to this coordinator (short 0x0000 or its extended address) in this PAN. */
	if (hdr->dst_pan != mac->pan ||
	    !((hdr->dst_mode == ZB_ADDR_SHORT && hdr->dst_short == 0x0000) ||
	      (hdr->dst_mode == ZB_ADDR_EXT && memcmp(hdr->dst_ext, mac->eui, 8) == 0))) {
		return;
	}
	cap = frame[hdr->len + 1];

	/*
	 * A slot for the response first, so that nothing is allocated above that cannot be
	 * answered. A joiner that asks again before it polled replaces its own queued response.
	 */
	pending = pending_find_ext(mac, hdr->src_ext);
	if (pending == NULL) {
		pending = pending_alloc(mac);
	}
	if (pending == NULL) {
		mac->tx_fail++;
		return;
	}

	if (!permit_open(mac)) {
		status = ZB_ASSOC_DENIED;
	} else {
		status = mac->up.assoc_req != NULL
				 ? mac->up.assoc_req(mac->up.ctx, hdr->src_ext, cap, &short_addr)
				 : ZB_ASSOC_DENIED;
	}
	if (status != ZB_ASSOC_OK) {
		short_addr = 0xFFFF;
	}

	memset(pending, 0, sizeof(*pending));
	pending->used = true;
	pending->assoc = true;
	pending->by_ext = true;
	memcpy(pending->ext, hdr->src_ext, 8);
	pending->short_addr = short_addr;
	pending->n = (uint8_t)zb_mac_build_assoc_rsp(pending->f, mac->dsn++, mac->pan, hdr->src_ext, mac->eui,
					       short_addr, status);
	pending->expiry = k_uptime_get() + ZB_MAC_PERSISTENCE_MS;
}

static void handle_data_req(struct zb_mac *mac, const struct zb_mac_hdr *hdr)
{
	struct zb_mac_pending *pending = NULL;
	uint8_t frame[ZB_MAC_MAX_FRAME];
	size_t frame_len;

	if (hdr->src_mode == ZB_ADDR_EXT) {
		pending = pending_find_ext(mac, hdr->src_ext);
	} else if (hdr->src_mode == ZB_ADDR_SHORT) {
		pending = pending_find_short(mac, hdr->src_short);
	} else {
		return;
	}

	if (pending != NULL) {
		/* The hardware ACKed the request with frame pending: deliver at once. */
		if (tx_frame(mac, pending->f, pending->n, true) == 0) {
			if (pending->assoc && mac->up.assoc_done != NULL) {
				mac->up.assoc_done(mac->up.ctx, pending->ext, pending->short_addr, true);
			}
			pending_free(pending);
		}
		return;
	}

	/* Nothing queued: the ACK promised a frame, so send an empty data frame. */
	if (hdr->src_mode == ZB_ADDR_SHORT) {
		frame_len = zb_mac_build_empty_data(frame, mac->dsn++, mac->pan, &hdr->src_short, NULL, 0x0000);
	} else {
		frame_len = zb_mac_build_empty_data(frame, mac->dsn++, mac->pan, NULL, hdr->src_ext, 0x0000);
	}
	(void)tx_frame(mac, frame, frame_len, true);
}

/* The frame is addressed to this coordinator or to everyone in its PAN (or to any PAN). */
static bool for_us(const struct zb_mac *mac, const struct zb_mac_hdr *hdr)
{
	if (hdr->dst_mode == ZB_ADDR_NONE || (hdr->dst_pan != mac->pan && hdr->dst_pan != ZB_PAN_BROADCAST)) {
		return false;
	}
	if (hdr->dst_mode == ZB_ADDR_SHORT) {
		return hdr->dst_short == 0x0000 || hdr->dst_short == ZB_SHORT_BROADCAST;
	}
	return memcmp(hdr->dst_ext, mac->eui, 8) == 0;
}

static void handle_rx(struct zb_mac *mac, const struct zb_mac_rx_item *rx_item)
{
	struct zb_mac_hdr hdr;

	trace(mac, false, rx_item->f, rx_item->n, rx_item->lqi, rx_item->rssi);
	if (!mac->started || zb_mac_parse(rx_item->f, rx_item->n, &hdr) != 0 || !for_us(mac, &hdr)) {
		return;
	}

	switch (hdr.type) {
	case ZB_FT_DATA:
		if (hdr.dst_mode != ZB_ADDR_SHORT || mac->up.data_ind == NULL) {
			return;
		}
		mac->up.data_ind(mac->up.ctx, &hdr, &rx_item->f[hdr.len], rx_item->n - hdr.len, rx_item->lqi, rx_item->rssi);
		return;
	case ZB_FT_CMD:
		if (rx_item->n <= hdr.len) {
			return;
		}
		switch (rx_item->f[hdr.len]) {
		case ZB_CMD_BEACON_REQ:
			send_beacon(mac);
			return;
		case ZB_CMD_ASSOC_REQ:
			handle_assoc_req(mac, &hdr, rx_item->f, rx_item->n);
			return;
		case ZB_CMD_DATA_REQ:
			handle_data_req(mac, &hdr);
			return;
		default:
			return;
		}
	default:
		return;
	}
}

static void expire_pending(struct zb_mac *mac)
{
	int64_t now = k_uptime_get();

	for (int i = 0; i < ZB_MAC_PENDING_MAX; i++) {
		struct zb_mac_pending *pending = &mac->pending[i];

		if (pending->used && now >= pending->expiry) {
			if (pending->assoc && mac->up.assoc_done != NULL) {
				mac->up.assoc_done(mac->up.ctx, pending->ext, pending->short_addr, false);
			}
			pending_free(pending);
		}
	}
}

static int64_t next_wait_ms(const struct zb_mac *mac)
{
	int64_t now = k_uptime_get(), wait = 1000;

	for (int i = 0; i < ZB_MAC_PENDING_MAX; i++) {
		if (mac->pending[i].used) {
			wait = MIN(wait, MAX(mac->pending[i].expiry - now, 1));
		}
	}
	return wait;
}

static void run_job(const struct zb_mac_job *job, struct zb_mac *mac)
{
	int ret = job->fn(mac, job->arg);

	if (job->ret != NULL) {
		*job->ret = ret;
	}
	if (job->done != NULL) {
		k_sem_give(job->done);
	}
}

static void mac_thread(void *p1, void *p2, void *p3)
{
	struct zb_mac *mac = p1;
	struct zb_mac_event event;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		if (k_msgq_get(&mac->q, &event, K_MSEC(next_wait_ms(mac))) == 0) {
			if (event.is_job) {
				run_job(&event.job, mac);
			} else {
				handle_rx(mac, &event.rx);
			}
		}
		expire_pending(mac);
		if (mac->up.tick != NULL) {
			mac->up.tick(mac->up.ctx);
		}
	}
}

void zb_mac_init(struct zb_mac *mac, const struct zb_radio_ops *radio, void *rctx,
		 const struct zb_mac_up *callbacks, const uint8_t eui[8])
{
	memset(mac, 0, sizeof(*mac));
	mac->radio = radio;
	mac->rctx = rctx;
	mac->up = *callbacks;
	memcpy(mac->eui, eui, 8);
	mac->dsn = (uint8_t)sys_rand32_get();
	mac->bsn = (uint8_t)sys_rand32_get();
	mac->tid = &mac->thread;
	k_msgq_init(&mac->q, mac->qbuf, sizeof(struct zb_mac_event), 16);
	k_msgq_init(&mac->scanq, mac->scanbuf, sizeof(struct zb_mac_rx_item), 16);
}

void zb_mac_run(struct zb_mac *mac, k_thread_stack_t *stack, size_t stack_size, int prio)
{
	k_thread_create(&mac->thread, stack, stack_size, mac_thread, mac, NULL, NULL, prio, 0,
			K_NO_WAIT);
	k_thread_name_set(&mac->thread, "zb_mac");
}

void zb_mac_rx(struct zb_mac *mac, const uint8_t *frame, uint8_t frame_len, uint8_t lqi, int8_t rssi)
{
	struct zb_mac_event event = {.is_job = false};
	struct zb_mac_rx_item *rx_item = &event.rx;

	if (frame_len == 0U || frame_len > ZB_MAC_MAX_FRAME) {
		return;
	}
	rx_item->n = frame_len;
	rx_item->lqi = lqi;
	rx_item->rssi = rssi;
	memcpy(rx_item->f, frame, frame_len);
	if (atomic_get(&mac->scanning) != 0) {
		if (k_msgq_put(&mac->scanq, rx_item, K_NO_WAIT) != 0) {
			mac->rx_dropped++;
		}
	} else if (k_msgq_put(&mac->q, &event, K_NO_WAIT) != 0) {
		mac->rx_dropped++;
	}
}

int zb_mac_post(struct zb_mac *mac, int (*fn)(struct zb_mac *mac, void *arg), void *arg)
{
	struct zb_mac_event event = {.is_job = true, .job = {.fn = fn, .arg = arg}};

	return k_msgq_put(&mac->q, &event, K_SECONDS(1)) == 0 ? 0 : -EBUSY;
}

int zb_mac_call(struct zb_mac *mac, int (*fn)(struct zb_mac *mac, void *arg), void *arg)
{
	struct k_sem done;
	int ret = 0;
	struct zb_mac_event event = {.is_job = true,
				  .job = {.fn = fn, .arg = arg, .done = &done, .ret = &ret}};

	if (in_mac_thread(mac)) {
		return fn(mac, arg);
	}
	k_sem_init(&done, 0, 1);
	if (k_msgq_put(&mac->q, &event, K_SECONDS(1)) != 0) {
		return -EBUSY;
	}
	k_sem_take(&done, K_FOREVER);
	return ret;
}

struct escan_args {
	uint32_t mask;
	uint8_t exp;
	uint8_t *ed;
};

static int energy_scan_job(struct zb_mac *mac, void *arg)
{
	struct escan_args *args = arg;
	uint32_t total = scan_ms(args->exp);
	size_t i = 0;
	int ret = 0;

	/* Frames that arrive while the radio is not set up for the network are not for it. */
	atomic_set(&mac->scanning, 1);
	for (uint8_t channel = 11; channel <= 26 && ret == 0; channel++) {
		int8_t best = INT8_MIN;

		if ((args->mask & BIT(channel)) == 0U) {
			continue;
		}
		ret = mac->radio->set_channel(mac->rctx, channel);
		/* The radio reports the mean over a window; the MAC scan wants the maximum. */
		for (uint32_t left = total; left > 0U && ret == 0;) {
			uint32_t win = MIN(left, ED_WINDOW_MS);
			int8_t dbm;

			ret = mac->radio->ed(mac->rctx, (uint16_t)win, &dbm);
			best = MAX(best, dbm);
			left -= win;
		}
		args->ed[i++] = ed_scale(best);
	}
	if (restore_radio(mac) != 0 && ret == 0) {
		ret = -EIO;
	}
	k_msgq_purge(&mac->scanq);
	atomic_set(&mac->scanning, 0);
	return ret;
}

int zb_mac_energy_scan(struct zb_mac *mac, uint32_t mask, uint8_t exp, uint8_t *energies)
{
	struct escan_args args = {.mask = mask, .exp = exp, .ed = energies};

	if (exp > ZB_MAC_SCAN_EXP_MAX) {
		return -EINVAL;
	}
	return zb_mac_call(mac, energy_scan_job, &args);
}

struct ascan_args {
	uint32_t mask;
	uint8_t exp;
	struct zb_beacon_info *out;
	size_t max, *count;
};

static void scan_add(struct ascan_args *args, const struct zb_beacon_info *beacon)
{
	for (size_t i = 0; i < *args->count; i++) {
		const struct zb_beacon_info *known = &args->out[i];

		if (known->channel == beacon->channel && known->pan == beacon->pan && known->src_short == beacon->src_short &&
		    memcmp(known->epid, beacon->epid, 8) == 0) {
			return;
		}
	}
	if (*args->count < args->max) {
		args->out[(*args->count)++] = *beacon;
	}
}

static int active_scan_job(struct zb_mac *mac, void *arg)
{
	static const uint16_t any = 0xFFFF;
	struct ascan_args *args = arg;
	uint32_t dwell = scan_ms(args->exp);
	int ret = 0;

	*args->count = 0;
	/* Frames received from here to the end of the restore are scan traffic, not the network's. */
	atomic_set(&mac->scanning, 1);
	/* Promiscuous (every beacon, whatever PAN) and no auto ACK: only for the scan. */
	ret = mac->radio->set_ids(mac->rctx, any, any, mac->eui);
	ret |= mac->radio->set_mode(mac->rctx, false, true);
	for (uint8_t channel = 11; channel <= 26 && ret == 0; channel++) {
		struct zb_mac_rx_item rx_item;
		uint8_t req[8];
		int64_t end;

		if ((args->mask & BIT(channel)) == 0U) {
			continue;
		}
		ret = mac->radio->set_channel(mac->rctx, channel);
		ret |= mac->radio->start(mac->rctx);
		k_msgq_purge(&mac->scanq);
		(void)tx_frame(mac, req, zb_mac_build_beacon_req(req, mac->dsn++), false);
		end = k_uptime_get() + dwell;
		for (int64_t left = dwell; left > 0; left = end - k_uptime_get()) {
			struct zb_mac_hdr hdr;
			struct zb_beacon_info beacon;

			if (k_msgq_get(&mac->scanq, &rx_item, K_MSEC(left)) != 0) {
				break;
			}
			if (zb_mac_parse(rx_item.f, rx_item.n, &hdr) == 0 && hdr.type == ZB_FT_BEACON &&
			    zb_mac_parse_beacon(&hdr, &rx_item.f[hdr.len], rx_item.n - hdr.len, &beacon) == 0) {
				beacon.channel = channel;
				beacon.lqi = rx_item.lqi;
				beacon.rssi = rx_item.rssi;
				scan_add(args, &beacon);
			}
		}
	}
	if (restore_radio(mac) != 0) {
		ret = -EIO;
	}
	k_msgq_purge(&mac->scanq);
	atomic_set(&mac->scanning, 0);
	return ret != 0 ? -EIO : 0;
}

int zb_mac_active_scan(struct zb_mac *mac, uint32_t mask, uint8_t exp, struct zb_beacon_info *out,
		       size_t max, size_t *count)
{
	struct ascan_args args = {.mask = mask, .exp = exp, .out = out, .max = max, .count = count};

	if (exp > ZB_MAC_SCAN_EXP_MAX) {
		return -EINVAL;
	}
	return zb_mac_call(mac, active_scan_job, &args);
}

struct start_args {
	uint16_t pan;
	uint8_t channel;
	const struct zb_beacon_info *bcn;
};

static int start_job(struct zb_mac *mac, void *arg)
{
	struct start_args *args = arg;

	pending_flush(mac);
	mac->pan = args->pan;
	mac->channel = args->channel;
	mac->bcn = *args->bcn;
	mac->bcn.pan = args->pan;
	mac->bcn.src_short = 0x0000;
	mac->bcn.pan_coord = true;
	mac->bcn.stack_profile = 2;
	mac->bcn.proto_ver = 2;
	mac->bcn.depth = 0;
	mac->permit_until = 0;
	mac->started = true;
	return restore_radio(mac);
}

int zb_mac_start(struct zb_mac *mac, uint16_t pan, uint8_t channel, const struct zb_beacon_info *bcn)
{
	struct start_args args = {.pan = pan, .channel = channel, .bcn = bcn};

	return zb_mac_call(mac, start_job, &args);
}

static int stop_job(struct zb_mac *mac, void *arg)
{
	ARG_UNUSED(arg);
	mac->started = false;
	mac->permit_until = 0;
	pending_flush(mac);
	return restore_radio(mac);
}

int zb_mac_stop(struct zb_mac *mac)
{
	return zb_mac_call(mac, stop_job, NULL);
}

static int permit_job(struct zb_mac *mac, void *arg)
{
	uint8_t seconds = *(uint8_t *)arg;

	mac->permit_until = seconds == 0U ? 0 : seconds == 0xFFU ? INT64_MAX : k_uptime_get() + seconds * 1000LL;
	return 0;
}

int zb_mac_permit(struct zb_mac *mac, uint8_t seconds)
{
	return zb_mac_call(mac, permit_job, &seconds);
}

bool zb_mac_permit_open(struct zb_mac *mac)
{
	return permit_open(mac);
}

struct cap_args {
	bool router, ed;
};

static int cap_job(struct zb_mac *mac, void *arg)
{
	struct cap_args *args = arg;

	mac->bcn.router_cap = args->router;
	mac->bcn.ed_cap = args->ed;
	return 0;
}

int zb_mac_set_capacity(struct zb_mac *mac, bool router_cap, bool ed_cap)
{
	struct cap_args args = {.router = router_cap, .ed = ed_cap};

	return zb_mac_call(mac, cap_job, &args);
}

struct net_args {
	const uint8_t *epid;
	uint8_t upd;
};

static int net_job(struct zb_mac *mac, void *arg)
{
	struct net_args *args = arg;

	memcpy(mac->bcn.epid, args->epid, 8);
	mac->bcn.upd = args->upd;
	return 0;
}

int zb_mac_set_network(struct zb_mac *mac, const uint8_t epid[8], uint8_t upd)
{
	struct net_args args = {.epid = epid, .upd = upd};

	return zb_mac_call(mac, net_job, &args);
}

static int txpower_job(struct zb_mac *mac, void *arg)
{
	mac->txpower = *(int8_t *)arg;
	mac->txpower_set = true;
	/* Reaches the hardware at the next start(), which a running network does now. */
	return mac->started ? restore_radio(mac) : mac->radio->set_txpower(mac->rctx, mac->txpower);
}

int zb_mac_set_txpower(struct zb_mac *mac, int8_t dbm)
{
	return zb_mac_call(mac, txpower_job, &dbm);
}

static int eui_job(struct zb_mac *mac, void *arg)
{
	memcpy(mac->eui, arg, 8);
	return 0;
}

int zb_mac_set_eui(struct zb_mac *mac, const uint8_t eui[8])
{
	uint8_t copy[8];

	memcpy(copy, eui, 8);
	return zb_mac_call(mac, eui_job, copy);
}

struct data_args {
	uint16_t dst;
	const uint8_t *payload;
	size_t n;
	bool ar;
};

static int data_job(struct zb_mac *mac, void *arg)
{
	struct data_args *args = arg;
	uint8_t frame[ZB_MAC_MAX_FRAME];
	size_t frame_len;

	if (!mac->started || args->n > ZB_MAC_MAX_FRAME - 9U) {
		return -EINVAL;
	}
	frame_len = zb_mac_build_data(frame, mac->dsn++, mac->pan, args->dst, 0x0000, args->ar, args->payload, args->n);
	return tx_frame(mac, frame, frame_len, args->ar);
}

int zb_mac_send_data(struct zb_mac *mac, uint16_t dst_short, const uint8_t *payload, size_t payload_len,
		     bool ack_request)
{
	struct data_args args = {.dst = dst_short, .payload = payload, .n = payload_len, .ar = ack_request};

	return zb_mac_call(mac, data_job, &args);
}
