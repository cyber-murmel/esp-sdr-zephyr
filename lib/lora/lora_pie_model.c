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

static inline int32_t s16(int64_t v)
{
	return v > 32767 ? 32767 : (v < -32768 ? -32768 : (int32_t)v);
}

/* ee.vmul.s16 with SAR = sh: the product shifted down (floor), kept in 16 bits. */
static inline int32_t vmul(int32_t a, int32_t b, unsigned sh)
{
	return (int16_t)((a * b) >> sh);
}

/* sat16((acc + 16384) >> 15): the kernels take the sum of the products as ACCX, shift it by 14,
 * add 1 and shift by 1, which is the rounding to nearest, half up. */
static inline int32_t round15(int64_t acc)
{
	return s16(((acc >> 14) + 1) >> 1);
}

void lora_pie_rs_model(const int16_t *xi, const int16_t *xq, const int16_t *h, uint32_t nvec,
		       int16_t *oi, int16_t *oq)
{
	int64_t ar = 0, aq = 0;

	for (uint32_t n = 0; n < 8U * nvec; n++) {
		ar += (int32_t)xi[n] * h[n];
		aq += (int32_t)xq[n] * h[n];
	}
	*oi = (int16_t)s16(ar >> 15);
	*oq = (int16_t)s16(aq >> 15);
}

void lora_pie_rs_g_model(struct lora_pie_rsg *job)
{
	/* the kernel works on pos + 2^14: the tap phase (rounded to 1/128) is then bits 15 to 21 */
	uint32_t n = 0, pos = job->pos + 0x4000U;

	while (n < job->nmax && (int32_t)(pos - job->pmax) <= 0) {
		const uint32_t fi = (pos >> 15) & 0x7FU; /* 0..127 */
		const uint32_t ix = (pos >> 22) & (LORA_HBUF - 1U);

		lora_pie_rs_model(job->hbi + ix, job->hbq + ix, job->taps + (size_t)fi * 8U * job->nvec,
				  job->nvec, &job->oi[n], &job->oq[n]);
		pos += job->step;
		n++;
	}
	job->pos = pos - 0x4000U;
	job->n = n;
}

void lora_pie_wdot_model(const int16_t *xi, const int16_t *xq, const int16_t *row, uint32_t n,
			 int16_t *zi, int16_t *zq)
{
	for (uint32_t k = 0; k < n; k++) {
		int64_t ar = 0, aq = 0;

		for (uint32_t i = 0; i < 9U; i++) {
			ar += (int32_t)xi[k + i] * row[8U + i];
			aq += (int32_t)xq[k + i] * row[8U + i];
		}
		zi[k] = (int16_t)round15(ar);
		zq[k] = (int16_t)round15(aq);
	}
}

void lora_pie_dechirp_model(const int16_t *zi, const int16_t *zq, const int16_t *cc,
			    const int16_t *cs, int16_t *out, uint32_t n_up)
{
	const uint32_t n = n_up & 0x7FFFFFFFU;
	const bool up = (n_up >> 31) != 0U;

	for (uint32_t k = 0; k < n; k++) {
		const int32_t a = vmul(zi[k], cc[k], 15), b = vmul(zq[k], cs[k], 15),
			      c = vmul(zq[k], cc[k], 15), d = vmul(zi[k], cs[k], 15);

		if (up) {
			out[2U * k] = (int16_t)s16(a + b);
			out[2U * k + 1U] = (int16_t)s16(c - d);
		} else {
			out[2U * k] = (int16_t)s16(a - b);
			out[2U * k + 1U] = (int16_t)s16(d + c);
		}
	}
}

/* The kernel's products are those of lora_pie_dechirp: only the loads differ. */
void lora_pie_dechirp_u_model(const int16_t *xi, const int16_t *xq, const int16_t *cc,
			      const int16_t *cs, int16_t *out, uint32_t n_up)
{
	lora_pie_dechirp_model(xi, xq, cc, cs, out, n_up);
}

void lora_pie_fe_model(const struct lora_pie_fe_job *job)
{
	const int16_t *kc = job->consts;
	uint32_t ph = job->ph;

	for (uint32_t b = 0; b < job->blocks; b++) {
		int32_t bc = 0, bs = 0;

		if ((job->flags & 2U) != 0U) {
			const uint32_t i = ((ph + (1U << 21)) >> 22) & (LORA_COS_N - 1U);

			bc = job->cos_tab[i];
			bs = job->cos_tab[(i - 256U) & (LORA_COS_N - 1U)];
		}
		for (uint32_t k = 0; k < 8U; k++) {
			int32_t i = job->iq[2U * (8U * b + k)], q = job->iq[2U * (8U * b + k) + 1U];

			i = s16(i - kc[16U + k]);
			q = s16(q - kc[24U + k]);
			i = i > kc[k] ? kc[k] : (i < kc[8U + k] ? kc[8U + k] : i);
			q = q > kc[k] ? kc[k] : (q < kc[8U + k] ? kc[8U + k] : q);
			i = s16(vmul(i, kc[32U + k], 8));
			q = s16(vmul(q, kc[32U + k], 8));
			if ((job->flags & 2U) != 0U) {
				const int32_t c8 = kc[40U + k], s8 = kc[48U + k];
				const int32_t yr = s16(vmul(i, c8, 15) + vmul(q, s8, 15));
				const int32_t yi = s16(vmul(q, c8, 15) - vmul(i, s8, 15));

				i = s16(vmul(yr, bc, 15) + vmul(yi, bs, 15));
				q = s16(vmul(yi, bc, 15) - vmul(yr, bs, 15));
			}
			if ((job->flags & 1U) != 0U) {
				q = s16(-q);
			}
			job->hbi[8U * b + k] = job->hbi[8U * b + k + job->mirror] = (int16_t)i;
			job->hbq[8U * b + k] = job->hbq[8U * b + k + job->mirror] = (int16_t)q;
		}
		if ((job->flags & 2U) != 0U) {
			ph += job->ph_step;
		}
	}
}

/* Step 1 splits the blocks (lora_pie_hb's e and o may be the arrays ein and oin: all of it first), step 2 is
 * lora_hb_one on each output. */
void lora_pie_hb_model(const struct lora_pie_hb_job *job)
{
	for (uint32_t b = 0; b < job->nb; b++) {
		for (uint32_t i = 0; i < 4U; i++) {
			job->e[8U * b + 2U * i] = job->x[16U * b + 4U * i];
			job->e[8U * b + 2U * i + 1U] = job->x[16U * b + 4U * i + 1U];
			job->o[8U * b + 2U * i] = job->x[16U * b + 4U * i + 2U];
			job->o[8U * b + 2U * i + 1U] = job->x[16U * b + 4U * i + 3U];
		}
	}
	for (uint32_t j = 0; j < 4U * job->ng; j++) {
		lora_hb_one(job->ein + 2U * j, job->oin + 2U * j, job->taps, job->out + 2U * j);
	}
}

void lora_pie_cp_model(const int16_t *si, const int16_t *sq, int16_t *di, int16_t *dq, uint32_t n)
{
	for (uint32_t k = 0; k < 8U * n; k++) {
		di[k] = di[k + LORA_HBUF] = si[k];
		dq[k] = dq[k + LORA_HBUF] = sq[k];
	}
}

uint64_t lora_pie_pkscan_model(const int16_t *x, uint32_t n)
{
	uint32_t bp = 0, bj = 0;

	for (uint32_t j = 0; j < n; j++) {
		const int32_t a = x[2U * j], b = x[2U * j + 1U];
		uint32_t p = (uint32_t)(a * a) + (uint32_t)(b * b);

		p = p > 0x7FFFFFFFU ? 0x7FFFFFFFU : p;
		if ((int32_t)(bp - p) < 0) {
			bp = p;
			bj = j;
		}
	}
	return (uint64_t)bp | ((uint64_t)bj << 32);
}

/* The vector kernel returns the scalar scan's result by construction (the coarse pass only skips groups that
 * cannot hold the maximum): its model is the scan. */
uint64_t lora_pie_pkscanv_model(const int16_t *x, uint32_t n, uint32_t sum)
{
	(void)sum;
	return lora_pie_pkscan_model(x, n);
}

/* The coarse power of a bin: two floored squares >> s, added with saturation; the first strongest wins. */
uint32_t lora_pie_pkidx_model(const int16_t *x, uint32_t n, uint32_t sum)
{
	const int bits = 32 - __builtin_clz(sum);
	const unsigned sh = bits > 15 ? (unsigned)(bits - 15) : 0U;
	int32_t best = 0;
	uint32_t idx = 0;

	for (uint32_t k = 0; k < n; k++) {
		const int32_t p = s16((int32_t)vmul(x[2U * k], x[2U * k], sh) + (int32_t)vmul(x[2U * k + 1U], x[2U * k + 1U], sh));

		if (p > best) {
			best = p;
			idx = k;
		}
	}
	return idx;
}

uint32_t lora_pie_powsum_model(const int16_t *x, uint32_t n)
{
	uint64_t s = 0;

	for (uint32_t k = 0; k < 2U * n; k++) {
		s += (uint64_t)((int32_t)x[k] * x[k]);
	}
	return s > 0x7FFFFFFFULL ? 0x7FFFFFFFU : (uint32_t)s;
}

#endif /* LORA_PHY_PIE_KERN */
