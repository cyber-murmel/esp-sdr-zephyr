/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The BLE receive modes on the 4 MS/s stream (ubt_rx_sess):
 *  - MODE_BT_FOLLOW_LE: the packets of one advertising channel (ubertooth-btle -n); with
 *    following on (-f) a CONNECT_IND sends the radio after the connection (le_conn), back to
 *    the advertising channel when it ends;
 *  - MODE_BT_PROMISC_LE (-p): the access address of a connection on a data channel, its
 *    CRCInit, interval and hop increment (ubt_promisc), then the connection is followed like
 *    one from a CONNECT_IND; when it ends the search starts over (upstream's bt_promisc_le()).
 * The demodulator, the packet finder and the planning run on the mode thread; a retune stops the
 * stream for 3 to 4 ms, so connection events the retune cannot reach are passed over (le_conn).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <esp_sdr/esp_sdr_place.h>

#include "le_conn.h"
#include "ubt_le.h"
#include "ubt_mode.h"
#include "ubt_radio.h"
#include "ubt_rssi.h"
#include "ubt_rx_sess.h"

LOG_MODULE_DECLARE(ubt_mode);

/* The squelch opens this far above the noise floor (0.5 dB units) and closes 3 dB under that. */
#define SQUELCH_MARGIN 14U
#define SQUELCH_HOLD   16U

/* The noise floor is measured over this many samples before the squelch is set. */
#define FLOOR_SAMPLES 120000U

/* Promiscuous mode starts on this data channel when the one set is not a data channel. */
#define PROMISC_DEFAULT_MHZ 2440U

/* Packets of one poll handed to le_conn (a 64 us chunk holds two at most). */
#define CONN_PKTS 4U

/*
 * Margin on the measured retune time (tune request to the stream's first sample) that le_conn
 * plans with, and its floor: the time stamps of the stream are exact, the start is not.
 */
#define RETUNE_MARGIN_TICKS (500U * LE_TICKS_PER_US)
#define RETUNE_MIN_TICKS    (4500U * LE_TICKS_PER_US)

/* Longest sleep while waiting for a planned retune (stays responsive to requests). */
#define WAIT_SLICE_MS 20

struct conn_pkt {
	struct le_conn_pkt p;
	uint8_t pdu[UBT_LE_USB_BODY];
};

struct le_run {
	struct ubt_dev *d;
	struct ubt_rx_sess *s;
	uint8_t mode;
	bool follow;
	uint16_t adv_mhz;
	uint8_t squelch;
	struct le_conn conn;
	struct ubt_promisc pm;
	/* A retune le_conn planned and its time. */
	bool tune_pending;
	struct le_conn_action pending;
	uint8_t npk;
	struct conn_pkt pk[CONN_PKTS];
	uint32_t follows, ended[LE_REASON_PHY + 1];
	/* The clip guard (ubt_rx_gain UBT_RX_GAIN_GUARD) and the noise floor at each of its levels. */
	bool guard;
	struct esp_sdr_gain_guard gg;
	uint8_t floors[UBT_GUARD_LEVELS];
	uint32_t level_changes;
};

/* Per packet state only: ordinary internal RAM (place.h; the high region holds the session). */
static ESP_SDR_DATA_F(STATE, run, NOINIT) struct le_run run;

ESP_SDR_CODE(EVENT, clk_of_sample)
static uint32_t clk_of_sample(void *ctx, uint32_t sample_index)
{
	/* Not ctx: the finder passes le->ctx, which promiscuous mode takes over for its emit hook. */
	struct le_run *lrun = &run;
	uint8_t high;

	ARG_UNUSED(ctx);
	uint32_t clk;

	ubt_rx_sess_split(lrun->s, sample_index, &high, &clk);
	return clk;
}

ESP_SDR_CODE(EVENT, time_of_sample)
static uint64_t time_of_sample(void *ctx, uint32_t sample_index)
{
	struct le_run *lrun = ctx;

	return ubt_rx_sess_t100(lrun->s, sample_index);
}

/* Every packet of the finder: to the host, and to le_conn when following. */
ESP_SDR_CODE(EVENT, emit_pkt)
static void emit_pkt(void *ctx, const usb_pkt_rx *pkt)
{
	struct le_run *lrun = ctx;
	const struct ubt_le_info *info = &lrun->s->le.info;
	struct conn_pkt *slot;

	ubt_rx_sess_emit(lrun->d, pkt);
	if (!lrun->follow || lrun->npk >= CONN_PKTS) {
		return;
	}
	slot = &lrun->pk[lrun->npk++];
	slot->p.mhz = lrun->s->le.mhz;
	slot->p.t = ubt_rx_sess_t100(lrun->s, info->t_start);
	slot->p.len = info->pdu_len < UBT_LE_USB_BODY ? info->pdu_len : (uint16_t)UBT_LE_USB_BODY;
	slot->p.crc_ok = info->crc_ok;
	memcpy(slot->pdu, &pkt->data[4], slot->p.len);
	slot->p.pdu = slot->pdu;
}

static void apply_squelch(struct le_run *lrun)
{
	gfsk_demod_set_squelch(&lrun->s->dm, lrun->squelch, SQUELCH_HOLD, false);
}

/* The stream needs a tune for the guard's level (its gain differs from the running one's). */
static bool level_stale(const struct le_run *lrun)
{
	return lrun->guard && lrun->s->gain != ubt_guard_gain[lrun->gg.level];
}

/* Tune to @p mhz; under the guard at its level, with that level's squelch and RSSI calibration. */
static int tune(struct le_run *lrun, uint16_t mhz)
{
	if (lrun->guard) {
		unsigned int level = lrun->gg.level;

		lrun->s->gain = ubt_guard_gain[level];
		lrun->squelch = (uint8_t)MIN(255U, lrun->floors[level] + SQUELCH_MARGIN);
		apply_squelch(lrun);
		ubt_rssi_set_cal(UBT_RSSI_K_DEFAULT + ubt_guard_drop_x2[level]);
	}
	return ubt_rx_sess_tune(lrun->s, mhz);
}

/* Listen on @p mhz for @p access_addr and @p crc_init. */
static int listen(struct le_run *lrun, uint16_t mhz, uint32_t access_addr, uint32_t crc_init)
{
	struct ubt_le *ble = &lrun->s->le;
	int ret = 0;

	if (mhz != lrun->s->mhz || !ubt_radio_rx_running() || level_stale(lrun)) {
		ret = tune(lrun, mhz);
	}
	(void)ubt_le_set_channel(ble, mhz);
	ubt_le_set_aa(ble, access_addr);
	ubt_le_set_crc_init(ble, crc_init);
	/* le_conn plans with the slowest retune seen. */
	lrun->conn.cfg.retune_ticks = MAX(RETUNE_MIN_TICKS, lrun->s->tune_max + RETUNE_MARGIN_TICKS);
	return ret;
}

static int listen_adv(struct le_run *lrun)
{
	return listen(lrun, lrun->adv_mhz, UBT_LE_ADV_AA, UBT_LE_ADV_CRC_INIT);
}

static int promisc_restart(struct le_run *lrun)
{
	struct ubt_le *ble = &lrun->s->le;
	uint16_t mhz = lrun->pm.scan_mhz;
	int ret = tune(lrun, mhz);

	ubt_promisc_start(&lrun->pm, mhz);
	ubt_le_set_crc_verify(ble, false);
	return ret;
}

static const char *const reason_str[] = {
	"none", "cancelled", "timeout", "terminated", "too fast", "bad parameters", "PHY change",
};

/* Carry out le_conn's plan. Returns false when the radio cannot be had. */
static bool apply(struct le_run *lrun, const struct le_conn_action *action)
{
	switch (action->act) {
	case LE_ACT_TUNE:
		if (action->mhz == lrun->s->mhz && ubt_radio_rx_running() && !level_stale(lrun)) {
			/* The same channel: nothing to retune, the finder keeps its state. */
			ubt_le_set_aa(&lrun->s->le, action->aa);
			ubt_le_set_crc_init(&lrun->s->le, action->crc_init);
			return true;
		}
		lrun->pending = *action;
		lrun->tune_pending = true;
		return true;
	case LE_ACT_ADV:
		lrun->tune_pending = false;
		if (action->reason <= LE_REASON_PHY) {
			lrun->ended[action->reason]++;
		}
		LOG_INF("connection %08x no longer followed: %s (%u events, %u missed, %u skipped)",
			lrun->conn.aa, reason_str[action->reason <= LE_REASON_PHY ? action->reason : 0],
			lrun->conn.stats.followed, lrun->conn.stats.missed, lrun->conn.stats.skipped);
		if (lrun->mode == MODE_BT_PROMISC_LE) {
			lrun->follow = false;
			return promisc_restart(lrun) == 0;
		}
		return listen_adv(lrun) == 0;
	default:
		return true;
	}
}

/* Wait for the planned retune's time, then retune. False if the mode is to end meanwhile. */
static bool do_pending_tune(struct le_run *lrun)
{
	struct ubt_dev *dev = lrun->d;
	const struct le_conn_action *action = &lrun->pending;

	for (;;) {
		uint64_t wall = ubt_rx_sess_wall(lrun->s);

		if (dev->requested_mode != lrun->mode || dev->cancel_follow) {
			return false;
		}
		if (wall >= action->t_retune) {
			break;
		}
		if (action->t_retune - wall > (uint64_t)WAIT_SLICE_MS * 10000U) {
			k_sleep(K_MSEC(WAIT_SLICE_MS));
			continue;
		}
		ubt_rx_sess_wait_until(lrun->s, action->t_retune);
	}
	lrun->tune_pending = false;
	return listen(lrun, action->mhz, action->aa, action->crc_init) == 0;
}

/* The packets of the last poll, then the time: le_conn's plan. */
static bool conn_step(struct le_run *lrun)
{
	uint64_t now;
	struct le_conn_action last = {0};

	/*
	 * Nothing for le_conn without a packet or a connection to tick. The time of the stream
	 * (64 bit divisions) cost some 800 cycles a poll, 3 a sample: on the advertising channel
	 * that margin decided whether the ring overflowed during the advertisement and the
	 * CONNECT_IND right behind it (2026-11-11: 3 of 24 CONNECT_INDs caught, 15 of 24 without).
	 */
	if (lrun->npk == 0U && !le_conn_following(&lrun->conn)) {
		return true;
	}
	now = ubt_rx_sess_now(lrun->s);

	for (uint8_t k = 0; k < lrun->npk; k++) {
		struct le_conn_action action = le_conn_packet(&lrun->conn, &lrun->pk[k].p, now);

		if (action.act != LE_ACT_NONE) {
			last = action;
		}
		if (action.act == LE_ACT_TUNE && lrun->conn.stats.connects != lrun->follows) {
			lrun->follows = lrun->conn.stats.connects;
			LOG_INF("following %08x, crc init %06x, interval %u us, hop %u%s", lrun->conn.aa,
				lrun->conn.crc_init, (unsigned int)(lrun->conn.interval / LE_TICKS_PER_US),
				lrun->conn.hop, lrun->conn.csa2 ? ", CSA #2" : "");
		}
	}
	lrun->npk = 0;
	if (last.act == LE_ACT_NONE && le_conn_following(&lrun->conn) && !ubt_le_busy(&lrun->s->le)) {
		last = le_conn_tick(&lrun->conn, now);
	}
	return apply(lrun, &last);
}

/* A configuration change from the host while sniffing on the advertising channel. */
static void le_config(struct le_run *lrun)
{
	struct ubt_dev *dev = lrun->d;
	struct ubt_le *ble = &lrun->s->le;
	uint16_t adv = dev->le_adv_channel;

	ubt_le_set_crc_verify(ble, dev->le.crc_verify);
	ubt_le_set_target_raw(ble, dev->le.target.set, dev->le.target.addr, dev->le.target.mask);
	if (lrun->mode != MODE_BT_FOLLOW_LE) {
		return;
	}
	lrun->follow = dev->le.follow;
	if (adv != lrun->adv_mhz && ubt_le_chan_idx(adv) >= 37U && ubt_le_chan_idx(adv) <= 39U) {
		/* SET_CHANNEL while sniffing: the advertising channel to listen on (and return to). */
		lrun->adv_mhz = adv;
		lrun->conn.cfg.adv_mhz = adv;
		if (!le_conn_following(&lrun->conn)) {
			(void)listen_adv(lrun);
		}
	}
}

/*
 * The helpers of le_run(), inlined into it: the mode is one hot loop and its steps stay in the
 * function's placement.
 */

/* Open the session and set up the finder and the connection tracker. False: the channel is no use. */
static ALWAYS_INLINE bool le_open(struct le_run *lrun, struct ubt_dev *dev, uint8_t mode, uint16_t *mhz)
{
	struct ubt_rx_sess *sess;
	struct le_conn_cfg cfg;

	memset(lrun, 0, sizeof(*lrun));
	lrun->d = dev;
	lrun->mode = mode;
	sess = ubt_rx_sess_open(dev, GFSK_BLE);
	lrun->s = sess;
	ubt_le_init(&sess->le, emit_pkt, clk_of_sample, ubt_rssi_raw, lrun);
	le_conn_cfg_default(&cfg);
	if (mode == MODE_BT_FOLLOW_LE) {
		if (ubt_le_chan_idx(*mhz) > 39U) {
			LOG_WRN("channel %u MHz is not a BLE channel", *mhz);
			dev->requested_mode = MODE_IDLE;
			return false;
		}
		lrun->follow = dev->le.follow;
	} else if (ubt_le_chan_idx(*mhz) > 36U) {
		/* Upstream jumps to a data channel when an odd one is set; any non data channel here. */
		*mhz = PROMISC_DEFAULT_MHZ;
	}
	lrun->adv_mhz = mode == MODE_BT_FOLLOW_LE && ubt_le_chan_idx(*mhz) >= 37U ? *mhz : 2402U;
	cfg.adv_mhz = lrun->adv_mhz;
	le_conn_init(&lrun->conn, &cfg);
	dev->cancel_follow = false;
	return true;
}

/*
 * The squelch follows the noise floor measured on this channel, for the whole mode. Under the
 * guard, at each of its levels (the lowest first, so the stream ends at the first). False if a
 * tune failed.
 */
static ALWAYS_INLINE bool le_measure_floors(struct le_run *lrun, uint16_t mhz, uint8_t *tracker)
{
	struct ubt_rx_sess *sess = lrun->s;

	lrun->guard = ubt_rx_gain == UBT_RX_GAIN_GUARD;
	esp_sdr_gain_guard_init(&lrun->gg, &ubt_guard_cfg, k_uptime_get());
	for (int guard_level = lrun->guard ? (int)UBT_GUARD_LEVELS - 1 : 0; guard_level >= 0; guard_level--) {
		if (lrun->guard) {
			sess->gain = ubt_guard_gain[guard_level];
		}
		if (ubt_rx_sess_tune(sess, mhz) != 0) {
			lrun->d->requested_mode = MODE_IDLE;
			return false;
		}
		lrun->floors[guard_level] = ubt_rx_sess_floor(sess, guard_level == 0 ? FLOOR_SAMPLES : FLOOR_SAMPLES / 2U, 400,
						 tracker);
	}
	return true;
}

/* Tune, set the squelch from the measured floor and start promiscuous mode's search. */
static ALWAYS_INLINE void le_arm(struct le_run *lrun, uint8_t mode, uint16_t mhz)
{
	struct ubt_rx_sess *sess = lrun->s;
	struct ubt_dev *dev = lrun->d;

	(void)ubt_le_set_channel(&sess->le, mhz);
	le_config(lrun);
	lrun->squelch = (uint8_t)MIN(255U, lrun->floors[0] + SQUELCH_MARGIN);
	apply_squelch(lrun);
	ubt_rssi_set_cal(UBT_RSSI_K_DEFAULT);

	if (mode == MODE_BT_PROMISC_LE) {
		ubt_promisc_init(&lrun->pm, &sess->le, emit_pkt, lrun);
		ubt_promisc_set_time(&lrun->pm, time_of_sample, lrun);
		if (dev->le.aa_set) {
			/* The host gave the access address (ubertooth-btle -p -a): CRCInit next. */
			dev->le.aa_set = false;
			ubt_promisc_start_aa(&lrun->pm, mhz, dev->le.access_address);
		} else {
			ubt_promisc_start(&lrun->pm, mhz);
		}
		ubt_le_set_crc_verify(&sess->le, false);
	}
}

static ALWAYS_INLINE void le_log_start(const struct le_run *lrun, uint8_t mode, uint16_t mhz, uint8_t tracker)
{
	const struct ubt_rx_sess *sess = lrun->s;

	LOG_INF("BLE %s on %u MHz, gain %d%s, noise floor pwr %u (tracker %u), squelch %u (%u "
		"samples lost measuring)",
		mode == MODE_BT_PROMISC_LE ? "promiscuous" : (lrun->follow ? "following" : "sniffing"),
		mhz, sess->gain, lrun->guard ? " (clip guard)" : "", lrun->floors[0], tracker, lrun->squelch,
		(unsigned int)sess->gap_samples);
	if (lrun->guard) {
		LOG_INF("clip guard floors: gain %u pwr %u, %u %u, %u %u, %u %u", ubt_guard_gain[0],
			lrun->floors[0], ubt_guard_gain[1], lrun->floors[1], ubt_guard_gain[2],
			lrun->floors[2], ubt_guard_gain[3], lrun->floors[3]);
	}
}

enum le_step {
	LE_PROCEED, /* go on with this pass of the loop */
	LE_NEXT,    /* start the next pass */
	LE_STOP,    /* leave the loop */
};

/* A changed config, a cancel from the host, a planned retune: handled before the stream. */
static ALWAYS_INLINE enum le_step le_pending(struct le_run *lrun, uint8_t mode, bool following,
					     uint32_t *cfg_seen)
{
	struct ubt_dev *dev = lrun->d;

	if (*cfg_seen != dev->cfg_gen) {
		*cfg_seen = dev->cfg_gen;
		le_config(lrun);
	}
	if (dev->cancel_follow) {
		dev->cancel_follow = false;
		if (following) {
			struct le_conn_action action = le_conn_cancel(&lrun->conn);

			if (!apply(lrun, &action)) {
				return LE_STOP;
			}
		}
		return LE_NEXT;
	}
	if (lrun->tune_pending) {
		if (!do_pending_tune(lrun) && dev->requested_mode != mode) {
			return LE_STOP;
		}
		return LE_NEXT;
	}
	return LE_PROCEED;
}

/* Promiscuous search: feed the finder, retune as it asks, follow the connection once found. */
static ALWAYS_INLINE bool le_promisc_step(struct le_run *lrun, const struct ubt_rx_poll *poll)
{
	struct ubt_rx_sess *sess = lrun->s;
	unsigned int want;

	if (poll->nsym != 0U) {
		(void)ubt_promisc_feed(&lrun->pm, sess->syms, poll->nsym);
	}
	want = ubt_promisc_take_retune(&lrun->pm);
	if (want == 0U) {
		want = ubt_promisc_tick(&lrun->pm, ubt_rx_sess_now(sess));
		if (want != 0U) {
			LOG_INF("promiscuous: connection %08x lost, searching again", lrun->pm.aa);
			want = ubt_promisc_take_retune(&lrun->pm);
		}
	}
	if (want != 0U && (want != sess->mhz || !ubt_radio_rx_running() || level_stale(lrun)) &&
	    tune(lrun, (uint16_t)want) != 0) {
		return false;
	}
	if (lrun->pm.phase == UBT_PM_DONE) {
		struct le_conn_known known = le_conn_known_from_promisc(&lrun->pm);
		struct le_conn_action action;

		lrun->follow = true;
		action = le_conn_start_known(&lrun->conn, &known, ubt_rx_sess_now(sess));
		if (!apply(lrun, &action)) {
			return false;
		}
	}
	return true;
}

/* The clip guard: a gain step; false if the retune it needed failed. */
static ALWAYS_INLINE bool le_guard_step(struct le_run *lrun, uint8_t mode)
{
	struct ubt_rx_sess *sess = lrun->s;

	if (!esp_sdr_gain_guard_update(&lrun->gg, k_uptime_get(), sess->le.stats.clipped, sess->le.stats.loud)) {
		return true;
	}
	lrun->level_changes++;
	LOG_INF("clip guard: gain %u", ubt_guard_gain[lrun->gg.level]);
	/*
	 * Following (and in promiscuous mode, which retunes by itself) the next tune takes the new
	 * gain; on the advertising channel the stream starts over at it now.
	 */
	return mode == MODE_BT_PROMISC_LE || le_conn_following(&lrun->conn) || lrun->tune_pending ||
	       listen(lrun, sess->mhz, sess->le.aa, sess->le.crc_init) == 0;
}

static ALWAYS_INLINE void le_log_stop(const struct le_run *lrun)
{
	const struct ubt_rx_sess *sess = lrun->s;

	LOG_INF("BLE receive stopped: %u hits, %u packets, %u bad CRC, %u of %u samples lost (%u "
		"gaps, %u restarts), demodulator %u cycles a sample, %u tunes (slowest %u us), "
		"%u connections followed (%u events, %u missed, %u skipped)",
		sess->le.stats.hits, sess->le.stats.packets, sess->le.stats.crc_bad,
		(unsigned int)sess->gap_samples, (unsigned int)(sess->dm_samples + sess->gap_samples),
		sess->gaps, sess->restarts, (unsigned int)(sess->dm_cycles / MAX(sess->dm_samples, 1U)), sess->tunes,
		sess->tune_max / LE_TICKS_PER_US,
		lrun->conn.stats.connects, lrun->conn.stats.followed, lrun->conn.stats.missed,
		lrun->conn.stats.skipped);
	if (lrun->guard) {
		LOG_INF("clip guard: %u packets at full scale, %u gain changes, gain %u at the end",
			sess->le.stats.clipped, lrun->level_changes, ubt_guard_gain[lrun->gg.level]);
	}
}

ESP_SDR_CODE(CHUNK, le_run)
static void le_run(struct ubt_dev *dev, uint8_t mode)
{
	struct le_run *lrun = &run;
	struct ubt_rx_sess *sess;
	uint32_t cfg_seen = dev->cfg_gen;
	uint16_t mhz = dev->channel;
	uint8_t tracker;

	if (!le_open(lrun, dev, mode, &mhz)) {
		return;
	}
	sess = lrun->s;
	if (!le_measure_floors(lrun, mhz, &tracker)) {
		return;
	}
	le_arm(lrun, mode, mhz);
	le_log_start(lrun, mode, mhz, tracker);
	ubt_rx_sess_stats_reset(sess);

	while (dev->requested_mode == mode) {
		struct ubt_rx_poll poll;
		bool following = le_conn_following(&lrun->conn);
		enum le_step step = le_pending(lrun, mode, following, &cfg_seen);

		if (step == LE_STOP) {
			break;
		}
		if (step == LE_NEXT) {
			continue;
		}
		ubt_rx_sess_poll(sess, &poll);
		if (poll.samples == 0U) {
			k_sleep(K_USEC(100));
			if (!following) {
				continue;
			}
		}
		if (poll.restarted) {
			ubt_le_reset(&sess->le);
		}
		lrun->npk = 0;
		if (mode == MODE_BT_PROMISC_LE && lrun->pm.phase != UBT_PM_DONE) {
			if (!le_promisc_step(lrun, &poll)) {
				break;
			}
			continue;
		}
		if (poll.nsym != 0U) {
			(void)ubt_le_feed(&sess->le, sess->syms, poll.nsym);
		}
		if (lrun->guard && !le_guard_step(lrun, mode)) {
			break;
		}
		if ((lrun->follow || following) && !conn_step(lrun)) {
			break;
		}
	}
	le_log_stop(lrun);
	ubt_rx_sess_log_cpu(sess);
	ubt_rssi_set_cal(UBT_RSSI_K_DEFAULT);
	ubt_rx_sess_close(sess);
}

void ubt_btle_run(struct ubt_dev *dev)
{
	le_run(dev, MODE_BT_FOLLOW_LE);
}

void ubt_promisc_run(struct ubt_dev *dev)
{
	le_run(dev, MODE_BT_PROMISC_LE);
}
