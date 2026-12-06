/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The monitor of the radios behind zsdr_remote.h (zsdr_mon.h).
 */

#include <string.h>

#include <zephyr/sys/util.h>
#include <zsdr/zsdr_place.h>

#include "zsdr_defs.h"
#include "zsdr_mon.h"

uint32_t zsdr_mon[ZSDR_MON_SAMPLES] ZSDR_DATA(BULK, zsdr_mon);
volatile uint64_t zsdr_mon_total;
volatile bool zsdr_mon_read;
volatile uint32_t zsdr_mon_want;

/* The last ZSDR_MON_SAMPLES of @p sample_count pairs, up to the monitor's wrap at a time. */
static void put(const void *iq_samples, uint32_t sample_count, bool narrow)
{
	uint32_t skip = sample_count > ZSDR_MON_SAMPLES ? sample_count - ZSDR_MON_SAMPLES : 0U;

	for (uint32_t k = skip; k < sample_count;) {
		uint32_t ring_at = (uint32_t)((zsdr_mon_total + k) % ZSDR_MON_SAMPLES);
		uint32_t chunk_count = MIN(sample_count - k, ZSDR_MON_SAMPLES - ring_at);

		if (narrow) {
			zsdr_widen((int16_t *)&zsdr_mon[ring_at],
				   (const int8_t *)iq_samples + 2U * k, chunk_count);
		} else {
			memcpy(&zsdr_mon[ring_at], (const int16_t *)iq_samples + 2U * k,
			       chunk_count * sizeof(zsdr_mon[0]));
		}
		k += chunk_count;
	}
	zsdr_mon_total += sample_count;
}

void zsdr_mon_put_s16(const int16_t *iq_samples, uint32_t sample_count)
{
	put(iq_samples, sample_count, false);
}

void zsdr_mon_put_s8(const int8_t *iq_samples, uint32_t sample_count)
{
	put(iq_samples, sample_count, true);
}

uint64_t zsdr_rx_latest(int16_t *dst, size_t want_samples)
{
	uint32_t *out = (uint32_t *)dst;
	uint64_t total = zsdr_mon_total;
	size_t have = (size_t)MIN(total, (uint64_t)ZSDR_MON_SAMPLES);
	size_t lead = 0;

	want_samples = MIN(want_samples, (size_t)ZSDR_MON_SAMPLES);
	if (have < want_samples) {
		lead = want_samples - have;
		memset(out, 0, lead * sizeof(*out));
	}
	for (size_t k = lead; k < want_samples; k++) {
		out[k] = zsdr_mon[(total - (want_samples - k)) % ZSDR_MON_SAMPLES];
	}
	zsdr_mon_want = (uint32_t)want_samples;
	zsdr_mon_read = true;
	return total;
}
