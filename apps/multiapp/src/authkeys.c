/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See authkeys.h.
 */

#include <errno.h>
#include <string.h>

#include "authkeys.h"

/* ---- SHA-256 (FIPS 180-4) ---- */

static const uint32_t K256[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(uint32_t state[8], const uint8_t *block)
{
	uint32_t schedule[64], work_a, work_b, work_c, work_d, work_e, work_f, work_g, work_h;

	for (int i = 0; i < 16; i++) {
		schedule[i] = (uint32_t)block[4 * i] << 24 | (uint32_t)block[4 * i + 1] << 16 |
			      (uint32_t)block[4 * i + 2] << 8 | block[4 * i + 3];
	}
	for (int i = 16; i < 64; i++) {
		uint32_t sigma0 = ROR(schedule[i - 15], 7) ^ ROR(schedule[i - 15], 18) ^
				  (schedule[i - 15] >> 3);
		uint32_t sigma1 = ROR(schedule[i - 2], 17) ^ ROR(schedule[i - 2], 19) ^
				  (schedule[i - 2] >> 10);

		schedule[i] = schedule[i - 16] + sigma0 + schedule[i - 7] + sigma1;
	}
	work_a = state[0]; work_b = state[1]; work_c = state[2]; work_d = state[3];
	work_e = state[4]; work_f = state[5]; work_g = state[6]; work_h = state[7];
	for (int i = 0; i < 64; i++) {
		uint32_t temp1 = work_h + (ROR(work_e, 6) ^ ROR(work_e, 11) ^ ROR(work_e, 25)) +
				 ((work_e & work_f) ^ (~work_e & work_g)) + K256[i] + schedule[i];
		uint32_t temp2 = (ROR(work_a, 2) ^ ROR(work_a, 13) ^ ROR(work_a, 22)) +
				 ((work_a & work_b) ^ (work_a & work_c) ^ (work_b & work_c));

		work_h = work_g; work_g = work_f; work_f = work_e; work_e = work_d + temp1;
		work_d = work_c; work_c = work_b; work_b = work_a; work_a = temp1 + temp2;
	}
	state[0] += work_a; state[1] += work_b; state[2] += work_c; state[3] += work_d;
	state[4] += work_e; state[5] += work_f; state[6] += work_g; state[7] += work_h;
}

void ak_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
	uint32_t state[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
			 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	uint8_t tail[128];
	size_t full = len / 64, rem = len % 64, tail_len;
	uint64_t bits = (uint64_t)len * 8;

	for (size_t i = 0; i < full; i++) {
		sha256_block(state, data + 64 * i);
	}
	memset(tail, 0, sizeof(tail));
	if (rem != 0) {
		memcpy(tail, data + 64 * full, rem);
	}
	tail[rem] = 0x80;
	tail_len = rem < 56 ? 64 : 128;
	for (int i = 0; i < 8; i++) {
		tail[tail_len - 1 - i] = (uint8_t)(bits >> (8 * i));
	}
	sha256_block(state, tail);
	if (tail_len == 128) {
		sha256_block(state, tail + 64);
	}
	for (int i = 0; i < 8; i++) {
		out[4 * i] = (uint8_t)(state[i] >> 24);
		out[4 * i + 1] = (uint8_t)(state[i] >> 16);
		out[4 * i + 2] = (uint8_t)(state[i] >> 8);
		out[4 * i + 3] = (uint8_t)state[i];
	}
}

/* ---- base64 ---- */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_val(char character)
{
	if (character >= 'A' && character <= 'Z') {
		return character - 'A';
	}
	if (character >= 'a' && character <= 'z') {
		return character - 'a' + 26;
	}
	if (character >= '0' && character <= '9') {
		return character - '0' + 52;
	}
	return character == '+' ? 62 : character == '/' ? 63 : -1;
}

/* The decoded length, or -1 (not base64) or -2 (does not fit in @p max). Padding is optional. */
static int b64_decode(const char *text, size_t len, uint8_t *out, size_t max)
{
	size_t decoded_bytes = 0;
	uint32_t acc = 0;
	int bits = 0;

	while (len > 0 && text[len - 1] == '=') {
		len--;
	}
	if (len == 0 || len % 4 == 1) {
		return -1;
	}
	for (size_t i = 0; i < len; i++) {
		int sextet = b64_val(text[i]);

		if (sextet < 0) {
			return -1;
		}
		acc = (acc << 6) | (uint32_t)sextet;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (decoded_bytes >= max) {
				return -2;
			}
			out[decoded_bytes++] = (uint8_t)(acc >> bits);
		}
	}
	return (int)decoded_bytes;
}

void ak_fingerprint(const uint8_t *blob, size_t len, char out[AK_FP_LEN])
{
	uint8_t digest[32];
	size_t out_pos = 0;

	ak_sha256(blob, len, digest);
	memcpy(out, "SHA256:", 7);
	out_pos = 7;
	for (size_t i = 0; i < 32; i += 3) {
		uint32_t group = (uint32_t)digest[i] << 16 | (i + 1 < 32 ? (uint32_t)digest[i + 1] << 8 : 0U) |
			     (i + 2 < 32 ? digest[i + 2] : 0U);
		size_t chars = i + 2 < 32 ? 4 : 3; /* the last group: 2 bytes, 3 characters, no padding */

		for (size_t char_index = 0; char_index < chars; char_index++) {
			out[out_pos++] = B64[(group >> (18 - 6 * char_index)) & 63U];
		}
	}
	out[out_pos] = '\0';
}

/* ---- the wire blob of an RSA key: string "ssh-rsa", mpint e, mpint n ---- */

static bool rd_u32(const uint8_t *data, size_t len, size_t *off, uint32_t *value)
{
	if (len - *off < 4) {
		return false;
	}
	*value = (uint32_t)data[*off] << 24 | (uint32_t)data[*off + 1] << 16 |
		 (uint32_t)data[*off + 2] << 8 | data[*off + 3];
	*off += 4;
	return true;
}

/* A string: points into @p data. */
static bool rd_str(const uint8_t *data, size_t len, size_t *off, const uint8_t **str, size_t *slen)
{
	uint32_t str_bytes;

	if (!rd_u32(data, len, off, &str_bytes) || str_bytes > len - *off) {
		return false;
	}
	*str = data + *off;
	*slen = str_bytes;
	*off += str_bytes;
	return true;
}

/* An unsigned big-endian number without its leading zeros. */
static void strip0(const uint8_t **number, size_t *number_bytes)
{
	while (*number_bytes > 0 && **number == 0) {
		(*number)++;
		(*number_bytes)--;
	}
}

static unsigned int bit_length(const uint8_t *number, size_t number_bytes)
{
	unsigned int top_bits = 0;

	if (number_bytes == 0) {
		return 0;
	}
	for (uint8_t top = number[0]; top != 0; top >>= 1) {
		top_bits++;
	}
	return (unsigned int)(number_bytes - 1) * 8U + top_bits;
}

/* Type, e and n of an ssh-rsa blob, the numbers stripped. false: malformed. */
static bool rsa_parts(const uint8_t *blob, size_t len, const uint8_t **exponent, size_t *elen,
		      const uint8_t **modulus, size_t *nlen)
{
	const uint8_t *type_str;
	size_t off = 0, tlen;

	if (!rd_str(blob, len, &off, &type_str, &tlen) || tlen != 7 || memcmp(type_str, "ssh-rsa", 7) != 0 ||
	    !rd_str(blob, len, &off, exponent, elen) || !rd_str(blob, len, &off, modulus, nlen) || off != len) {
		return false;
	}
	strip0(exponent, elen);
	strip0(modulus, nlen);
	return *elen >= 1 && *elen <= 8 && *nlen >= 1;
}

/* ---- authorized_keys lines ---- */

static bool is_blank(char character)
{
	return character == ' ' || character == '\t';
}

static size_t token(const char *text, size_t len)
{
	size_t token_bytes = 0;

	while (token_bytes < len && !is_blank(text[token_bytes])) {
		token_bytes++;
	}
	return token_bytes;
}

static bool has_prefix(const char *text, size_t len, const char *prefix)
{
	size_t prefix_bytes = strlen(prefix);

	return len >= prefix_bytes && memcmp(text, prefix, prefix_bytes) == 0;
}

static void skip_blanks(const char **line, size_t *len)
{
	while (*len > 0 && is_blank(**line)) {
		(*line)++;
		(*len)--;
	}
}

static bool has_control_byte(const char *line, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		unsigned char byte = (unsigned char)line[i];

		if ((byte < 0x20 && byte != '\t') || byte == 0x7f) {
			return true;
		}
	}
	return false;
}

/* The blob starts with the type again: a key of another type under this name is no key. */
static bool blob_type_matches(const struct ak_key *k)
{
	const uint8_t *type_str;
	size_t off = 0, type_len;

	return rd_str(k->blob, k->blob_len, &off, &type_str, &type_len) &&
	       type_len == strlen(k->type) && memcmp(type_str, k->type, type_len) == 0;
}

/* A raw key (ed25519 or ECDSA P-256): its kind, size and the check that its blob parses. */
static int set_raw_key(struct ak_key *k, int kind)
{
	const uint8_t *key;

	k->kind = kind;
	if (ak_raw_pubkey(k, &key) < 0) {
		return AK_E_BLOB;
	}
	k->bits = 256;
	k->supported = true;
	return 0;
}

static int set_key_kind(struct ak_key *k)
{
	if (strcmp(k->type, "ssh-rsa") == 0) {
		const uint8_t *exponent, *modulus;
		size_t exponent_len, modulus_len;

		/* Listed (with its size) but never used: this build has no RSA */
		k->kind = AK_KIND_RSA;
		if (!rsa_parts(k->blob, k->blob_len, &exponent, &exponent_len, &modulus, &modulus_len)) {
			return AK_E_BLOB;
		}
		k->bits = bit_length(modulus, modulus_len);
		k->why = "RSA keys are not supported (use ssh-ed25519 or ecdsa-sha2-nistp256)";
		return 0;
	}
	if (strcmp(k->type, "ssh-ed25519") == 0) {
		return set_raw_key(k, AK_KIND_ED25519);
	}
	if (strcmp(k->type, "ecdsa-sha2-nistp256") == 0) {
		return set_raw_key(k, AK_KIND_ECDSA_P256);
	}
	k->why = "the server takes ssh-ed25519 and ecdsa-sha2-nistp256 keys only";
	return 0;
}

int ak_parse_line(const char *line, size_t len, struct ak_key *k)
{
	size_t token_bytes;
	int blob;

	memset(k, 0, sizeof(*k));
	while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || is_blank(line[len - 1]))) {
		len--;
	}
	skip_blanks(&line, &len);
	if (len == 0 || *line == '#') {
		return AK_SKIP;
	}
	/*
	 * No control bytes: the line is written to the key file as it is, and a newline in it (an exec command
	 * with a quoted \n) would make a second line that nothing has checked.
	 */
	if (has_control_byte(line, len)) {
		return AK_E_SYNTAX;
	}
	token_bytes = token(line, len);
	if (!has_prefix(line, token_bytes, "ssh-") && !has_prefix(line, token_bytes, "ecdsa-sha2-") &&
	    !has_prefix(line, token_bytes, "sk-")) {
		/* command="...", from="...", restrict, no-pty: not honoured, so not accepted */
		return AK_E_OPTIONS;
	}
	if (token_bytes >= sizeof(k->type)) {
		return AK_E_SYNTAX;
	}
	memcpy(k->type, line, token_bytes);
	line += token_bytes;
	len -= token_bytes;
	skip_blanks(&line, &len);
	token_bytes = token(line, len);
	if (token_bytes == 0) {
		return AK_E_SYNTAX;
	}
	blob = b64_decode(line, token_bytes, k->blob, sizeof(k->blob));
	if (blob == -2) {
		return AK_E_SIZE;
	}
	if (blob < 0) {
		return AK_E_BLOB;
	}
	k->blob_len = (size_t)blob;
	line += token_bytes;
	len -= token_bytes;
	skip_blanks(&line, &len);
	if (len >= sizeof(k->comment)) {
		len = sizeof(k->comment) - 1;
	}
	memcpy(k->comment, line, len);
	if (!blob_type_matches(k)) {
		return AK_E_BLOB;
	}
	return set_key_kind(k);
}

const char *ak_strerror(int err)
{
	switch (err) {
	case AK_E_SYNTAX:
		return "not a line of the form: <type> <base64 key> [comment]";
	case AK_E_OPTIONS:
		return "key options are not supported (a line starts with the key type)";
	case AK_E_BLOB:
		return "the key is malformed";
	case AK_E_SIZE:
		return "the key is too long";
	default:
		return "error";
	}
}

/* ---- raw keys ---- */

static uint8_t *put_u32(uint8_t *out, size_t value)
{
	*out++ = (uint8_t)(value >> 24);
	*out++ = (uint8_t)(value >> 16);
	*out++ = (uint8_t)(value >> 8);
	*out++ = (uint8_t)value;
	return out;
}

int ak_raw_pubkey(const struct ak_key *k, const uint8_t **raw)
{
	const uint8_t *type_str, *curve, *key;
	size_t off = 0, tlen, clen, klen;

	if (!rd_str(k->blob, k->blob_len, &off, &type_str, &tlen)) {
		return -EINVAL;
	}
	if (k->kind == AK_KIND_ED25519) {
		if (!rd_str(k->blob, k->blob_len, &off, &key, &klen) || off != k->blob_len ||
		    klen != AK_ED25519_KEY_LEN) {
			return -EINVAL;
		}
	} else if (k->kind == AK_KIND_ECDSA_P256) {
		if (!rd_str(k->blob, k->blob_len, &off, &curve, &clen) || clen != 8 ||
		    memcmp(curve, "nistp256", 8) != 0 || !rd_str(k->blob, k->blob_len, &off, &key, &klen) ||
		    off != k->blob_len || klen != AK_ECDSA_POINT_LEN || key[0] != 0x04) {
			return -EINVAL;
		}
	} else {
		return -EINVAL;
	}
	*raw = key;
	return (int)klen;
}

int ak_from_ecdsa_point(const uint8_t *point, size_t len, struct ak_key *k)
{
	uint8_t *cursor;

	memset(k, 0, sizeof(*k));
	if (len != AK_ECDSA_POINT_LEN || point[0] != 0x04) {
		return -EINVAL;
	}
	cursor = k->blob;
	cursor = put_u32(cursor, 19);
	memcpy(cursor, "ecdsa-sha2-nistp256", 19);
	cursor += 19;
	cursor = put_u32(cursor, 8);
	memcpy(cursor, "nistp256", 8);
	cursor += 8;
	cursor = put_u32(cursor, len);
	memcpy(cursor, point, len);
	cursor += len;
	k->blob_len = (size_t)(cursor - k->blob);
	strcpy(k->type, "ecdsa-sha2-nistp256");
	k->kind = AK_KIND_ECDSA_P256;
	k->bits = 256;
	k->supported = true;
	return 0;
}
