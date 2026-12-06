/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Receive: gain, analog low-pass, burst and decimated capture.
 */

#include <errno.h>
#include <limits.h>
#include <stdbool.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/util/lock.h>
#include <esp_sdr/util/reg.h>

/* Upstream helpers, used unmodified. */
#include "rx_bandwidth.h"
#if !defined(CONFIG_SOC_SERIES_ESP32C5) && !defined(CONFIG_SOC_SERIES_ESP32S31)
#include "rx_lo.h"
#endif

#include "esp_sdr_priv.h"

/*
 * The baseband top's registers, for a caller inside the regi2c critical section. Here and not in
 * esp_sdr_priv.h: the ROM accessors are declared per chip, by what this file includes.
 */
static ALWAYS_INLINE unsigned int esp_sdr_bbtop_read_locked(unsigned int reg)
{
	return rom_chip_i2c_readReg(BBTOP_BLOCK, BBTOP_HOST, reg);
}

static ALWAYS_INLINE void esp_sdr_bbtop_write_locked(unsigned int reg, unsigned int value)
{
	rom_chip_i2c_writeReg(BBTOP_BLOCK, BBTOP_HOST, reg, value);
}

/* A burst's words, past the engine's settling ones. */
#if defined(CONFIG_SOC_SERIES_ESP32S31)
#define BURST_WORDS (ESP_SDR_S31_BURST_BANK + DUMP_FIRST_WORD)
#else
#define BURST_WORDS (__esp_sdr_bank_start + DUMP_FIRST_WORD)
#endif

LOG_MODULE_DECLARE(esp_sdr, CONFIG_ESP_SDR_LOG_LEVEL);

static int lpf_code = ESP_SDR_RX_LPF_AUTO;
static int gain_index = ESP_SDR_RX_GAIN_AUTO;
static uint32_t lpf_saved[2];

static unsigned int gain_max(void)
{
	unsigned int max = FIELD_GET(AGC_GAIN_MAX, REG_READ(AGC_FORCE_REG));

	return max <= AGC_GAIN_MAX_VALID ? max : 0U;
}

#if defined(CONFIG_ESP_SDR_RFTEST)
/* When gain_apply() last ran (k_uptime_get()). */
static int64_t gain_applied_ms;
#endif

static void lpf_apply(void);

static void gain_apply(void)
{
#if defined(CONFIG_SOC_SERIES_ESP32S31)
	esp_sdr_s31_gain(gain_index >= 0 ? (int)MIN((unsigned int)gain_index, gain_max()) : -1);
	gain_applied_ms = k_uptime_get();
#elif defined(CONFIG_ESP_SDR_RFTEST)
	bool manual = gain_index >= 0;
	unsigned int index = manual ? MIN((unsigned int)gain_index, gain_max())
				    : MIN(AGC_DEFAULT_INDEX, gain_max());
	uint32_t start_cycles = k_cycle_get_32();

	/* Releasing the force (manual false) hands control back to the AGC. */
	force_rx_gain(manual, index, 0);
	esp_sdr_counters.gain_apply_us = k_cyc_to_us_ceil32(k_cycle_get_32() - start_cycles);
	gain_applied_ms = k_uptime_get();
#elif defined(CONFIG_SOC_SERIES_ESP32)
	/* As upstream: the force bit and the index in the AGC register itself. */
	uint32_t agc = REG_READ(AGC_FORCE_REG) & ~(AGC_FORCE_INDEX | AGC_FORCE_EN);

	if (gain_index >= 0) {
		agc |= FIELD_PREP(AGC_FORCE_INDEX, MIN((unsigned int)gain_index, gain_max())) |
		       AGC_FORCE_EN;
	}
	REG_WRITE(AGC_FORCE_REG, agc);
#endif
}

/*
 * A forced gain is occasionally lost (measured, cause unknown: after some
 * thousand transmissions; the AGC then takes over and, with nothing on air,
 * raises the noise floor by up to 30 dB, until the next turnaround forces it
 * again). Re-forced at a capture when the last time is more than 20 ms ago.
 */
#define GAIN_REFRESH_MS 20

ESP_SDR_CODE(PACED_CHUNK, esp_sdr_rx_gain_refresh_after)
bool esp_sdr_rx_gain_refresh_after(uint32_t max_age_ms)
{
#if defined(CONFIG_ESP_SDR_RFTEST)
	if (gain_index >= 0 && k_uptime_get() - gain_applied_ms > (int64_t)max_age_ms) {
		esp_sdr_counters.gain_refreshed++;
		gain_apply();
		return true;
	}
#else
	ARG_UNUSED(max_age_ms);
#endif
	return false;
}

ESP_SDR_CODE(PACED_CHUNK, esp_sdr_rx_gain_refresh) bool esp_sdr_rx_gain_refresh(void)
{
	return esp_sdr_rx_gain_refresh_after(GAIN_REFRESH_MS);
}

/* Passive: the MAC and AGC own the front end, a capture only samples (esp_sdr_rx_set_passive()). */
static bool rx_passive;

/* The radio may be touched now: initialized and, with the arbiter, claimed or Wi-Fi's own. */
#define SDR_LIVE() (esp_sdr_ready && esp_sdr_arb_gate(rx_passive) == 0)

static void rx_front_end(bool retune, uint32_t settle_us)
{
	if (rx_passive) {
		return;
	}
	if (retune) {
		esp_sdr_tune();
	}
#if defined(CONFIG_SOC_SERIES_ESP32S31)
	/* The gain's own sequence sets the front end up too; nothing transmits here. */
	gain_apply();
	lpf_apply();
	k_busy_wait(settle_us);
	return;
#else
#if !defined(CONFIG_SOC_SERIES_ESP32)
	/* The ESP32 never transmits here. */
	phy_stop_tx_tone(1);
#endif
#if defined(CONFIG_ESP_SDR_RFTEST) && defined(CONFIG_SOC_SERIES_ESP32S3)
	force_txon_mode(0, 0, 0);
#endif
	phy_pbus_workmode();
	phy_pbus_xpd_tx_off();
	phy_pbus_xpd_rx_on(1);
	phy_set_rxclk_en(1);
	gain_apply();
#if !defined(CONFIG_SOC_SERIES_ESP32C5)
	/* The 5/6 LO divider is selected after RX setup, as upstream. */
	regi2c_enter_critical();
	rx_lo_select(esp_sdr_lo_divided());
	regi2c_exit_critical();
#endif
	lpf_apply();
	k_busy_wait(settle_us);
#endif
}

void esp_sdr_rx_prepare(void)
{
	/* Outside any regi2c critical section: the temperature sensor uses the bus too. */
	esp_sdr_corr_refresh();
	rx_front_end(true, SDR_RETUNE_SETTLE_US);
}

ESP_SDR_CODE(PACED_EVENT, esp_sdr_rx_resume) void esp_sdr_rx_resume(void)
{
	rx_front_end(esp_sdr_turn_retune, esp_sdr_turn_settle_us);
}

/*
 * The filter code is written at each front end setup and when it changes,
 * not around every capture: each I2C access costs tens of microseconds. The
 * PHY's own setting is read once, when leaving auto, and restored on return.
 */
static bool lpf_forced;

static void lpf_apply_locked(void);

static void lpf_apply(void)
{
	regi2c_enter_critical();
	lpf_apply_locked();
	regi2c_exit_critical();
}

static void lpf_apply_locked(void)
{
	if (lpf_code < 0) {
		if (lpf_forced) {
			for (unsigned int j = 0; j < ARRAY_SIZE(lpf_saved); j++) {
				esp_sdr_bbtop_write_locked(BBTOP_LPF_REG + j, lpf_saved[j]);
			}
			lpf_forced = false;
		}
		return;
	}
	for (unsigned int j = 0; j < ARRAY_SIZE(lpf_saved); j++) {
		unsigned int reg = BBTOP_LPF_REG + j;

		if (!lpf_forced) {
			lpf_saved[j] = esp_sdr_bbtop_read_locked(reg);
		}
		esp_sdr_bbtop_write_locked(reg, (lpf_saved[j] & ~BBTOP_LPF_DCAP) |
							(unsigned int)lpf_code);
	}
	lpf_forced = true;
}

#if defined(CONFIG_ESP_SDR_GAPLESS)
uint32_t esp_sdr_rx_gain_force_locked(int index)
{
	uint32_t start_cycles = k_cycle_get_32();

	gain_index = index;
	gain_apply();
	return k_cycle_get_32() - start_cycles;
}
#endif

int esp_sdr_rx_set_passive(bool passive)
{
#if defined(CONFIG_ESP_SDR_RFTEST) || defined(CONFIG_SOC_SERIES_ESP32)
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	if (passive && !rx_passive) {
		/* The AGC owns the gain, the PHY's filter codes come back. */
		gain_index = ESP_SDR_RX_GAIN_AUTO;
		lpf_code = ESP_SDR_RX_LPF_AUTO;
		if (SDR_LIVE()) {
			gain_apply();
			lpf_apply();
		}
	}
	rx_passive = passive;
	k_mutex_unlock(&esp_sdr_lock);
	return 0;
#else
	return passive ? -ENOTSUP : 0;
#endif
}

bool esp_sdr_rx_is_passive(void)
{
	return rx_passive;
}

int esp_sdr_rx_agc_index(void)
{
#if defined(CONFIG_SOC_SERIES_ESP32S3)
	return (int)FIELD_GET(AGC_FORCE_INDEX, REG_READ(AGC_FORCE_REG));
#else
	return -ENOTSUP;
#endif
}

int esp_sdr_rx_set_gain(int index)
{
	int ret;

	if (rx_passive && index != ESP_SDR_RX_GAIN_AUTO) {
		return -EBUSY;
	}

	if (index < ESP_SDR_RX_GAIN_AUTO) {
		return -EINVAL;
	}
	if (index >= 0 && !IS_ENABLED(CONFIG_ESP_SDR_RFTEST) &&
	    !IS_ENABLED(CONFIG_SOC_SERIES_ESP32)) {
		return -ENOTSUP;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	if (index > (int)gain_max()) {
		ret = -EINVAL;
	} else {
		/* As upstream: a forced index alone can leave stale RX state. */
		gain_index = index;
		ret = esp_sdr_retune();
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

int esp_sdr_rx_get_gain(void)
{
	return gain_index;
}

int esp_sdr_rx_gain_max(void)
{
	return (int)gain_max();
}

int esp_sdr_rx_set_bandwidth(uint32_t mhz)
{
	if (mhz != 0U && (mhz < RX_BANDWIDTH_MIN || mhz > RX_BANDWIDTH_MAX)) {
		return -EINVAL;
	}
#if defined(CONFIG_SOC_SERIES_ESP32C5)
	/* As upstream: above 23 MHz (or open) the PHY's wide path, a full channel setup. */
	int ret = esp_sdr_set_channel_bw(rx_bandwidth_phy_mode(mhz));

	if (ret != 0 && ret != -EAGAIN) {
		return ret;
	}
#endif
	return esp_sdr_rx_set_lpf(rx_bandwidth_dcap(mhz));
}

void esp_sdr_rx_bandwidth_range(uint32_t *min, uint32_t *max)
{
	*min = RX_BANDWIDTH_MIN;
	*max = RX_BANDWIDTH_MAX;
}

int esp_sdr_rx_set_lpf(int code)
{
	if (rx_passive && code != ESP_SDR_RX_LPF_AUTO) {
		return -EBUSY;
	}
	if (code < ESP_SDR_RX_LPF_AUTO || code > ESP_SDR_RX_LPF_MAX) {
		return -EINVAL;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	lpf_code = code;
	if (SDR_LIVE()) {
		lpf_apply();
	}
	k_mutex_unlock(&esp_sdr_lock);
	return 0;
}

int esp_sdr_rx_get_lpf(void)
{
	return lpf_code;
}

uint32_t esp_sdr_rx_rate_hz(enum esp_sdr_rate rate)
{
	switch (rate) {
	case ESP_SDR_RATE_80MSPS:
		return 80000000U;
#if defined(CONFIG_SOC_SERIES_ESP32S3) || defined(CONFIG_SOC_SERIES_ESP32)
	case ESP_SDR_RATE_40MSPS:
		return 40000000U;
	case ESP_SDR_RATE_16MSPS:
		return 16000000U;
#elif defined(CONFIG_SOC_SERIES_ESP32C5) || defined(CONFIG_SOC_SERIES_ESP32S31)
	case ESP_SDR_RATE_40MSPS:
		return 40000000U;
	case ESP_SDR_RATE_20MSPS:
		return 20000000U;
	case ESP_SDR_RATE_10MSPS:
		return 10000000U;
	case ESP_SDR_RATE_8MSPS:
		return 8000000U;
	case ESP_SDR_RATE_4MSPS:
		return 4000000U;
#endif
	default:
		return 0U;
	}
}

#if defined(CONFIG_SOC_SERIES_ESP32S3) || defined(CONFIG_SOC_SERIES_ESP32)
static uint32_t rate_bits(enum esp_sdr_rate rate)
{
	switch (rate) {
	case ESP_SDR_RATE_40MSPS:
		return DUMP_CTRL_40MSPS;
	case ESP_SDR_RATE_16MSPS:
		return DUMP_CTRL_16MSPS;
	default:
		return 0U;
	}
}
#endif

#if !defined(CONFIG_SOC_SERIES_ESP32S31)
/* Point the engine at the receive I/Q; returns the saved bank usage. */
uint32_t esp_sdr_dump_arm(uint32_t usage)
{
	uint32_t saved = DUMP_USAGE_READ();

	REG_WRITE(DUMP_CTRL_REG, 0);
#if defined(CONFIG_SOC_SERIES_ESP32S3) || defined(CONFIG_SOC_SERIES_ESP32)
	REG_WRITE(DUMP_CONFIG_REG, DUMP_CONFIG_IQ);
	DUMP_USAGE_WRITE((saved & ~DUMP_USAGE_M) | usage);
#else
#if defined(CONFIG_SOC_SERIES_ESP32C5)
	REG_WRITE(DUMP_CLK_FORCE_REG, UINT32_MAX);
	REG_SET_BIT(DUMP_CLK_EN_REG, DUMP_CLK_EN_BIT);
#else
	REG_WRITE(DUMP_CLK_FORCE0_REG, UINT32_MAX);
	REG_WRITE(DUMP_CLK_FORCE2_REG, DUMP_CLK_FORCE2);
	REG_WRITE(DUMP_CLK_FORCE1_REG, UINT32_MAX);
#endif
	REG_WRITE(DUMP_CONFIG_REG, (REG_READ(DUMP_CONFIG_REG) & ~DUMP_CONFIG_LANES) | DUMP_CONFIG_IQ);
	esp_sdr_reg_set_field((volatile uint32_t *)DUMP_MODE_REG, DUMP_MODE_SOURCE, DUMP_SOURCE_IQ);
#if !defined(CONFIG_SOC_SERIES_ESP32C5)
	REG_CLR_BIT(DUMP_GATE_REG, DUMP_GATE_BIT);
#endif
	REG_WRITE(DUMP_USAGE_REG, (saved & ~DUMP_USAGE_M) | usage);
	/* The bank switch must land before the engine starts writing. */
	__asm__ volatile("fence rw, rw" ::: "memory");
	(void)REG_READ(DUMP_USAGE_REG);
#endif
	return saved;
}

void esp_sdr_dump_disarm(uint32_t saved)
{
	REG_WRITE(DUMP_CTRL_REG, 0);
#if defined(CONFIG_SOC_SERIES_ESP32)
	/* As upstream: the engine lets go of SRAM1 before the CPUs get it back. */
	k_busy_wait(10);
#endif
	DUMP_USAGE_WRITE(saved);
#if !defined(CONFIG_SOC_SERIES_ESP32S3) && !defined(CONFIG_SOC_SERIES_ESP32)
	__asm__ volatile("fence rw, rw" ::: "memory");
	(void)REG_READ(DUMP_USAGE_REG);
#endif
}
#endif /* !CONFIG_SOC_SERIES_ESP32S31 */

/*
 * One capture into the bank; caller holds esp_sdr_lock. first_sample_cycles is the cycle count of
 * the first sample returned: at arming, but on the S31 settling words later.
 */
static void (*capture_hook)(void *user);
static void *capture_hook_user;

void esp_sdr_rx_set_capture_hook(void (*fn)(void *user), void *user)
{
	capture_hook = fn;
	capture_hook_user = user;
}

#if defined(CONFIG_SOC_SERIES_ESP32S31)
static int capture_locked(enum esp_sdr_rate rate, size_t count, volatile uint32_t *words,
			  uint32_t usage, uint32_t *elapsed_us, uint64_t *first_sample_cycles)
{
	uint32_t past = 0U;
	int ret;

	ARG_UNUSED(words);
	ARG_UNUSED(usage);

	ret = esp_sdr_s31_capture(rate, count, capture_hook, capture_hook_user, elapsed_us, &past);
	/*
	 * The samples returned end where the engine stopped, but for what it wrote after them while
	 * a hook ran: their first, not the engine's start.
	 */
	*first_sample_cycles = k_cycle_get_64() - (uint64_t)(count + past) * sys_clock_hw_cycles_per_sec() /
					 esp_sdr_rx_rate_hz(rate);
	return ret;
}
#else
static int capture_locked(enum esp_sdr_rate rate, size_t count, volatile uint32_t *words,
			  uint32_t usage, uint32_t *elapsed_us, uint64_t *first_sample_cycles)
{
	uint32_t saved, ctrl, start, elapsed;
	bool done;

	/*
	 * The engine fills the bank in order: a sentinel left in the first or
	 * last word means a short capture. Checking every word cost 1.2 ms for
	 * a full bank.
	 */
	words[0] = SENTINEL;
	words[count - 1] = SENTINEL;

	(void)esp_sdr_rx_gain_refresh();
	*first_sample_cycles = k_cycle_get_64();
	start = (uint32_t)*first_sample_cycles;
	saved = esp_sdr_dump_arm(usage);

#if defined(CONFIG_SOC_SERIES_ESP32S3) || defined(CONFIG_SOC_SERIES_ESP32)
	ctrl = DUMP_CTRL_RUN | rate_bits(rate) | FIELD_PREP(DUMP_CTRL_COUNT, count);
#else
#if defined(CONFIG_SOC_SERIES_ESP32C5)
	/* The enum values are the engine's rate indices. */
	REG_WRITE(DUMP_MODE_REG, (REG_READ(DUMP_MODE_REG) & ~DUMP_MODE_RATE) |
					 FIELD_PREP(DUMP_MODE_RATE, (uint32_t)rate));
#else
	ARG_UNUSED(rate);
#endif
	ctrl = DUMP_CTRL_RUN | FIELD_PREP(DUMP_CTRL_COUNT, count);
	/* As upstream: clear a stale done flag before running. */
	REG_WRITE(DUMP_CTRL_REG, FIELD_PREP(DUMP_CTRL_COUNT, count) | DUMP_CTRL_DONE);
#endif
	REG_WRITE(DUMP_CTRL_REG, ctrl);
	REG_WRITE(DUMP_CTRL_REG, ctrl | DUMP_CTRL_TRIGGER);
	REG_WRITE(DUMP_CTRL_REG, ctrl);
	if (capture_hook != NULL) {
		capture_hook(capture_hook_user);
	}
	do {
		done = (REG_READ(DUMP_CTRL_REG) & DUMP_CTRL_DONE) != 0U;
		elapsed = k_cyc_to_us_floor32(k_cycle_get_32() - start);
	} while (!done && elapsed < DUMP_TIMEOUT_US);

	esp_sdr_dump_disarm(saved);

	if (!done) {
		return -ETIMEDOUT;
	}
	if (words[0] == SENTINEL || words[count - 1] == SENTINEL) {
		return -ETIMEDOUT;
	}
	*elapsed_us = elapsed;
	return 0;
}
#endif /* CONFIG_SOC_SERIES_ESP32S31 */

/* A capture if the radio is initialized and, with the arbiter, ours (or Wi-Fi's, if passive). */
static int capture_gated(enum esp_sdr_rate rate, size_t count, volatile uint32_t *words,
			 uint32_t usage, uint32_t *elapsed_us, uint64_t *first_sample_cycles)
{
	int ret;

	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
	ret = esp_sdr_arb_gate(rx_passive);
	if (ret != 0) {
		return ret;
	}
	return capture_locked(rate, count, words, usage, elapsed_us, first_sample_cycles);
}

int esp_sdr_rx_capture(enum esp_sdr_rate rate, size_t count, struct esp_sdr_rx_burst *burst)
{
	uint32_t usage, elapsed;
	uint64_t first_sample_cycles;
	int ret;

	if (esp_sdr_rx_rate_hz(rate) == 0U || count < ESP_SDR_SAMPLES_MIN ||
	    count > ESP_SDR_SAMPLES_MAX || esp_sdr_bank_usage(&usage) != 0) {
		return -EINVAL;
	}

	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	ret = capture_gated(rate, count, __esp_sdr_bank_start, usage, &elapsed, &first_sample_cycles);
	if (ret == 0) {
		burst->words = BURST_WORDS;
		burst->count = count;
		burst->elapsed_us = elapsed;
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

#if defined(CONFIG_SOC_SERIES_ESP32S31)
/* The longest window of the slowest rate, a Wi-Fi frame in one of them left out by the median. */
#define DC_BURSTS 5U

static bool dc_measure_bursts(int32_t mean[2], void *user)
{
	int32_t seen[2][DC_BURSTS];
	uint32_t elapsed;

	ARG_UNUSED(user);
	for (unsigned int burst = 0; burst < DC_BURSTS; burst++) {
		const uint32_t *words = BURST_WORDS;
		int32_t sum_i = 0, sum_q = 0;
		uint32_t past;

		if (esp_sdr_s31_capture(ESP_SDR_RATE_4MSPS, ESP_SDR_SAMPLES_MAX, NULL, NULL, &elapsed,
					&past) != 0) {
			return false;
		}
		for (size_t j = 0; j < ESP_SDR_SAMPLES_MAX; j++) {
			sum_i += esp_sdr_rx_i(words[j]);
			sum_q += esp_sdr_rx_q(words[j]);
		}
		/* 10-bit counts to 1/256 of an 8-bit step: times 64. */
		seen[0][burst] = (sum_i * 64) / (int32_t)ESP_SDR_SAMPLES_MAX;
		seen[1][burst] = (sum_q * 64) / (int32_t)ESP_SDR_SAMPLES_MAX;
	}
	for (unsigned int axis = 0; axis < 2U; axis++) {
		for (unsigned int i = 1; i < DC_BURSTS; i++) {
			for (unsigned int j = i; j > 0U && seen[axis][j - 1U] > seen[axis][j]; j--) {
				int32_t swap = seen[axis][j];

				seen[axis][j] = seen[axis][j - 1U];
				seen[axis][j - 1U] = swap;
			}
		}
		mean[axis] = seen[axis][DC_BURSTS / 2U];
	}
	return true;
}

int esp_sdr_rx_dc_calibrate(struct esp_sdr_rx_dc *result)
{
	int ret;

	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	ret = esp_sdr_ready ? esp_sdr_s31_dc_calibrate(dc_measure_bursts, NULL, result) : -EAGAIN;
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}
#endif /* CONFIG_SOC_SERIES_ESP32S31 */

int esp_sdr_rx_capture_with(enum esp_sdr_rate rate, size_t count, esp_sdr_rx_words_fn_t words_fn,
			    void *user, uint64_t *first_ns)
{
	uint32_t usage, elapsed;
	uint64_t first_sample_cycles;
	int ret;

	if (esp_sdr_rx_rate_hz(rate) == 0U || count < ESP_SDR_SAMPLES_MIN ||
	    count > ESP_SDR_SAMPLES_MAX || esp_sdr_bank_usage(&usage) != 0) {
		return -EINVAL;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	ret = capture_gated(rate, count, __esp_sdr_bank_start, usage, &elapsed, &first_sample_cycles);
	if (ret == 0) {
		/* Still under the lock: another thread's capture or transmit reuses the bank. */
		words_fn(user, BURST_WORDS, count);
		*first_ns = k_cyc_to_ns_floor64(first_sample_cycles);
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

static void words_to_iq(void *user, const uint32_t *words, size_t count)
{
	struct esp_sdr_iq16 *out = user;

	for (size_t j = 0; j < count; j++) {
		out[j].i = esp_sdr_rx_i(words[j]);
		out[j].q = esp_sdr_rx_q(words[j]);
	}
}

int esp_sdr_rx_capture_iq(enum esp_sdr_rate rate, size_t count, struct esp_sdr_iq16 *out,
			  uint64_t *first_ns)
{
	return esp_sdr_rx_capture_with(rate, count, words_to_iq, out, first_ns);
}

int esp_sdr_rx_capture_bank(enum esp_sdr_rate rate, size_t count, int bank,
			    struct esp_sdr_rx_burst *burst)
{
	uint32_t usage, elapsed;
	uint32_t *words;
	uint64_t first_sample_cycles;
	int ret;

	if (bank == 0) {
		return esp_sdr_rx_capture(rate, count, burst);
	}
	if (bank != 1 || ESP_SDR_BANKS < 2 || esp_sdr_rx_rate_hz(rate) == 0U ||
	    count < ESP_SDR_SAMPLES_MIN || count > ESP_SDR_SAMPLES_MAX) {
		return -EINVAL;
	}
#if defined(CONFIG_ESP_SDR_BANK1)
	words = __esp_sdr_bank1_start;
#else
	words = NULL;
#endif
	usage = BIT(1) << DUMP_USAGE_S;

	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	ret = capture_gated(rate, count, words, usage, &elapsed, &first_sample_cycles);
	if (ret == 0) {
		burst->words = words;
		burst->count = count;
		burst->elapsed_us = elapsed;
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

#if defined(CONFIG_ESP_SDR_RX_DECIM)
#define CIC_STAGES ESP_SDR_RX_DECIM_SETTLE

/*
 * Third order CIC decimator over the bank, decimation input samples per output. Wraps
 * in 32 bits by design (only differences matter); exact while 512 * decimation^3 fits,
 * hence ESP_SDR_RX_DECIM_MAX. Output scaled so the 10-bit full scale is +-32767.
 */
__attribute__((optimize("O3"))) static size_t cic(const volatile uint32_t *vwords,
						  size_t count, unsigned int decimation,
						  struct esp_sdr_iq16 *out, size_t max_out)
{
	const uint32_t *words = (const uint32_t *)vwords;
	int32_t ii1 = 0, ii2 = 0, ii3 = 0, qi1 = 0, qi2 = 0, qi3 = 0;
	int32_t comb_i[CIC_STAGES] = {0}, comb_q[CIC_STAGES] = {0};
	/*
	 * Output gain decimation^3 down to 32767 / 512, by the high word of a 32 by 32 bit multiply:
	 * scale is normalized to fit, a small decimation's outputs shifted up to match.
	 */
	int64_t scale64 = ((int64_t)64 << 32) / ((int64_t)decimation * decimation * decimation);
	unsigned int pre = 0;
	size_t out_count = 0, outs = count / decimation;

	while (scale64 > INT32_MAX) {
		scale64 >>= 1;
		pre++;
	}
	const int32_t scale = (int32_t)scale64;

	for (size_t k = 0; k < outs; k++) {
		const uint32_t *block = &words[k * decimation];

		for (unsigned int j = 0; j < decimation; j++) {
			/* Receive words: I in bits 19:10, Q in bits 9:0. */
			ii1 += (int32_t)(block[j] << 12) >> 22;
			qi1 += (int32_t)(block[j] << 22) >> 22;
			ii2 += ii1;
			qi2 += qi1;
			ii3 += ii2;
			qi3 += qi2;
		}
		int32_t diff_i = ii3, diff_q = qi3;

		for (int stage = 0; stage < CIC_STAGES; stage++) {
			int32_t next_i = diff_i - comb_i[stage], next_q = diff_q - comb_q[stage];

			comb_i[stage] = diff_i;
			comb_q[stage] = diff_q;
			diff_i = next_i;
			diff_q = next_q;
		}
		/* The first outputs still see the integrators settling. */
		if (k >= CIC_STAGES && out_count < max_out) {
			int32_t scaled_i = (int32_t)(((int64_t)(diff_i << pre) * scale) >> 32);
			int32_t scaled_q = (int32_t)(((int64_t)(diff_q << pre) * scale) >> 32);

			out[out_count].i = (int16_t)CLAMP(scaled_i, INT16_MIN, INT16_MAX);
			out[out_count].q = (int16_t)CLAMP(scaled_q, INT16_MIN, INT16_MAX);
			out_count++;
		}
	}
	return out_count;
}

int esp_sdr_rx_capture_decimated(enum esp_sdr_rate rate, size_t count, unsigned int decimation,
			      struct esp_sdr_iq16 *out, size_t max_out, size_t *n_out,
			      uint64_t *first_ns)
{
	uint32_t usage, elapsed;
	uint64_t first_sample_cycles;
	int ret;

	if (esp_sdr_rx_rate_hz(rate) == 0U || count < ESP_SDR_SAMPLES_MIN ||
	    count > ESP_SDR_SAMPLES_MAX || decimation < ESP_SDR_RX_DECIM_MIN || decimation > ESP_SDR_RX_DECIM_MAX ||
	    count / decimation <= CIC_STAGES || esp_sdr_bank_usage(&usage) != 0) {
		return -EINVAL;
	}

	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	ret = capture_gated(rate, count, __esp_sdr_bank_start, usage, &elapsed, &first_sample_cycles);
	if (ret == 0) {
		/* Still under the lock: a transmit session would overwrite the bank. */
		*n_out = cic(BURST_WORDS, count, decimation, out, max_out);
		/* Output k is centred 1.5 (decimation - 1) samples before input (k + 1) decimation - 1 */
		*first_ns = k_cyc_to_ns_floor64(first_sample_cycles) +
			    ((uint64_t)(CIC_STAGES + 1U) * decimation - 1U - (3U * (decimation - 1U)) / 2U) *
				    NSEC_PER_SEC / esp_sdr_rx_rate_hz(rate);
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}
/*
 * Decimation in frequency: sum block_count time-shifted blocks of count / block_count words
 * each, averaged back to the raw scale. Equivalent to picking every block_count-th bin
 * of a count-point FFT and taking a count/block_count-point IFFT, without computing
 * either. No settling delay (unlike the CIC): every output is a full sum.
 */
__attribute__((optimize("O3"))) static size_t fold(const volatile uint32_t *vwords, size_t count,
						    unsigned int block_count, struct esp_sdr_iq16 *out,
						    size_t max_out)
{
	const uint32_t *words = (const uint32_t *)vwords;
	size_t period = count / block_count;
	size_t outs = MIN(period, max_out);

	for (size_t k = 0; k < outs; k++) {
		int32_t sum_i = 0, sum_q = 0;

		for (unsigned int j = 0; j < block_count; j++) {
			uint32_t word = words[k + j * period];

			/* Receive words: I in bits 19:10, Q in bits 9:0. */
			sum_i += (int32_t)(word << 12) >> 22;
			sum_q += (int32_t)(word << 22) >> 22;
		}
		out[k].i = (int16_t)(sum_i / (int32_t)block_count);
		out[k].q = (int16_t)(sum_q / (int32_t)block_count);
	}
	return outs;
}

int esp_sdr_rx_capture_folded(enum esp_sdr_rate rate, size_t count, unsigned int block_count,
			      struct esp_sdr_iq16 *out, size_t max_out, size_t *n_out,
			      uint64_t *first_ns)
{
	uint32_t usage, elapsed;
	uint64_t first_sample_cycles;
	int ret;

	if (esp_sdr_rx_rate_hz(rate) == 0U || count < ESP_SDR_SAMPLES_MIN ||
	    count > ESP_SDR_SAMPLES_MAX || block_count < ESP_SDR_RX_FOLD_MIN || block_count > ESP_SDR_RX_FOLD_MAX ||
	    count / block_count == 0U || esp_sdr_bank_usage(&usage) != 0) {
		return -EINVAL;
	}

	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	ret = capture_gated(rate, count, __esp_sdr_bank_start, usage, &elapsed, &first_sample_cycles);
	if (ret == 0) {
		/* Still under the lock: a transmit session would overwrite the bank. */
		*n_out = fold(BURST_WORDS, count, block_count, out, max_out);
		*first_ns = k_cyc_to_ns_floor64(first_sample_cycles);
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}
#endif /* CONFIG_ESP_SDR_RX_DECIM */

#if defined(CONFIG_SOC_SERIES_ESP32S3)
/* TX baseband low-pass codes, inferred from the vendor PHY: 0x67 regs 0x0c/0x0d and 0x0e/0x0f. */
#define BBTOP_TX_LPF_A 0x0cU
#define BBTOP_TX_LPF_B 0x0eU

static int tx_lpf[2] = {ESP_SDR_RX_LPF_AUTO, ESP_SDR_RX_LPF_AUTO};
static uint32_t tx_lpf_saved[2][2];
static bool tx_lpf_forced[2];

/* Codes are written once and stay: no retune rewrites these registers. */
static void tx_lpf_apply_locked(void);

static void tx_lpf_apply(void)
{
	regi2c_enter_critical();
	tx_lpf_apply_locked();
	regi2c_exit_critical();
}

/* One register of a pair: force the code over the PHY's value, or put the PHY's value back. */
static void tx_lpf_apply_reg(unsigned int pair, unsigned int j, unsigned int reg)
{
	if (tx_lpf[pair] < 0) {
		if (tx_lpf_forced[pair]) {
			esp_sdr_bbtop_write_locked(reg, tx_lpf_saved[pair][j]);
		}
		return;
	}
	if (!tx_lpf_forced[pair]) {
		tx_lpf_saved[pair][j] = esp_sdr_bbtop_read_locked(reg);
	}
	esp_sdr_bbtop_write_locked(reg, (tx_lpf_saved[pair][j] & ~BBTOP_LPF_DCAP) |
					(unsigned int)tx_lpf[pair]);
}

static void tx_lpf_apply_locked(void)
{
	static const unsigned int base[2] = {BBTOP_TX_LPF_A, BBTOP_TX_LPF_B};

	for (unsigned int pair = 0; pair < 2; pair++) {
		for (unsigned int j = 0; j < 2; j++) {
			tx_lpf_apply_reg(pair, j, base[pair] + j);
		}
		tx_lpf_forced[pair] = tx_lpf[pair] >= 0;
	}
}

int esp_sdr_tx_set_lpf(int code_a, int code_b)
{
	if (code_a < ESP_SDR_RX_LPF_AUTO || code_a > ESP_SDR_RX_LPF_MAX ||
	    code_b < ESP_SDR_RX_LPF_AUTO || code_b > ESP_SDR_RX_LPF_MAX) {
		return -EINVAL;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	tx_lpf[0] = code_a;
	tx_lpf[1] = code_b;
	if (SDR_LIVE()) {
		tx_lpf_apply();
	}
	k_mutex_unlock(&esp_sdr_lock);
	return 0;
}

#else
int esp_sdr_tx_set_lpf(int code_a, int code_b)
{
	ARG_UNUSED(code_a);
	ARG_UNUSED(code_b);
	return -ENOTSUP;
}
#endif

int esp_sdr_bbtop_read(unsigned int reg)
{
	int value;

	ESP_SDR_MUTEX_GUARD(&esp_sdr_lock);
	regi2c_enter_critical();
	value = (int)esp_sdr_bbtop_read_locked(reg);
	regi2c_exit_critical();
	return value;
}

void esp_sdr_bbtop_write(unsigned int reg, unsigned int val)
{
	ESP_SDR_MUTEX_GUARD(&esp_sdr_lock);
	regi2c_enter_critical();
	esp_sdr_bbtop_write_locked(reg, val);
	regi2c_exit_critical();
}


#if defined(CONFIG_ESP_SDR_ARB)
/*
 * What the SDR changed that Wi-Fi's MAC does not set itself on the next frame. The PHY's
 * low-pass codes are read again at the next claim (the PHY may have been powered down since).
 */
void esp_sdr_rx_arb_restore(uint32_t wifi_mhz, unsigned int wifi_cbw)
{
#if defined(CONFIG_ESP_SDR_RFTEST)
	/* The same call gain_apply() makes to release a forced gain. */
	force_rx_gain(0, MIN(AGC_DEFAULT_INDEX, gain_max()), 0);
#if defined(CONFIG_SOC_SERIES_ESP32S3)
	force_txon_mode(0, 0, 0);
#endif
#endif
	regi2c_enter_critical();
	if (lpf_forced) {
		for (unsigned int j = 0; j < ARRAY_SIZE(lpf_saved); j++) {
			esp_sdr_bbtop_write_locked(BBTOP_LPF_REG + j, lpf_saved[j]);
		}
		lpf_forced = false;
	}
#if defined(CONFIG_SOC_SERIES_ESP32S3)
	/* The 5/6 divider is for tunings below 2210 MHz only. */
	if (esp_sdr_lo_divided()) {
		rx_lo_select(false);
	}
#endif
	regi2c_exit_critical();
#if defined(CONFIG_SOC_SERIES_ESP32S3)
	if (wifi_mhz != 0U && !rx_passive) {
		/* Not passive, so tuned: a full channel setup clears the kHz offset too. */
		set_chanfreq(wifi_mhz, wifi_cbw);
	}
#else
	ARG_UNUSED(wifi_mhz);
	ARG_UNUSED(wifi_cbw);
#endif
}
#endif /* CONFIG_ESP_SDR_ARB */
