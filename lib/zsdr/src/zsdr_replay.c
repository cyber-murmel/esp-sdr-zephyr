/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Loop replay through the modem DAC engine on the ESP32-C5 and the ESP32-S31
 * (zsdr_replay.h).
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include <zsdr/zsdr.h>
#include <zsdr/zsdr_replay.h>

#include "zsdr_priv.h"

LOG_MODULE_DECLARE(zsdr, CONFIG_ZSDR_LOG_LEVEL);

#if defined(CONFIG_SOC_SERIES_ESP32S31)
#include <esp_cpu.h>

/* The scale the tone stop leaves (0xff) is kept: the S31's is no plain gain
 * (doc/samples/transmit.md).
 */
#define SCALE_DEFAULT 0U

/* The reader's rate codes in DUMP_MODE: 80, 40 and 20 MS/s; others were not measured. */
static int rate_code(enum zsdr_rate rate)
{
	switch (rate) {
	case ZSDR_RATE_80MSPS:
		return 0;
	case ZSDR_RATE_40MSPS:
		return 1;
	case ZSDR_RATE_20MSPS:
		return 3;
	default:
		return -1;
	}
}

static inline uint32_t cycles(void)
{
	return (uint32_t)esp_cpu_get_cycle_count();
}
#else
#include <zsdr/zsdr_paced.h>

/* Upstream's scale for replay: the full scale the tone stop leaves clips. */
#define SCALE_DEFAULT 15U

/* The trigger's rate bit: none is 80 MS/s, HALF 40. */
static int rate_code(enum zsdr_rate rate)
{
	switch (rate) {
	case ZSDR_RATE_80MSPS:
		return 0;
	case ZSDR_RATE_40MSPS:
		return 1;
	default:
		return -1;
	}
}

static inline uint32_t cycles(void)
{
	return zsdr_paced_cycles();
}
#endif

/* The power step's range, as zsdr_tx_paced_start(). */
#define POWER_MAX 15U

/* A mutex belongs to the thread that took it: the replay holds zsdr_lock from zsdr_replay_start()
 * to zsdr_replay_stop(), so both must run on one thread. From another thread the unlock fails
 * (-EPERM) and the lock stays with the starter for good: say so.
 */
static void replay_unlock(void)
{
	const int ret = k_mutex_unlock(&zsdr_lock);

	if (ret != 0) {
		LOG_ERR("replay: zsdr_lock not released (%d): start and stop must run on one thread", ret);
	}
}

static struct {
	bool on;
	bool endless;
	uint32_t ctrl, saved_usage, saved_scale, t0;
} rp;

uint32_t *zsdr_replay_buf(size_t *words)
{
	*words = ZSDR_REPLAY_MAX;
#if defined(CONFIG_SOC_SERIES_ESP32S31)
	return __zsdr_group2_start;
#else
	return __zsdr_bank_start;
#endif
}

int zsdr_replay_start(const struct zsdr_replay_cfg *cfg)
{
	int code = rate_code(cfg->rate);
	uint32_t scale;
#if !defined(CONFIG_SOC_SERIES_ESP32S31)
	uint32_t usage;
	unsigned int key;
#endif
	int ret;

	if (cfg->count == 0U || cfg->count > ZSDR_REPLAY_MAX || cfg->passes > 255U ||
	    code < 0 || cfg->power > POWER_MAX) {
		return -EINVAL;
	}
#if !defined(CONFIG_SOC_SERIES_ESP32S31)
	if (zsdr_bank_usage(&usage) != 0) {
		return -EINVAL;
	}
#endif
	if (!zsdr_ready) {
		return -EAGAIN;
	}
	k_mutex_lock(&zsdr_lock, K_FOREVER);
	if (rp.on) {
		replay_unlock();
		return -EBUSY;
	}
	ret = zsdr_tx_chain_on(cfg->power);
	if (ret != 0) {
		replay_unlock();
		return ret;
	}
	scale = cfg->scale != 0U ? cfg->scale : SCALE_DEFAULT;
	rp.ctrl = DAC_TRIG_RUN | FIELD_PREP(DAC_TRIG_COUNT, cfg->count) | cfg->ctrl_extra;
	if (cfg->passes != 1U) {
		/* Repeat count 0 with LOOP plays until RUN clears. */
		rp.ctrl |= DAC_TRIG_LOOP | FIELD_PREP(DAC_TRIG_REPEAT, cfg->passes);
	}
	rp.endless = cfg->passes == 0U;
	rp.saved_scale = sys_read32(DAC_SCALE_REG);
	if (scale != 0U) {
		sys_write32((rp.saved_scale & ~DAC_SCALE_M) | (scale << 16) | (scale << 8),
			    DAC_SCALE_REG);
	}
#if defined(CONFIG_SOC_SERIES_ESP32S31)
	ret = zsdr_s31_dac_start((unsigned int)code, rp.ctrl, &rp.t0);
	if (ret != 0) {
		sys_write32(rp.saved_scale, DAC_SCALE_REG);
		zsdr_tx_chain_off();
		replay_unlock();
		return ret;
	}
#else
	if (code != 0) {
		rp.ctrl |= DAC_TRIG_HALF;
	}
	key = irq_lock();
	/* Dump clocks forced and the bank handed to the engine, as for a capture. */
	rp.saved_usage = zsdr_dump_arm(usage);
	sys_write32(0, DAC_TRIG_REG);
	rp.t0 = cycles();
	sys_write32(rp.ctrl, DAC_TRIG_REG);
	irq_unlock(key);
#endif
	rp.on = true;
	return 0;
}

int zsdr_replay_wait(uint32_t timeout_us, uint32_t *cycles_out)
{
	uint32_t limit = timeout_us * (ZSDR_CPU_HZ / 1000000U), elapsed_cycles;
	unsigned int key;
	bool done;

	if (!rp.on || rp.endless) {
		return -EINVAL;
	}
	/* Polled with interrupts locked so the cycle count is the engine's. */
	key = irq_lock();
	do {
		done = (sys_read32(DAC_TRIG_REG) & DAC_TRIG_DONE) != 0U;
		elapsed_cycles = cycles() - rp.t0;
	} while (!done && elapsed_cycles < limit);
	irq_unlock(key);
	if (cycles_out != NULL) {
		*cycles_out = elapsed_cycles;
	}
	return done ? 0 : -ETIMEDOUT;
}

int zsdr_replay_restart(void)
{
	if (!rp.on) {
		return -EINVAL;
	}
	sys_write32(rp.ctrl & ~DAC_TRIG_RUN, DAC_TRIG_REG);
	rp.t0 = cycles();
	sys_write32(rp.ctrl, DAC_TRIG_REG);
	return 0;
}

uint32_t zsdr_replay_ctrl(void)
{
	return sys_read32(DAC_TRIG_REG);
}

bool zsdr_replay_active(void)
{
	return rp.on;
}

void zsdr_replay_stop(void)
{
	if (!rp.on) {
		return;
	}
#if defined(CONFIG_SOC_SERIES_ESP32S31)
	zsdr_s31_dac_stop();
#else
	sys_write32(rp.ctrl & ~DAC_TRIG_RUN, DAC_TRIG_REG);
	sys_write32(0, DAC_TRIG_REG);
	zsdr_dump_disarm(rp.saved_usage);
#endif
	sys_write32(rp.saved_scale, DAC_SCALE_REG);
	zsdr_tx_chain_off();
	rp.on = false;
	replay_unlock();
}
