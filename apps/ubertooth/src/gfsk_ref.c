/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The reference demodulator: gfsk_demod.c as of commit 0918f8f and the changes to the algorithm
 * since (gfsk_ref.h).
 *
 * Indexes are sample numbers of the 4 MS/s stream (wrapping at 2^32). The full path works in
 * groups of 4 samples starting at a multiple of 4 (one symbol period): the sample loop (hot())
 * does the FIR, the discriminator and its running sum into a ring, and the power of each group;
 * run_groups() then does the per group logic (detector, burst edge, the decision cursor).
 */

#include <string.h>

#include <esp_sdr/esp_sdr_place.h>

#include "gfsk_ref.h"

#ifdef GFSK_REF_TUNABLE
#define TUNE(f, def) (gfsk_ref_tune.f)
unsigned long gfsk_ref_acquisitions; /* for tools/gfsk_sim.c */
#define COUNT_ACQ() (gfsk_ref_acquisitions++)
struct gfsk_ref_tune gfsk_ref_tune = {
	.disc = 2, .win = 2, .dd_k = 5, .nseed = 4, .seed_skip = 9, .el_period = 32,
	.el_shift = 2, .el_stride = 1, .sq_shift = 2, .toff = 3, .floor_up = 12, .restep = 1,
};
#else
#define TUNE(f, def) (def)
#define COUNT_ACQ()
#endif

#define DISC      TUNE(disc, 2)
#define WIN       TUNE(win, 2)
#define DD_K      TUNE(dd_k, 5)
#define NSEED     TUNE(nseed, 4)
#define SEED_SKIP TUNE(seed_skip, 9)
#define EL_PERIOD TUNE(el_period, 32)
#define EL_SHIFT  TUNE(el_shift, 2)
#define EL_STRIDE TUNE(el_stride, 1)
#define SQ_SHIFT  TUNE(sq_shift, 2)
#define TOFF      TUNE(toff, 3)
#define FLOOR_UP  TUNE(floor_up, 12)
#define RESTEP    TUNE(restep, 1)

#define PROF_T(v)
#define PROF_ADD(field, t0)

#define RM (GFSK_REF_RING - 1U)
#define PM (GFSK_REF_PRING - 1U)

/* Groups without signal before a rise counts as a new burst (two groups up confirm it). */
#define IDLE_RESET 8U
/* The cursor stays this many samples ahead of the burst start estimate. */
#define LEAD_IN 8U
/* Lock threshold over the tracked noise floor: x6, 7.8 dB. */
#define FLOOR_MUL 6U
/* Power compensation for the boxcar's roll-off at the deviation, in pwr counts. */
#define PWR_COMP_BLE 1
#define PWR_COMP_BR  0

_Static_assert((GFSK_REF_RING & (GFSK_REF_RING - 1U)) == 0U &&
		       GFSK_REF_RING >= 4U * (GFSK_REF_LAT_SYMS + GFSK_REF_CHUNK) + 12U,
	       "ring holds the look-ahead and a chunk");
_Static_assert((GFSK_REF_PRING & (GFSK_REF_PRING - 1U)) == 0U &&
		       GFSK_REF_PRING >= GFSK_REF_LAT_SYMS + GFSK_REF_CHUNK + 4U,
	       "power ring holds the look-ahead and a chunk");
_Static_assert(GFSK_REF_HIST >= GFSK_REF_PRE_SAMPLES + 12U, "history covers the replay");
_Static_assert(GFSK_REF_PRE_SAMPLES % 4U == 0U, "the replay is whole groups");

/* log2(1 + (m + 0.5) / 64) * 256 */
static const uint8_t log2_lut[64] = {
	3,   9,   14,  20,  25,  30,  36,  41,  46,  51,  56,  61,  66,  71,  75,  80,
	85,  89,  94,  98,  103, 107, 111, 116, 120, 124, 128, 132, 136, 140, 144, 148,
	152, 155, 159, 163, 167, 170, 174, 178, 181, 185, 188, 192, 195, 198, 202, 205,
	208, 212, 215, 218, 221, 224, 228, 231, 234, 237, 240, 243, 246, 249, 252, 255,
};

/* 10^(r / 20) * 2^15 */
static const uint32_t pow10_lut[20] = {
	32768,  36781,  41285,  46341,  52016,  58386,  65536,  73562,  82570,  92682,
	104032, 116772, 131072, 147123, 165140, 185364, 208064, 233544, 262144, 294245,
};

uint8_t gfsk_ref_pwr_from_s(uint32_t power_sum)
{
	unsigned int leading_zeros;
	uint32_t log2_q8;
	int32_t half_db;

	if (power_sum == 0U) {
		return 0;
	}
	leading_zeros = (unsigned int)__builtin_clz(power_sum);
	/* log2(s) in Q8: the exponent and the six bits after the leading one. */
	log2_q8 = ((31U - leading_zeros) << 8) + log2_lut[((power_sum << leading_zeros) >> 25) & 63U];
	/* 20 log10(s) + 25.4 = 6.0206 log2(s) + 25.4 in half dB steps relative to s = 2^29. */
	half_db = (int32_t)((log2_q8 * 1541U + 1664780U + 32768U) >> 16);
	return (uint8_t)(half_db > 255 ? 255 : half_db);
}

uint32_t gfsk_ref_s_from_pwr(uint8_t pwr)
{
	int32_t rel_half_db = (int32_t)pwr - 200;
	int32_t decades = rel_half_db >= 0 ? rel_half_db / 20 : -((-rel_half_db + 19) / 20);
	uint64_t power_sum = (uint64_t)pow10_lut[rel_half_db - 20 * decades] << 14;

	for (; decades > 0; decades--) {
		power_sum *= 10U;
	}
	for (; decades < 0; decades++) {
		power_sum /= 10U;
	}
	return power_sum > UINT32_MAX ? UINT32_MAX : (uint32_t)power_sum;
}

static inline uint8_t pwr_of(const struct gfsk_ref *demod, uint32_t power_sum)
{
	int half_db = gfsk_ref_pwr_from_s(power_sum) + (demod->mod == GFSK_BLE ? PWR_COMP_BLE : PWR_COMP_BR);

	return (uint8_t)(half_db > 255 ? 255 : half_db);
}

struct emit {
	struct gfsk_sym *out;
	size_t cap, n;
};

static inline void emit_sym(struct emit *emitter, uint32_t time, unsigned int bit, uint8_t pwr)
{
	if (emitter->n < emitter->cap) {
		emitter->out[emitter->n].t = time;
		emitter->out[emitter->n].bit = (uint8_t)bit;
		emitter->out[emitter->n].pwr = pwr;
		emitter->n++;
	}
}

static inline uint32_t align_up4(uint32_t index)
{
	return (index + 3U) & ~3U;
}

/* Smallest index >= x whose low two bits are ph. */
static inline uint32_t align_ph(uint32_t index, unsigned int phase)
{
	return index + ((phase - index) & 3U);
}

/* Sample k of the stream relative to the buffer start; negative k reads the history. */
static inline int32_t xs(const int16_t *hist, const int16_t *buf, int32_t k)
{
	return k >= 0 ? buf[k] : hist[(int32_t)GFSK_REF_HIST + k];
}

static inline uint32_t power_of(int32_t i_value, int32_t q_value)
{
	return (((uint32_t)i_value * (uint32_t)i_value) + ((uint32_t)q_value * (uint32_t)q_value)) >> 1;
}

/* z[k] = x[k] + x[k-1] + x[k-2] + x[k-3] (the channel at DC), straight from the samples. */
static void fir_at(const struct gfsk_ref *demod, const int16_t *i, const int16_t *q, int32_t k,
		   int32_t *i_pos, int32_t *q_pos)
{
	int32_t i_tap0 = xs(demod->hi, i, k), q_tap0 = xs(demod->hq, q, k);
	int32_t i_tap1 = xs(demod->hi, i, k - 1), q_tap1 = xs(demod->hq, q, k - 1);
	int32_t i_tap2 = xs(demod->hi, i, k - 2), q_tap2 = xs(demod->hq, q, k - 2);
	int32_t i_tap3 = xs(demod->hi, i, k - 3), q_tap3 = xs(demod->hq, q, k - 3);

	*i_pos = i_tap0 + i_tap1 + i_tap2 + i_tap3;
	*q_pos = q_tap0 + q_tap1 + q_tap2 + q_tap3;
}

void gfsk_ref_init(struct gfsk_ref *demod, enum gfsk_modulation mod)
{
	memset(demod, 0, sizeof(*demod));
	demod->mod = (uint8_t)mod;
	demod->always = 1;
	demod->hold = 1;
	gfsk_ref_reset(demod);
}

void gfsk_ref_reset(struct gfsk_ref *demod)
{
	/* The configuration sits before n in the struct. */
	size_t keep = offsetof(struct gfsk_ref, n);

	memset((uint8_t *)demod + keep, 0, sizeof(*demod) - keep);
	demod->ph = 3;
	demod->open = demod->always ? 1U : 0U;
	demod->hold_cnt = demod->hold;
	/* The squelch's gate is configuration; without a squelch it follows the floor anyway. */
	demod->s_gate = demod->s_thr >> 1;
}

void gfsk_ref_set_squelch(struct gfsk_ref *demod, uint8_t pwr_threshold, uint16_t hold_syms,
			    bool always_emit)
{
	demod->pwr_thr = pwr_threshold;
	demod->hold = hold_syms < 1U ? 1U : hold_syms;
	demod->always = (always_emit || pwr_threshold == 0U) ? 1U : 0U;
	if (pwr_threshold == 0U) {
		demod->s_thr = demod->s_close = demod->s_gate = 0;
	} else {
		demod->s_thr = gfsk_ref_s_from_pwr(pwr_threshold);
		demod->s_close = demod->s_thr >> 1;
		demod->s_gate = demod->s_thr >> 1;
	}
	if (demod->always && !demod->open) {
		demod->open = 1;
		demod->front_ok = 0;
	}
	demod->hold_cnt = demod->hold;
}

uint8_t gfsk_ref_level(const struct gfsk_ref *demod)
{
	return pwr_of(demod, demod->savg);
}

uint8_t gfsk_ref_noise_floor(const struct gfsk_ref *demod)
{
	return pwr_of(demod, demod->floor);
}

int32_t gfsk_ref_cfo_hz(const struct gfsk_ref *demod)
{
	/* The mean deviation of a modulated carrier is about 0.9 of the peak. */
	int32_t dev_hz = demod->mod == GFSK_BLE ? 225000 : 144000;
	int32_t half = (demod->m0 >> 1) - (demod->m1 >> 1), mid = (demod->m0 >> 1) + (demod->m1 >> 1);

	if (!demod->seeded || half <= 0) {
		return 0;
	}
	return (int32_t)(-((int64_t)dev_hz * mid) / half);
}

uint32_t gfsk_ref_horizon(const struct gfsk_ref *demod)
{
	if (demod->open && demod->cur_valid) {
		return demod->cur - (uint32_t)TOFF - 2U;
	}
	return demod->f - GFSK_REF_PRE_SAMPLES - 8U;
}

/* ---------------------------------------------------------------------------------------- */
/* Sampling phase, slicing                                                                  */
/* ---------------------------------------------------------------------------------------- */

/* Window sum of the discriminator ending at index c. */
static inline int32_t wsum(const struct gfsk_ref *demod, uint32_t end_index)
{
	return (int32_t)(demod->cring[end_index & RM] - demod->cring[(end_index - (uint32_t)WIN) & RM]);
}

/*
 * A burst starts at about d->edge. Every packet begins with alternating symbols (the
 * preamble, and for BR its first sync bit), so the window sums of consecutive symbols differ by
 * twice the eye opening at the right phase and by less at the others: the largest difference
 * sets the phase. The mean of the sums at that phase is the middle between the two levels
 * whatever the carrier offset, and their mean distance from it the distance to each level.
 */
static void acquire(struct gfsk_ref *demod)
{
	uint32_t edge_group = demod->edge >> 2, burst_group, from, best_a = 0, best_start, settled_power, half;
	unsigned int best = 0;
	int32_t mean = 0, dev = 0;
	int seed_count = (demod->mod == GFSK_BLE ? NSEED : NSEED - 1), seed_sums[8];

	/* The burst started at the first group with half the power it settles at. */
	settled_power = (demod->pring[(edge_group + 3U) & PM] >> 2) + (demod->pring[(edge_group + 4U) & PM] >> 2) +
	     (demod->pring[(edge_group + 5U) & PM] >> 2) + (demod->pring[(edge_group + 6U) & PM] >> 2);
	half = settled_power >> 1;
	for (burst_group = edge_group - 1U; burst_group != edge_group + 3U && demod->pring[burst_group & PM] < half; burst_group++) {
	}
	from = (burst_group << 2) + (uint32_t)SEED_SKIP;
	if ((int32_t)(from - demod->start - 4U) < 0) {
		from = demod->start + 4U;
	}
	seed_count = seed_count > 8 ? 8 : seed_count;
	COUNT_ACQ();
	for (unsigned int phase = 0; phase < 4U; phase++) {
		uint32_t phase_score = 0, phase_start = align_ph(from, phase);
		int32_t prev = wsum(demod, phase_start);

		for (int j = 1; j < seed_count; j++) {
			int32_t window_sum = wsum(demod, phase_start + 4U * (uint32_t)j);
			int32_t window_step = window_sum - prev;

			phase_score += (uint32_t)(window_step < 0 ? -window_step : window_step) >> 4;
			prev = window_sum;
		}
		if (phase_score > best_a) {
			best_a = phase_score;
			best = phase;
		}
	}
	demod->ph = (uint8_t)best;
	best_start = align_ph(from, best);
	for (int j = 0; j < seed_count; j++) {
		seed_sums[j] = wsum(demod, best_start + 4U * (uint32_t)j);
		mean += seed_sums[j] / seed_count;
	}
	for (int j = 0; j < seed_count; j++) {
		int32_t window_sum = seed_sums[j] - mean;

		dev += (window_sum < 0 ? -window_sum : window_sum) / seed_count;
	}
	demod->m0 = mean + dev;
	demod->m1 = mean - dev;
	demod->el_e = 0;
	demod->el_a = 0;
	demod->el_cnt = (uint8_t)EL_PERIOD;
	demod->seeded = 1;
}

/*
 * Early/late: the eye opening one sample later against one sample earlier, summed over EL_PERIOD
 * symbols against their mean eye opening; moves the sampling phase by one sample when it is
 * clearly better on one side. @p eye is the window sum less the threshold.
 */
static inline __attribute__((always_inline)) void early_late(const uint32_t *cum_ring, uint32_t cur, int32_t eye,
							     unsigned int bit, int32_t *el_e, uint32_t *el_a,
							     unsigned int *cnt, unsigned int *phase)
{
	int32_t window_late = (int32_t)(cum_ring[(cur + 1U) & RM] - cum_ring[(cur + 1U - (uint32_t)WIN) & RM]);
	int32_t window_early = (int32_t)(cum_ring[(cur - 1U) & RM] - cum_ring[(cur - 1U - (uint32_t)WIN) & RM]);
	int32_t late_minus_early = (window_late - window_early) >> 4;
	int32_t eye_opening = eye >> 4;

	*el_e += bit != 0U ? -late_minus_early : late_minus_early;
	*el_a += (uint32_t)(eye_opening < 0 ? -eye_opening : eye_opening);
	if (--*cnt == 0U) {
		int32_t lim = (int32_t)(*el_a >> EL_SHIFT);

		*cnt = (unsigned int)EL_PERIOD;
		if (*el_e > lim) {
			*phase = (*phase + 1U) & 3U;
		} else if (*el_e < -lim) {
			*phase = (*phase - 1U) & 3U;
		}
		*el_e = 0;
		*el_a = 0;
	}
}

/*
 * The symbols at the cursor while its window ends at or before @p last: per symbol the window
 * sum against the middle of the two levels, the level the decision belongs to follows it, and
 * (while @p early: the samples after the window are there) the eye opening one sample later
 * against one sample earlier moves the sampling phase when it is clearly better on one side.
 */
static void slice_batch(struct gfsk_ref *demod, struct emit *emitter, uint32_t last, bool early)
{
	uint32_t cur = demod->cur;
	unsigned int phase = demod->ph;
	int32_t level_zero = demod->m0, level_one = demod->m1, thr = (level_zero >> 1) + (level_one >> 1);
	unsigned int cnt = demod->el_cnt;
	int32_t el_e = demod->el_e;
	uint32_t el_a = demod->el_a, emit_count = emitter->n;
	const uint32_t *cum_ring = demod->cring;
	const uint8_t *pwr_ring = demod->wring;
	struct gfsk_sym *out = emitter->out;

	while ((int32_t)(last - cur) >= 0) {
		int32_t window_sum;
		unsigned int bit, sh;
		uint8_t power;

		if (!demod->seeded && (int32_t)(cur + LEAD_IN - demod->edge) >= 0) {
			demod->m0 = level_zero;
			demod->m1 = level_one;
			acquire(demod);
			phase = demod->ph;
			level_zero = demod->m0;
			level_one = demod->m1;
			cnt = demod->el_cnt;
			el_e = 0;
			el_a = 0;
			thr = (level_zero >> 1) + (level_one >> 1);
		}
		/* Align to the sampling phase: a step of -1 to +2 samples. */
		sh = (phase - cur) & 3U;
		cur = sh == 3U ? cur - 1U : cur + sh;
		window_sum = (int32_t)(cum_ring[cur & RM] - cum_ring[(cur - (uint32_t)WIN) & RM]);
		/* e = -|z|^2 sin(theta): a positive deviation is negative. */
		bit = window_sum < thr ? 1U : 0U;
		if (bit != 0U) {
			level_one += (window_sum - level_one) >> DD_K;
		} else {
			level_zero += (window_sum - level_zero) >> DD_K;
		}
		if (early && EL_PERIOD != 0) {
			early_late(cum_ring, cur, window_sum - thr, bit, &el_e, &el_a, &cnt, &phase);
		}
		thr = (level_zero >> 1) + (level_one >> 1);
		power = pwr_ring[(((cur + 1U) >> 2) - 1U) & PM];
		if (emit_count < emitter->cap) {
			out[emit_count].t = cur - (uint32_t)TOFF;
			out[emit_count].bit = (uint8_t)bit;
			out[emit_count].pwr = power;
			emit_count++;
		}
		cur += 4U;
	}
	demod->cur = cur;
	demod->ph = (uint8_t)phase;
	demod->m0 = level_zero;
	demod->m1 = level_one;
	demod->el_cnt = (uint8_t)cnt;
	demod->el_e = el_e;
	demod->el_a = el_a;
	demod->sliced |= (uint8_t)(emit_count != emitter->n);
	emitter->n = emit_count;
}

/* Emit every symbol whose window the processed samples cover. */
static void flush_pending(struct gfsk_ref *demod, struct emit *emitter)
{
	if (demod->cur_valid) {
		slice_batch(demod, emitter, demod->f - 3U, false);
	}
	demod->cur_valid = 0;
}

/* ---------------------------------------------------------------------------------------- */
/* Full path                                                                                */
/* ---------------------------------------------------------------------------------------- */

/* Start the full path at index f0 (a multiple of 4), from the raw samples before it. */
static void front_start(struct gfsk_ref *demod, const int16_t *i, const int16_t *q, uint32_t base,
			uint32_t start_index)
{
	uint32_t first = base - demod->hist_n;
	int32_t k, fir_i, fir_q;

	if ((int32_t)(start_index - (first + 7U)) < 0) {
		start_index = align_up4(first + 7U);
	}
	k = (int32_t)(start_index - base);
	for (int j = 1; j <= 4; j++) {
		fir_at(demod, i, q, k - j, &fir_i, &fir_q);
		if (j == 1) {
			demod->zi = fir_i;
			demod->zq = fir_q;
			demod->a1i = fir_i >> 2;
			demod->a1q = fir_q >> 2;
		} else if (j == 2) {
			demod->a2i = fir_i >> 2;
			demod->a2q = fir_q >> 2;
		}
#ifdef GFSK_REF_TUNABLE
		demod->ah_i[(start_index - (uint32_t)j) & 3U] = fir_i >> 2;
		demod->ah_q[(start_index - (uint32_t)j) & 3U] = fir_q >> 2;
#endif
	}
	demod->cs = 0;
	demod->cring[(start_index - 1U) & RM] = 0;
	demod->f = demod->lg = demod->start = start_index;
	demod->off = (uint8_t)IDLE_RESET;
	demod->run = 0;
	demod->seeded = 0;
	demod->cur_valid = 0;
	demod->need_cursor = 1;
	demod->sliced = 0;
	demod->s_init = 0;
	demod->front_ok = 1;
}

/*
 * The sample loop: ng groups from the buffer position pi, pq (which is at least 4 samples into
 * the stream), starting at the index d->f, a multiple of 4. Per sample the FIR z[n] = z[n-1] +
 * x[n] - x[n-4], the delay-2 discriminator -Im(z z[n-2]*) of z >> 2 (negative for a positive
 * deviation) and its running sum into the ring; per group the power. The discriminator history
 * alternates between two register pairs by the parity of the index.
 */
#ifndef GFSK_REF_TUNABLE
static void hot(struct gfsk_ref *demod, const int16_t *plane_i, const int16_t *plane_q, unsigned int group_count)
{
	int32_t fir_i = demod->zi, fir_q = demod->zq;
	int32_t r0i = demod->a2i, r0q = demod->a2q, r1i = demod->a1i, r1q = demod->a1q;
	uint32_t cum_sum = demod->cs, sample_index = demod->f;

#define STEP(PH, RI, RQ)                                         \
	do {                                                     \
		int32_t ni = (plane_i[PH] - plane_i[(PH) - 4]) + fir_i;       \
		int32_t nq = (plane_q[PH] - plane_q[(PH) - 4]) + fir_q;       \
		int32_t ai = ni >> 2, aq = nq >> 2;              \
		fir_i = ni;                                         \
		fir_q = nq;                                         \
		cum_sum += (uint32_t)(ai * (RQ) - aq * (RI));         \
		cum_row[PH] = cum_sum;                                     \
		RI = ai;                                         \
		RQ = aq;                                         \
	} while (0)

	while (group_count-- != 0U) {
		uint32_t *cum_row = &demod->cring[sample_index & RM];

		STEP(0, r0i, r0q);
		STEP(1, r1i, r1q);
		STEP(2, r0i, r0q);
		STEP(3, r1i, r1q);
		demod->pring[(sample_index >> 2) & PM] = power_of(fir_i, fir_q);
		plane_i += 4;
		plane_q += 4;
		sample_index += 4U;
	}
#undef STEP
	demod->zi = fir_i;
	demod->zq = fir_q;
	demod->a2i = r0i;
	demod->a2q = r0q;
	demod->a1i = r1i;
	demod->a1q = r1q;
	demod->cs = cum_sum;
	demod->f = sample_index;
}

/* One sample of the same, any alignment. */
static void step1(struct gfsk_ref *demod, int32_t in_i, int32_t in_q, int32_t xi4, int32_t xq4)
{
	uint32_t sample_index = demod->f;
	int32_t new_i = (in_i - xi4) + demod->zi, new_q = (in_q - xq4) + demod->zq;
	int32_t avg_i = new_i >> 2, avg_q = new_q >> 2;
	int32_t *acc_i = (sample_index & 1U) != 0U ? &demod->a1i : &demod->a2i, *acc_q = (sample_index & 1U) != 0U ? &demod->a1q : &demod->a2q;

	demod->zi = new_i;
	demod->zq = new_q;
	demod->cs += (uint32_t)(avg_i * *acc_q - avg_q * *acc_i);
	demod->cring[sample_index & RM] = demod->cs;
	*acc_i = avg_i;
	*acc_q = avg_q;
	demod->f = sample_index + 1U;
	if (((sample_index + 1U) & 3U) == 0U) {
		demod->pring[(sample_index >> 2) & PM] = power_of(new_i, new_q);
	}
}
#else
/* The tunable build keeps the discriminator history in memory to vary its delay. */
static void step1(struct gfsk_ref *demod, int32_t in_i, int32_t in_q, int32_t xi4, int32_t xq4)
{
	uint32_t sample_index = demod->f;
	int32_t new_i = (in_i - xi4) + demod->zi, new_q = (in_q - xq4) + demod->zq;
	int32_t avg_i = new_i >> 2, avg_q = new_q >> 2, disc;
	int32_t past_i = demod->ah_i[(sample_index - (uint32_t)DISC) & 3U];
	int32_t past_q = demod->ah_q[(sample_index - (uint32_t)DISC) & 3U];

	demod->zi = new_i;
	demod->zq = new_q;
	/* -Im(z z[n-DISC]*): negative for a positive deviation, whatever the delay. */
	disc = avg_i * past_q - avg_q * past_i;
	demod->ah_i[sample_index & 3U] = avg_i;
	demod->ah_q[sample_index & 3U] = avg_q;
	demod->cs += (uint32_t)disc;
	demod->cring[sample_index & RM] = demod->cs;
	demod->f = sample_index + 1U;
	if (((sample_index + 1U) & 3U) == 0U) {
		demod->pring[(sample_index >> 2) & PM] = power_of(new_i, new_q);
	}
}
#endif

/* The noise floor after one more group, in uint32 without products: a group near full scale (the
 * receiver's start after a tune) made 4 floor wrap, and the floor never came down again. */
static inline __attribute__((always_inline)) uint32_t floor_track(uint32_t floor, uint32_t group_power)
{
	if ((group_power >> 2) < floor) {
		if (group_power >= floor) {
			return floor + ((group_power - floor) >> 6);
		}
		return floor - ((floor - group_power) >> 6);
	}
	return floor + (floor >> FLOOR_UP) + 1U;
}

/* A new burst starts at pend: reseed on it, and pull an unsliced cursor forward to its lead-in. */
static inline __attribute__((always_inline)) void restart_at_edge(struct gfsk_ref *demod, uint32_t pend)
{
	demod->edge = pend;
	demod->seeded = 0;
	if (demod->cur_valid && !demod->sliced) {
		uint32_t cursor_start = align_ph(pend - LEAD_IN, demod->ph);

		if ((int32_t)(cursor_start - demod->cur) > 0) {
			demod->cur = cursor_start;
		}
	}
}

/* A group above the gate: counts the run, and on its second group restarts the cursor at the edge. */
static inline __attribute__((always_inline)) void gate_open_group(struct gfsk_ref *demod, uint32_t group_power,
								  uint32_t savg_prev, uint32_t last_group,
								  unsigned int *run, unsigned int *off,
								  uint32_t *pend, uint32_t *sbase)
{
	if (RESTEP && *run >= 2U && group_power > 4U * savg_prev) {
		*run = 0; /* a step up inside a run: perhaps a new burst */
	}
	*run = *run < 255U ? *run + 1U : *run;
	if (*run == 1U) {
		*pend = last_group - 4U;
		*sbase = savg_prev;
	} else if (*run == 2U) {
		if (*off >= IDLE_RESET || group_power > 4U * *sbase) {
			restart_at_edge(demod, *pend);
		}
		*off = 0;
	}
}

/* Squelch hold (not while replaying the pre-roll): true when the squelch closes. */
static inline __attribute__((always_inline)) bool squelch_closes(struct gfsk_ref *demod, uint32_t savg,
								 uint32_t last_group)
{
	if (demod->always || (int32_t)(last_group - demod->replay_end) < 0) {
		return false;
	}
	if (savg >= demod->s_close) {
		demod->hold_cnt = demod->hold;
	} else if (demod->hold_cnt <= 1U) {
		return true;
	} else {
		demod->hold_cnt--;
	}
	return false;
}

/*
 * The groups the sample loop completed: the detector and the burst edge per group, then the
 * decisions the cursor can take. Returns true when the squelch closes (d->f is then the first
 * sample not processed).
 */
static bool run_groups(struct gfsk_ref *demod, struct emit *emitter)
{
	uint32_t last_group = demod->lg, sample_index = demod->f, savg = demod->savg, floor = demod->floor, sgate = demod->s_gate;
	uint32_t pend = demod->pend, sbase = demod->sbase;
	unsigned int run = demod->run, off = demod->off;
	bool closing = false;
	uint8_t pw_c = demod->pw_c;

	while ((int32_t)(sample_index - last_group) >= 4) {
		uint32_t group = last_group >> 2, group_power = demod->pring[group & PM], savg_prev = savg;

		last_group += 4U;
		if (!demod->s_init) {
			/*
			 * The floor is seeded once after a reset, not at every start of the full path:
			 * after a gap the first group (a Wi-Fi burst, say) set the floor 30 dB high.
			 */
			savg = group_power;
			floor = floor == 0U ? group_power : floor;
			demod->s_init = 1;
		} else {
			savg = (uint32_t)((int32_t)savg + (((int32_t)(group_power - savg)) >> SQ_SHIFT));
		}
		if ((group & 3U) == 0U) {
			pw_c = pwr_of(demod, savg);
		}
		demod->wring[group & PM] = pw_c;

		/*
		 * Burst edge: two groups above the gate level after a pause or a step up; a step up
		 * inside a run (a group 6 dB over the smoothed power before it) starts the run over.
		 */
		if (demod->pwr_thr == 0U) {
			/* No squelch: the gate follows the tracked noise floor. */
			floor = floor_track(floor, group_power);
			sgate = floor > UINT32_MAX / FLOOR_MUL ? UINT32_MAX : floor * FLOOR_MUL;
		}
		if (group_power >= sgate) {
			gate_open_group(demod, group_power, savg_prev, last_group, &run, &off, &pend, &sbase);
		} else {
			run = 0;
			off = off < 255U ? off + 1U : off;
		}
		if (squelch_closes(demod, savg, last_group)) {
			closing = true;
			break;
		}
	}
	demod->lg = last_group;
	demod->savg = savg;
	demod->floor = floor;
	demod->s_gate = sgate;
	demod->pend = pend;
	demod->sbase = sbase;
	demod->run = (uint8_t)run;
	demod->off = (uint8_t)off;
	demod->pw_c = pw_c;

	/* Decision cursor. */
	if (demod->need_cursor && (int32_t)(last_group - 1U - demod->start) >= 7) {
		demod->cur = align_ph(demod->start + 4U, demod->ph);
		demod->cur_valid = 1;
		demod->need_cursor = 0;
	}
	if (closing) {
		demod->f = last_group;
		return true;
	}
	if (demod->cur_valid) {
		PROF_T(t2);
		slice_batch(demod, emitter, last_group - 1U - 4U * GFSK_REF_LAT_SYMS, true);
		PROF_ADD(slice, t2);
	}
	return false;
}

/* Returns true when the squelch closed (d->f is then the first sample not processed). */
static bool front_run(struct gfsk_ref *demod, const int16_t *i, const int16_t *q, uint32_t base,
		      size_t count, struct emit *emitter)
{
	int32_t k = (int32_t)(demod->f - base);
	const int32_t kend = (int32_t)count;

	while (k < kend) {
#ifndef GFSK_REF_TUNABLE
		if ((demod->f & 3U) == 0U && k >= 4 && kend - k >= 4) {
			unsigned int group_count = (unsigned int)((kend - k) / 4);

			group_count = group_count > GFSK_REF_CHUNK ? GFSK_REF_CHUNK : group_count;
			PROF_T(t0);
			hot(demod, i + k, q + k, group_count);
			PROF_ADD(hot, t0);
			k += 4 * (int32_t)group_count;
		} else
#endif
		{
			step1(demod, xs(demod->hi, i, k), xs(demod->hq, q, k), xs(demod->hi, i, k - 4),
			      xs(demod->hq, q, k - 4));
			k++;
			if ((demod->f & 3U) != 0U && k < kend) {
				continue;
			}
		}
		PROF_T(t1);
		bool closed = run_groups(demod, emitter);

		PROF_ADD(groups, t1);
		if (closed) {
			return true;
		}
	}
	return false;
}

/* ---------------------------------------------------------------------------------------- */
/* Closed path                                                                              */
/* ---------------------------------------------------------------------------------------- */

/* Returns true when the detector opened (d->f is then the first sample after the group). */
static bool closed_scan(struct gfsk_ref *demod, const int16_t *i, const int16_t *q,
				uint32_t base, size_t count)
{
	uint32_t idx = demod->f + ((3U - demod->f) & 3U);
	int32_t block_offset = (int32_t)(idx - base);
	const int32_t kend = (int32_t)count;
	const int32_t first_offset = 3 - (int32_t)demod->hist_n;
	uint32_t savg = demod->savg;
	const uint32_t thr = demod->s_thr;
	bool init = demod->s_init;

	for (; block_offset < kend; block_offset += 4) {
		int32_t fir_i, fir_q;
		uint32_t group_power;

		if (block_offset < first_offset) {
			continue;
		}
		if (block_offset >= 3) {
			fir_i = i[block_offset] + i[block_offset - 1] + i[block_offset - 2] + i[block_offset - 3];
			fir_q = q[block_offset] + q[block_offset - 1] + q[block_offset - 2] + q[block_offset - 3];
		} else {
			fir_at(demod, i, q, block_offset, &fir_i, &fir_q);
		}
		group_power = power_of(fir_i, fir_q);
		if (!init) {
			savg = group_power;
			init = true;
		} else {
			savg = (uint32_t)((int32_t)savg + (((int32_t)(group_power - savg)) >> SQ_SHIFT));
		}
		if (savg >= thr) {
			demod->savg = savg;
			demod->s_init = 1;
			demod->f = base + (uint32_t)block_offset + 1U;
			return true;
		}
	}
	demod->savg = savg;
	demod->s_init = init;
	demod->f = base + (uint32_t)block_offset - 3U;
	return false;
}

static void save_history(struct gfsk_ref *demod, const int16_t *i, const int16_t *q, size_t count)
{
	if (count >= GFSK_REF_HIST) {
		memcpy(demod->hi, i + count - GFSK_REF_HIST, sizeof(demod->hi));
		memcpy(demod->hq, q + count - GFSK_REF_HIST, sizeof(demod->hq));
	} else if (count != 0U) {
		size_t keep = GFSK_REF_HIST - count;

		memmove(demod->hi, demod->hi + count, keep * sizeof(demod->hi[0]));
		memmove(demod->hq, demod->hq + count, keep * sizeof(demod->hq[0]));
		memcpy(demod->hi + keep, i, count * sizeof(demod->hi[0]));
		memcpy(demod->hq + keep, q, count * sizeof(demod->hq[0]));
	}
	demod->hist_n = (uint16_t)((size_t)demod->hist_n + count > GFSK_REF_HIST ? GFSK_REF_HIST : demod->hist_n + count);
}

/* The reference the bench and the unit tests compare against: never in a mode. */
ESP_SDR_CODE(COLD, gfsk_ref_push)
size_t gfsk_ref_push(struct gfsk_ref *demod, const int16_t *i, const int16_t *q, size_t count,
		       struct gfsk_sym *out, size_t out_cap)
{
	struct emit emitter = {.out = out, .cap = out_cap, .n = 0};
	uint32_t base = demod->n;

	if (demod->flushing) {
		/* The symbols whose windows end before the gap; f has already jumped over it. */
		uint32_t sample_index = demod->f;

		demod->f = demod->flush_f;
		flush_pending(demod, &emitter);
		demod->f = sample_index;
		demod->flushing = 0;
	}
	for (;;) {
		if (!demod->open) {
			uint32_t trig;

			if (!closed_scan(demod, i, q, base, count)) {
				break;
			}
			/* Replay the pre-roll through the full path. */
			trig = demod->f;
			front_start(demod, i, q, base, trig - GFSK_REF_PRE_SAMPLES);
			demod->open = 1;
			demod->replay_end = trig;
			demod->hold_cnt = demod->hold;
		} else if (!demod->front_ok) {
			front_start(demod, i, q, base, align_up4(demod->f));
		}
		PROF_T(t3);
		bool closed = front_run(demod, i, q, base, count, &emitter);

		PROF_ADD(front, t3);
		if (!closed) {
			break;
		}
		flush_pending(demod, &emitter);
		demod->open = 0;
	}
	save_history(demod, i, q, count);
	demod->n = base + (uint32_t)count;
	return emitter.n;
}

size_t gfsk_ref_flush(struct gfsk_ref *demod, struct gfsk_sym *out, size_t out_cap)
{
	struct emit emitter = {.out = out, .cap = out_cap, .n = 0};

	if (demod->open && demod->front_ok) {
		flush_pending(demod, &emitter);
		demod->front_ok = 0;
		demod->f = demod->n;
	}
	return emitter.n;
}

void gfsk_ref_gap(struct gfsk_ref *demod, uint32_t n_lost)
{
	if (demod->open && !demod->flushing) {
		/* Slicing the look-ahead past f would read ring entries of samples never pushed. */
		demod->flushing = 1;
		demod->flush_f = demod->f;
	}
	if (demod->open) {
		demod->front_ok = 0;
	}
	demod->n += n_lost;
	demod->hist_n = 0;
	demod->f = demod->n;
}
