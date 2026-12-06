/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Transmit stream, expansion kernels: see txs_expand.h.
 */

#include <string.h>

#include <esp_sdr/esp_sdr_place.h>

#include "txs_expand.h"

/* The reference: one sample at a time through memcpy, any alignment. */
static void ref_iq8(uint32_t *dst, const uint8_t *src, uint32_t count_samples)
{
	for (uint32_t k = 0; k < count_samples; k++) {
		uint16_t sample;

		memcpy(&sample, src + 2U * k, sizeof(sample));
		dst[k] = txs_iq8_word(sample);
	}
}

static void ref_word32(uint32_t *dst, const uint8_t *src, uint32_t count_words)
{
	memcpy(dst, src, 4U * (size_t)count_words);
}

static void ref_zero(uint32_t *dst, uint32_t count_words)
{
	memset(dst, 0, 4U * (size_t)count_words);
}

const struct txs_kern txs_kern_ref = {
	.name = "ref", .iq8 = ref_iq8, .word32 = ref_word32, .zero = ref_zero,
};

/* Loads through the packet's bytes: an aligned type that may alias them. */
typedef uint16_t __attribute__((may_alias)) u16a;
typedef uint32_t __attribute__((may_alias)) u32a;

static inline uint32_t ld16(const uint8_t *src)
{
	return *(const u16a *)__builtin_assume_aligned(src, 2);
}

ESP_SDR_CODE(PACED_SAMPLE, txs_fast_iq8) __attribute__((optimize("O3")))
static void txs_fast_iq8(uint32_t *dst, const uint8_t *src, uint32_t count_samples)
{
	const u32a *src32;

	if (count_samples != 0U && ((uintptr_t)src & 2U) != 0U) {
		*dst++ = txs_iq8_word(ld16(src));
		src += 2;
		count_samples--;
	}
	src32 = (const u32a *)__builtin_assume_aligned(src, 4);
	for (; count_samples >= 2U; count_samples -= 2U) {
		uint32_t sample_pair = *src32++;

		/* sample 0: the low half of sample_pair, sample 1: the high half */
		dst[0] = ((sample_pair & 0xffU) << 2) | ((sample_pair & 0xff00U) << 4);
		dst[1] = ((sample_pair >> 14) & 0x3fcU) | ((sample_pair >> 12) & 0xff000U);
		dst += 2;
	}
	if (count_samples != 0U) {
		*dst = txs_iq8_word(ld16((const uint8_t *)src32));
	}
}

ESP_SDR_CODE(PACED_SAMPLE, txs_fast_word32) __attribute__((optimize("O3")))
static void txs_fast_word32(uint32_t *dst, const uint8_t *src, uint32_t count_words)
{
	const u32a *src32;
	uint32_t carry;

	if (((uintptr_t)src & 2U) == 0U) {
		src32 = (const u32a *)__builtin_assume_aligned(src, 4);
		for (; count_words >= 4U; count_words -= 4U) {
			uint32_t word0 = src32[0], word1 = src32[1];
			uint32_t word2 = src32[2], word3 = src32[3];

			dst[0] = word0;
			dst[1] = word1;
			dst[2] = word2;
			dst[3] = word3;
			src32 += 4;
			dst += 4;
		}
		while (count_words-- != 0U) {
			*dst++ = *src32++;
		}
		return;
	}
	if (count_words == 0U) {
		return;
	}
	/* Words straddle two aligned ones: the first halfword, then aligned loads, then the last
	 * halfword (an aligned load of it would read 2 bytes past the payload).
	 */
	carry = ld16(src);
	src32 = (const u32a *)__builtin_assume_aligned(src + 2, 4);
	/* four words a turn, the loads first: the TCM's load to use stall would otherwise cost more than
	 * the shifts (9 cycles a word measured for the plain loop)
	 */
	for (; count_words > 4U; count_words -= 4U) {
		const uint32_t word0 = src32[0], word1 = src32[1];
		const uint32_t word2 = src32[2], word3 = src32[3];

		dst[0] = carry | (word0 << 16);
		dst[1] = (word0 >> 16) | (word1 << 16);
		dst[2] = (word1 >> 16) | (word2 << 16);
		dst[3] = (word2 >> 16) | (word3 << 16);
		carry = word3 >> 16;
		src32 += 4;
		dst += 4;
	}
	for (; count_words > 1U; count_words--) {
		uint32_t word = *src32++;

		*dst++ = carry | (word << 16);
		carry = word >> 16;
	}
	*dst = carry | (ld16((const uint8_t *)src32) << 16);
}

ESP_SDR_CODE(PACED_SAMPLE, txs_fast_zero) __attribute__((optimize("O3")))
static void txs_fast_zero(uint32_t *dst, uint32_t count_words)
{
	for (; count_words >= 4U; count_words -= 4U) {
		dst[0] = 0;
		dst[1] = 0;
		dst[2] = 0;
		dst[3] = 0;
		dst += 4;
	}
	while (count_words-- != 0U) {
		*dst++ = 0;
	}
}

const struct txs_kern txs_kern_fast = {
	.name = "fast", .iq8 = txs_fast_iq8, .word32 = txs_fast_word32, .zero = txs_fast_zero,
};

const struct txs_kern *txs_kern_find(const char *name)
{
	if (strcmp(name, "ref") == 0) {
		return &txs_kern_ref;
	}
	if (strcmp(name, "fast") == 0) {
		return &txs_kern_fast;
	}
#ifdef CONFIG_ESP_SDR_TXS_PIE
	if (strcmp(name, "pie") == 0) {
		return &txs_kern_pie;
	}
#endif
	return NULL;
}
