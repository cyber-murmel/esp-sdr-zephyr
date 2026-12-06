/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * RS(255,223) codec. The encoder runs the parity register a word at a time
 * from a 256 x 32 byte table; the decoder first checks the codeword with the
 * same register (a clean one costs no more than encoding) and only computes
 * syndromes, Berlekamp-Massey, Chien search and Forney for a dirty one,
 * after Phil Karn's decode_rs().
 */

#include <stdbool.h>
#include <string.h>

#if defined(__ZEPHYR__)
#include <zephyr/toolchain.h>
#else
#define ALWAYS_INLINE inline __attribute__((always_inline))
#endif

#include "rs.h"

#include <esp_sdr/esp_sdr_place.h>

/* Placed by category (esp_sdr_place.h), never inlined into a caller placed elsewhere. */
#if defined(__ZEPHYR__)
#define RS_HOT(cat, fn) ESP_SDR_CODE(cat, fn) __attribute__((noinline))
#else
#define RS_HOT(cat, fn)
#endif

#define A0     RS_N /* log of zero */
#define FCR    1
#define WORDS  (RS_NROOTS / 4)
/* Largest even i <= min(a, b): even powers of the formal derivative of lambda. */
#define MIN_EVEN(a, b) (((a) < (b) ? (a) : (b)) & ~1)

static uint8_t alpha_to[RS_N + 1], index_of[RS_N + 1];
/* Generator polynomial in index form, genpoly[RS_NROOTS] = 1 (monic). */
static uint8_t genpoly[RS_NROOTS + 1];
/* Feedback byte times the generator taps, packed for the word-wide register. */
static ESP_SDR_DATA(TABLE, enc_table) uint32_t enc_table[256][WORDS];

static inline unsigned int modnn(unsigned int value)
{
	while (value >= RS_N) {
		value -= RS_N;
		value = (value >> 8) + (value & RS_N);
	}
	return value;
}

/* x mod RS_N for x < 2 RS_N: the sum of two indices, without modnn()'s loop. */
static inline unsigned int mod2(unsigned int value)
{
	return value >= RS_N ? value - RS_N : value;
}

static uint8_t gf_mul(uint8_t factor_a, uint8_t factor_b)
{
	if (factor_a == 0 || factor_b == 0) {
		return 0;
	}
	return alpha_to[modnn(index_of[factor_a] + index_of[factor_b])];
}

void rs_init(void)
{
	unsigned int lfsr_state = 1;
	uint8_t generator[RS_NROOTS + 1];

	index_of[0] = A0;
	alpha_to[A0] = 0;
	for (unsigned int i = 0; i < RS_N; i++) {
		index_of[lfsr_state] = (uint8_t)i;
		alpha_to[i] = (uint8_t)lfsr_state;
		lfsr_state <<= 1;
		if (lfsr_state & 0x100) {
			lfsr_state ^= 0x11d;
		}
	}

	/* g(x) = prod (x - alpha^(FCR + i)), poly form, g[i] the x^i coefficient. */
	memset(generator, 0, sizeof(generator));
	generator[0] = 1;
	for (unsigned int i = 0; i < RS_NROOTS; i++) {
		uint8_t root = alpha_to[FCR + i];

		generator[i + 1] = 1;
		for (unsigned int j = i; j > 0; j--) {
			generator[j] = generator[j - 1] ^ gf_mul(generator[j], root);
		}
		generator[0] = gf_mul(generator[0], root);
	}
	for (unsigned int i = 0; i <= RS_NROOTS; i++) {
		genpoly[i] = index_of[generator[i]];
	}

	/*
	 * Register byte j (j = 0 the highest degree) after one data byte:
	 * reg[j + 1] ^ fb * g[RS_NROOTS - 1 - j]. Byte j sits in word j / 4,
	 * bits 8 * (j % 4), so the shift is one byte down across the words.
	 */
	for (unsigned int feedback = 0; feedback < 256; feedback++) {
		for (unsigned int word_index = 0; word_index < WORDS; word_index++) {
			uint32_t word = 0;

			for (unsigned int byte_index = 0; byte_index < 4; byte_index++) {
				unsigned int j = 4 * word_index + byte_index;

				word |= (uint32_t)gf_mul((uint8_t)feedback, generator[RS_NROOTS - 1 - j]) << (8 * byte_index);
			}
			enc_table[feedback][word_index] = word;
		}
	}
}

/* Parity register over data[0..RS_K). */
RS_HOT(CHUNK, parity)
static void parity(const uint8_t *data, uint32_t reg[WORDS])
{
	uint32_t state[WORDS] = {0};

	for (unsigned int i = 0; i < RS_K; i++) {
		const uint32_t *taps = enc_table[data[i] ^ (state[0] & 0xff)];

#pragma GCC unroll 16
		for (unsigned int word_index = 0; word_index < WORDS - 1; word_index++) {
			state[word_index] = ((state[word_index] >> 8) | (state[word_index + 1] << 24)) ^ taps[word_index];
		}
		state[WORDS - 1] = (state[WORDS - 1] >> 8) ^ taps[WORDS - 1];
	}
#pragma GCC unroll 16
	for (unsigned int word_index = 0; word_index < WORDS; word_index++) {
		reg[word_index] = state[word_index];
	}
}

void rs_encode(uint8_t *codeword)
{
	uint32_t reg[WORDS];

	parity(codeword, reg);
	for (unsigned int j = 0; j < RS_NROOTS; j++) {
		codeword[RS_K + j] = (uint8_t)(reg[j / 4] >> (8 * (j % 4)));
	}
}

/* Remainder of the received word modulo g(x); zero for a codeword. Returns the OR of all bytes. */
static ALWAYS_INLINE unsigned int remainder_of(const uint8_t *codeword, uint8_t remainder[RS_NROOTS])
{
	uint32_t parity_words[WORDS];
	unsigned int dirty = 0;

	parity(codeword, parity_words);
	for (unsigned int j = 0; j < RS_NROOTS; j++) {
		remainder[j] = (uint8_t)(parity_words[j / 4] >> (8 * (j % 4))) ^ codeword[RS_K + j];
		dirty |= remainder[j];
	}
	return dirty;
}

/* Syndromes: g(x) vanishes at the roots, so r(alpha^i) = rem(alpha^i). Index form. */
static ALWAYS_INLINE void syndromes_of(const uint8_t remainder[RS_NROOTS], uint8_t syndrome[RS_NROOTS])
{
	for (unsigned int i = 0; i < RS_NROOTS; i++) {
		unsigned int acc = remainder[0];

		for (unsigned int j = 1; j < RS_NROOTS; j++) {
			acc = remainder[j] ^
			      (acc == 0 ? 0 : alpha_to[mod2(index_of[acc] + mod2(FCR + i))]);
		}
		syndrome[i] = index_of[acc];
	}
}

/* Berlekamp-Massey: the error locator lambda, in index form on return, and its degree. */
static ALWAYS_INLINE int locator_of(const uint8_t syndrome[RS_NROOTS], uint8_t lambda[RS_NROOTS + 1])
{
	uint8_t prev_poly[RS_NROOTS + 1], next_poly[RS_NROOTS + 1];
	int lfsr_length = 0;
	int degree = 0;

	memset(lambda + 1, 0, RS_NROOTS);
	lambda[0] = 1;
	for (unsigned int i = 0; i <= RS_NROOTS; i++) {
		prev_poly[i] = index_of[lambda[i]];
	}
	for (int step = 1; step <= RS_NROOTS; step++) {
		unsigned int discr = 0;

		for (int i = 0; i < step; i++) {
			if (lambda[i] != 0 && syndrome[step - i - 1] != A0) {
				discr ^= alpha_to[mod2(index_of[lambda[i]] + syndrome[step - i - 1])];
			}
		}
		discr = index_of[discr];
		if (discr == A0) {
			memmove(&prev_poly[1], prev_poly, RS_NROOTS);
			prev_poly[0] = A0;
			continue;
		}
		/* lambda and prev_poly have degree below step: the coefficients above stay as they are. */
		int top = step < RS_NROOTS ? step : RS_NROOTS;

		memcpy(next_poly, lambda, RS_NROOTS + 1);
		for (int i = 0; i < top; i++) {
			if (prev_poly[i] != A0) {
				next_poly[i + 1] = lambda[i + 1] ^ alpha_to[mod2(discr + prev_poly[i])];
			}
		}
		if (2 * lfsr_length <= step - 1) {
			lfsr_length = step - lfsr_length;
			for (int i = 0; i <= RS_NROOTS; i++) {
				prev_poly[i] = lambda[i] == 0
						       ? A0
						       : (uint8_t)mod2(index_of[lambda[i]] + RS_N - discr);
			}
		} else {
			memmove(&prev_poly[1], prev_poly, RS_NROOTS);
			prev_poly[0] = A0;
		}
		memcpy(lambda, next_poly, RS_NROOTS + 1);
	}

	for (int i = 0; i <= RS_NROOTS; i++) {
		lambda[i] = index_of[lambda[i]];
		if (lambda[i] != A0) {
			degree = i;
		}
	}
	return degree;
}

/* Chien search for the roots of lambda; returns how many were found. */
static ALWAYS_INLINE int roots_of(const uint8_t lambda[RS_NROOTS + 1], int degree_lambda,
				  uint8_t root[RS_NROOTS], uint8_t location[RS_NROOTS])
{
	uint8_t reg[RS_NROOTS + 1];
	int count = 0;

	memcpy(&reg[1], &lambda[1], RS_NROOTS);
	for (int i = 1, k = 0; i <= RS_N; i++, k++) {
		unsigned int sum = 1;

		for (int j = degree_lambda; j > 0; j--) {
			if (reg[j] != A0) {
				reg[j] = (uint8_t)mod2(reg[j] + j);
				sum ^= alpha_to[reg[j]];
			}
		}
		if (sum != 0) {
			continue;
		}
		root[count] = (uint8_t)i;
		location[count] = (uint8_t)k;
		if (++count == degree_lambda) {
			break;
		}
	}
	return count;
}

/* omega(x) = s(x) lambda(x) mod x^RS_NROOTS, index form. */
static ALWAYS_INLINE void evaluator_of(const uint8_t syndrome[RS_NROOTS], const uint8_t lambda[RS_NROOTS + 1],
				       int degree_omega, uint8_t omega[RS_NROOTS + 1])
{
	for (int i = 0; i <= degree_omega; i++) {
		unsigned int tmp = 0;

		for (int j = i; j >= 0; j--) {
			if (syndrome[i - j] != A0 && lambda[j] != A0) {
				tmp ^= alpha_to[mod2(syndrome[i - j] + lambda[j])];
			}
		}
		omega[i] = index_of[tmp];
	}
}

/* Forney: error values, codeword[0] is the highest degree coefficient. False on a zero denominator. */
static ALWAYS_INLINE bool correct_errors(uint8_t *codeword, const uint8_t lambda[RS_NROOTS + 1],
					 int degree_lambda, const uint8_t omega[RS_NROOTS + 1],
					 int degree_omega, const uint8_t root[RS_NROOTS],
					 const uint8_t location[RS_NROOTS], int count)
{
	for (int j = count - 1; j >= 0; j--) {
		unsigned int numerator = 0, numerator_scale, denominator = 0;

		for (int i = degree_omega; i >= 0; i--) {
			if (omega[i] != A0) {
				numerator ^= alpha_to[modnn(omega[i] + i * root[j])];
			}
		}
		numerator_scale = alpha_to[modnn(root[j] * (FCR - 1) + RS_N)];
		for (int i = MIN_EVEN(degree_lambda, RS_NROOTS - 1); i >= 0; i -= 2) {
			if (lambda[i + 1] != A0) {
				denominator ^= alpha_to[modnn(lambda[i + 1] + i * root[j])];
			}
		}
		if (denominator == 0) {
			return false;
		}
		if (numerator != 0) {
			codeword[location[j]] ^= alpha_to[modnn(index_of[numerator] +
								index_of[numerator_scale] + RS_N -
								index_of[denominator])];
		}
	}
	return true;
}

RS_HOT(CHUNK, rs_decode)
int rs_decode(uint8_t *codeword)
{
	uint8_t remainder[RS_NROOTS], syndrome[RS_NROOTS];
	uint8_t lambda[RS_NROOTS + 1], omega[RS_NROOTS + 1];
	uint8_t root[RS_NROOTS], location[RS_NROOTS];
	int degree_lambda, degree_omega, count;

	if (remainder_of(codeword, remainder) == 0) {
		return 0;
	}
	syndromes_of(remainder, syndrome);
	degree_lambda = locator_of(syndrome, lambda);
	if (degree_lambda > RS_NROOTS / 2) {
		return -1;
	}
	count = roots_of(lambda, degree_lambda, root, location);
	if (count != degree_lambda) {
		return -1;
	}
	degree_omega = degree_lambda - 1;
	evaluator_of(syndrome, lambda, degree_omega, omega);
	if (!correct_errors(codeword, lambda, degree_lambda, omega, degree_omega, root, location,
			    count)) {
		return -1;
	}
	return count;
}
