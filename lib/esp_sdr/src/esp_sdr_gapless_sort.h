/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The gapless receiver's width sorting (esp_sdr_gapless_cfg.wide), its arithmetic alone: a
 * chunk of raw dump words judged by its correlations SORT_LAG_A, _B and _C samples apart,
 * summed every SORT_STRIDE samples, against its power above the noise. A flat band 17 MHz wide
 * gives 0.17, 0.19 and 0.06 at 80 MS/s, a 2 MHz one 0.98, 0.96 and 0.90; two equal narrow
 * tones keep at least one of the three above 0.5 whatever their spacing. Plain C, no Zephyr:
 * tests/unit/gapless_sort runs it on native_sim.
 */

#ifndef ESP_SDR_GAPLESS_SORT_H_
#define ESP_SDR_GAPLESS_SORT_H_

#include <stdbool.h>
#include <stdint.h>

#ifndef ESP_SDR_SORT_INLINE
#ifdef ALWAYS_INLINE
/* A Zephyr build: whatever the toolchain makes of it (nothing in a coverage build). */
#define ESP_SDR_SORT_INLINE static ALWAYS_INLINE
#else
/* The unit test builds this header with the host compiler alone. */
#define ESP_SDR_SORT_INLINE static inline __attribute__((always_inline))
#endif
#endif

/* Samples a chunk holds (a window), points one apart, the lags. */
#define SORT_CHUNK  800U
#define SORT_STRIDE 16U
#define SORT_LAG_A  4U
#define SORT_LAG_B  6U
#define SORT_LAG_C  10U
/* A chunk is wide when all three correlations stay below half of its power (sort_decide()). */

/* The sums over a chunk's points; zeroed to start one. */
struct sort_acc {
	uint32_t points;
	/* The points' own sums: what DC the receiver's estimate left is taken out with them. */
	int32_t si, sq;
	int32_t r0;
	int32_t r1i, r1q, rai, raq, rbi, rbq, rci, rcq;
};

/* I and Q of a dump word: two 10-bit two's complement fields, I in bits 19:10, Q in 9:0. */
ESP_SDR_SORT_INLINE int32_t sort_raw_i(uint32_t word)
{
	return (int32_t)(word << 12) >> 22;
}

ESP_SDR_SORT_INLINE int32_t sort_raw_q(uint32_t word)
{
	return (int32_t)(word << 22) >> 22;
}

/*
 * The points of @p words (a chunk's words) from sample @p pos on, every SORT_STRIDE up to
 * @p end_pos, at most @p max_points of them, less DC @p dc_i, @p dc_q (raw units): a point needs
 * SORT_LAG_C samples before it, so a chunk starts at pos = SORT_LAG_C.
 * Returns the position after the last point.
 */
ESP_SDR_SORT_INLINE uint32_t sort_points(struct sort_acc *acc, const uint32_t *words, uint32_t pos,
					 uint32_t end_pos, uint32_t max_points, int32_t dc_i, int32_t dc_q)
{
	int32_t sum_i = acc->si, sum_q = acc->sq;
	int32_t power_sum = acc->r0, r1i = acc->r1i, r1q = acc->r1q, rai = acc->rai, raq = acc->raq;
	int32_t rbi = acc->rbi, rbq = acc->rbq, rci = acc->rci, rcq = acc->rcq;
	uint32_t k = 0;

	for (; k < max_points && pos < end_pos; k++, pos += SORT_STRIDE) {
		uint32_t word_0 = words[pos], word_1 = words[pos - 1U], word_a = words[pos - SORT_LAG_A];
		uint32_t word_b = words[pos - SORT_LAG_B], word_c = words[pos - SORT_LAG_C];
		int32_t cur_i = sort_raw_i(word_0) - dc_i, cur_q = sort_raw_q(word_0) - dc_q;
		int32_t lag1_i = sort_raw_i(word_1) - dc_i, lag1_q = sort_raw_q(word_1) - dc_q;
		int32_t laga_i = sort_raw_i(word_a) - dc_i, laga_q = sort_raw_q(word_a) - dc_q;
		int32_t lagb_i = sort_raw_i(word_b) - dc_i, lagb_q = sort_raw_q(word_b) - dc_q;
		int32_t lagc_i = sort_raw_i(word_c) - dc_i, lagc_q = sort_raw_q(word_c) - dc_q;

		/* cur conj(lag): (cur_i lag_i + cur_q lag_q) + j (cur_q lag_i - cur_i lag_q). */
		sum_i += cur_i;
		sum_q += cur_q;
		power_sum += cur_i * cur_i + cur_q * cur_q;
		r1i += cur_i * lag1_i + cur_q * lag1_q;
		r1q += cur_q * lag1_i - cur_i * lag1_q;
		rai += cur_i * laga_i + cur_q * laga_q;
		raq += cur_q * laga_i - cur_i * laga_q;
		rbi += cur_i * lagb_i + cur_q * lagb_q;
		rbq += cur_q * lagb_i - cur_i * lagb_q;
		rci += cur_i * lagc_i + cur_q * lagc_q;
		rcq += cur_q * lagc_i - cur_i * lagc_q;
	}
	acc->points += k;
	acc->si = sum_i;
	acc->sq = sum_q;
	acc->r0 = power_sum;
	acc->r1i = r1i;
	acc->r1q = r1q;
	acc->rai = rai;
	acc->raq = raq;
	acc->rbi = rbi;
	acc->rbq = rbq;
	acc->rci = rci;
	acc->rcq = rcq;
	return pos;
}

/*
 * At most 64 points a chunk: the sums of squares stay below 2^25 and the squared sums of the
 * samples below 2^30, so the verdict needs no 64-bit arithmetic (on the C6 that is libgcc's,
 * out of flash, too slow for the run).
 */
_Static_assert(SORT_CHUNK / SORT_STRIDE <= 64U, "the sums fit 32 bits");

/* |re + j im| within 7 %: the larger component plus 3/8 of the smaller. */
ESP_SDR_SORT_INLINE uint32_t sort_mag(int32_t re_part, int32_t im_part)
{
	uint32_t abs_re = re_part < 0 ? -(uint32_t)re_part : (uint32_t)re_part;
	uint32_t abs_im = im_part < 0 ? -(uint32_t)im_part : (uint32_t)im_part;
	uint32_t larger = abs_re > abs_im ? abs_re : abs_im, smaller = abs_re > abs_im ? abs_im : abs_re;

	return larger + (smaller >> 2) + (smaller >> 3);
}

/* @p mag over @p sig (> 0), 255 for 1 and above; 32-bit arithmetic. */
ESP_SDR_SORT_INLINE uint8_t sort_rho(uint32_t mag, uint32_t sig)
{
	if (mag >= sig) {
		return 255U;
	}
	while (sig >= (1U << 23)) {
		sig >>= 1;
		mag >>= 1;
	}
	return (uint8_t)(mag * 255U / sig);
}

/* @p value scaled by 127 over @p max_abs (|value| <= max_abs, > 0), in 32 bits. */
ESP_SDR_SORT_INLINE int8_t sort_unit(int32_t value, uint32_t max_abs)
{
	uint32_t abs_v = value < 0 ? -(uint32_t)value : (uint32_t)value;

	while (max_abs >= (1U << 24)) {
		max_abs >>= 1;
		abs_v >>= 1;
	}
	abs_v = abs_v * 127U / max_abs;
	return (int8_t)(value < 0 ? -(int32_t)abs_v : (int32_t)abs_v);
}

/* What sort_decide() found, besides the verdict. */
struct sort_result {
	/* Power per sample (raw units squared, the noise in it) of the points. */
	uint32_t power;
	/* The correlation one apart, the larger component +-127; the three rhos (255 for 1). */
	int8_t r1_i, r1_q;
	uint8_t rho[3];
	/* The chunk's power passed @p thr. */
	bool loud;
};

/*
 * The verdict on a chunk's sums: wide when its power per sample passes @p thr (the keep
 * threshold; else the chunk is no evidence and gets @p inherit) and all three correlations
 * stay below half its power above @p noise (per sample).
 */
ESP_SDR_SORT_INLINE bool sort_decide(const struct sort_acc *acc, uint32_t noise, uint32_t thr,
				     bool inherit, struct sort_result *res)
{
	uint32_t points_n = acc->points, dc_power = 0U, m1i, m1q, max_comp, mag_a, mag_b, mag_c;
	int32_t sig;

	/*
	 * A DC m in every sample adds P |m|^2 to the power and to each correlation's real part
	 * (P points): taken out with the points' own mean.
	 */
	if (points_n != 0U) {
		uint32_t abs_sum_i = acc->si < 0 ? -(uint32_t)acc->si : (uint32_t)acc->si;
		uint32_t abs_sum_q = acc->sq < 0 ? -(uint32_t)acc->sq : (uint32_t)acc->sq;

		dc_power = (abs_sum_i * abs_sum_i + abs_sum_q * abs_sum_q) / points_n;
	}
	res->power = points_n != 0U && (uint32_t)acc->r0 > dc_power
			     ? ((uint32_t)acc->r0 - dc_power) / points_n
			     : 0U;
	res->loud = points_n != 0U && res->power > thr;
	m1i = acc->r1i < 0 ? -(uint32_t)acc->r1i : (uint32_t)acc->r1i;
	m1q = acc->r1q < 0 ? -(uint32_t)acc->r1q : (uint32_t)acc->r1q;
	max_comp = m1i > m1q ? m1i : m1q;
	res->r1_i = max_comp != 0U ? sort_unit(acc->r1i, max_comp) : 0;
	res->r1_q = max_comp != 0U ? sort_unit(acc->r1q, max_comp) : 0;
	/* noise * points_n: the baseline stays below 2^19 a sample (full scale), points_n below 64. */
	sig = acc->r0 - (int32_t)dc_power -
	      (int32_t)((noise < (1U << 19) ? noise : (1U << 19)) * points_n);
	if (!res->loud || sig <= 0) {
		res->rho[0] = res->rho[1] = res->rho[2] = 255U;
		return res->loud ? false : inherit;
	}
	mag_a = sort_mag(acc->rai - (int32_t)dc_power, acc->raq);
	mag_b = sort_mag(acc->rbi - (int32_t)dc_power, acc->rbq);
	mag_c = sort_mag(acc->rci - (int32_t)dc_power, acc->rcq);
	res->rho[0] = sort_rho(mag_a, (uint32_t)sig);
	res->rho[1] = sort_rho(mag_b, (uint32_t)sig);
	res->rho[2] = sort_rho(mag_c, (uint32_t)sig);
	/* Below half of the power above the noise, all three. */
	return 2U * mag_a < (uint32_t)sig && 2U * mag_b < (uint32_t)sig && 2U * mag_c < (uint32_t)sig;
}

#endif /* ESP_SDR_GAPLESS_SORT_H_ */
