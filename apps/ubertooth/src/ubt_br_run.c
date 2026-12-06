/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * MODE_RX_SYMBOLS and MODE_AFH (upstream bt_stream_rx()): the Bluetooth BR symbol stream of
 * ubertooth-rx, -scan, -afh and -dump -b. The 4 MS/s stream goes through the demodulator in BR
 * mode, its symbols into 400 symbol BR_PACKETs (ubt_br) with the RSSI fields and the carrier
 * sense flags of SET_SQUELCH (ubt_rssi).
 *
 * The channel stays put or moves as upstream's timer moves it: SET_CHANNEL 9999 sweeps the band
 * 32 MHz at a time every 128 CLKN ticks (40 ms, the 25 Hz sweep; channels missing from an AFH
 * map are passed over), and the AFH mode visits the channels its map does not hold yet every
 * 158 ticks (49 ms). The Bluetooth hop sequence (1600 hops/s, START_HOPPING) is out of reach of
 * a 3 to 4 ms retune: MODE_BT_FOLLOW stalls. Upstream's AFH mode never ran its loop (the loop
 * condition lists RX_SYMBOLS and BT_FOLLOW only); here it streams.
 *
 * Squelch: the demodulator runs behind its own squelch, at least SQUELCH_MARGIN over the noise
 * floor, so the symbols of the noise between packets are not computed (the CC2400 streamed them;
 * no access code search finds anything in them). The blocks of that time carry idle symbols, and
 * after IDLE_SEND of them in a row they are not sent at all (ubt_br.h).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "ubt_br.h"
#include "ubt_mode.h"
#include "ubt_radio.h"
#include "ubt_rssi.h"
#include "ubt_rx_sess.h"

LOG_MODULE_DECLARE(ubt_mode);

/* The demodulator's squelch: at least this far over the noise floor (0.5 dB units). */
#define SQUELCH_MARGIN 14U
#define SQUELCH_HOLD   16U
#define FLOOR_SAMPLES  120000U

/* Idle blocks sent in a row before further ones are dropped (the host sees the channel quiet). */
#define IDLE_SEND 4U

/* Dwell per channel of the sweep (128 CLKN ticks) and of the AFH mode (158). */
#define SWEEP_TICKS (128U * UBT_CLK100NS_PER_CLKN)
#define AFH_TICKS   (158U * UBT_CLK100NS_PER_CLKN)

struct br_run {
	struct ubt_dev *d;
	struct ubt_rx_sess *s;
	struct ubt_br br;
	struct ubt_rssi rssi;
	uint8_t floor;
	uint32_t hops;
};

/* Per block state: ordinary internal RAM. */
static struct br_run brun;

static void stamp(void *ctx, uint32_t t_end, uint8_t *clkn_high, uint32_t *clk100ns)
{
	struct br_run *state = ctx;

	ubt_rx_sess_split(state->s, t_end, clkn_high, clk100ns);
}

static void emit(void *ctx, const usb_pkt_rx *pkt)
{
	struct br_run *state = ctx;

	ubt_rx_sess_emit(state->d, pkt);
}

/* The demodulator's squelch: the host's level, but never below the noise floor's margin. */
static void set_squelch(struct br_run *state)
{
	uint8_t host = ubt_rssi_squelch_pwr(&state->rssi);
	uint8_t own = (uint8_t)MIN(255U, state->floor + SQUELCH_MARGIN);

	gfsk_demod_set_squelch(&state->s->dm, MAX(host, own), SQUELCH_HOLD, false);
}

static int retune(struct br_run *state, uint16_t mhz)
{
	int ret = ubt_rx_sess_tune(state->s, mhz);

	ubt_br_retune(&state->br, mhz);
	set_squelch(state);
	state->hops++;
	return ret;
}

/* Open the session, tune to the channel and measure the floor. False: the mode ends at once. */
static ALWAYS_INLINE bool br_open(struct br_run *state, struct ubt_dev *dev, uint16_t *mhz)
{
	struct ubt_rx_sess *sess;
	uint8_t tracker;

	memset(state, 0, sizeof(*state));
	state->d = dev;
	sess = ubt_rx_sess_open(dev, GFSK_BR);
	state->s = sess;
	ubt_rssi_init(&state->rssi);
	ubt_rssi_set_squelch(&state->rssi, dev->cs_threshold_req);
	ubt_br_init(&state->br, emit, stamp, state, &state->rssi);
	ubt_br_set_drop(&state->br, IDLE_SEND);

	/* SET_CHANNEL 9999 (the sweep) and the AFH mode's host leave the channel at 2402. */
	*mhz = dev->channel;
	if (*mhz < 2402U || *mhz > 2480U) {
		LOG_WRN("channel %u MHz is outside the Bluetooth band", *mhz);
		dev->requested_mode = MODE_IDLE;
		return false;
	}
	if (ubt_rx_sess_tune(sess, *mhz) != 0) {
		dev->requested_mode = MODE_IDLE;
		return false;
	}
	state->floor = ubt_rx_sess_floor(sess, FLOOR_SAMPLES, 400, &tracker);
	ubt_br_retune(&state->br, *mhz);
	set_squelch(state);
	LOG_INF("BR symbols on %u MHz%s, noise floor pwr %u (tracker %u), squelch %d dBm (%u "
		"samples lost measuring)", *mhz,
		dev->hop_mode == HOP_SWEEP ? " (sweep)" : (dev->hop_mode == HOP_AFH ? " (AFH)" : ""),
		state->floor, tracker, state->rssi.cs_cur, (unsigned int)sess->gap_samples);
	return true;
}

enum br_step {
	BR_PROCEED, /* go on with this pass of the loop */
	BR_NEXT,    /* start the next pass */
	BR_STOP,    /* leave the loop */
};

/* A changed config: the squelch, and a new channel the host set. */
static ALWAYS_INLINE enum br_step br_config_step(struct br_run *state, uint32_t *cfg_seen, uint16_t *mhz)
{
	struct ubt_dev *dev = state->d;

	if (*cfg_seen == dev->cfg_gen) {
		return BR_PROCEED;
	}
	*cfg_seen = dev->cfg_gen;
	ubt_rssi_set_squelch(&state->rssi, dev->cs_threshold_req);
	ubt_rssi_squelch_update(&state->rssi, *mhz);
	set_squelch(state);
	if (dev->hop_mode == HOP_NONE && dev->channel != *mhz && dev->channel >= 2402U &&
	    dev->channel <= 2480U) {
		*mhz = dev->channel;
		return retune(state, *mhz) != 0 ? BR_STOP : BR_NEXT;
	}
	return BR_PROCEED;
}

/* The sweep's and the AFH mode's hops: the timer's, or the host's (UBERTOOTH_HOP). */
static ALWAYS_INLINE enum br_step br_hop_step(struct br_run *state, uint64_t now, uint64_t *next_hop,
					      uint16_t *mhz)
{
	struct ubt_dev *dev = state->d;

	if (dev->hop_mode != HOP_SWEEP && dev->hop_mode != HOP_AFH) {
		/* A fixed channel: upstream's hop() returns when the channel is the one set. */
		dev->do_hop = 0;
		*next_hop = 0;
		return BR_PROCEED;
	}
	if (*next_hop == 0U) {
		*next_hop = now + (dev->hop_mode == HOP_AFH ? AFH_TICKS : SWEEP_TICKS);
	} else if (now >= *next_hop || dev->do_hop) {
		dev->do_hop = 0;
		*next_hop = now + (dev->hop_mode == HOP_AFH ? AFH_TICKS : SWEEP_TICKS);
		*mhz = ubt_br_next_channel(dev->hop_mode, dev->afh_enabled, dev->afh_map, *mhz);
		dev->channel = *mhz;
		return retune(state, *mhz) != 0 ? BR_STOP : BR_NEXT;
	}
	return BR_PROCEED;
}

void ubt_symbols_run(struct ubt_dev *dev)
{
	struct br_run *state = &brun;
	uint8_t mode = dev->mode;
	uint32_t cfg_seen = dev->cfg_gen;
	uint64_t next_hop = 0;
	struct ubt_rx_sess *sess;
	uint16_t mhz;

	if (!br_open(state, dev, &mhz)) {
		return;
	}
	sess = state->s;
	ubt_rx_sess_stats_reset(sess);

	while (dev->requested_mode == mode) {
		struct ubt_rx_poll poll;
		uint64_t now = ubt_rx_sess_wall(sess);
		enum br_step step = br_config_step(state, &cfg_seen, &mhz);

		if (step == BR_PROCEED) {
			step = br_hop_step(state, now, &next_hop, &mhz);
		}
		if (step == BR_STOP) {
			break;
		}
		if (step == BR_NEXT) {
			continue;
		}
		ubt_rx_sess_poll(sess, &poll);
		if (poll.samples == 0U && poll.gap == 0U) {
			k_sleep(K_USEC(100));
			continue;
		}
		if (poll.restarted) {
			ubt_br_retune(&state->br, mhz);
		} else if (poll.gap != 0U) {
			ubt_br_gap(&state->br);
		}
		if (poll.nsym != 0U) {
			ubt_br_push(&state->br, sess->syms, poll.nsym);
		}
		/* Turn the squelched time into idle blocks (not before the pre-roll history exists). */
		if (gfsk_demod_now(&sess->dm) >= UBT_RX_CHUNK) {
			ubt_br_advance(&state->br, gfsk_demod_horizon(&sess->dm), gfsk_demod_level(&sess->dm));
		}
	}
	LOG_INF("BR symbols stopped: %u blocks (%u idle, %u not sent), %u hops, %u of %u samples "
		"lost (%u gaps, %u restarts), demodulator %u cycles a sample", state->br.blocks,
		state->br.idle_blocks, state->br.dropped_blocks, state->hops, (unsigned int)sess->gap_samples,
		(unsigned int)(sess->dm_samples + sess->gap_samples), sess->gaps, sess->restarts,
		(unsigned int)(sess->dm_cycles / MAX(sess->dm_samples, 1U)));
	ubt_rx_sess_log_cpu(sess);
	ubt_rx_sess_close(sess);
}
