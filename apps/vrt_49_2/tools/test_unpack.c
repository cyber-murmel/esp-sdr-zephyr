// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * test_unpack: the sample layouts of the board's data packets as the host tools decode them (vrt_unpack.h, which
 * vrt_udp.c and vrt_fake.c include): which payload format means which item width, how many samples a body holds,
 * and the unpacking of 4 bit items (80 MS/s) into the int8 I,Q pairs the tools write. No libvrt, no network.
 * Prints ok lines, exits 1 on the first difference. Run by "make test".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vrt_unpack.h"

static int fails;

#define CHECK(c)                                                                                   \
	do {                                                                                       \
		if (!(c)) {                                                                        \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                         \
			fails++;                                                                   \
		}                                                                                  \
	} while (0)

/* A signed 4 bit two's complement nibble as its value. */
static int nib(unsigned v)
{
	return (int)(v & 0xfU) >= 8 ? (int)(v & 0xfU) - 16 : (int)(v & 0xfU);
}

static void test_unpack(void)
{
	uint8_t src[256], dst[512];

	for (unsigned b = 0; b < 256; b++) {
		src[b] = (uint8_t)b;
	}
	vrt_unpack4(src, 256, dst);
	for (unsigned b = 0; b < 256; b++) {
		/* I is the high nibble, Q the low one, each sign extended and times 16 as an int8 */
		CHECK((int8_t)dst[2 * b] == nib(b >> 4) * 16);
		CHECK((int8_t)dst[2 * b + 1] == nib(b) * 16);
	}
	/* a few by hand: 0x7f is I 7, Q -1; 0x80 is I -8, Q 0; 0x08 is I 0, Q -8; 0xf1 is I -1, Q 1 */
	vrt_unpack4((const uint8_t[]){0x7f, 0x80, 0x08, 0xf1}, 4, dst);
	CHECK(memcmp(dst, (const uint8_t[]){0x70, 0xf0, 0x80, 0x00, 0x00, 0x80, 0xf0, 0x10}, 8) == 0);
	/* not past n */
	memset(dst, 0xaa, sizeof(dst));
	vrt_unpack4(src, 3, dst);
	CHECK(dst[6] == 0xaa && dst[7] == 0xaa);
	printf("ok   unpack of 4 bit items: all 256 bytes, I high nibble, Q low, sign extended times 16\n");
}

static void test_bits(void)
{
	/* every combination of the format fields: only link efficient, complex cartesian, signed fixed point, no tags, no
	 * fraction size, with item packing field size = data item size = 7 or 3, is a layout of the board */
	for (unsigned pm = 0; pm < 2; pm++) {
		for (unsigned roc = 0; roc < 3; roc++) {
			for (unsigned dif = 0; dif < 3; dif++) {
				for (unsigned pack = 0; pack < 16; pack++) {
					for (unsigned item = 0; item < 16; item++) {
						for (unsigned tags = 0; tags < 2; tags++) {
							for (unsigned frac = 0; frac < 3; frac++) {
								unsigned want = pm == 1 && roc == 1 && dif == 0 && pack == item && !tags &&
										frac == 0
											? (item == 7 ? 8U : item == 3 ? 4U : 0U)
											: 0U;

								CHECK(vrt_item_bits(pm, roc, dif, pack, item, tags, frac) == want);
							}
						}
					}
				}
			}
		}
	}
	CHECK(vrt_item_bits(1, 1, 0, 7, 7, 0, 0) == 8 && vrt_item_bits(1, 1, 0, 3, 3, 0, 0) == 4);
	CHECK(vrt_item_bits(1, 1, 0, 31, 31, 0, 0) == 0 && vrt_item_bits(1, 1, 0, 3, 7, 0, 0) == 0);
	CHECK(vrt_item_bits(1, 1, 0, 7, 7, 0, 1) == 0 && vrt_item_bits(1, 1, 0, 3, 3, 0, 15) == 0);
	printf("ok   payload formats: 7/7 is 8 bit items, 3/3 4 bit ones, nothing else is a layout\n");
}

static void test_samples(void)
{
	/* a packet of 1440 body bytes: 720 samples of int8 pairs, or 1440 of 4 bit items */
	CHECK(vrt_body_samples(1440, 8) == 720 && vrt_body_samples(1440, 4) == 1440);
	CHECK(vrt_sample_bytes(8) == 2 && vrt_sample_bytes(4) == 1);
	/* the unpacked output has two bytes a sample at either width */
	CHECK(vrt_body_samples(1440, 4) * 2 == 2880 && vrt_body_samples(1440, 8) * 2 == 1440);
	printf("ok   samples in a body: bytes / 2 at 8 bit, bytes at 4 bit\n");
}

int main(void)
{
	test_unpack();
	test_bits();
	test_samples();
	printf(fails ? "FAILED: %d\n" : "all ok\n", fails);
	return fails ? 1 : 0;
}
