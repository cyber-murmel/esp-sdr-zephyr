/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AES-128, CCM* and the Zigbee MMO hash: see include/zigbee/zb_crypto.h.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <zigbee/zb_crypto.h>

static const uint8_t sbox[256] = {
	0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5,
	0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
	0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
	0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
	0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc,
	0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
	0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a,
	0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
	0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
	0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
	0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
	0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
	0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85,
	0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
	0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
	0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
	0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17,
	0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
	0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88,
	0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
	0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
	0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
	0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9,
	0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
	0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6,
	0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
	0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
	0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
	0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94,
	0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
	0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68,
	0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static uint8_t xtime(uint8_t value)
{
	return (uint8_t)((value << 1) ^ ((value & 0x80U) != 0U ? 0x1BU : 0U));
}

/* Key schedule: 11 round keys of 16 bytes. */
static void expand_key(const uint8_t key[16], uint8_t round_keys[176])
{
	uint8_t rcon = 1;

	memcpy(round_keys, key, 16);
	for (int i = 16; i < 176; i += 4) {
		uint8_t word[4];

		memcpy(word, &round_keys[i - 4], 4);
		if (i % 16 == 0) {
			uint8_t k = word[0];

			word[0] = (uint8_t)(sbox[word[1]] ^ rcon);
			word[1] = sbox[word[2]];
			word[2] = sbox[word[3]];
			word[3] = sbox[k];
			rcon = xtime(rcon);
		}
		for (int j = 0; j < 4; j++) {
			round_keys[i + j] = (uint8_t)(round_keys[i - 16 + j] ^ word[j]);
		}
	}
}

static void add_round_key(uint8_t state[16], const uint8_t *round_keys)
{
	for (int i = 0; i < 16; i++) {
		state[i] ^= round_keys[i];
	}
}

/* SubBytes and ShiftRows in one pass (state is column major, as the block bytes). */
static void sub_shift(uint8_t state[16])
{
	uint8_t shifted[16];

	for (int column = 0; column < 4; column++) {
		for (int row = 0; row < 4; row++) {
			shifted[4 * column + row] = sbox[state[4 * ((column + row) % 4) + row]];
		}
	}
	memcpy(state, shifted, 16);
}

static void mix_columns(uint8_t state[16])
{
	for (int column = 0; column < 4; column++) {
		uint8_t *column_bytes = &state[4 * column];
		uint8_t byte0 = column_bytes[0], byte1 = column_bytes[1], byte2 = column_bytes[2], byte3 = column_bytes[3];
		uint8_t all = byte0 ^ byte1 ^ byte2 ^ byte3;

		column_bytes[0] ^= all ^ xtime(byte0 ^ byte1);
		column_bytes[1] ^= all ^ xtime(byte1 ^ byte2);
		column_bytes[2] ^= all ^ xtime(byte2 ^ byte3);
		column_bytes[3] ^= all ^ xtime(byte3 ^ byte0);
	}
}

void zb_aes128_encrypt(const uint8_t key[16], const uint8_t plain[16], uint8_t out[16])
{
	uint8_t round_keys[176], state[16];

	expand_key(key, round_keys);
	memcpy(state, plain, 16);
	add_round_key(state, round_keys);
	for (int round = 1; round < 10; round++) {
		sub_shift(state);
		mix_columns(state);
		add_round_key(state, &round_keys[16 * round]);
	}
	sub_shift(state);
	add_round_key(state, &round_keys[160]);
	memcpy(out, state, 16);
}

/* ------------------------------------------------------------------------------------------ */
/* CCM* (M = 4, L = 2) */

static void xor_into(uint8_t *dst, const uint8_t *src, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		dst[i] ^= src[i];
	}
}

/* CBC-MAC over the header block, the additional data and the message; returns T (16 bytes). */
static void cbc_mac(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad,
		    size_t alen, const uint8_t *msg, size_t mlen, uint8_t tag[16])
{
	uint8_t block[16] = {0};
	size_t off;

	/* B0: flags (Adata, M' = (4 - 2) / 2, L' = 1), nonce, message length */
	block[0] = (uint8_t)((alen > 0U ? 0x40U : 0U) | (((ZB_MIC_LEN - 2U) / 2U) << 3) | 1U);
	memcpy(&block[1], nonce, 13);
	sys_put_be16((uint16_t)mlen, &block[14]);
	zb_aes128_encrypt(key, block, tag);

	if (alen > 0U) {
		/* The length prefix (alen < 0xFF00: two bytes), then the data, zero padded. */
		memset(block, 0, sizeof(block));
		sys_put_be16((uint16_t)alen, &block[0]);
		off = 2;
		for (size_t i = 0; i < alen;) {
			size_t chunk_len = MIN(alen - i, 16U - off);

			memcpy(&block[off], &aad[i], chunk_len);
			i += chunk_len;
			off += chunk_len;
			if (off == 16U || i == alen) {
				xor_into(tag, block, 16);
				zb_aes128_encrypt(key, tag, tag);
				memset(block, 0, sizeof(block));
				off = 0;
			}
		}
	}
	for (size_t i = 0; i < mlen; i += 16U) {
		size_t chunk_len = MIN(mlen - i, 16U);

		memset(block, 0, sizeof(block));
		memcpy(block, &msg[i], chunk_len);
		xor_into(tag, block, 16);
		zb_aes128_encrypt(key, tag, tag);
	}
}

/* CTR keystream block @p ctr (A_i): flags L' = 1, nonce, counter. */
static void ctr_block(const uint8_t key[16], const uint8_t nonce[13], uint16_t ctr, uint8_t keystream[16])
{
	uint8_t counter_block[16];

	counter_block[0] = 1;
	memcpy(&counter_block[1], nonce, 13);
	sys_put_be16(ctr, &counter_block[14]);
	zb_aes128_encrypt(key, counter_block, keystream);
}

static void ctr_crypt(const uint8_t key[16], const uint8_t nonce[13], uint8_t *data, size_t len)
{
	uint8_t keystream[16];

	for (size_t i = 0; i < len; i += 16U) {
		ctr_block(key, nonce, (uint16_t)(1U + i / 16U), keystream);
		xor_into(&data[i], keystream, MIN(len - i, 16U));
	}
}

void zb_ccm_encrypt(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad,
		    size_t aad_len, uint8_t *data, size_t len, uint8_t mic[4])
{
	uint8_t cbc_tag[16], keystream0[16];

	cbc_mac(key, nonce, aad, aad_len, data, len, cbc_tag);
	ctr_block(key, nonce, 0, keystream0);
	for (int i = 0; i < ZB_MIC_LEN; i++) {
		mic[i] = (uint8_t)(cbc_tag[i] ^ keystream0[i]);
	}
	ctr_crypt(key, nonce, data, len);
}

int zb_ccm_decrypt(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad,
		   size_t aad_len, uint8_t *data, size_t len, const uint8_t mic[4])
{
	uint8_t cbc_tag[16], keystream0[16], diff = 0;

	ctr_crypt(key, nonce, data, len);
	cbc_mac(key, nonce, aad, aad_len, data, len, cbc_tag);
	ctr_block(key, nonce, 0, keystream0);
	for (int i = 0; i < ZB_MIC_LEN; i++) {
		diff |= (uint8_t)(cbc_tag[i] ^ keystream0[i] ^ mic[i]);
	}
	return diff == 0U ? 0 : -EBADMSG;
}

/* ------------------------------------------------------------------------------------------ */
/* Matyas-Meyer-Oseas hash */

/* H_i = E_{H_{i-1}}(M_i) xor M_i over the padded message. */
static void mmo_block(uint8_t hash[16], const uint8_t message[16])
{
	uint8_t encrypted[16];

	zb_aes128_encrypt(hash, message, encrypted);
	for (int i = 0; i < 16; i++) {
		hash[i] = (uint8_t)(encrypted[i] ^ message[i]);
	}
}

void zb_mmo_hash(const uint8_t *msg, size_t len, uint8_t out[16])
{
	uint8_t hash[16] = {0}, block[16];
	size_t i = 0;
	size_t bits = len * 8U;

	for (; len - i >= 16U; i += 16U) {
		mmo_block(hash, &msg[i]);
	}
	/* Pad: a 1 bit, zeros up to 14 bytes of the last block, then the length in bits. */
	memset(block, 0, sizeof(block));
	memcpy(block, &msg[i], len - i);
	block[len - i] = 0x80;
	if (len - i >= 14U) {
		mmo_block(hash, block);
		memset(block, 0, sizeof(block));
	}
	sys_put_be16((uint16_t)bits, &block[14]);
	mmo_block(hash, block);
	memcpy(out, hash, 16);
}

void zb_keyed_hash(const uint8_t key[16], const uint8_t *msg, size_t len, uint8_t out[16])
{
	uint8_t buf[16 + 64], inner[16];

	len = MIN(len, 64U); /* only short messages (a link key derivation) are hashed with a key */
	for (int i = 0; i < 16; i++) {
		buf[i] = (uint8_t)(key[i] ^ 0x36U);
	}
	memcpy(&buf[16], msg, len);
	zb_mmo_hash(buf, 16U + len, inner);
	for (int i = 0; i < 16; i++) {
		buf[i] = (uint8_t)(key[i] ^ 0x5CU);
	}
	memcpy(&buf[16], inner, 16);
	zb_mmo_hash(buf, 32, out);
}

void zb_key_transport_key(const uint8_t link_key[16], uint8_t out[16])
{
	static const uint8_t zero = 0x00;

	zb_keyed_hash(link_key, &zero, 1, out);
}
