/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The monitor of the radios behind esdr_remote.h (esdr_mon.h).
 */

#include <string.h>

#include <zephyr/sys/util.h>
#include <esp_sdr/esp_sdr_place.h>

#include "esdr_defs.h"
#include "esdr_mon.h"

uint32_t esdr_mon[ESDR_MON_SAMPLES] ESP_SDR_DATA(BULK, esdr_mon);
volatile uint64_t esdr_mon_total;
volatile bool esdr_mon_read;
volatile uint32_t esdr_mon_want;

/* The last ESDR_MON_SAMPLES of @p sample_count pairs, up to the monitor's wrap at a time. */
static void put(const void *iq_samples, uint32_t sample_count, bool narrow)
{
	uint32_t skip = sample_count > ESDR_MON_SAMPLES ? sample_count - ESDR_MON_SAMPLES : 0U;

	for (uint32_t k = skip; k < sample_count;) {
		uint32_t ring_at = (uint32_t)((esdr_mon_total + k) % ESDR_MON_SAMPLES);
		uint32_t chunk_count = MIN(sample_count - k, ESDR_MON_SAMPLES - ring_at);

		if (narrow) {
			esdr_widen((int16_t *)&esdr_mon[ring_at],
				   (const int8_t *)iq_samples + 2U * k, chunk_count);
		} else {
			memcpy(&esdr_mon[ring_at], (const int16_t *)iq_samples + 2U * k,
			       chunk_count * sizeof(esdr_mon[0]));
		}
		k += chunk_count;
	}
	esdr_mon_total += sample_count;
}

void esdr_mon_put_s16(const int16_t *iq_samples, uint32_t sample_count)
{
	put(iq_samples, sample_count, false);
}

void esdr_mon_put_s8(const int8_t *iq_samples, uint32_t sample_count)
{
	put(iq_samples, sample_count, true);
}

uint64_t esdr_rx_latest(int16_t *dst, size_t want_samples)
{
	uint32_t *out = (uint32_t *)dst;
	uint64_t total = esdr_mon_total;
	size_t have = (size_t)MIN(total, (uint64_t)ESDR_MON_SAMPLES);
	size_t lead = 0;

	want_samples = MIN(want_samples, (size_t)ESDR_MON_SAMPLES);
	if (have < want_samples) {
		lead = want_samples - have;
		memset(out, 0, lead * sizeof(*out));
	}
	for (size_t k = lead; k < want_samples; k++) {
		out[k] = esdr_mon[(total - (want_samples - k)) % ESDR_MON_SAMPLES];
	}
	esdr_mon_want = (uint32_t)want_samples;
	esdr_mon_read = true;
	return total;
}
