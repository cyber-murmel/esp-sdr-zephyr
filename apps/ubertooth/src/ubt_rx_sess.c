/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See ubt_rx_sess.h.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_xtensa.h>

#include "ubt_attr.h"
#include "ubt_radio.h"
#include "ubt_rssi.h"
#include "ubt_rx_sess.h"
#include "ubt_usb.h"

LOG_MODULE_DECLARE(ubt_mode);

/* The session is touched every sample: internal RAM (the high region). */
static struct ubt_rx_sess sess ESP_SDR_DATA_F(STATE, sess, NOINIT);

int ubt_rx_gain = UBT_RX_GAIN;

struct ubt_rx_sess *ubt_rx_sess_open(struct ubt_dev *dev, enum gfsk_modulation mod)
{
	struct ubt_rx_sess *session = &sess;

	/* The high region is not zeroed at boot; the demodulator and the finder set themselves up. */
	memset(session, 0, offsetof(struct ubt_rx_sess, bi));
	memset(&session->mhz, 0, sizeof(*session) - offsetof(struct ubt_rx_sess, mhz));
	session->d = dev;
	session->gain = ubt_rx_gain == UBT_RX_GAIN_GUARD ? UBT_RX_GAIN : ubt_rx_gain;
	gfsk_demod_init(&session->dm, mod);
	return session;
}

uint64_t ubt_rx_sess_wall(const struct ubt_rx_sess *sess)
{
	return ubt_clock_t100(&sess->d->clock, sess->d->plat->cycles());
}

int ubt_rx_sess_tune(struct ubt_rx_sess *sess, uint16_t mhz)
{
	int ret;

	sess->t_tune = ubt_rx_sess_wall(sess);
	ret = ubt_radio_rx_start(mhz, sess->gain);
	sess->mhz = mhz;
	sess->next = 0;
	sess->n64 = 0;
	sess->tunes++;
	gfsk_demod_reset(&sess->dm);
	if (ret != 0) {
		LOG_ERR("receive stream did not start on %u MHz (%d)", mhz, ret);
		return ret;
	}
	sess->t_first = ubt_clock_t100(&sess->d->clock, ubt_radio_rx_cycles(0));
	if (sess->t_first > sess->t_tune && sess->t_first - sess->t_tune > sess->tune_max) {
		sess->tune_max = (uint32_t)(sess->t_first - sess->t_tune);
	}
	return 0;
}

void ubt_rx_sess_close(struct ubt_rx_sess *sess)
{
	ARG_UNUSED(sess);
	ubt_radio_rx_stop();
}

UBT_HOT(CHUNK, ubt_rx_sess_poll)
void ubt_rx_sess_poll(struct ubt_rx_sess *sess, struct ubt_rx_poll *poll)
{
	uint32_t first;
	uint32_t gap;
	/*
	 * The statistics' clock: this CPU's cycle counter (the mode thread is pinned to CPU 0);
	 * plat->cycles() reads the system timer under a spinlock, some 1.7 % of CPU 0 at 4 a poll.
	 */
	uint32_t start_cycles = esp_sdr_ccount();
	size_t off = 0;
	size_t count = ubt_radio_rx_read8(sess->bi, sess->bq, UBT_RX_CHUNK, GFSK_IN_HIST, &first, &gap,
				      &off);
	uint32_t elapsed_cycles;
	bool was_open;

	sess->rd_cycles += esp_sdr_ccount() - start_cycles;
	memset(poll, 0, sizeof(*poll));
	if (count == 0U) {
		if (gap != 0U) {
			/* A damaged chunk was dropped: the samples are gone, the index moves on. */
			sess->gaps_open += sess->dm.open != 0U ? 1U : 0U;
			gfsk_demod_gap(&sess->dm, gap);
			sess->next += gap;
			sess->n64 += gap;
			sess->gaps++;
			sess->gap_samples += gap;
			poll->gap = gap;
		}
		return;
	}
	if (first != sess->next + gap) {
		/* A new run of the ring (it restarts after an error): the stream starts over. */
		sess->restarts++;
		gfsk_demod_reset(&sess->dm);
		sess->next = 0;
		sess->n64 = 0;
		gap = first;
		poll->restarted = true;
	}
	if (gap != 0U) {
		sess->gaps_open += sess->dm.open != 0U ? 1U : 0U;
		gfsk_demod_gap(&sess->dm, gap);
		sess->n64 += gap;
		sess->gaps++;
		sess->gap_samples += gap;
		poll->gap = gap;
	}
	poll->samples = count;
	was_open = sess->dm.open != 0U;
	start_cycles = esp_sdr_ccount();
	poll->nsym = gfsk_demod_push(&sess->dm, sess->bi + off, sess->bq + off, count, sess->syms, ARRAY_SIZE(sess->syms));
	elapsed_cycles = esp_sdr_ccount() - start_cycles;
	sess->dm_cycles += elapsed_cycles;
	sess->dm_samples += count;
	if (was_open || sess->dm.open != 0U || poll->nsym != 0U) {
		sess->dm_open_cycles += elapsed_cycles;
		sess->dm_open_samples += count;
	}
	sess->next = first + (uint32_t)count;
	sess->n64 += count;
}

uint8_t ubt_rx_sess_floor(struct ubt_rx_sess *sess, uint32_t samples, int64_t timeout_ms,
			  uint8_t *tracker)
{
	struct ubt_floor_hist hist;
	uint64_t done = 0;
	int64_t end = k_uptime_get() + timeout_ms;
	uint8_t floor;

	ubt_floor_hist_init(&hist);
	while (done < samples && k_uptime_get() < end) {
		struct ubt_rx_poll poll;

		ubt_rx_sess_poll(sess, &poll);
		if (poll.samples == 0U) {
			k_sleep(K_USEC(100));
			continue;
		}
		done += poll.samples;
		for (size_t k = 0; k < poll.nsym; k++) {
			ubt_floor_hist_add(&hist, sess->syms[k].pwr);
		}
	}
	/* The low percentile, not the tracker (it follows the mean, Wi-Fi bursts and all). */
	*tracker = gfsk_demod_noise_floor(&sess->dm);
	floor = ubt_floor_hist_get(&hist);
	return floor != 0U ? floor : *tracker;
}

uint64_t ubt_rx_sess_t100(const struct ubt_rx_sess *sess, uint32_t index)
{
	/* The index lies at or before the newest sample: count back from the 64 bit position. */
	uint32_t back = (uint32_t)sess->n64 - index;
	uint64_t i64 = back <= sess->n64 ? sess->n64 - back : 0U;

	return ubt_clock_t100(&sess->d->clock, ubt_radio_rx_cycles(i64));
}

uint64_t ubt_rx_sess_now(const struct ubt_rx_sess *sess)
{
	if (sess->n64 == 0U) {
		return ubt_rx_sess_wall(sess);
	}
	return ubt_rx_sess_t100(sess, (uint32_t)sess->n64);
}

void ubt_rx_sess_wait_until(const struct ubt_rx_sess *sess, uint64_t t100)
{
	uint64_t cyc = ubt_clock_cyc_at(&sess->d->clock, t100);

	for (;;) {
		uint64_t now = sess->d->plat->cycles();
		uint64_t wait_us;

		if (now >= cyc) {
			return;
		}
		wait_us = (cyc - now) / (ESP_SDR_CPU_HZ / 1000000U);
		if (wait_us > 1500U) {
			/* Sleep most of it (tick granularity), spin the rest. */
			k_sleep(K_USEC((int32_t)(wait_us - 1000U)));
		} else {
			k_busy_wait((uint32_t)wait_us);
		}
	}
}

void ubt_rx_sess_split(const struct ubt_rx_sess *sess, uint32_t index, uint8_t *clkn_high,
		       uint32_t *clk100ns)
{
	ubt_clock_split(ubt_rx_sess_t100(sess, index), clkn_high, clk100ns);
}

void ubt_rx_sess_stats_reset(struct ubt_rx_sess *sess)
{
#ifdef GFSK_PROF
	memset(&gfsk_prof, 0, sizeof(gfsk_prof));
#endif
	sess->gap_samples = 0;
	sess->dm_cycles = 0;
	sess->dm_samples = 0;
	sess->dm_open_cycles = 0;
	sess->dm_open_samples = 0;
	sess->rd_cycles = 0;
	sess->gaps_open = 0;
}

void ubt_rx_sess_log_cpu(const struct ubt_rx_sess *sess)
{
	uint64_t closed_n = sess->dm_samples - sess->dm_open_samples;

	LOG_INF("CPU 0 a sample: reader %u cycles, demodulator %u closed and %u open (%u %% of the "
		"samples open; %u of the gaps found open)",
		(unsigned int)(sess->rd_cycles / MAX(sess->dm_samples, 1U)),
		(unsigned int)((sess->dm_cycles - sess->dm_open_cycles) / MAX(closed_n, 1U)),
		(unsigned int)(sess->dm_open_cycles / MAX(sess->dm_open_samples, 1U)),
		(unsigned int)(100U * sess->dm_open_samples / MAX(sess->dm_samples, 1U)), sess->gaps_open);
#ifdef GFSK_PROF
	/* The full path's runs (each opening of the squelch to its closing) and their samples. */
	LOG_INF("full path: %u runs, %u samples a run; sample loop %u, groups %u, slicer %u cycles a "
		"sample of it", gfsk_prof.opens, gfsk_prof.open / MAX(gfsk_prof.opens, 1U),
		gfsk_prof.hot / MAX(gfsk_prof.open, 1U),
		(gfsk_prof.groups - gfsk_prof.slice) / MAX(gfsk_prof.open, 1U),
		gfsk_prof.slice / MAX(gfsk_prof.open, 1U));
#endif
}

void ubt_rx_sess_emit(struct ubt_dev *dev, const usb_pkt_rx *pkt)
{
	usb_pkt_rx *slot = ubt_queue_alloc(&dev->queue);

	if (slot == NULL) {
		return;
	}
	*slot = *pkt;
	ubt_queue_commit(&dev->queue);
	ubt_usb_kick();
}
