/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Binary BCH codec, see bch.h. A block's bits in order (data bytes, then the
 * parity bytes, each byte LSB first) are the coefficients of the codeword
 * polynomial from the highest degree down, n' = 8 k + r of them. The remainder
 * register is reflected like a CRC's: bit i holds the coefficient of
 * x^(r - 1 - i).
 */

#include <string.h>

#include "bch.h"

#include <esp_sdr/esp_sdr_place.h>

/* Placed by category (esp_sdr_place.h), never inlined into a caller placed elsewhere. */
#if defined(__ZEPHYR__)
#define BCH_HOT(cat, fn) ESP_SDR_CODE(cat, fn) __attribute__((noinline))
#else
#define BCH_HOT(cat, fn)
#endif

/* Primitive polynomials of GF(2^m), m 5 to 11. */
static const uint16_t prim_poly[BCH_M_MAX + 1U] = {
	[5] = 0x25, [6] = 0x43, [7] = 0x89, [8] = 0x11d, [9] = 0x211, [10] = 0x409, [11] = 0x805,
};

static bool in_range(unsigned int field_degree, unsigned int max_errors)
{
	return field_degree >= BCH_M_MIN && field_degree <= BCH_M_MAX && max_errors >= 1U && max_errors <= BCH_T_MAX;
}

/* The generator's degree: the size of the union of the cyclotomic cosets of 1, 3, .., 2t - 1. */
static unsigned int gen_degree(unsigned int field_degree, unsigned int max_errors)
{
	unsigned int field_order = (1U << field_degree) - 1U, degree = 0;
	uint32_t seen[(BCH_N_MAX + 32U) / 32U];

	memset(seen, 0, sizeof(seen));
	for (unsigned int i = 1; i < 2U * max_errors; i += 2U) {
		unsigned int exponent = i;

		do {
			if ((seen[exponent / 32U] & (1U << (exponent % 32U))) == 0U) {
				seen[exponent / 32U] |= 1U << (exponent % 32U);
				degree++;
			}
			exponent = (2U * exponent) % field_order;
		} while (exponent != i);
	}
	return degree;
}

bool bch_params(unsigned int field_degree, unsigned int max_errors, unsigned int *parity_bits,
		unsigned int *rbytes, unsigned int *kmax)
{
	unsigned int deg;

	if (!in_range(field_degree, max_errors)) {
		return false;
	}
	deg = gen_degree(field_degree, max_errors);
	if (deg > 64U || deg + 8U > (1U << field_degree) - 1U) {
		return false;
	}
	*parity_bits = deg;
	*rbytes = (deg + 7U) / 8U;
	*kmax = ((1U << field_degree) - 1U - deg) / 8U;
	return true;
}

static inline unsigned int gf_mul(const struct bch_code *code, unsigned int factor_a, unsigned int factor_b)
{
	unsigned int field_order = (1U << code->m) - 1U, exponent_sum;

	if (factor_a == 0U || factor_b == 0U) {
		return 0;
	}
	exponent_sum = code->index_of[factor_a] + code->index_of[factor_b];
	return code->alpha_to[exponent_sum >= field_order ? exponent_sum - field_order : exponent_sum];
}

static inline unsigned int gf_div(const struct bch_code *code, unsigned int dividend, unsigned int divisor)
{
	unsigned int field_order = (1U << code->m) - 1U, exponent_diff;

	if (dividend == 0U) {
		return 0;
	}
	exponent_diff = code->index_of[dividend] + field_order - code->index_of[divisor];
	return code->alpha_to[exponent_diff >= field_order ? exponent_diff - field_order : exponent_diff];
}

/* g = g (x + root) over GF(2^m); @p degree is the degree after the step. */
static inline __attribute__((always_inline)) void generator_times_root(const struct bch_code *code,
								       uint16_t *generator,
								       unsigned int degree,
								       unsigned int root)
{
	for (unsigned int j = degree; j > 0U; j--) {
		generator[j] = (uint16_t)(generator[j - 1U] ^ gf_mul(code, generator[j], root));
	}
	generator[0] = (uint16_t)gf_mul(code, generator[0], root);
}

/* The product of (x + alpha^e) over the cosets of 1, 3, .., 2t - 1; returns its degree. */
static inline __attribute__((always_inline)) unsigned int
generator_build(const struct bch_code *code, unsigned int max_errors, uint16_t *generator)
{
	unsigned int field_order = (1U << code->m) - 1U;
	unsigned int degree = 0;
	uint32_t seen[(BCH_N_MAX + 32U) / 32U];

	memset(seen, 0, sizeof(seen));
	for (unsigned int i = 1; i < 2U * max_errors; i += 2U) {
		unsigned int exponent = i;

		do {
			if ((seen[exponent / 32U] & (1U << (exponent % 32U))) == 0U) {
				seen[exponent / 32U] |= 1U << (exponent % 32U);
				degree++;
				generator_times_root(code, generator, degree, code->alpha_to[exponent]);
			}
			exponent = (2U * exponent) % field_order;
		} while (exponent != i);
	}
	return degree;
}

static inline __attribute__((always_inline)) uint64_t reflected_step(uint64_t remainder,
								      uint64_t reflected)
{
	return (remainder & 1U) != 0U ? (remainder >> 1) ^ reflected : remainder >> 1;
}

/* r > 32: one table, the register after a byte, 64 bits wide. */
static inline __attribute__((always_inline)) void tables_fill_wide(struct bch_code *code,
								    uint64_t reflected)
{
	for (unsigned int byte = 0; byte < 256U; byte++) {
		uint64_t remainder = byte;

		for (unsigned int step = 1; step <= 8U; step++) {
			remainder = reflected_step(remainder, reflected);
		}
		code->tab.t64[byte] = remainder;
	}
}

/* r <= 32: the register after one to four bytes, for slicing by 4. */
static inline __attribute__((always_inline)) void tables_fill_sliced(struct bch_code *code,
								      uint64_t reflected)
{
	for (unsigned int byte = 0; byte < 256U; byte++) {
		uint64_t remainder = byte;

		for (unsigned int step = 1; step <= 32U; step++) {
			remainder = reflected_step(remainder, reflected);
			if (step % 8U == 0U) {
				code->tab.t32[step / 8U - 1U][byte] = (uint32_t)remainder;
			}
		}
	}
}

ESP_SDR_CODE(COLD, bch_init)
int bch_init(struct bch_code *code, unsigned int field_degree, unsigned int max_errors)
{
	unsigned int field_order, parity_bits, parity_bytes, data_bytes_max, element = 1;
	/* The generator over GF(2^m) while it is multiplied up: coefficient of x^i. */
	uint16_t generator[64U + 1U];
	uint64_t reflected = 0;

	if (!bch_params(field_degree, max_errors, &parity_bits, &parity_bytes, &data_bytes_max)) {
		return -1;
	}
	field_order = (1U << field_degree) - 1U;
	code->m = (uint8_t)field_degree;
	code->t = (uint8_t)max_errors;
	code->r = (uint8_t)parity_bits;
	code->rbytes = (uint8_t)parity_bytes;
	code->kmax = (uint16_t)data_bytes_max;

	for (unsigned int i = 0; i < field_order; i++) {
		code->alpha_to[i] = (uint16_t)element;
		code->index_of[element] = (uint16_t)i;
		element <<= 1;
		if ((element & (1U << field_degree)) != 0U) {
			element ^= prim_poly[field_degree];
		}
	}
	code->alpha_to[field_order] = 0;
	code->index_of[0] = (uint16_t)field_order;

	memset(generator, 0, sizeof(generator));
	generator[0] = 1;
	generator_build(code, max_errors, generator);
	/* Binary coefficients; without the leading term, reflected: x^k at bit r - 1 - k. */
	for (unsigned int k = 0; k < parity_bits; k++) {
		if (generator[k] != 0U) {
			reflected |= (uint64_t)1U << (parity_bits - 1U - k);
		}
	}

	if (parity_bits > 32U) {
		tables_fill_wide(code, reflected);
	} else {
		tables_fill_sliced(code, reflected);
	}
	return 0;
}

/* The remainder of the @p data_bytes bytes' polynomial times x^r. */
BCH_HOT(CHUNK, bch_rem)
static uint64_t bch_rem(const struct bch_code *code, const uint8_t *bytes, size_t data_bytes)
{
	if (code->r > 32U) {
		uint64_t reg = 0;

		for (size_t i = 0; i < data_bytes; i++) {
			reg = (reg >> 8) ^ code->tab.t64[(reg ^ bytes[i]) & 0xffU];
		}
		return reg;
	}

	const uint32_t(*t)[256] = code->tab.t32;
	uint32_t reg = 0;

	/* Bytes to a word boundary, words (little endian: the first byte lowest), the rest. */
	while (data_bytes > 0U && ((uintptr_t)bytes & 3U) != 0U) {
		reg = (reg >> 8) ^ t[0][(reg ^ *bytes++) & 0xffU];
		data_bytes--;
	}
	for (; data_bytes >= 4U; data_bytes -= 4U, bytes += 4) {
		uint32_t word = reg ^ *(const uint32_t *)(const void *)bytes;

		reg = t[3][word & 0xffU] ^ t[2][(word >> 8) & 0xffU] ^ t[1][(word >> 16) & 0xffU] ^
		      t[0][word >> 24];
	}
	while (data_bytes-- > 0U) {
		reg = (reg >> 8) ^ t[0][(reg ^ *bytes++) & 0xffU];
	}
	return reg;
}

void bch_encode(const struct bch_code *code, const uint8_t *data, size_t data_bytes, uint8_t *parity)
{
	uint64_t reg = bch_rem(code, data, data_bytes);

	for (unsigned int q = 0; q < code->rbytes; q++) {
		parity[q] = (uint8_t)(reg >> (8U * q));
	}
}

/* Syndromes S_j = s(alpha^j), j = 1 .. 2t (syndrome[j - 1]); the even ones as squares. */
static inline __attribute__((always_inline)) void syndromes_compute(const struct bch_code *code,
								     uint64_t remainder,
								     unsigned int *syndrome)
{
	unsigned int field_order = (1U << code->m) - 1U, max_errors = code->t, parity_bits = code->r;

	for (unsigned int j = 1; j <= 2U * max_errors; j += 2U) {
		unsigned int acc = 0;

		for (unsigned int i = 0; i < parity_bits; i++) {
			if (((remainder >> i) & 1U) != 0U) {
				acc ^= code->alpha_to[(j * (parity_bits - 1U - i)) % field_order];
			}
		}
		syndrome[j - 1U] = acc;
	}
	for (unsigned int j = 2; j <= 2U * max_errors; j += 2U) {
		syndrome[j - 1U] = gf_mul(code, syndrome[j / 2U - 1U], syndrome[j / 2U - 1U]);
	}
}

/* Berlekamp-Massey: the error locator lam(x) of the returned degree. */
static inline __attribute__((always_inline)) unsigned int
locator_compute(const struct bch_code *code, const unsigned int *syndrome, unsigned int *lam)
{
	unsigned int max_errors = code->t;
	unsigned int prev_locator[2U * BCH_T_MAX + 1U], scratch[2U * BCH_T_MAX + 1U];
	unsigned int degree = 0, shift = 1, prev_discrepancy = 1;

	memset(lam, 0, (2U * BCH_T_MAX + 1U) * sizeof(*lam));
	memset(prev_locator, 0, sizeof(prev_locator));
	lam[0] = 1;
	prev_locator[0] = 1;
	for (unsigned int i = 0; i < 2U * max_errors; i++) {
		unsigned int discrepancy = syndrome[i];
		unsigned int scale;

		for (unsigned int j = 1; j <= degree; j++) {
			discrepancy ^= gf_mul(code, lam[j], syndrome[i - j]);
		}
		if (discrepancy == 0U) {
			shift++;
			continue;
		}
		scale = gf_div(code, discrepancy, prev_discrepancy);
		memcpy(scratch, lam, sizeof(scratch));
		for (unsigned int j = 0; j + shift <= 2U * max_errors; j++) {
			lam[j + shift] ^= gf_mul(code, scale, prev_locator[j]);
		}
		if (2U * degree <= i) {
			degree = i + 1U - degree;
			memcpy(prev_locator, scratch, sizeof(prev_locator));
			prev_discrepancy = discrepancy;
			shift = 1;
		} else {
			shift++;
		}
	}
	return degree;
}

/*
 * Chien search over the block's degrees e = 0 .. len - 1: lam(alpha^-e) = 0. Returns the number
 * of roots, or -1 unless it equals the locator's degree.
 */
static inline __attribute__((always_inline)) int
roots_search(const struct bch_code *code, const unsigned int *lam, unsigned int degree,
	     unsigned int length_bits, unsigned int *position)
{
	unsigned int field_order = (1U << code->m) - 1U, nroots = 0;
	unsigned int term[BCH_T_MAX + 1U];

	for (unsigned int j = 0; j <= degree; j++) {
		term[j] = code->index_of[lam[j]];
	}
	for (unsigned int exponent = 0; exponent < length_bits; exponent++) {
		unsigned int sum = 0;

		for (unsigned int j = 0; j <= degree; j++) {
			if (term[j] != field_order) {
				sum ^= code->alpha_to[term[j]];
				term[j] = term[j] >= j ? term[j] - j : term[j] + field_order - j;
			}
		}
		if (sum != 0U) {
			continue;
		}
		if (nroots == degree) {
			return -1;
		}
		position[nroots++] = exponent;
	}
	return nroots == degree ? (int)nroots : -1;
}

/* Degree e is bit len - 1 - e in order: data, then parity. */
static inline __attribute__((always_inline)) void error_bits_flip(uint8_t *data, size_t data_bytes,
								   uint8_t *parity,
								   unsigned int length_bits,
								   const unsigned int *position,
								   unsigned int nroots)
{
	for (unsigned int i = 0; i < nroots; i++) {
		unsigned int bit_index = length_bits - 1U - position[i];

		if (bit_index < 8U * (unsigned int)data_bytes) {
			data[bit_index / 8U] ^= (uint8_t)(1U << (bit_index % 8U));
		} else {
			bit_index -= 8U * (unsigned int)data_bytes;
			parity[bit_index / 8U] ^= (uint8_t)(1U << (bit_index % 8U));
		}
	}
}

ESP_SDR_CODE(CHUNK, bch_decode)
int bch_decode(const struct bch_code *code, uint8_t *data, size_t data_bytes, uint8_t *parity)
{
	unsigned int max_errors = code->t, parity_bits = code->r;
	unsigned int length_bits = 8U * (unsigned int)data_bytes + parity_bits;
	/* The locator may grow to degree 2t on the way (more than t errors: rejected below). */
	unsigned int syndrome[2U * BCH_T_MAX], lam[2U * BCH_T_MAX + 1U];
	unsigned int locator_degree, position[BCH_T_MAX];
	uint64_t received_parity = 0, remainder;
	int nroots;

	for (unsigned int q = 0; q < code->rbytes; q++) {
		received_parity |= (uint64_t)parity[q] << (8U * q);
	}
	if (parity_bits < 64U) {
		received_parity &= ((uint64_t)1U << parity_bits) - 1U;
	}
	remainder = bch_rem(code, data, data_bytes) ^ received_parity;
	if (remainder == 0U) {
		return 0;
	}

	syndromes_compute(code, remainder, syndrome);
	locator_degree = locator_compute(code, syndrome, lam);
	if (locator_degree == 0U || locator_degree > max_errors) {
		return -1;
	}
	nroots = roots_search(code, lam, locator_degree, length_bits, position);
	if (nroots < 0) {
		return -1;
	}
	error_bits_flip(data, data_bytes, parity, length_bits, position, (unsigned int)nroots);
	return nroots;
}
