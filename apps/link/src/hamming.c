/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Data bit k (byte k / 8, bit k % 8) sits at code position pos[k], the k-th
 * of 1..127 that is not a power of two; the parity byte's bits 0..6 are the
 * check bits at positions 1, 2, 4, .., 64, and bit 7 is the overall parity.
 * The syndrome of a byte is looked up per byte position and nibble.
 */

#include "hamming.h"

/* Syndromes per byte position and nibble: 480 bytes instead of 3840. */
static uint8_t syn_lo[HAM_K][16], syn_hi[HAM_K][16];
/* Data bit at each code position, 0xff for the check bit positions. */
static uint8_t bit_at[128];

static unsigned int parity8(unsigned int value)
{
	value ^= value >> 4;
	value ^= value >> 2;
	value ^= value >> 1;
	return value & 1U;
}

/* XOR of the code positions of the set bits in a nibble, bits from @p first_bit up. */
static inline __attribute__((always_inline)) uint8_t nibble_syndrome(const uint8_t *position,
								     unsigned int first_bit,
								     unsigned int value)
{
	uint8_t syndrome = 0;

	for (unsigned int i = 0; i < 4; i++) {
		if (value & (1U << i)) {
			syndrome ^= position[first_bit + i];
		}
	}
	return syndrome;
}

void ham_init(void)
{
	uint8_t pos[HAM_K * 8];
	unsigned int k = 0;

	for (unsigned int code_position = 0; code_position < 128; code_position++) {
		bit_at[code_position] = 0xff;
	}
	for (unsigned int code_position = 3; code_position < 128; code_position++) {
		if ((code_position & (code_position - 1U)) != 0) {
			bit_at[code_position] = (uint8_t)k;
			pos[k++] = (uint8_t)code_position;
		}
	}
	for (unsigned int byte_index = 0; byte_index < HAM_K; byte_index++) {
		for (unsigned int value = 0; value < 16; value++) {
			syn_lo[byte_index][value] = nibble_syndrome(pos, byte_index * 8, value);
			syn_hi[byte_index][value] = nibble_syndrome(pos, byte_index * 8 + 4, value);
		}
	}
}

static inline unsigned int data_syndrome(const uint8_t *blk, unsigned int *par)
{
	unsigned int syndrome = 0, byte_xor = 0;

	for (unsigned int byte_index = 0; byte_index < HAM_K; byte_index++) {
		syndrome ^= syn_lo[byte_index][blk[byte_index] & 15U] ^ syn_hi[byte_index][blk[byte_index] >> 4];
		byte_xor ^= blk[byte_index];
	}
	*par = parity8(byte_xor);
	return syndrome;
}

void ham_encode(uint8_t *blk)
{
	unsigned int par, syndrome = data_syndrome(blk, &par);

	/* Check bits equal the data syndrome, so the full syndrome is zero. */
	blk[HAM_K] = (uint8_t)(syndrome | ((par ^ parity8(syndrome)) << 7));
}

int ham_decode(uint8_t *blk)
{
	unsigned int par, syndrome = data_syndrome(blk, &par) ^ (blk[HAM_K] & 0x7fU);
	unsigned int odd = par ^ parity8(blk[HAM_K]);

	if (syndrome == 0) {
		/* Clean, or only the overall parity bit flipped. */
		return odd ? 1 : 0;
	}
	if (!odd) {
		return -1;
	}
	if (bit_at[syndrome] != 0xff) {
		blk[bit_at[syndrome] / 8] ^= (uint8_t)(1U << (bit_at[syndrome] % 8));
	}
	return 1;
}
