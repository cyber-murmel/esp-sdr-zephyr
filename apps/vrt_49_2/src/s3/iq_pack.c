/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <zephyr/sys/util.h>
#include <esp_sdr/esp_sdr_place.h>

#include "iq_pack.h"

size_t iq_samples_per_words(unsigned int bits, size_t max_words)
{
	size_t count = max_words * 32U / (2U * bits);

	return count - count % iq_sample_quantum(bits);
}

/* Item of `bits` from a sample: scaled by 2^-shift (rounded) or 2^shift, saturated. */
static inline uint32_t item(int32_t value, int32_t shift, int32_t lim, uint32_t mask)
{
	if (shift > 0) {
		value = (value + (1 << (shift - 1))) >> shift;
	} else {
		/* a product, not x << -shift: a left shift of a negative x is undefined */
		value *= (int32_t)1 << -shift;
	}
	return (uint32_t)CLAMP(value, -lim, lim - 1) & mask;
}

ESP_SDR_CODE(SAMPLE, iq_pack)
size_t iq_pack(const struct esp_sdr_iq16 *samples, size_t count, unsigned int bits, int32_t full_scale,
	       uint32_t *words)
{
	int32_t lim = 1 << (bits - 1U);
	uint32_t mask = (1U << bits) - 1U;
	/* full_scale is a power of two: 512 (raw) or 32768 (decimated). */
	int32_t shift = (int32_t)(31 - __builtin_clz((uint32_t)full_scale)) - (int32_t)(bits - 1U);
	uint64_t acc = 0;
	unsigned int have = 0;
	size_t word_count = 0, j = 0;

	if (bits == 16U) {
		/* Legacy layout: native scale, I in the upper half word. */
		for (; j < count; j++) {
			words[j] = ((uint32_t)(uint16_t)samples[j].i << 16) | (uint16_t)samples[j].q;
		}
		return count;
	}
	if (bits == 8U) {
		/* Two samples per word. */
		for (; j + 2U <= count; j += 2U) {
			words[word_count++] = item(samples[j].i, shift, lim, mask) << 24 |
				     item(samples[j].q, shift, lim, mask) << 16 |
				     item(samples[j + 1U].i, shift, lim, mask) << 8 |
				     item(samples[j + 1U].q, shift, lim, mask);
		}
	} else if (bits == 12U) {
		/* Four samples, eight items, in three words. */
		for (; j + 4U <= count; j += 4U) {
			uint32_t i_item0 = item(samples[j].i, shift, lim, mask), q_item0 = item(samples[j].q, shift, lim, mask);
			uint32_t i_item1 = item(samples[j + 1U].i, shift, lim, mask);
			uint32_t q_item1 = item(samples[j + 1U].q, shift, lim, mask);
			uint32_t i_item2 = item(samples[j + 2U].i, shift, lim, mask);
			uint32_t q_item2 = item(samples[j + 2U].q, shift, lim, mask);
			uint32_t i_item3 = item(samples[j + 3U].i, shift, lim, mask);
			uint32_t q_item3 = item(samples[j + 3U].q, shift, lim, mask);

			words[word_count++] = i_item0 << 20 | q_item0 << 8 | i_item1 >> 4;
			words[word_count++] = i_item1 << 28 | q_item1 << 16 | i_item2 << 4 | q_item2 >> 8;
			words[word_count++] = q_item2 << 24 | i_item3 << 12 | q_item3;
		}
	}
	/* Whatever is left (none in whole quanta), MSB first. */
	for (; j < count; j++) {
		acc = (acc << (2U * bits)) | ((uint64_t)item(samples[j].i, shift, lim, mask) << bits) |
		      item(samples[j].q, shift, lim, mask);
		have += 2U * bits;
		while (have >= 32U) {
			have -= 32U;
			words[word_count++] = (uint32_t)(acc >> have);
		}
	}
	if (have > 0U) {
		/* Left aligned, zero padded (less than one item thanks to the quantum). */
		words[word_count++] = (uint32_t)(acc << (32U - have));
	}
	return word_count;
}

size_t iq_unpack(const uint32_t *words, size_t nwords, unsigned int bits, int16_t *iq_samples,
		 size_t max)
{
	uint64_t acc = 0;
	unsigned int have = 0;
	size_t count = 0;

	if (bits == 16U) {
		for (; count < nwords && count < max; count++) {
			iq_samples[2U * count] = (int16_t)(words[count] >> 16);
			iq_samples[2U * count + 1U] = (int16_t)(words[count] & 0xffffU);
		}
		return count;
	}
	for (size_t k = 0; k < nwords && count < max; k++) {
		acc = (acc << 32) | words[k];
		have += 32U;
		while (have >= 2U * bits && count < max) {
			uint32_t pair = (uint32_t)(acc >> (have - 2U * bits));

			have -= 2U * bits;
			/* Item to the top of 32 bits (sign there), down 16: int16 full scale. */
			iq_samples[2U * count] = (int16_t)((int32_t)((pair >> bits) << (32U - bits)) >> 16);
			iq_samples[2U * count + 1U] = (int16_t)((int32_t)(pair << (32U - bits)) >> 16);
			count++;
		}
	}
	return count;
}
