/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The sample layouts of the board's data packets (apps/vrt_49_2/doc/receive.rst), for the host tools: which one the
 * payload format of a context packet announces, how many samples a body holds, and the unpacking of 4 bit items.
 * Plain C, no libvrt: vrt_udp.c, vrt_fake.c and tests/host/vrt_49_2/test_unpack.c include it.
 *
 * Two layouts, both link efficient, complex cartesian, signed fixed point (the payload format words 0xa00001c7 and
 * 0xa00000c3, item packing field size = data item size, written minus 1):
 *   8 bit items (sizes 7/7), every rate but 80 MS/s: int8 I,Q pairs, 2 bytes a sample.
 *   4 bit items (sizes 3/3), 80 MS/s: one byte a sample, I in the high nibble and Q in the low one, each signed 4 bit
 *   two's complement (the first item in the MSBs, as VITA 49.2 link efficient packing has it).
 */
#ifndef VRT_UNPACK_H_
#define VRT_UNPACK_H_

#include <stddef.h>
#include <stdint.h>

/*
 * Bits per item of a payload format (libvrt's field values): 8 for sizes 7/7, 4 for sizes 3/3, 0 for anything else
 * (another packing, real data, polar, another item format, other sizes, repeated components or event or channel tags:
 * tagged is non-zero for any of them, or a non-zero fraction size: the reserved bits 15..12 of the word, which libvrt
 * does not keep, so vrt_udp.c passes 0 because libvrt's reader refuses such a word first). packing_method 1 is link
 * efficient, real_or_complex 1 complex cartesian, data_item_format 0 signed fixed point.
 */
static inline unsigned vrt_item_bits(unsigned packing_method, unsigned real_or_complex, unsigned data_item_format,
				     unsigned item_packing_field_size, unsigned data_item_size, unsigned tagged,
				     unsigned fraction_size)
{
	if (packing_method != 1U || real_or_complex != 1U || data_item_format != 0U || tagged != 0U ||
	    fraction_size != 0U || item_packing_field_size != data_item_size) {
		return 0;
	}
	return data_item_size == 7U ? 8U : data_item_size == 3U ? 4U : 0U;
}

/* Bytes of the body that one sample takes, as the packets have it (bits 4 or 8). */
static inline size_t vrt_sample_bytes(unsigned bits)
{
	return bits == 4U ? 1U : 2U;
}

/* Samples in a body of this many bytes. */
static inline size_t vrt_body_samples(size_t body_bytes, unsigned bits)
{
	return body_bytes / vrt_sample_bytes(bits);
}

/*
 * n 4 bit samples (bytes) to int8 I,Q pairs (2n bytes): each nibble sign extended and times 16, as the SoapySDR
 * module's CS8 are. I is the high nibble, Q the low one.
 */
static inline void vrt_unpack4(const uint8_t *src, size_t count, uint8_t *dst)
{
	for (size_t k = 0; k < count; k++) {
		dst[2 * k] = (uint8_t)(src[k] & 0xf0U);
		dst[2 * k + 1] = (uint8_t)(src[k] << 4);
	}
}

#endif /* VRT_UNPACK_H_ */
