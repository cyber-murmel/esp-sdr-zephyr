/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit boundaries of a dump ring by marker words (h0m3us3r/eSpDR): the CPU fills the windows
 * where a unit may start and end with markers, the engine overwrites them with samples, and a
 * binary search finds where the samples begin or end. Shared by the S3 ring and the C6
 * gapless ring; each fills its markers its own way.
 */

#ifndef ESP_SDR_MARK_H_
#define ESP_SDR_MARK_H_

#include <stdint.h>

#include <zephyr/toolchain.h>

#define ESP_SDR_MARK           0xa5c33c5aU
#define ESP_SDR_MARK_NOT_FOUND 0xffffffffU

/*
 * The searches read the ring with plain loads (a volatile pointer costs the S3 a memw per
 * probe); the barrier keeps the compiler from reusing loads of an earlier search.
 */

/* The first written word in [origin, origin + guard) of @p ring: markers up to it, data on. */
static ALWAYS_INLINE uint32_t esp_sdr_mark_first(const uint32_t *ring, uint32_t mask,
						 uint32_t origin, uint32_t guard)
{
	uint32_t low_index = 0, high_index = guard - 1U;

	__asm__ volatile("" ::: "memory");
	if (ring[origin & mask] != ESP_SDR_MARK || ring[(origin + guard - 1U) & mask] == ESP_SDR_MARK) {
		return ESP_SDR_MARK_NOT_FOUND;
	}
	while (low_index < high_index) {
		uint32_t mid = (low_index + high_index) / 2U;

		if (ring[(origin + mid) & mask] == ESP_SDR_MARK) {
			low_index = mid + 1U;
		} else {
			high_index = mid;
		}
	}
	return (origin + low_index) & mask;
}

/* One past the last written word in [origin, origin + guard), from the last index seen, @p write_index. */
static ALWAYS_INLINE uint32_t esp_sdr_mark_end(const uint32_t *ring, uint32_t mask, uint32_t origin,
					       uint32_t write_index, uint32_t guard)
{
	uint32_t low_index = (write_index - origin) & mask, high_index = guard - 1U;

	__asm__ volatile("" ::: "memory");
	if (low_index >= guard || ring[(origin + guard - 1U) & mask] != ESP_SDR_MARK) {
		return ESP_SDR_MARK_NOT_FOUND;
	}
	while (low_index < high_index) {
		uint32_t mid = (low_index + high_index) / 2U;

		if (ring[(origin + mid) & mask] == ESP_SDR_MARK) {
			high_index = mid;
		} else {
			low_index = mid + 1U;
		}
	}
	return (origin + low_index) & mask;
}

#endif /* ESP_SDR_MARK_H_ */
