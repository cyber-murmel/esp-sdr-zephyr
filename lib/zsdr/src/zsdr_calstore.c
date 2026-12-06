/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The crystal calibration in Zephyr settings, key "esp_sdr/cal", with a version word. The
 * app picks the backend; the apps here use the file backend on a FAT volume in the
 * storage partition (lib/app_common/calstore.conf and calstore.overlay), apps/multiapp on the
 * ESP32-S31 settings on ZMS in a partition of its own, so that the device never writes the FAT
 * volume the PC may have as a USB drive.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include <zsdr/zsdr.h>
#include <zsdr/zsdr_cal.h>

#include "zsdr_priv.h"

LOG_MODULE_DECLARE(zsdr, CONFIG_ZSDR_LOG_LEVEL);

/* The key predates the rename and stays, so that stored calibrations still load. */
#define CAL_KEY     "esp_sdr/cal"
#define CAL_VERSION 1U

struct cal_entry {
	uint32_t version;
	struct zsdr_cal_record rec;
};

static K_MUTEX_DEFINE(cal_lock);
static struct cal_entry loaded;
static bool have;

static int cal_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	struct cal_entry entry;
	ssize_t read_bytes;

	if (strcmp(name, "cal") != 0) {
		return -ENOENT;
	}
	if (len != sizeof(entry)) {
		return 0;
	}
	read_bytes = read_cb(cb_arg, &entry, sizeof(entry));
	if (read_bytes == (ssize_t)sizeof(entry) && entry.version == CAL_VERSION) {
		loaded = entry;
		have = true;
	}
	return read_bytes < 0 ? (int)read_bytes : 0;
}

/* The subtree name is the key's: it predates the rename and stays. */
SETTINGS_STATIC_HANDLER_DEFINE(zsdr, "esp_sdr", NULL, cal_set, NULL, NULL);

int zsdr_cal_load(struct zsdr_cal_record *rec)
{
	int ret;

	k_mutex_lock(&cal_lock, K_FOREVER);
	have = false;
	ret = settings_subsys_init();
	if (ret == 0) {
		ret = settings_load_subtree("esp_sdr");
	}
	if (ret == 0) {
		if (have) {
			*rec = loaded.rec;
		} else {
			ret = -ENOENT;
		}
	}
	k_mutex_unlock(&cal_lock);
	return ret;
}

int zsdr_cal_save(const struct zsdr_cal_record *rec)
{
	struct cal_entry entry = {.version = CAL_VERSION, .rec = *rec};
	int ret;

	k_mutex_lock(&cal_lock, K_FOREVER);
	ret = settings_subsys_init();
	if (ret == 0) {
		ret = settings_save_one(CAL_KEY, &entry, sizeof(entry));
	}
	k_mutex_unlock(&cal_lock);
	return ret;
}

int zsdr_cal_clear(void)
{
	int ret;

	k_mutex_lock(&cal_lock, K_FOREVER);
	ret = settings_subsys_init();
	if (ret == 0) {
		ret = settings_delete(CAL_KEY);
	}
	k_mutex_unlock(&cal_lock);
	return ret;
}

void zsdr_cal_apply_stored(void)
{
	struct zsdr_cal_record rec;
	int ret = zsdr_cal_load(&rec);

	if (ret == 0 && rec.ppb >= -ZSDR_FREQ_CORR_MAX_PPB &&
	    rec.ppb <= ZSDR_FREQ_CORR_MAX_PPB) {
		/* Called from zsdr_init() with the lock held (k_mutex nests): no retune yet. */
		(void)zsdr_set_freq_corr_model(&rec);
		LOG_INF("crystal correction %d ppb (stored, cell %d, %u kHz, %u points)",
			zsdr_corr_ppb, rec.cell_id, rec.carrier_khz, rec.points);
	} else if (ret != -ENOENT) {
		LOG_WRN("no stored crystal correction: %d", ret);
	}
}
