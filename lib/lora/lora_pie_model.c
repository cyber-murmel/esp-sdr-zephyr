/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The vector kernels of lora_pie.S in C, bit for bit: the same products, the same shifts, the same
 * saturation, in the same order. The host build (LORA_PHY_PIE_HOST) runs these in their place, so
 * that the unit tests exercise the arithmetic of the S3; `slora pietest` runs both on the board
 * and requires the same result. Change a kernel and its model together.
 */

#include "lora_dsp.h"

#if defined(LORA_PHY_PIE_KERN)

static inline int32_t s16(int64_t value)
{
	return value > 32767 ? 32767 : (value < -32768 ? -32768 : (int32_t)value);
}

/* ee.vmul.s16 with SAR = sh: the product shifted down (floor), kept in 16 bits. */
static inline int32_t vmul(int32_t lhs, int32_t rhs, unsigned sh)
{
	return (int16_t)((lhs * rhs) >> sh);
}

/* sat16((acc + 16384) >> 15): the kernels take the sum of the products as ACCX, shift it by 14,
 * add 1 and shift by 1, which is the rounding to nearest, half up. */
static inline int32_t round15(int64_t acc)
{
	return s16(((acc >> 14) + 1) >> 1);
}

void lora_pie_rs_model(const int16_t *in_i, const int16_t *in_q, const int16_t *taps, uint32_t nvec,
		       int16_t *out_i, int16_t *out_q)
{
	int64_t acc_i = 0, acc_q = 0;

	for (uint32_t tap_index = 0; tap_index < 8U * nvec; tap_index++) {
		acc_i += (int32_t)in_i[tap_index] * taps[tap_index];
		acc_q += (int32_t)in_q[tap_index] * taps[tap_index];
	}
	*out_i = (int16_t)s16(acc_i >> 15);
	*out_q = (int16_t)s16(acc_q >> 15);
}

void lora_pie_rs_g_model(struct lora_pie_rsg *job)
{
	/* the kernel works on pos + 2^14: the tap phase (rounded to 1/128) is then bits 15 to 21 */
	uint32_t done_count = 0, pos = job->pos + 0x4000U;

	while (done_count < job->nmax && (int32_t)(pos - job->pmax) <= 0) {
		const uint32_t phase_index = (pos >> 15) & 0x7FU; /* 0..127 */
		const uint32_t ring_index = (pos >> 22) & (LORA_HBUF - 1U);

		lora_pie_rs_model(job->hbi + ring_index, job->hbq + ring_index, job->taps + (size_t)phase_index * 8U * job->nvec,
				  job->nvec, &job->oi[done_count], &job->oq[done_count]);
		pos += job->step;
		done_count++;
	}
	job->pos = pos - 0x4000U;
	job->n = done_count;
}

void lora_pie_wdot_model(const int16_t *in_i, const int16_t *in_q, const int16_t *row, uint32_t count,
			 int16_t *out_i, int16_t *out_q)
{
	for (uint32_t k = 0; k < count; k++) {
		int64_t acc_i = 0, acc_q = 0;

		for (uint32_t i = 0; i < 9U; i++) {
			acc_i += (int32_t)in_i[k + i] * row[8U + i];
			acc_q += (int32_t)in_q[k + i] * row[8U + i];
		}
		out_i[k] = (int16_t)round15(acc_i);
		out_q[k] = (int16_t)round15(acc_q);
	}
}

void lora_pie_dechirp_model(const int16_t *in_i, const int16_t *in_q, const int16_t *cos_tab,
			    const int16_t *sin_tab, int16_t *out, uint32_t n_up)
{
	const uint32_t chip_count = n_up & 0x7FFFFFFFU;
	const bool upchirp = (n_up >> 31) != 0U;

	for (uint32_t k = 0; k < chip_count; k++) {
		const int32_t prod_ic = vmul(in_i[k], cos_tab[k], 15), prod_qs = vmul(in_q[k], sin_tab[k], 15),
			      prod_qc = vmul(in_q[k], cos_tab[k], 15), prod_is = vmul(in_i[k], sin_tab[k], 15);

		if (upchirp) {
			out[2U * k] = (int16_t)s16(prod_ic + prod_qs);
			out[2U * k + 1U] = (int16_t)s16(prod_qc - prod_is);
		} else {
			out[2U * k] = (int16_t)s16(prod_ic - prod_qs);
			out[2U * k + 1U] = (int16_t)s16(prod_is + prod_qc);
		}
	}
}

/* The kernel's products are those of lora_pie_dechirp: only the loads differ. */
void lora_pie_dechirp_u_model(const int16_t *in_i, const int16_t *in_q, const int16_t *cos_tab,
			      const int16_t *sin_tab, int16_t *out, uint32_t n_up)
{
	lora_pie_dechirp_model(in_i, in_q, cos_tab, sin_tab, out, n_up);
}

void lora_pie_fe_model(const struct lora_pie_fe_job *job)
{
	const int16_t *consts = job->consts;
	uint32_t phase = job->ph;

	for (uint32_t block = 0; block < job->blocks; block++) {
		int32_t cos_val = 0, sin_val = 0;

		if ((job->flags & 2U) != 0U) {
			const uint32_t i = ((phase + (1U << 21)) >> 22) & (LORA_COS_N - 1U);

			cos_val = job->cos_tab[i];
			sin_val = job->cos_tab[(i - 256U) & (LORA_COS_N - 1U)];
		}
		for (uint32_t k = 0; k < 8U; k++) {
			int32_t i = job->iq[2U * (8U * block + k)], q = job->iq[2U * (8U * block + k) + 1U];

			i = s16(i - consts[16U + k]);
			q = s16(q - consts[24U + k]);
			i = i > consts[k] ? consts[k] : (i < consts[8U + k] ? consts[8U + k] : i);
			q = q > consts[k] ? consts[k] : (q < consts[8U + k] ? consts[8U + k] : q);
			i = s16(vmul(i, consts[32U + k], 8));
			q = s16(vmul(q, consts[32U + k], 8));
			if ((job->flags & 2U) != 0U) {
				const int32_t cos8 = consts[40U + k], sin8 = consts[48U + k];
				const int32_t rot_re = s16(vmul(i, cos8, 15) + vmul(q, sin8, 15));
				const int32_t rot_im = s16(vmul(q, cos8, 15) - vmul(i, sin8, 15));

				i = s16(vmul(rot_re, cos_val, 15) + vmul(rot_im, sin_val, 15));
				q = s16(vmul(rot_im, cos_val, 15) - vmul(rot_re, sin_val, 15));
			}
			if ((job->flags & 1U) != 0U) {
				q = s16(-q);
			}
			job->hbi[8U * block + k] = job->hbi[8U * block + k + job->mirror] = (int16_t)i;
			job->hbq[8U * block + k] = job->hbq[8U * block + k + job->mirror] = (int16_t)q;
		}
		if ((job->flags & 2U) != 0U) {
			phase += job->ph_step;
		}
	}
}

/* Step 1 splits the blocks (lora_pie_hb's e and o may be the arrays ein and oin: all of it first), step 2 is
 * lora_hb_one on each output. */
void lora_pie_hb_model(const struct lora_pie_hb_job *job)
{
	for (uint32_t block = 0; block < job->nb; block++) {
		for (uint32_t i = 0; i < 4U; i++) {
			job->e[8U * block + 2U * i] = job->x[16U * block + 4U * i];
			job->e[8U * block + 2U * i + 1U] = job->x[16U * block + 4U * i + 1U];
			job->o[8U * block + 2U * i] = job->x[16U * block + 4U * i + 2U];
			job->o[8U * block + 2U * i + 1U] = job->x[16U * block + 4U * i + 3U];
		}
	}
	for (uint32_t j = 0; j < 4U * job->ng; j++) {
		lora_hb_one(job->ein + 2U * j, job->oin + 2U * j, job->taps, job->out + 2U * j);
	}
}

void lora_pie_cp_model(const int16_t *src_i, const int16_t *src_q, int16_t *dst_i, int16_t *dst_q, uint32_t block_count)
{
	for (uint32_t k = 0; k < 8U * block_count; k++) {
		dst_i[k] = dst_i[k + LORA_HBUF] = src_i[k];
		dst_q[k] = dst_q[k + LORA_HBUF] = src_q[k];
	}
}

uint64_t lora_pie_pkscan_model(const int16_t *spectrum, uint32_t bin_count)
{
	uint32_t best_power = 0, best_index = 0;

	for (uint32_t j = 0; j < bin_count; j++) {
		const int32_t part_re = spectrum[2U * j], part_im = spectrum[2U * j + 1U];
		uint32_t power = (uint32_t)(part_re * part_re) + (uint32_t)(part_im * part_im);

		power = power > 0x7FFFFFFFU ? 0x7FFFFFFFU : power;
		if ((int32_t)(best_power - power) < 0) {
			best_power = power;
			best_index = j;
		}
	}
	return (uint64_t)best_power | ((uint64_t)best_index << 32);
}

/* The vector kernel returns the scalar scan's result by construction (the coarse pass only skips groups that
 * cannot hold the maximum): its model is the scan. */
uint64_t lora_pie_pkscanv_model(const int16_t *spectrum, uint32_t bin_count, uint32_t sum)
{
	(void)sum;
	return lora_pie_pkscan_model(spectrum, bin_count);
}

/* The coarse power of a bin: two floored squares >> s, added with saturation; the first strongest wins. */
uint32_t lora_pie_pkidx_model(const int16_t *spectrum, uint32_t bin_count, uint32_t sum)
{
	const int bits = 32 - __builtin_clz(sum);
	const unsigned sh = bits > 15 ? (unsigned)(bits - 15) : 0U;
	int32_t best = 0;
	uint32_t idx = 0;

	for (uint32_t k = 0; k < bin_count; k++) {
		const int32_t power = s16((int32_t)vmul(spectrum[2U * k], spectrum[2U * k], sh) + (int32_t)vmul(spectrum[2U * k + 1U], spectrum[2U * k + 1U], sh));

		if (power > best) {
			best = power;
			idx = k;
		}
	}
	return idx;
}

uint32_t lora_pie_powsum_model(const int16_t *spectrum, uint32_t bin_count)
{
	uint64_t power_sum = 0;

	for (uint32_t k = 0; k < 2U * bin_count; k++) {
		power_sum += (uint64_t)((int32_t)spectrum[k] * spectrum[k]);
	}
	return power_sum > 0x7FFFFFFFULL ? 0x7FFFFFFFU : (uint32_t)power_sum;
}

#endif /* LORA_PHY_PIE_KERN */
