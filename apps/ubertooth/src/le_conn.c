/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * BLE connection following state machine, see le_conn.h. The model: event ev has a
 * predicted master anchor `anchor`; the sniffer listens in [anchor - w, anchor + spread + w]
 * where w grows with the time since the master's timing was last observed (the sleep
 * clock accuracy of the CONNECT_REQ plus our own), and `spread` is the transmit window of
 * the first event or of a connection update instant. The first packet of an event is the
 * master's; a pair of packets 150 us apart proves it.
 *
 * The logic is ported from the Project Ubertooth firmware (bluetooth_rxtx.c, Copyright
 * 2010-2013 Michael Ossmann and 2011-2013 Dominic Spill; le_phy.c, Copyright 2017 Mike Ryan),
 * released under the GPL version 2 or later.
 */

#include <string.h>

#include <esp_sdr/esp_sdr_place.h>

#include "le_conn.h"

#define ADV_AA       0x8E89BED6U
#define ADV_CRC_INIT 0x555555U

#define CONNECT_REQ_TYPE 5U
#define CONNECT_REQ_LEN  34U

/* The master's sleep clock accuracy field of the CONNECT_REQ, in ppm. */
static const uint16_t sca_ppm[8] = {500, 250, 150, 100, 75, 50, 30, 20};

static inline unsigned int le16(const uint8_t *bytes)
{
	return (unsigned int)bytes[0] | ((unsigned int)bytes[1] << 8);
}

static inline uint32_t le24(const uint8_t *bytes)
{
	return (uint32_t)le16(bytes) | ((uint32_t)bytes[2] << 16);
}

static inline uint32_t le32(const uint8_t *bytes)
{
	return le24(bytes) | ((uint32_t)bytes[3] << 24);
}

static uint16_t chan_mhz(unsigned int idx)
{
	if (idx < 11U) {
		return (uint16_t)(2404U + 2U * idx);
	}
	if (idx < 37U) {
		return (uint16_t)(2428U + 2U * (idx - 11U));
	}
	return idx == 37U ? 2402U : (idx == 38U ? 2426U : 2480U);
}

/* ---- channel map and selection ---- */

static void chm_set(struct le_conn_chm *chan_map, const uint8_t *bytes)
{
	unsigned int i, j;

	memcpy(chan_map->map, bytes, 5);
	chan_map->map[4] &= 0x1fU; /* channels 37 to 39 do not exist in the map */
	chan_map->n = 0;
	for (i = 0; i < 5U; i++) {
		for (j = 0; j < 8U; j++) {
			chan_map->n = (uint8_t)(chan_map->n + ((chan_map->map[i] >> j) & 1U));
		}
	}
}

static inline bool chm_used(const struct le_conn_chm *chan_map, unsigned int channel)
{
	return ((chan_map->map[channel >> 3] >> (channel & 7U)) & 1U) != 0U;
}

/* The k-th (from 0) channel in use. */
static unsigned int chm_nth(const struct le_conn_chm *chan_map, unsigned int k)
{
	unsigned int channel;

	for (channel = 0; channel < 37U; channel++) {
		if (chm_used(chan_map, channel)) {
			if (k == 0U) {
				return channel;
			}
			k--;
		}
	}
	return 0;
}

static uint16_t csa2_perm(uint16_t value)
{
	value = (uint16_t)(((value & 0xf0f0U) >> 4) | ((value & 0x0f0fU) << 4));
	value = (uint16_t)(((value & 0xccccU) >> 2) | ((value & 0x3333U) << 2));
	value = (uint16_t)(((value & 0xaaaaU) >> 1) | ((value & 0x5555U) << 1));
	return value;
}

uint16_t le_conn_csa2_prn(uint16_t counter, uint32_t access_addr)
{
	uint16_t cid = (uint16_t)((access_addr >> 16) ^ access_addr);
	uint16_t perm = counter ^ cid;
	unsigned int i;

	for (i = 0; i < 3U; i++) {
		perm = csa2_perm(perm);
		perm = (uint16_t)(17U * perm + cid);
	}
	return perm ^ cid;
}

unsigned int le_conn_chan_idx(const struct le_conn *conn, uint32_t event_counter)
{
	unsigned int unmapped;

	if (conn->csa2) {
		uint16_t prn = le_conn_csa2_prn((uint16_t)event_counter, conn->aa);

		unmapped = prn % 37U;
		if (chm_used(&conn->chm, unmapped)) {
			return unmapped;
		}
		return chm_nth(&conn->chm, ((uint32_t)conn->chm.n * prn) >> 16);
	}
	unmapped = (unsigned int)((conn->unmapped0 + (uint64_t)(uint32_t)(event_counter - conn->ev0) * conn->hop) % 37U);
	if (chm_used(&conn->chm, unmapped)) {
		return unmapped;
	}
	return chm_nth(&conn->chm, unmapped % conn->chm.n);
}

/* ---- actions ---- */

static struct le_conn_action act_adv(struct le_conn *conn, enum le_conn_reason reason)
{
	struct le_conn_action action;

	memset(&action, 0, sizeof(action));
	conn->state = LE_CONN_ADV;
	conn->cur_mhz = conn->cfg.adv_mhz;
	action.act = LE_ACT_ADV;
	action.reason = (uint8_t)reason;
	action.mhz = conn->cfg.adv_mhz;
	action.aa = ADV_AA;
	action.crc_init = ADV_CRC_INIT;
	return action;
}

static inline uint64_t max64(uint64_t first, uint64_t second)
{
	return first > second ? first : second;
}

/* Listening window of the planned event: the packet start lies in [*lo, *hi]. */
static void window(const struct le_conn *conn, uint64_t *low_ticks, uint64_t *high_ticks, uint64_t *ww_out)
{
	uint64_t elapsed = conn->anchor > conn->ref_t ? conn->anchor - conn->ref_t : 0U;
	uint64_t widening_ticks = elapsed * conn->ppm / 1000000U + conn->cfg.jitter_ticks;
	uint64_t half = conn->interval / 2U;
	uint64_t cap = half > 20000U ? half - 10000U : half / 2U; /* stay clear of the next event */
	uint64_t early;

	if (widening_ticks > cap) {
		widening_ticks = max64(cap, conn->cfg.jitter_ticks);
	}
	early = widening_ticks + conn->cfg.pre_ticks;
	if (conn->anchored && !conn->verified) {
		early += conn->cfg.guard_ticks; /* the anchor may be the slave's packet */
	}
	*low_ticks = conn->anchor > early ? conn->anchor - early : 0U;
	*high_ticks = conn->anchor + conn->spread + widening_ticks;
	if (ww_out != NULL) {
		*ww_out = widening_ticks;
	}
}

/* Move the plan to the next event, applying the instants that fall on it. */
static void advance(struct le_conn *conn)
{
	uint32_t next = conn->ev + 1U;

	if (conn->upd_pending && conn->counter_known && (uint16_t)next == conn->upd_instant) {
		conn->anchor += conn->interval + conn->upd_offset;
		conn->interval = conn->upd_interval;
		conn->timeout = conn->upd_timeout;
		conn->spread = conn->upd_size;
		conn->anchored = false;
		conn->upd_pending = false;
		conn->stats.updates++;
	} else {
		conn->anchor += conn->interval;
	}
	if (conn->chm_pending && conn->counter_known && (uint16_t)next == conn->chm_instant) {
		conn->chm = conn->chm_new;
		conn->chm_pending = false;
		conn->stats.chm_updates++;
	}
	if (conn->phy_pending && conn->counter_known && (uint16_t)next == conn->phy_instant) {
		conn->phy_pending = false;
		conn->phy_lost = true;
	}
	conn->ev = next;
}

/* Plan the radio for the planned event, skipping events the retune cannot reach. */
static struct le_conn_action plan(struct le_conn *conn, uint64_t now)
{
	uint64_t free_t = max64(now, conn->radio_free);
	uint32_t skipped = 0;
	struct le_conn_action action;

	for (;;) {
		unsigned int idx;

		if (conn->phy_lost) {
			return act_adv(conn, LE_REASON_PHY);
		}
		idx = le_conn_chan_idx(conn, conn->ev);
		uint16_t mhz = chan_mhz(idx);
		uint64_t low_ticks, high_ticks;
		bool same = mhz == conn->cur_mhz;

		window(conn, &low_ticks, &high_ticks, NULL);
		if (free_t + (same ? 0U : conn->cfg.retune_ticks) <= low_ticks) {
			memset(&action, 0, sizeof(action));
			action.act = LE_ACT_TUNE;
			action.mhz = mhz;
			action.aa = conn->aa;
			action.crc_init = conn->crc_init;
			action.event = (uint16_t)conn->ev;
			action.skipped = skipped;
			action.t_listen = low_ticks;
			action.t_retune = same ? low_ticks : max64(free_t, low_ticks - conn->cfg.retune_ticks);
			action.t_end = high_ticks + conn->cfg.detect_ticks + conn->cfg.slave_ticks;
			conn->deadline = action.t_end;
			conn->cur_mhz = mhz;
			conn->npk = 0;
			conn->stats.planned++;
			return action;
		}
		if (++skipped > conn->cfg.max_skip) {
			return act_adv(conn, LE_REASON_TOO_FAST);
		}
		conn->stats.skipped++;
		advance(conn);
	}
}

/* ---- events ---- */

static bool gap_ok(uint64_t end_prev, uint64_t t_next)
{
	uint64_t gap = t_next > end_prev ? t_next - end_prev : 0U;

	return gap + 150U >= LE_T_IFS_TICKS && gap <= LE_T_IFS_TICKS + 150U;
}

/* The planned event is over: take its anchor, check the supervision timer, plan the next. */
static struct le_conn_action close_event(struct le_conn *conn, uint64_t now)
{
	if (conn->npk > 0U) {
		uint64_t low_ticks, high_ticks;
		bool pair = conn->npk >= 2U && gap_ok(conn->pk[0].end, conn->pk[1].t);
		bool master;

		window(conn, &low_ticks, &high_ticks, NULL);
		master = pair || (conn->pk[0].t >= low_ticks && conn->pk[0].t <= high_ticks);
		if (master) {
			conn->anchor = conn->pk[0].t;
			conn->ref_t = conn->pk[0].t;
			conn->spread = 0;
			if (!conn->anchored) {
				conn->anchored = true;
				conn->verified = pair;
			}
			conn->state = LE_CONN_TRACK;
		}
		if (pair) {
			conn->verified = true;
		}
		conn->stats.followed++;
	} else {
		conn->stats.missed++;
	}
	conn->radio_free = now;
	if (conn->terminating) {
		return act_adv(conn, LE_REASON_TERMINATE);
	}
	if (conn->state == LE_CONN_FIRST ? now > conn->first_deadline
				      : now > conn->last_valid + conn->timeout) {
		return act_adv(conn, LE_REASON_TIMEOUT);
	}
	advance(conn);
	return plan(conn, now);
}

/* LL control PDUs that move the schedule. */
static void control_pdu(struct le_conn *conn, const struct le_conn_pkt *pkt)
{
	const uint8_t *data = pkt->pdu;
	uint8_t len = data[1];

	if ((data[0] & 0x03U) != 0x03U || len == 0U || conn->encrypted || pkt->len < 3U) {
		return;
	}
	switch (data[2]) {
	case 0x00: /* LL_CONNECTION_UPDATE_IND */
		if (len == 12U && pkt->len >= 14U && conn->counter_known) {
			unsigned int interval = le16(&data[6]), timeout = le16(&data[10]);
			uint16_t instant = (uint16_t)le16(&data[12]);
			uint16_t ahead = (uint16_t)(instant - (uint16_t)conn->ev);

			if (interval >= 6U && interval <= 3200U && timeout >= 10U &&
			    timeout <= 3200U && le16(&data[4]) <= interval && ahead >= 1U &&
			    ahead < 0x8000U) {
				conn->upd_size = (uint64_t)data[3] * LE_TICKS_PER_UNIT;
				conn->upd_offset = (uint64_t)le16(&data[4]) * LE_TICKS_PER_UNIT;
				conn->upd_interval = (uint64_t)interval * LE_TICKS_PER_UNIT;
				conn->upd_timeout = (uint64_t)timeout * LE_TICKS_PER_10MS;
				conn->upd_instant = instant;
				conn->upd_pending = true;
			}
		}
		break;
	case 0x01: /* LL_CHANNEL_MAP_IND */
		if (len == 8U && pkt->len >= 10U && conn->counter_known) {
			uint16_t instant = (uint16_t)le16(&data[8]);
			uint16_t ahead = (uint16_t)(instant - (uint16_t)conn->ev);
			struct le_conn_chm chan_map;

			chm_set(&chan_map, &data[3]);
			if (chan_map.n >= 2U && ahead >= 1U && ahead < 0x8000U) {
				conn->chm_new = chan_map;
				conn->chm_instant = instant;
				conn->chm_pending = true;
			}
		}
		break;
	case 0x02: /* LL_TERMINATE_IND */
		if (len == 2U) {
			conn->terminating = true;
		}
		break;
	case 0x05: /* LL_START_ENC_REQ: everything after is encrypted */
		conn->encrypted = true;
		break;
	case 0x18: /* LL_PHY_UPDATE_IND: LE 2M and Coded cannot be followed (0: no change, 1: 1M) */
		if (len == 5U && pkt->len >= 7U && conn->counter_known && (data[3] > 1U || data[4] > 1U)) {
			uint16_t instant = (uint16_t)le16(&data[5]);
			uint16_t ahead = (uint16_t)(instant - (uint16_t)conn->ev);

			if (ahead >= 1U && ahead < 0x8000U) {
				conn->phy_instant = instant;
				conn->phy_pending = true;
			}
		}
		break;
	default:
		break;
	}
}

static struct le_conn_action start_connect(struct le_conn *conn, const struct le_conn_pkt *pkt,
					   uint64_t now)
{
	const uint8_t *data = pkt->pdu;
	unsigned int win_size = data[21], win_offset = le16(&data[22]), interval = le16(&data[24]);
	unsigned int latency = le16(&data[26]), timeout = le16(&data[28]), hop = data[35] & 0x1fU;
	struct le_conn_chm chan_map;
	uint64_t connect_end = pkt->t + LE_PKT_TICKS(CONNECT_REQ_LEN);

	chm_set(&chan_map, &data[30]);
	/* the limits of Core Vol 6 Part B 2.3.3.1 */
	if (interval < 6U || interval > 3200U || win_offset > interval || win_size < 1U ||
	    win_size > 8U || win_size > interval - 1U || timeout < 10U || timeout > 3200U ||
	    latency > 499U || chan_map.n < 2U || hop == 0U) {
		return act_adv(conn, LE_REASON_BAD_PARAMS);
	}
	memset(&conn->chm_new, 0, sizeof(conn->chm_new));
	conn->csa2 = (data[0] & 0x20U) != 0U;
	conn->aa = le32(&data[14]);
	conn->crc_init = le24(&data[18]);
	conn->hop = (uint8_t)hop;
	conn->ev0 = 0;
	conn->unmapped0 = (uint8_t)(hop % 37U);
	conn->chm = chan_map;
	conn->chm_pending = false;
	conn->upd_pending = false;
	conn->terminating = false;
	conn->encrypted = false;
	conn->phy_pending = false;
	conn->phy_lost = false;
	conn->counter_known = true;
	conn->ppm = sca_ppm[data[35] >> 5] + (uint32_t)conn->cfg.own_ppm;
	conn->interval = (uint64_t)interval * LE_TICKS_PER_UNIT;
	conn->timeout = (uint64_t)timeout * LE_TICKS_PER_10MS;
	conn->spread = (uint64_t)win_size * LE_TICKS_PER_UNIT;
	/* transmitWindowDelay 1.25 ms after the CONNECT_REQ, then WinOffset */
	conn->anchor = connect_end + LE_TICKS_PER_UNIT + (uint64_t)win_offset * LE_TICKS_PER_UNIT;
	conn->ref_t = connect_end;
	conn->last_valid = connect_end;
	conn->first_deadline = conn->anchor + conn->spread + 6U * conn->interval;
	conn->anchored = false;
	conn->verified = false;
	conn->ev = 0;
	conn->radio_free = max64(now, connect_end);
	conn->cur_mhz = pkt->mhz;
	conn->state = LE_CONN_FIRST;
	conn->stats.connects++;
	return plan(conn, now);
}

/* ---- API ---- */

void le_conn_cfg_default(struct le_conn_cfg *cfg)
{
	cfg->retune_ticks = 40U * 1000U; /* 4 ms */
	cfg->pre_ticks = 20U * LE_TICKS_PER_US;
	cfg->jitter_ticks = 32U * LE_TICKS_PER_US;
	cfg->detect_ticks = 64U * LE_TICKS_PER_US; /* preamble and AA take 40 us */
	cfg->slave_ticks = 240U * LE_TICKS_PER_US; /* empty packet and T_IFS: 230 us */
	cfg->ifs_slack = 40U * LE_TICKS_PER_US;
	cfg->guard_ticks = 300U * LE_TICKS_PER_US;
	cfg->promisc_timeout = 50U * 1000U * 1000U; /* 5 s */
	cfg->own_ppm = 50;
	cfg->adv_mhz = 2402;
	cfg->max_skip = 64;
	cfg->connect_crc = true;
}

void le_conn_init(struct le_conn *conn, const struct le_conn_cfg *cfg)
{
	memset(conn, 0, sizeof(*conn));
	if (cfg != NULL) {
		conn->cfg = *cfg;
	} else {
		le_conn_cfg_default(&conn->cfg);
	}
	conn->state = LE_CONN_ADV;
	conn->cur_mhz = conn->cfg.adv_mhz;
}

ESP_SDR_CODE(EVENT, le_conn_packet)
struct le_conn_action le_conn_packet(struct le_conn *conn, const struct le_conn_pkt *pkt, uint64_t now)
{
	struct le_conn_action action;
	uint8_t plen;
	uint64_t end;
	bool more_data;

	memset(&action, 0, sizeof(action));
	if (conn->state == LE_CONN_ADV) {
		if (pkt->len >= 36U && (pkt->pdu[0] & 0x0fU) == CONNECT_REQ_TYPE &&
		    pkt->pdu[1] == CONNECT_REQ_LEN && (pkt->crc_ok || !conn->cfg.connect_crc)) {
			return start_connect(conn, pkt, now);
		}
		return action;
	}
	if (pkt->mhz != conn->cur_mhz || pkt->len < 2U) {
		conn->stats.stale++;
		return action;
	}
	if (!pkt->crc_ok) {
		conn->stats.bad_crc++;
		return action;
	}
	plen = pkt->pdu[1];
	end = pkt->t + LE_PKT_TICKS(plen);
	more_data = ((pkt->pdu[0] >> 4) & 1U) != 0U;
	if (conn->npk < 4U) {
		conn->pk[conn->npk].t = pkt->t;
		conn->pk[conn->npk].end = end;
		conn->pk[conn->npk].md = more_data;
	}
	if (conn->npk < 255U) {
		conn->npk++;
	}
	conn->last_valid = pkt->t;
	conn->stats.packets++;
	control_pdu(conn, pkt);
	/* An exchange is a packet of each side; the event goes on while either has more data. */
	if ((conn->npk & 1U) == 0U && conn->npk <= 4U && !conn->pk[conn->npk - 1U].md &&
	    !conn->pk[conn->npk - 2U].md) {
		return close_event(conn, now);
	}
	if ((conn->npk & 1U) == 0U && conn->npk > 4U && !more_data) {
		return close_event(conn, now); /* long events: judge by the last packet only */
	}
	conn->deadline = end + LE_T_IFS_TICKS + conn->cfg.ifs_slack + conn->cfg.detect_ticks;
	action.act = LE_ACT_WAIT;
	action.mhz = conn->cur_mhz;
	action.aa = conn->aa;
	action.crc_init = conn->crc_init;
	action.t_end = conn->deadline;
	return action;
}

ESP_SDR_CODE(CHUNK, le_conn_tick)
struct le_conn_action le_conn_tick(struct le_conn *conn, uint64_t now)
{
	struct le_conn_action none;

	if (conn->state == LE_CONN_ADV || now < conn->deadline) {
		memset(&none, 0, sizeof(none));
		return none;
	}
	return close_event(conn, now);
}

struct le_conn_action le_conn_cancel(struct le_conn *conn)
{
	return act_adv(conn, LE_REASON_CANCEL);
}

struct le_conn_action le_conn_start_known(struct le_conn *conn, const struct le_conn_known *k,
					  uint64_t now)
{
	static const uint8_t all[5] = {0xff, 0xff, 0xff, 0xff, 0x1f};

	if (k->interval < 6U || k->interval > 3200U || k->hop == 0U || k->chan_idx > 36U) {
		return act_adv(conn, LE_REASON_BAD_PARAMS);
	}
	conn->csa2 = false;
	conn->aa = k->aa;
	conn->crc_init = k->crc_init;
	conn->hop = k->hop;
	conn->ev0 = 0;
	conn->unmapped0 = k->chan_idx;
	chm_set(&conn->chm, all);
	conn->chm_pending = false;
	conn->upd_pending = false;
	conn->terminating = false;
	conn->encrypted = false;
	conn->phy_pending = false;
	conn->phy_lost = false;
	conn->counter_known = false;
	conn->ppm = sca_ppm[0] + (uint32_t)conn->cfg.own_ppm;
	conn->interval = (uint64_t)k->interval * LE_TICKS_PER_UNIT;
	conn->timeout = max64(conn->cfg.promisc_timeout, 10U * conn->interval);
	conn->spread = 0;
	conn->ev = 0;
	conn->anchor = k->t;
	conn->ref_t = k->t;
	conn->last_valid = k->t;
	conn->anchored = true;
	conn->verified = false;
	conn->radio_free = max64(now, k->t);
	conn->cur_mhz = chan_mhz(k->chan_idx);
	conn->state = LE_CONN_TRACK;
	conn->stats.connects++;
	advance(conn);
	return plan(conn, now);
}
