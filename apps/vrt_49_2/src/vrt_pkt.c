/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <string.h>

#include "vrt_pkt.h"

#define PS_PER_S 1000000000000ULL

static inline void put_be32(uint8_t *bytes, uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

void vrt_clock_seek(struct vrt_clock *clock, uint32_t rate, uint64_t index)
{
	clock->rate = rate;
	clock->ps_unit = (PS_PER_S % rate) == 0U ? (uint32_t)(PS_PER_S / rate) : 0U;
	clock->index = index;
	clock->sec = (uint32_t)(index / rate);
	clock->sub = (uint32_t)(index % rate);
}

void vrt_clock_advance(struct vrt_clock *clock, uint32_t count)
{
	clock->index += count;
	clock->sub += count;
	if (clock->sub >= clock->rate) {
		clock->sub -= clock->rate;
		clock->sec++;
	}
}

uint64_t vrt_clock_ps(const struct vrt_clock *clock)
{
	if (clock->ps_unit != 0U) {
		return (uint64_t)clock->sub * clock->ps_unit;
	}
	/* sub * (q * rate + r) / rate, each part below 2^52 */
	return (uint64_t)clock->sub * (PS_PER_S / clock->rate) +
	       (uint64_t)clock->sub * (uint32_t)(PS_PER_S % clock->rate) / clock->rate;
}

size_t vrt_payload_bytes(unsigned int mtu, bool ipv6)
{
	size_t fixed = (ipv6 ? 40U : 20U) + 8U + VRT_DATA_HDR_BYTES + VRT_TRAILER_BYTES;

	if (mtu <= fixed + 4U) {
		return 0;
	}
	return (mtu - fixed) & ~(size_t)3U;
}

void vrt_data_header(uint8_t *out, uint32_t stream_id, uint8_t count, uint16_t words,
		     uint32_t sec, uint64_t picoseconds)
{
	/* type 1 (data with stream ID), trailer, TSI other (3), TSF real time (2) */
	uint32_t hdr = (1U << 28) | (1U << 26) | (3U << 22) | (2U << 20) |
		       ((uint32_t)(count & 0xfU) << 16) | words;

	put_be32(out, hdr);
	put_be32(out + 4, stream_id);
	put_be32(out + 8, sec);
	put_be32(out + 12, (uint32_t)(picoseconds >> 32));
	put_be32(out + 16, (uint32_t)picoseconds);
}

uint32_t vrt_trailer_word(bool agc, bool over_range, bool sample_loss)
{
	/* enables in 31..20, indicators in 19..8, same order: valid data 30, AGC/MGC 28,
	 * over-range 25, sample loss 24
	 */
	uint32_t enable = (1U << 30) | (1U << 28) | (1U << 25) | (1U << 24);
	uint32_t ind = (1U << 30) | (agc ? (1U << 28) : 0U) | (over_range ? (1U << 25) : 0U) |
		       (sample_loss ? (1U << 24) : 0U);

	return enable | (ind >> 12);
}

void vrt_put_trailer(uint8_t *out, uint32_t word)
{
	put_be32(out, word);
}

bool vrt_clipped(const uint8_t *payload, size_t bytes, unsigned int stride)
{
	const uint32_t *word = (const uint32_t *)__builtin_assume_aligned(payload, 4);
	size_t count = bytes / 4U;
	uint32_t hit = 0;

	if (stride == 0U) {
		stride = 1U;
	}
	for (size_t k = 0; k < count; k += stride) {
		uint32_t masked = word[k] ^ 0x7f7f7f7fU, biased = word[k] ^ 0x80808080U;

		/* a zero byte in masked or biased: the sample byte is 0x7f or 0x80 */
		hit |= ((masked - 0x01010101U) & ~masked & 0x80808080U) |
		       ((biased - 0x01010101U) & ~biased & 0x80808080U);
	}
	return hit != 0U;
}

/*
 * 4 bit items (80 MS/s) are four of the receiver's ten bits, [lsb+3:lsb], cut out with no saturation: a value above the
 * window's range (+-8 << lsb) wraps and shows as a small one of the other sign. A nibble at 0x7 or 0x8 is the
 * window's top, which receiver noise reaches in 3 to 60 % of the packets depending on the window the start chose;
 * nothing in the nibbles says that a value was beyond the window. So no packet at 80 MS/s is flagged over range.
 */
bool vrt_over_range(const uint8_t *payload, size_t bytes, unsigned int stride, uint32_t rate)
{
	return vrt_bytes_per_sample(rate) == 2U && vrt_clipped(payload, bytes, stride);
}
