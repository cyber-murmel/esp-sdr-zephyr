/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * CPU-paced streaming on the ESP32-C6 and C5, transmit only on the ESP32-S31 (esp_sdr_paced.h).
 * Timing comes from the CPU cycle counter; the caller polls with interrupts locked.
 * Transmit with CONFIG_ESP_SDR_PACED_TX_BLOCK: the caller only stores, a thread on the other core
 * computes the words (esp_sdr_paced_blk.h).
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include <esp_attr.h>
#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_paced.h>
#include <esp_sdr/esp_sdr_place.h>

#include "esp_sdr_priv.h"
#if defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
#include "esp_sdr_paced_blk.h"
#endif

LOG_MODULE_DECLARE(esp_sdr, CONFIG_ESP_SDR_LOG_LEVEL);

/* One estimator run (IQE_COUNT_MAX inputs at 80 MHz) lasts 65536 CPU cycles: restart well before.
 */
#define IQE_RUN_CYCLES 60000U
#define FIR_TAPS       8U
#define FIR_MAX_L      8U
#define TX_POWER_MAX   15U
#if !defined(CONFIG_SOC_SERIES_ESP32S31)
/* librftest: tone backoff in quarter dB; the tone path also turns the TX chain on. */
#define TX_BACKOFF_STEP 8U

extern void esp_phy_wifi_tx_tone(uint32_t start, uint32_t chan, uint32_t backoff);
#endif

/* The S31 runs the transmit poll from RAM: a flash cache miss would move a DAC write. */

static struct esp_sdr_paced_stats stats;
static bool tx_on;

static inline void note_late(uint32_t late, uint32_t step)
{
	if (late > stats.late_max) {
		stats.late_max = late;
	}
	if (late >= step) {
		stats.late++;
	}
}

/* Receive: the IQ estimator's running sums, which the S31 does not have. */
#if defined(IQE_CTRL1_REG)
static bool rx_on;

static struct {
	uint32_t step, target, rearm_every, left, ctrl1;
	int32_t pi, pq;
	/* The DC of one sample (dc_measure(), then dc_track()), and the raw sums since. */
	int32_t oi, oq;
	int32_t acc_i, acc_q;
	uint32_t acc_n;
} rxp;

static void iqe_start(void)
{
	sys_write32(rxp.ctrl1 | IQE_CTRL1_EN, IQE_CTRL1_REG);
	sys_write32(rxp.ctrl1 | IQE_CTRL1_EN | IQE_CTRL1_START, IQE_CTRL1_REG);
}

/*
 * Receive DC (CONFIG_ESP_SDR_RX_DC_REMOVE): the receive chain leaves a few ADC steps of DC,
 * some 45 dB over the noise floor at the stream's centre. At a stream's start the estimator
 * sums 32768 inputs for their mean; each sample, a sum of 80 MHz / rate inputs, then has that
 * many means taken off. Measured once per stream: a gain change starts a new one.
 */
int32_t esp_sdr_rx_dc_mean[2];

/*
 * The DC drifts as the chain settles (some 10 steps of an 8-bit item over the first
 * 100 ms at 2 MS/s): the offset follows the mean of the raw samples, 1 / 2^DC_TRACK_SHIFT of
 * the way each DC_TRACK_N samples or fill call (time constant 2^16 samples: 33 ms at 2 MS/s,
 * a DC notch a few Hz wide). Faster tracking (1/16) followed the signal itself: a burst moved
 * the offset, the noise rose some 20 dB at 250 kS/s and a line showed at half the rate.
 */
#define DC_TRACK_SHIFT 8
#define DC_TRACK_N     256U

static void dc_track(void)
{
	if (IS_ENABLED(CONFIG_ESP_SDR_RX_DC_REMOVE) && rxp.acc_n != 0U) {
		rxp.oi += (rxp.acc_i / (int32_t)rxp.acc_n - rxp.oi) / (1 << DC_TRACK_SHIFT);
		rxp.oq += (rxp.acc_q / (int32_t)rxp.acc_n - rxp.oq) / (1 << DC_TRACK_SHIFT);
	}
	rxp.acc_i = 0;
	rxp.acc_q = 0;
	rxp.acc_n = 0;
}

static void dc_measure(uint32_t inputs)
{
	uint32_t ctrl1;
	int64_t sum_i, sum_q;

	rxp.oi = 0;
	rxp.oq = 0;
	rxp.acc_i = 0;
	rxp.acc_q = 0;
	rxp.acc_n = 0;
	if (!IS_ENABLED(CONFIG_ESP_SDR_RX_DC_REMOVE)) {
		return;
	}
	/* The chain settles after the retune esp_sdr_rx_prepare() may have done. */
	k_busy_wait(2000);
	ctrl1 = iqe_window_mode();
	sys_write32(ctrl1, IQE_CTRL1_REG);
	sys_write32(ctrl1 | IQE_CTRL1_EN, IQE_CTRL1_REG);
	k_busy_wait(1);
	sys_write32(ctrl1 | IQE_CTRL1_EN | IQE_CTRL1_START, IQE_CTRL1_REG);
	/* 32768 inputs at 80 MHz: 410 us. */
	k_busy_wait(500);
	sum_i = (int32_t)sys_read32(IQE_SUM_I_REG) >> 6;
	sum_q = (int32_t)sys_read32(IQE_SUM_Q_REG) >> 6;
	sys_write32(ctrl1, IQE_CTRL1_REG);
	/* Thousandths of an ADC step, and per sample. */
	esp_sdr_rx_dc_mean[0] = (int32_t)(sum_i * 1000 / IQE_COUNT_MAX);
	esp_sdr_rx_dc_mean[1] = (int32_t)(sum_q * 1000 / IQE_COUNT_MAX);
	rxp.oi = (int32_t)((sum_i * inputs + IQE_COUNT_MAX / 2) / IQE_COUNT_MAX);
	rxp.oq = (int32_t)((sum_q * inputs + IQE_COUNT_MAX / 2) / IQE_COUNT_MAX);
}

int esp_sdr_rx_paced_start(uint32_t rate_hz)
{
	if (rate_hz < 10000U || ESP_SDR_CPU_HZ % rate_hz != 0U ||
	    ESP_SDR_PACED_INPUT_HZ % rate_hz != 0U) {
		return -EINVAL;
	}
	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	esp_sdr_rx_prepare();
	esp_sdr_paced_cycles_enable();
	memset(&stats, 0, sizeof(stats));
	rxp.step = ESP_SDR_CPU_HZ / rate_hz;
	rxp.rearm_every = MAX(1U, IQE_RUN_CYCLES / rxp.step);
	rxp.left = rxp.rearm_every;
	dc_measure(ESP_SDR_PACED_INPUT_HZ / rate_hz);
	rxp.pi = 0;
	rxp.pq = 0;
	rxp.ctrl1 = iqe_window_mode();
	sys_write32(rxp.ctrl1, IQE_CTRL1_REG);
	sys_write32(rxp.ctrl1 | IQE_CTRL1_EN, IQE_CTRL1_REG);
	k_busy_wait(1);
	sys_write32(rxp.ctrl1 | IQE_CTRL1_EN | IQE_CTRL1_START, IQE_CTRL1_REG);
	rxp.target = esp_sdr_paced_cycles() + rxp.step;
	rx_on = true;
	return 0;
}

ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_rx_paced_poll) bool esp_sdr_rx_paced_poll(int32_t *i, int32_t *q)
{
	uint32_t now = esp_sdr_paced_cycles();
	int32_t sum_i, sum_q, q_before;

	if ((int32_t)(now - rxp.target) < 0) {
		return false;
	}
	note_late(now - rxp.target, rxp.step);
	/* Q before and after I: their mean is taken at the instant I is (no I/Q skew). */
	q_before = (int32_t)sys_read32(IQE_SUM_Q_REG) >> 6;
	sum_i = (int32_t)sys_read32(IQE_SUM_I_REG) >> 6;
	sum_q = (q_before + ((int32_t)sys_read32(IQE_SUM_Q_REG) >> 6)) / 2;
	*i = sum_i - rxp.pi - rxp.oi;
	*q = sum_q - rxp.pq - rxp.oq;
	rxp.acc_i += sum_i - rxp.pi;
	rxp.acc_q += sum_q - rxp.pq;
	if (++rxp.acc_n == DC_TRACK_N) {
		dc_track();
	}
	rxp.pi = sum_i;
	rxp.pq = sum_q;
	if (--rxp.left == 0U) {
		/* Restart before the count runs out; the next window starts from zero. */
		iqe_start();
		rxp.pi = 0;
		rxp.pq = 0;
		rxp.left = rxp.rearm_every;
		stats.events++;
	}
	rxp.target += rxp.step;
	stats.samples++;
	return true;
}

/* One compare in the common case, the clamp only when out of range. */
static inline uint32_t sat8(int32_t value)
{
	if (unlikely((uint32_t)(value + 127) > 254U)) {
		value = value < 0 ? -127 : 127;
	}
	return (uint8_t)value;
}

/*
 * esp_sdr_rx_paced_poll() a chunk at a time, for MS/s: the state in registers, no call per
 * sample. A poll whole steps late (the caller's I/O between calls) gets sums spanning that many
 * windows more: each missed sample gets an equal share, so that the samples stay on their grid
 * (catching up with short windows would skew the next dozens of them). In RAM: a cache miss
 * would move samples.
 */
ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_rx_paced_fill_iq8)
__attribute__((optimize("O3"))) uint32_t
	esp_sdr_rx_paced_fill_iq8(int8_t *out, size_t count_samples, unsigned int shift)
{
	uint16_t *pair = (uint16_t *)out;
	uint32_t target = rxp.target, step = rxp.step, left = rxp.left, late = 0;
	/* The shift rounds to the nearest: half a step comes off with the DC. */
	int32_t half = shift != 0U ? 1 << (shift - 1U) : 0;
	int32_t prev_i = rxp.pi, prev_q = rxp.pq, offset_i = rxp.oi - half,
		offset_q = rxp.oq - half, acc_i = 0, acc_q = 0;

#pragma GCC unroll 2
	for (size_t k = 0; k < count_samples; k++) {
		uint32_t now;
		int32_t q_before, sum_i, sum_q, diff_i, diff_q;

		do {
			now = esp_sdr_paced_cycles();
		} while ((int32_t)(now - target) < 0);
		q_before = (int32_t)sys_read32(IQE_SUM_Q_REG) >> 6;
		sum_i = (int32_t)sys_read32(IQE_SUM_I_REG) >> 6;
		sum_q = (q_before + ((int32_t)sys_read32(IQE_SUM_Q_REG) >> 6)) >> 1;
		diff_i = sum_i - prev_i;
		diff_q = sum_q - prev_q;
		acc_i += diff_i;
		acc_q += diff_q;
		prev_i = sum_i;
		prev_q = sum_q;
		if (unlikely(now - target >= step)) {
			uint32_t miss =
				MIN((now - target) / step, (uint32_t)(count_samples - 1U - k));

			late++;
			diff_i /= (int32_t)(miss + 1U);
			diff_q /= (int32_t)(miss + 1U);
			for (uint32_t j = 0; j < miss; j++) {
				pair[k++] = (uint16_t)(sat8((diff_i - offset_i) >> shift) |
						       (sat8((diff_q - offset_q) >> shift) << 8));
			}
			target += miss * step;
			/* The estimator counted those windows too. */
			left = left > miss ? left - miss : 1U;
		}
		pair[k] = (uint16_t)(sat8((diff_i - offset_i) >> shift) |
				     (sat8((diff_q - offset_q) >> shift) << 8));
		if (unlikely(--left == 0U)) {
			iqe_start();
			prev_i = 0;
			prev_q = 0;
			left = rxp.rearm_every;
			stats.events++;
		}
		target += step;
	}
	rxp.target = target;
	rxp.left = left;
	rxp.pi = prev_i;
	rxp.pq = prev_q;
	rxp.acc_i = acc_i;
	rxp.acc_q = acc_q;
	rxp.acc_n = count_samples;
	dc_track();
	stats.samples += count_samples;
	stats.late += late;
	return late;
}

void esp_sdr_rx_paced_stop(void)
{
	if (!rx_on) {
		return;
	}
	sys_write32(rxp.ctrl1 | IQE_CTRL1_EN, IQE_CTRL1_REG);
	k_busy_wait(1);
	sys_write32(rxp.ctrl1, IQE_CTRL1_REG);
	rx_on = false;
	k_mutex_unlock(&esp_sdr_lock);
}
#endif /* IQE_CTRL1_REG */

static struct {
	uint32_t step, target, ph, l, pos, upper, next, orig;
	esp_sdr_tx_paced_input_t input;
	void *user;
	uint32_t power, mhz;
	int16_t coef[FIR_MAX_L][FIR_TAPS];
#if !defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
	/* History, newest first, mirrored so that a window is contiguous. */
	int16_t hi[2 * FIR_TAPS], hq[2 * FIR_TAPS];
#endif
} txp;

#if defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
/* The blocks of DAC words and the input history: internal RAM, read by both cores. */
static struct esp_sdr_paced_blk txb ESP_SDR_DATA(STATE, txb);

ESP_SDR_STACK_DEFINE(fill_stack, CONFIG_ESP_SDR_PACED_FILL_STACK_SIZE);
static struct k_thread fill_thread ESP_SDR_DATA_F(STATE, fill_thread, ATOMIC);

/* Between start and stop, shared with the fill thread (atomics; no kernel calls on its path). */
static struct {
	uint32_t up, req, done, quit;
	uint32_t cpu;
	bool created;
} fl ESP_SDR_DATA(STATE, fl);

/* The fill thread: the input callback and the FIR, no kernel call. */
ESP_SDR_CODE(PACED_SAMPLE, fill_main) static void fill_main(void *p1, void *p2, void *p3)
{
	bool run = false;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	__atomic_store_n(&fl.up, 1U, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&fl.quit, __ATOMIC_ACQUIRE)) {
		if (!run) {
			/* The first two blocks, on request of esp_sdr_paced_sync(). */
			if (__atomic_load_n(&fl.req, __ATOMIC_ACQUIRE) != 0U) {
				esp_sdr_paced_blk_prefill(&txb);
				run = true;
				__atomic_store_n(&fl.done, 1U, __ATOMIC_RELEASE);
			}
		} else if (esp_sdr_paced_blk_work(&txb)) {
			esp_sdr_paced_blk_fill(&txb, PBLK_MAX_WORDS);
			continue;
		}
		__asm__ volatile("nop");
	}
}

/*
 * The fill thread on the core the caller is not on, up before the radio is touched. The caller
 * must stay on its core until the stop (pin it; apps built with CPU_MASK_PIN_ONLY do): the fill
 * thread outranks every thread on its core, so a caller moved there would not run again before
 * the stop. esp_sdr_paced_sync() refuses (-EPERM) a caller it finds on that core.
 */
static int fill_up(void)
{
	unsigned int key = arch_irq_lock();
	uint32_t cpu = arch_proc_id() == 0U ? 1U : 0U;
	int ret;

	arch_irq_unlock(key);
	if (arch_num_cpus() < 2U) {
		LOG_ERR("paced tx: no second core to fill the blocks");
		return -ENODEV;
	}
	memset(&fl, 0, sizeof(fl));
	fl.cpu = cpu;
	k_thread_create(&fill_thread, fill_stack, K_KERNEL_STACK_SIZEOF(fill_stack), fill_main,
			NULL, NULL, NULL, K_PRIO_COOP(0),
			IS_ENABLED(CONFIG_FPU_SHARING) ? K_FP_REGS : 0, K_FOREVER);
	k_thread_name_set(&fill_thread, "esp_sdr_paced_fill");
	fl.created = true;
	/* A running thread would not move: -EINVAL. */
	ret = k_thread_cpu_pin(&fill_thread, (int)cpu);
	if (ret != 0) {
		LOG_ERR("paced tx: pinning the fill thread to CPU %u: %d", cpu, ret);
		fl.created = false;
		k_thread_abort(&fill_thread);
		return -ENODEV;
	}
	k_thread_start(&fill_thread);
	for (int wait_ms = 0; wait_ms < 200 && !__atomic_load_n(&fl.up, __ATOMIC_ACQUIRE);
	     wait_ms++) {
		k_msleep(1);
	}
	if (!__atomic_load_n(&fl.up, __ATOMIC_ACQUIRE)) {
		LOG_ERR("paced tx: CPU %u does not run the fill thread", cpu);
		k_thread_abort(&fill_thread);
		fl.created = false;
		return -ENODEV;
	}
	return 0;
}

static void fill_down(void)
{
	if (!fl.created) {
		return;
	}
	__atomic_store_n(&fl.quit, 1U, __ATOMIC_RELEASE);
	if (k_thread_join(&fill_thread, K_SECONDS(1)) != 0) {
		LOG_ERR("paced tx: the fill thread (the input callback?) does not stop");
		k_thread_abort(&fill_thread);
	}
	fl.created = false;
	if (IS_ENABLED(CONFIG_THREAD_STACK_INFO) && IS_ENABLED(CONFIG_INIT_STACKS)) {
		size_t unused;

		if (k_thread_stack_space_get(&fill_thread, &unused) == 0) {
			LOG_INF("paced tx: fill stack %u B free of %u B", (unsigned int)unused,
				(unsigned int)K_KERNEL_STACK_SIZEOF(fill_stack));
		}
	}
}
#endif

/* Blackman-windowed sinc low-pass at the input Nyquist frequency, split into L phases (Q15). */
static void fir_design(uint32_t interp)
{
	uint32_t total_taps = interp * FIR_TAPS;
	double impulse[FIR_MAX_L * FIR_TAPS], sum = 0.0;

	for (uint32_t k = 0; k < total_taps; k++) {
		double sinc_arg = ((double)k - (double)(total_taps - 1U) / 2.0) / (double)interp;

		impulse[k] = esp_sdr_sinc(sinc_arg) *
			     (double)esp_sdr_window(ESP_SDR_WINDOW_BLACKMAN, k, total_taps - 1U);
		sum += impulse[k];
	}
	for (uint32_t phase = 0; phase < interp; phase++) {
		for (uint32_t k = 0; k < FIR_TAPS; k++) {
			txp.coef[phase][k] = (int16_t)lround(impulse[phase + k * interp] *
							     (double)interp / sum * 32767.0);
		}
	}
}

unsigned int esp_sdr_tx_paced_power_max(void)
{
	return TX_POWER_MAX;
}

#if !defined(CONFIG_SOC_SERIES_ESP32S31)
#if !defined(CONFIG_SOC_SERIES_ESP32C5)
/* Transmit range in MHz: what the vendor tone path tunes (C6 2.4 GHz). */
static void tx_range(uint32_t *min_mhz, uint32_t *max_mhz)
{
	*min_mhz = 2400U;
	*max_mhz = 2500U;
}
#endif

int esp_sdr_tx_chain_on(unsigned int power)
{
#if !defined(CONFIG_SOC_SERIES_ESP32C5)
	uint32_t min_mhz, max_mhz;

	tx_range(&min_mhz, &max_mhz);
#endif
	if (power > TX_POWER_MAX) {
		return -EINVAL;
	}
#if defined(CONFIG_SOC_SERIES_ESP32C5)
	/* The same measured lock windows as receive (frequency plus offset), 2.4 and 5 GHz. */
	if (!esp_sdr_c5_lo_in_window()) {
		return -ERANGE;
	}
#else
	if (esp_sdr_freq_mhz < min_mhz || esp_sdr_freq_mhz > max_mhz) {
		return -ERANGE;
	}
#endif
	/*
	 * The vendor CW turns the transmit chain on (pbus debug mode, TX clock,
	 * calibrated DC) on the channel holding the frequency; stopping its tone
	 * hands the DAC to the data path and keeps the chain on. Then only the PLL
	 * moves to the exact frequency: a second channel setup would undo the
	 * front-end forcing.
	 */
	txp.mhz = esp_sdr_freq_mhz;
	txp.power = power;
#if defined(CONFIG_SOC_SERIES_ESP32C5)
	/* Below 2400 MHz the channel setup wraps (index (f - 2400) & 0x7f): set up at 2400. */
	esp_phy_wifi_tx_tone(1, MAX(txp.mhz, 2400U), (TX_POWER_MAX - power) * TX_BACKOFF_STEP);
#else
	esp_phy_wifi_tx_tone(1, txp.mhz, (TX_POWER_MAX - power) * TX_BACKOFF_STEP);
#endif
	phy_stop_tx_tone(1);
	esp_sdr_corr_refresh();
#if defined(CONFIG_SOC_SERIES_ESP32C5)
	/*
	 * The tone path set up the channel at the MHz, or at 2400 below it: the PLL then moves to
	 * the exact frequency, always below 2400, else only for a kHz offset (as esp_sdr_tune()).
	 */
	uint64_t want = (uint64_t)txp.mhz * 1000000U + (int64_t)esp_sdr_fofs_khz * 1000;
	int64_t exact;
	int32_t khz = esp_sdr_pll_khz(want, txp.mhz * 1000U, &exact);

	esp_sdr_tuned((int64_t)txp.mhz * 1000000 + (int64_t)khz * 1000 - exact, false);
	if (khz != 0 || txp.mhz < 2400U) {
		phy_set_rf_freq_offset(phy_param[PHY_PARAM_XTAL], txp.mhz, khz);
	}
#else
	/* The tone path tunes the PLL to the RF itself, not through the 5/6 divider. */
	uint64_t want = (uint64_t)txp.mhz * 1000000U + (int64_t)esp_sdr_fofs_khz * 1000;
	int64_t exact;
	int32_t khz = esp_sdr_pll_khz(want, txp.mhz * 1000U, &exact);

	esp_sdr_tuned((int64_t)txp.mhz * 1000000 + (int64_t)khz * 1000 - exact, false);
	phy_set_freq(txp.mhz, khz);
#endif
	return 0;
}

void esp_sdr_tx_chain_off(void)
{
	esp_phy_wifi_tx_tone(0, txp.mhz, (TX_POWER_MAX - txp.power) * TX_BACKOFF_STEP);
	/* Back to receive at the frequency in use. */
	(void)esp_sdr_retune();
}
#endif /* !CONFIG_SOC_SERIES_ESP32S31 */

int esp_sdr_tx_paced_start(uint32_t rate_hz, unsigned int interp, unsigned int power,
			   esp_sdr_tx_paced_input_t input, void *user)
{
	int ret;

	if (rate_hz == 0U || !(interp == 1U || interp == 2U || interp == 4U || interp == 8U) ||
	    ESP_SDR_CPU_HZ % (rate_hz * interp) != 0U || power > TX_POWER_MAX || input == NULL) {
		return -EINVAL;
	}
	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
#if defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
	/* The lock is recursive: a second start from the owner would get through it. */
	if (tx_on) {
		return -EBUSY;
	}
#endif
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
#if defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
	ret = fill_up();
	if (ret != 0) {
		k_mutex_unlock(&esp_sdr_lock);
		return ret;
	}
#endif
	ret = esp_sdr_tx_chain_on(power);
	if (ret != 0) {
#if defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
		fill_down();
#endif
		k_mutex_unlock(&esp_sdr_lock);
		return ret;
	}
	esp_sdr_paced_cycles_enable();
	memset(&stats, 0, sizeof(stats));
	fir_design(interp);
#if !defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
	memset(txp.hi, 0, sizeof(txp.hi));
	memset(txp.hq, 0, sizeof(txp.hq));
#endif
	txp.l = interp;
	txp.ph = 0;
	txp.pos = 0;
	txp.input = input;
	txp.user = user;
	txp.orig = sys_read32(TXDC_REG);
	txp.upper = (txp.orig & ~TXDC_IQ) | TXDC_INJECT;
	txp.next = txp.upper;
	txp.step = ESP_SDR_CPU_HZ / (rate_hz * interp);
#if defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
	/*
	 * No input is taken yet: esp_sdr_paced_sync() has the fill thread take the first two
	 * blocks, so that the caller can still load what the input reads between the start and the
	 * sync.
	 */
	esp_sdr_paced_blk_init(&txb, interp, CONFIG_ESP_SDR_PACED_BLOCK_WORDS, txp.coef, txp.upper,
			       input, user);
#endif
	txp.target = esp_sdr_paced_cycles() + txp.step;
	tx_on = true;
	return 0;
}

#if defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
BUILD_ASSERT(CONFIG_ESP_SDR_PACED_BLOCK_WORDS % 8 == 0,
	     "a block holds whole inputs of every phase count");

/* The store, then the next word off the block: the swap is the only other work. */
ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_tx_paced_poll) bool esp_sdr_tx_paced_poll(void)
{
	uint32_t now = esp_sdr_paced_cycles();

	if ((int32_t)(now - txp.target) < 0) {
		return false;
	}
	note_late(now - txp.target, txp.step);
	sys_write32(txp.next, TXDC_REG);
	txp.next = esp_sdr_paced_blk_pop(&txb);
	txp.target += txp.step;
	return true;
}

ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_tx_paced_samples) uint64_t esp_sdr_tx_paced_samples(void)
{
	return esp_sdr_paced_blk_played(&txb);
}
#else
/* The DAC word, each component clamped to +-511. */
static inline uint32_t iq10(int32_t i, int32_t q)
{
	return esp_sdr_tx_word((int16_t)CLAMP(i, -511, 511), (int16_t)CLAMP(q, -511, 511));
}

ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_tx_paced_poll) bool esp_sdr_tx_paced_poll(void)
{
	uint32_t now = esp_sdr_paced_cycles();
	const int16_t *coef, *hist_i, *hist_q;
	int32_t acc_i, acc_q;

	if ((int32_t)(now - txp.target) < 0) {
		return false;
	}
	note_late(now - txp.target, txp.step);
	sys_write32(txp.next, TXDC_REG);
	if (txp.ph == 0U) {
		int16_t i = 0, q = 0;

		if (!txp.input(txp.user, &i, &q)) {
			i = 0;
			q = 0;
			stats.events++;
		}
		stats.samples++;
		txp.pos = txp.pos == 0U ? FIR_TAPS - 1U : txp.pos - 1U;
		/* Full scale 32767 to the DAC's 511. */
		txp.hi[txp.pos] = txp.hi[txp.pos + FIR_TAPS] = (int16_t)(i >> 6);
		txp.hq[txp.pos] = txp.hq[txp.pos + FIR_TAPS] = (int16_t)(q >> 6);
	}
	if (txp.l == 1U) {
		/* No interpolation: the input goes to the DAC as it is. */
		txp.next = txp.upper | iq10(txp.hi[txp.pos], txp.hq[txp.pos]);
		txp.target += txp.step;
		return true;
	}
	coef = txp.coef[txp.ph];
	hist_i = &txp.hi[txp.pos];
	hist_q = &txp.hq[txp.pos];
	acc_i = coef[0] * hist_i[0] + coef[1] * hist_i[1] + coef[2] * hist_i[2] +
		coef[3] * hist_i[3] + coef[4] * hist_i[4] + coef[5] * hist_i[5] +
		coef[6] * hist_i[6] + coef[7] * hist_i[7];
	acc_q = coef[0] * hist_q[0] + coef[1] * hist_q[1] + coef[2] * hist_q[2] +
		coef[3] * hist_q[3] + coef[4] * hist_q[4] + coef[5] * hist_q[5] +
		coef[6] * hist_q[6] + coef[7] * hist_q[7];
	txp.next = txp.upper | iq10(acc_i >> 15, acc_q >> 15);
	txp.ph = (txp.ph + 1U) & (txp.l - 1U);
	txp.target += txp.step;
	return true;
}

#endif

#if !defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_tx_paced_samples) uint64_t esp_sdr_tx_paced_samples(void)
{
	return stats.samples;
}
#endif

void esp_sdr_tx_paced_stop(void)
{
	if (!tx_on) {
		return;
	}
	sys_write32(txp.orig, TXDC_REG);
#if defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
	/* The fill thread is gone before the counts are read and the next start. */
	fill_down();
	/* Kept for esp_sdr_paced_get_stats() after the stream. */
	esp_sdr_paced_blk_stats(&txb, &stats.samples, &stats.events);
	stats.starved = txb.starved;
#endif
	esp_sdr_tx_chain_off();
	tx_on = false;
	k_mutex_unlock(&esp_sdr_lock);
}
int esp_sdr_paced_sync(void)
{
#if defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
	if (tx_on && !txb.primed) {
		/* The fill thread takes 2 blocks of inputs while we wait: before the clock
		 * restarts. */
		uint32_t start_cycles = esp_sdr_paced_cycles();

		/* The caller cannot run on the fill core: it is moved, and must be pinned. */
		if (arch_proc_id() == fl.cpu) {
			LOG_ERR("paced tx: the caller runs on CPU %u, the fill core; pin it",
				fl.cpu);
			return -EPERM;
		}
		__atomic_store_n(&fl.req, 1U, __ATOMIC_RELEASE);
		while (!__atomic_load_n(&fl.done, __ATOMIC_ACQUIRE) &&
		       esp_sdr_paced_cycles() - start_cycles < ESP_SDR_CPU_HZ) {
		}
		if (!__atomic_load_n(&fl.done, __ATOMIC_ACQUIRE)) {
			/*
			 * Nothing is played from the blocks, whenever the fill ends: until the play
			 * the poll replays the idle word (starved). The caller stops the stream; a
			 * second sync may still succeed when the fill was only slow.
			 */
			LOG_ERR("paced tx: no blocks from the fill thread on CPU %u within 1 s "
				"(the "
				"input callback blocks, or that core is held)",
				fl.cpu);
			return -ETIMEDOUT;
		}
		esp_sdr_paced_blk_play(&txb);
	}
#endif
	if (tx_on) {
		txp.target = esp_sdr_paced_cycles() + txp.step;
		return 0;
	}
#if defined(IQE_CTRL1_REG)
	rxp.target = esp_sdr_paced_cycles() + rxp.step;
#endif
	return 0;
}

uint32_t esp_sdr_paced_deadline(void)
{
	if (tx_on) {
		return txp.target;
	}
#if defined(IQE_CTRL1_REG)
	return rxp.target;
#else
	return esp_sdr_paced_cycles();
#endif
}

void esp_sdr_paced_get_stats(struct esp_sdr_paced_stats *out_stats)
{
	*out_stats = stats;
#if defined(CONFIG_ESP_SDR_PACED_TX_BLOCK)
	if (tx_on) {
		/* As played, not as pulled: the fill runs blocks ahead. */
		esp_sdr_paced_blk_stats(&txb, &out_stats->samples, &out_stats->events);
		out_stats->starved = txb.starved;
	}
#endif
}
