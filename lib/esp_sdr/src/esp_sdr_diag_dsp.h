/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Signal processing of the diagnostic-bus ring (esp_sdr_diag.h), plain C on 32-bit integers so that
 * the same code runs in the unit test on the host.
 *
 * A ring byte is two signed nibbles, Q in bits 3:0 and I in bits 7:4, at 40 MS/s. box16() sums 16
 * bytes (a boxcar of 16, 2.5 MS/s out); the third-order CIC then decimates by R. With S = the sum of
 * 16 signed nibbles, the CIC output is S summed through three boxcars of R and scaled to
 * 16 * nibble * 2^lsb, that is raw 10-bit counts times 16, by esp_sdr_diag_norm().
 */

#ifndef ESP_SDR_DIAG_DSP_H_
#define ESP_SDR_DIAG_DSP_H_

#include <stddef.h>
#include <stdint.h>

/* Bytes per box16() output. */
#define DIAG_BOX 16U

/* Decimation limits of the CIC: R^3 must keep the 32-bit reciprocal of diag_cic_inv() in range. */
#define DIAG_CIC_R_MIN 8U
#define DIAG_CIC_R_MAX 255U

/*
 * Sum of the signed nibbles of 16 bytes (4 words): the low nibbles into *sum_q, the high ones into
 * *sum_i.
 * Flipping the top bit of each nibble turns the signed value v into v + 8 (0 to 15); four words add
 * up to at most 60 per byte lane, and the four lanes of the multiply by 0x01010101 to at most 240.
 */
static inline void diag_box16(const uint32_t *words, int32_t *sum_i, int32_t *sum_q)
{
	const uint32_t nibble_mask = 0x0f0f0f0fU, sign_flip_mask = 0x88888888U;
	uint32_t word0 = words[0] ^ sign_flip_mask, word1 = words[1] ^ sign_flip_mask;
	uint32_t word2 = words[2] ^ sign_flip_mask, word3 = words[3] ^ sign_flip_mask;
	uint32_t low_sum = (word0 & nibble_mask) + (word1 & nibble_mask) +
			   (word2 & nibble_mask) + (word3 & nibble_mask);
	uint32_t high_sum = ((word0 >> 4) & nibble_mask) + ((word1 >> 4) & nibble_mask) +
			    ((word2 >> 4) & nibble_mask) + ((word3 >> 4) & nibble_mask);

	*sum_q = (int32_t)((low_sum * 0x01010101U) >> 24) - 128;
	*sum_i = (int32_t)((high_sum * 0x01010101U) >> 24) - 128;
}

struct diag_cic {
	/* Integrators, running at the input rate and wrapping at 32 bits on purpose. */
	uint32_t i1, i2, i3, q1, q2, q3;
	/* Comb delays, running at the output rate. */
	uint32_t di1, di2, di3, dq1, dq2, dq3;
	uint32_t r, phase;
	/* Outputs still to drop while the filter fills. */
	uint32_t settle;
};

static inline void diag_cic_init(struct diag_cic *cic, uint32_t decim)
{
	*cic = (struct diag_cic){.r = decim, .phase = 0, .settle = 3};
}

/*
 * Feed @p nbytes (a multiple of DIAG_BOX, 4-byte aligned) of the ring. Appends the CIC outputs as
 * interleaved I, Q to @p out (unscaled: the sum through the three boxcars, see diag_norm()) and
 * returns their number of pairs. The first three outputs after diag_cic_init() are dropped.
 *
 * The state lives in locals for the call: out is int32_t and the state uint32_t, which may alias,
 * so through *cic every store to out reloaded it. The boxes up to the next output go in a loop of
 * their own, without the phase's test.
 */
static inline size_t diag_cic_run(struct diag_cic *cic, const uint32_t *words, size_t nbytes,
				  int32_t *out)
{
	size_t pairs_written = 0;
	uint32_t integ_i1 = cic->i1, integ_i2 = cic->i2, integ_i3 = cic->i3;
	uint32_t integ_q1 = cic->q1, integ_q2 = cic->q2, integ_q3 = cic->q3;
	uint32_t di1 = cic->di1, di2 = cic->di2, di3 = cic->di3, dq1 = cic->dq1, dq2 = cic->dq2,
		 dq3 = cic->dq3;
	const uint32_t decim = cic->r;
	uint32_t phase = cic->phase, settle = cic->settle;
	const uint32_t *word_ptr = words;
	size_t boxes = nbytes / DIAG_BOX;

	while (boxes > 0U) {
		const uint32_t boxes_to_run = (uint32_t)(boxes < decim - phase ? boxes : decim - phase);

		for (uint32_t j = 0; j < boxes_to_run; j++, word_ptr += 4) {
			int32_t sum_i, sum_q;

			diag_box16(word_ptr, &sum_i, &sum_q);
			integ_i1 += (uint32_t)sum_i;
			integ_i2 += integ_i1;
			integ_i3 += integ_i2;
			integ_q1 += (uint32_t)sum_q;
			integ_q2 += integ_q1;
			integ_q3 += integ_q2;
		}
		boxes -= boxes_to_run;
		phase += boxes_to_run;
		if (phase == decim) {
			/* Three combs, x minus its previous value, three times. */
			const uint32_t comb1_i = integ_i3 - di1, comb1_q = integ_q3 - dq1;
			const uint32_t comb2_i = comb1_i - di2, comb2_q = comb1_q - dq2;

			phase = 0;
			di1 = integ_i3;
			dq1 = integ_q3;
			di2 = comb1_i;
			dq2 = comb1_q;
			if (settle != 0U) {
				settle--;
			} else {
				out[2U * pairs_written] = (int32_t)(comb2_i - di3);
				out[2U * pairs_written + 1U] = (int32_t)(comb2_q - dq3);
				pairs_written++;
			}
			di3 = comb2_i;
			dq3 = comb2_q;
		}
	}
	*cic = (struct diag_cic){.i1 = integ_i1, .i2 = integ_i2, .i3 = integ_i3,
			       .q1 = integ_q1, .q2 = integ_q2, .q3 = integ_q3,
			       .di1 = di1, .di2 = di2, .di3 = di3, .dq1 = dq1, .dq2 = dq2,
			       .dq3 = dq3, .r = decim, .phase = phase, .settle = settle};
	return pairs_written;
}

/* Reciprocal for diag_norm(): 2^(32 + lsb) / R^3, rounded. Compute once per stream. */
static inline uint32_t diag_cic_inv(uint32_t decim, unsigned int lsb)
{
	uint64_t decim_cubed = (uint64_t)decim * decim * decim;

	return (uint32_t)(((1ULL << (32U + lsb)) + decim_cubed / 2U) / decim_cubed);
}

/* One CIC output scaled to raw 10-bit counts times 16: acc * 2^lsb / R^3. */
static inline int32_t diag_norm(int32_t acc, uint32_t inv)
{
	return (int32_t)(((int64_t)acc * (int64_t)inv) >> 32);
}

#endif /* ESP_SDR_DIAG_DSP_H_ */
