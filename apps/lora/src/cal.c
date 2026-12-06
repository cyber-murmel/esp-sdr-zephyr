/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * `slora cal`: the S3's crystal correction in ppb. esp_sdr applies it to the PLL on every tune, so
 * the whole carrier moves, receive and transmit alike. Until a calibration is stored the board's
 * starting value (CONFIG_ESP_SDR_FREQ_CORR_DEFAULT_PPB, boards/<board>.conf) is in force.
 *
 * Sign. esp_sdr_tune() asks the PLL for f / (1 + ppb), so with a crystal error e (the PLL runs
 * e high, positive when the LO runs high) the LO sits at f (1 + e - ppb) and a ppb equal to e
 * puts it on f. The soft receiver reports a frame's carrier offset as transmitter minus LO
 * (lora_phy_frame.cfo_hz, total, prior included), so with the correction old in force
 * mean = f_tx - f_lo = -f (e - old), and the correction that makes it vanish is
 *   new = old - mean * 1e9 / f_lo.
 * Example: the XIAO sees the T3-S3's SX1280 17 kHz low at 2450 MHz: mean = -17000, old = 0, new =
 * +6900 ppb (the LO runs 6900 ppb high). The SX1280's own crystal is taken as the reference.
 */

#include <errno.h>
#include <math.h>
#include <stdlib.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_cal.h>

#include "app_shell.h"
#include "cal.h"
#include "cal_math.h"

#define U(x) ((unsigned int)(x))

#if IS_ENABLED(CONFIG_APP_LORA_RX)
/* The PHY thread writes the offsets while `on` is set, the shell reads them after clearing it. */
static struct {
	atomic_t on;
	atomic_t n;
	atomic_t want;
	float cfo_hz[LORA_CAL_MAX];
} col;

void lora_cal_feed(float cfo_hz)
{
	atomic_val_t i = atomic_get(&col.n);

	if (atomic_get(&col.on) != 0 && i < atomic_get(&col.want)) {
		col.cfo_hz[i] = cfo_hz;
		atomic_set(&col.n, i + 1);
	}
}
#endif

/* The ring run holds the radio's lock: a correction cannot be applied while the receiver runs. */
static bool rx_busy(void)
{
#if IS_ENABLED(CONFIG_APP_LORA_RX)
	return lora_app_rx_running();
#else
	return false;
#endif
}

static void cal_print_record(const struct shell *sh, const char *what,
			     const struct esp_sdr_cal_record *rec)
{
	shell_print(sh, "cal: %s ppb=%d spread_ppb=%d carrier_khz=%u estimates=%u points=%u", what,
		    (int)rec->ppb, (int)rec->spread_ppb, U(rec->carrier_khz), U(rec->estimates),
		    U(rec->points));
}

/* slora cal show */
static int cmd_show(const struct shell *sh, size_t argc, char **argv)
{
	struct esp_sdr_cal_record rec;
	int ret = esp_sdr_cal_load(&rec);
	const char *source = ret == 0 ? "stored"
		: (CONFIG_ESP_SDR_FREQ_CORR_DEFAULT_PPB != 0 ? "board default" : "none");

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "cal: applied_ppb=%d source=%s", (int)esp_sdr_get_freq_corr_ppb(), source);
	if (ret == 0) {
		cal_print_record(sh, "stored", &rec);
	} else if (ret != -ENOENT && ret != -ENOTSUP) {
		shell_warn(sh, "cal: store unreadable: %d", ret);
	}
	return 0;
}

static int cal_store(const struct shell *sh, int32_t ppb, const struct esp_sdr_cal_record *meas)
{
	struct esp_sdr_cal_record rec;
	int ret = esp_sdr_cal_update(meas, &rec);

	if (ret == -EINVAL) {
		shell_error(sh, "cal: %d ppb is beyond +-%d", (int)ppb, ESP_SDR_FREQ_CORR_MAX_PPB);
	} else if (ret == -ENOTSUP) {
		shell_warn(sh, "cal: applied %d ppb, this image cannot store it", (int)ppb);
		return 0;
	} else if (ret != 0) {
		shell_error(sh, "cal: applied but not stored: %d", ret);
	} else {
		cal_print_record(sh, "saved", &rec);
	}
	return ret;
}

/* slora cal set <ppb> */
static int cmd_set(const struct shell *sh, size_t argc, char **argv)
{
	long ppb;
	struct esp_sdr_cal_record meas = {.cell_id = -1, .temp_dc = ESP_SDR_CAL_TEMP_UNKNOWN};

	ARG_UNUSED(argc);
	if (app_shell_long(sh, argv[1], -ESP_SDR_FREQ_CORR_MAX_PPB, ESP_SDR_FREQ_CORR_MAX_PPB,
			   &ppb) != 0) {
		return -EINVAL;
	}
	if (rx_busy()) {
		shell_error(sh, "the live receiver runs: slora rx stop");
		return -EBUSY;
	}
	meas.ppb = (int32_t)ppb;
	return cal_store(sh, meas.ppb, &meas);
}

/* slora cal clear: drop the stored record, the board's starting value is back */
static int cmd_clear(const struct shell *sh, size_t argc, char **argv)
{
	int ret;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (rx_busy()) {
		shell_error(sh, "the live receiver runs: slora rx stop");
		return -EBUSY;
	}
	ret = esp_sdr_cal_clear();
	if (ret != 0) {
		shell_error(sh, "cal: cannot clear: %d", ret);
		return ret;
	}
	ret = esp_sdr_set_freq_corr_ppb(CONFIG_ESP_SDR_FREQ_CORR_DEFAULT_PPB);
	shell_print(sh, "cal: cleared, applied_ppb=%d", (int)esp_sdr_get_freq_corr_ppb());
	return ret == -ERANGE ? 0 : ret;
}

#if IS_ENABLED(CONFIG_APP_LORA_RX)
/* slora cal run <n 3..64> <timeout_s> */
static int cmd_run(const struct shell *sh, size_t argc, char **argv)
{
	struct lora_cal_stats stats;
	struct esp_sdr_cal_record meas = {.cell_id = -1, .temp_dc = ESP_SDR_CAL_TEMP_UNKNOWN};
	long want, timeout_s;
	uint32_t lo_hz;
	int32_t old_ppb, new_ppb;
	int ret;

	ARG_UNUSED(argc);
	if (app_shell_long(sh, argv[1], LORA_CAL_MIN, LORA_CAL_MAX, &want) != 0 ||
	    app_shell_long(sh, argv[2], 1, 3600, &timeout_s) != 0) {
		return -EINVAL;
	}
	if (!lora_app_rx_running()) {
		shell_error(sh, "start the receiver first (slora rx start), with the transmitter in range");
		return -ENODEV;
	}
	lo_hz = lora_app_lo_khz() * 1000U;
	old_ppb = esp_sdr_get_freq_corr_ppb();
	atomic_set(&col.n, 0);
	atomic_set(&col.want, want);
	atomic_set(&col.on, 1);
	for (int64_t end = k_uptime_get() + timeout_s * 1000; k_uptime_get() < end &&
	     atomic_get(&col.n) < want && lora_app_rx_running();) {
		k_sleep(K_MSEC(100));
	}
	atomic_set(&col.on, 0);
	k_sleep(K_MSEC(5));
	lora_cal_stats(col.cfo_hz, (size_t)atomic_get(&col.n), &stats);
	if (stats.n < (uint32_t)want) {
		shell_error(sh, "cal: only %u of %ld frames in %lds, nothing changed", U(stats.n), want,
			    timeout_s);
		return -ETIMEDOUT;
	}
	shell_print(sh, "cal: n=%u mean_hz=%d sd_hz=%d min_hz=%d max_hz=%d lo_khz=%u", U(stats.n),
		    (int)lround(stats.mean_hz), (int)lround(stats.sd_hz), (int)lround(stats.min_hz),
		    (int)lround(stats.max_hz), U(lo_hz / 1000U));
	if (!lora_cal_spread_ok(&stats, lo_hz)) {
		shell_error(sh, "cal: spread beyond %d ppb: one transmitter, steady? nothing changed",
			    LORA_CAL_SD_MAX_PPB);
		return -EIO;
	}
	ret = lora_cal_new_ppb(old_ppb, stats.mean_hz, lo_hz, ESP_SDR_FREQ_CORR_MAX_PPB, &new_ppb);
	if (ret != 0) {
		shell_error(sh, "cal: %d ppb would be beyond +-%d, nothing changed",
			    (int)lround(old_ppb - stats.mean_hz * 1e9 / lo_hz), ESP_SDR_FREQ_CORR_MAX_PPB);
		return ret;
	}
	/* The ring run holds the radio: stop the receiver, then retune with the new correction. */
	if (lora_app_rx_stop(sh) != 0) {
		return -ETIMEDOUT;
	}
	meas.ppb = new_ppb;
	meas.spread_ppb = (int32_t)lround(stats.sd_hz * 1e9 / lo_hz);
	meas.carrier_khz = lo_hz / 1000U;
	meas.estimates = (uint16_t)stats.n;
	shell_print(sh, "cal: old_ppb=%d new_ppb=%d, restart the receiver", (int)old_ppb, (int)new_ppb);
	return cal_store(sh, new_ppb, &meas);
}
#endif

static const struct shell_static_entry cal_entries[] = {
	SHELL_CMD(show, NULL, "Applied ppb, its source, the stored record", cmd_show),
#if IS_ENABLED(CONFIG_APP_LORA_RX)
	SHELL_CMD_ARG(run, NULL, "<n 3..64> <timeout_s>: measure n frames, store", cmd_run, 3, 0),
#endif
	SHELL_CMD_ARG(set, NULL, "<ppb>: apply and store by hand", cmd_set, 2, 0),
	SHELL_CMD(clear, NULL, "Drop the stored value, back to the board's", cmd_clear),
	SHELL_SUBCMD_SET_END};

const union shell_cmd_entry lora_cal_cmds = {.entry = cal_entries};
