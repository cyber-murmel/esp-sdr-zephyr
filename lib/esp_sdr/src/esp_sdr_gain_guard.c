/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See esp_sdr_gain_guard.h. From apps/ubertooth's clip guard (ubt_rssi.c), its thresholds now the
 * app's configuration.
 */

#include <string.h>

#include <esp_sdr/esp_sdr_gain_guard.h>
#include <esp_sdr/esp_sdr_place.h>

void esp_sdr_gain_guard_init(struct esp_sdr_gain_guard *guard, const struct esp_sdr_gain_guard_cfg *cfg,
			     int64_t now_ms)
{
	memset(guard, 0, sizeof(*guard));
	guard->cfg = cfg;
	guard->t_loud = now_ms;
	guard->hold_ms = cfg->up_ms;
	guard->t_up = now_ms - (int64_t)cfg->up_max_ms;
}

ESP_SDR_CODE(CHUNK, esp_sdr_gain_guard_update)
bool esp_sdr_gain_guard_update(struct esp_sdr_gain_guard *guard, int64_t now_ms, uint32_t clipped,
			       uint32_t loud)
{
	const struct esp_sdr_gain_guard_cfg *cfg = guard->cfg;
	uint32_t clipped_delta = clipped - guard->clipped_seen;

	if (loud != guard->loud_seen) {
		guard->t_loud = now_ms;
	}
	guard->clipped_seen = clipped;
	guard->loud_seen = loud;
	if (clipped_delta != 0U) {
		if (guard->nclip == 0U || now_ms - guard->t_clip > (int64_t)cfg->down_ms) {
			guard->nclip = 0;
			guard->t_clip = now_ms;
		}
		guard->nclip = (uint8_t)(guard->nclip + clipped_delta > 255U ? 255U : guard->nclip + clipped_delta);
		if (guard->nclip >= cfg->down_n && guard->level + 1U < cfg->levels) {
			if (now_ms - guard->t_up < (int64_t)cfg->bounce_ms) {
				/* Back down soon after a step up: hold longer. */
				guard->hold_ms = 2U * guard->hold_ms < cfg->up_max_ms ? 2U * guard->hold_ms
									   : cfg->up_max_ms;
			}
			guard->level++;
			guard->nclip = 0;
			guard->t_loud = now_ms;
			return true;
		}
	}
	if (guard->level > 0U && now_ms - guard->t_loud >= (int64_t)guard->hold_ms) {
		guard->level--;
		guard->nclip = 0;
		guard->t_loud = now_ms;
		guard->t_up = now_ms;
		return true;
	}
	if (guard->level == 0U && now_ms - guard->t_loud >= (int64_t)cfg->up_max_ms &&
	    now_ms - guard->t_up >= (int64_t)cfg->up_max_ms) {
		guard->hold_ms = cfg->up_ms;
	}
	return false;
}
