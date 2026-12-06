/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Triggered snapshots on the ESP32-C6 (esp_sdr_trig.h): the dump engine as a
 * circular ring in SRAM block 2, the IQ estimator's power sums as the trigger.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_paced.h>
#include <esp_sdr/esp_sdr_trig.h>

#include "esp_sdr_priv.h"

extern uint32_t __esp_sdr_bank_end[];

/*
 * In circular mode (DUMP_CTRL_CIRCULAR) DUMP_MODE_REG's low bits give the write index (bit 14
 * toggles per lap) and read 0 once the engine stops.
 */
#define DUMP_INDEX_M GENMASK(14, 0)

#define WINDOW_CYC (ESP_SDR_TRIG_WINDOW_US * (ESP_SDR_CPU_HZ / 1000000U))
/*
 * Restart the estimator every 8000 inputs (100 us): its sums then stay below
 * 2^31 at full scale, whatever they do past that.
 */
#define RESTART_CYC (WINDOW_CYC * 10U)
/* 2 CPU cycles per sample at 160 MHz. */
#define CYC_PER_SAMPLE (ESP_SDR_CPU_HZ / ESP_SDR_TRIG_RATE_HZ)
#define LEARN_WINDOWS 64U
/*
 * No quiet window for this long (10 ms) after learning: learn again. A window of a receiver
 * that held its output (a gain change) has no power about its mean, and a baseline learnt
 * from it is so low that no window is quiet again; nor would a band that is busy throughout.
 */
#define RELEARN_WINDOWS 1000U
#define BASE_FOLLOW   256

static uint32_t baseline;
static uint32_t learnt;
/* The windows' powers while learning. */
static uint32_t learn_pw[LEARN_WINDOWS];

/*
 * One reading of the sums, and the cycle count just before it. With the sums of I and Q (times
 * 64) the power sums give a window's power about its mean: the receiver's DC is larger than
 * its noise and drifts after a retune.
 */
struct est_sums {
	uint32_t t, p, si, sq;
};

static inline void est_read(struct est_sums *sums)
{
	sums->t = esp_sdr_paced_cycles();
	sums->si = sys_read32(IQE_SUM_I_REG);
	sums->sq = sys_read32(IQE_SUM_Q_REG);
	sums->p = sys_read32(IQE_POW_REG);
}

/*
 * The power of the inputs between two readings about their mean: the sum of I^2 + Q^2 less
 * (sum I)^2 + (sum Q)^2 over their count. The count comes from the readings' own cycle counts:
 * each input off adds the DC's square, many times the noise's. One window's sums fit 32 bits,
 * so the differences are exact across a wrap.
 */
static uint32_t est_power(const struct est_sums *before, const struct est_sums *after)
{
	uint32_t sample_count = (after->t - before->t + CYC_PER_SAMPLE / 2U) / CYC_PER_SAMPLE;
	int64_t sum_i = (int32_t)(after->si - before->si) / 64;
	int64_t sum_q = (int32_t)(after->sq - before->sq) / 64;
	int64_t power_sum = (int64_t)(uint32_t)(after->p - before->p) * 8;

	power_sum -= (sum_i * sum_i + sum_q * sum_q) / (int64_t)MAX(sample_count, 1U);
	return power_sum > 0 ? (uint32_t)power_sum : 0U;
}

/*
 * The lower quartile of the learning windows: neither bursts in up to three quarters of them
 * nor windows of a held output (no power about the mean) in up to a quarter move it much.
 * Sorts @p powers.
 */
static uint32_t lower_quartile(uint32_t *powers)
{
	for (uint32_t i = 1; i < LEARN_WINDOWS; i++) {
		uint32_t value = powers[i], j = i;

		for (; j > 0U && powers[j - 1U] > value; j--) {
			powers[j] = powers[j - 1U];
		}
		powers[j] = value;
	}
	return powers[LEARN_WINDOWS / 4U];
}

void esp_sdr_trig_reset(void)
{
	baseline = 0;
	learnt = 0;
}

/* What the window loop of esp_sdr_trig_wait() has seen of a burst so far. */
struct trig_state {
	uint32_t t_trig, trig_idx, power, thr_base, run, loud;
	bool quiet, trig;
};

static int trig_check_args(const struct esp_sdr_trig_cfg *cfg, const struct esp_sdr_trig_snap *snap,
			   uint32_t *usage_out)
{
	if (cfg == NULL || snap == NULL || cfg->post == 0U || cfg->post >= ESP_SDR_TRIG_RING ||
	    (cfg->level == 0U && cfg->ratio_x16 <= 16U)) {
		return -EINVAL;
	}
	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
	if (esp_sdr_bank_usage(usage_out) != 0) {
		return -EINVAL;
	}
	return 0;
}

/* One window's power while learning the baseline: the lower quartile of LEARN_WINDOWS of them. */
static void trig_learn_window(uint32_t window_power)
{
	learn_pw[learnt++] = window_power;
	if (learnt == LEARN_WINDOWS) {
		baseline = MAX(lower_quartile(learn_pw), 1U);
	}
}

/* One window's power against the threshold: a burst starts after TRIG_WINDOWS loud ones in a row. */
static void trig_judge_window(const struct esp_sdr_trig_cfg *cfg, struct trig_state *state,
			      uint32_t window_power, uint32_t now, uint32_t t_arm)
{
	uint32_t thr;

	if (cfg->level == 0U && learnt < LEARN_WINDOWS) {
		trig_learn_window(window_power);
		return;
	}
	thr = cfg->level != 0U ? cfg->level
			       : (uint32_t)MIN((uint64_t)baseline * cfg->ratio_x16 / 16U, UINT32_MAX);
	if (window_power <= thr) {
		state->run = 0U;
		state->quiet = true;
		if (cfg->level == 0U) {
			baseline = (uint32_t)((int64_t)baseline +
					      ((int64_t)window_power - (int64_t)baseline) / BASE_FOLLOW);
		}
		return;
	}
	if (state->run > 0U) {
		state->run++;
	} else if (state->quiet && now - t_arm >= ESP_SDR_TRIG_RING * CYC_PER_SAMPLE) {
		/*
		 * A rising edge, once the ring holds only samples taken since
		 * arming: the burst starts here if it lasts.
		 */
		state->run = 1U;
		state->t_trig = now;
		state->trig_idx = sys_read32(DUMP_MODE_REG) & DUMP_INDEX_M;
		state->power = window_power;
		state->thr_base = baseline;
	}
	state->trig = state->run >= ESP_SDR_TRIG_WINDOWS;
	if (!state->quiet && cfg->level == 0U && ++state->loud >= RELEARN_WINDOWS) {
		learnt = 0;
		state->loud = 0;
	}
}

static void trig_fill_snap(struct esp_sdr_trig_snap *snap, const struct trig_state *state,
			   uint32_t stop_idx)
{
	uint32_t after = (stop_idx - state->trig_idx) & (ESP_SDR_TRIG_RING - 1U);

	snap->words = (const uint32_t *)__esp_sdr_bank_start;
	snap->first = stop_idx & (ESP_SDR_TRIG_RING - 1U);
	/* The window that triggered began one window before its reading. */
	snap->trig = ESP_SDR_TRIG_RING - after -
		     MIN(ESP_SDR_TRIG_WINDOW_US * (ESP_SDR_TRIG_RATE_HZ / 1000000U),
			 ESP_SDR_TRIG_RING - after);
	snap->power = state->power;
	snap->baseline = state->thr_base;
	snap->scratch = (uint8_t *)__esp_sdr_bank_start + ESP_SDR_TRIG_RING * 4U;
	snap->scratch_len = (size_t)((uintptr_t)__esp_sdr_bank_end -
				     (uintptr_t)__esp_sdr_bank_start) -
			    ESP_SDR_TRIG_RING * 4U;
}

int esp_sdr_trig_wait(const struct esp_sdr_trig_cfg *cfg, struct esp_sdr_trig_snap *snap)
{
	uint32_t usage, saved, ctrl1;
	struct est_sums sums_before, sums_after;
	uint32_t t_win, t_restart, t_arm;
	uint32_t stop_idx = 0;
	struct trig_state state = {0};
	unsigned int key;
	int ret = trig_check_args(cfg, snap, &usage);

	if (ret != 0) {
		return ret;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	(void)esp_sdr_rx_gain_refresh();
	esp_sdr_paced_cycles_enable();
	ctrl1 = iqe_window_mode();

	key = irq_lock();
	saved = esp_sdr_dump_arm(usage);
	sys_write32(DUMP_CTRL_CIRCULAR, DUMP_CTRL_REG);
	sys_write32(DUMP_CTRL_CIRCULAR | DUMP_CTRL_RUN, DUMP_CTRL_REG);
	iqe_restart(ctrl1);
	t_arm = t_win = t_restart = esp_sdr_paced_cycles();
	est_read(&sums_before);

	for (;;) {
		uint32_t now = esp_sdr_paced_cycles(), elapsed_cycles, window_power;

		if (now - t_win < WINDOW_CYC) {
			continue;
		}
		est_read(&sums_after);
		elapsed_cycles = now - t_win;
		t_win = now;
		window_power = est_power(&sums_before, &sums_after);
		if (elapsed_cycles > WINDOW_CYC) {
			/* A late window (the stop() poll ran long): scaled to the nominal length. */
			window_power = (uint32_t)((uint64_t)window_power * WINDOW_CYC / elapsed_cycles);
		}
		if (now - t_restart >= RESTART_CYC) {
			iqe_restart(ctrl1);
			t_restart = now;
			est_read(&sums_after);
		}
		sums_before = sums_after;

		if (state.trig) {
			if (now - state.t_trig >= cfg->post * CYC_PER_SAMPLE) {
				stop_idx = sys_read32(DUMP_MODE_REG) & DUMP_INDEX_M;
				sys_write32(DUMP_CTRL_CIRCULAR, DUMP_CTRL_REG);
				break;
			}
			continue;
		}

		trig_judge_window(cfg, &state, window_power, now, t_arm);
		if (cfg->stop != NULL && !state.trig) {
			irq_unlock(key);
			bool end = cfg->stop(cfg->user);

			key = irq_lock();
			if (end) {
				sys_write32(DUMP_CTRL_CIRCULAR, DUMP_CTRL_REG);
				ret = -EINTR;
				break;
			}
		}
	}
	esp_sdr_dump_disarm(saved);
	irq_unlock(key);
	k_mutex_unlock(&esp_sdr_lock);
	if (ret != 0) {
		return ret;
	}

	trig_fill_snap(snap, &state, stop_idx);
	return 0;
}

void esp_sdr_trig_pack_iq8(const struct esp_sdr_trig_snap *snap, uint32_t from, uint32_t count,
			   int8_t *out)
{
	uint16_t *out_words = (uint16_t *)out;
	uint32_t ring_index = (snap->first + from) & (ESP_SDR_TRIG_RING - 1U);

	while (count > 0U) {
		/* Up to the ring's end, then from its start. */
		uint32_t run = MIN(count, ESP_SDR_TRIG_RING - ring_index);
		const uint32_t *words_at = snap->words + ring_index;

		count -= run;
		ring_index = 0;
		for (; run >= 4U; run -= 4U, words_at += 4, out_words += 4) {
			uint32_t word0 = words_at[0], word1 = words_at[1], word2 = words_at[2], word3 = words_at[3];

			out_words[0] = (uint16_t)esp_sdr_rx_iq8(word0);
			out_words[1] = (uint16_t)esp_sdr_rx_iq8(word1);
			out_words[2] = (uint16_t)esp_sdr_rx_iq8(word2);
			out_words[3] = (uint16_t)esp_sdr_rx_iq8(word3);
		}
		for (; run > 0U; run--, words_at++, out_words++) {
			out_words[0] = (uint16_t)esp_sdr_rx_iq8(words_at[0]);
		}
	}
}
