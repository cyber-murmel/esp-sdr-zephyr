/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * 1 Msym/s GFSK demodulator, see gfsk_demod.h for the design.
 *
 * Indexes are sample numbers of the 4 MS/s stream (wrapping at 2^32). The FIR's output z and the
 * discriminator are computed ahead for a stretch of the push (the plane zp; the vector unit on the
 * S3). The full path works in groups of 4 samples starting at a multiple of 4 (one symbol period):
 * the sample loop (hot()) adds the discriminator into its running sum in a ring and takes the
 * power of each group, scaled to the reference's int16 values; run_groups() then does the per
 * group logic (detector, burst edge, the decision cursor). The closed path reads the plane's z.
 */

#include <string.h>

#include "gfsk_demod.h"
#include "gfsk_demod_off.h"
#include "ubt_attr.h"

#if defined(__ZEPHYR__) && defined(CONFIG_SOC_SERIES_ESP32S3)
#include <zephyr/kernel.h>

#include <esp_sdr/esp_sdr_xtensa.h>

#define GFSK_PIE 1
/* gfsk_pie.S */
void gfsk_pie_u(const int8_t *x, int16_t *u, uint32_t nblk);
void gfsk_pie_z(int16_t *zi, int16_t *zq, uint32_t nblk);
void gfsk_pie_e(const int16_t *zi, const int16_t *zq, int32_t *e, uint32_t nvec);
#endif

/* The reference's parameters (gfsk_ref.c; tuning runs there, GFSK_REF_TUNABLE). */
#define WIN       2
#define DD_K      5
#define NSEED     4
#define SEED_SKIP 9
#define EL_PERIOD 32
#define EL_SHIFT  2
#define SQ_SHIFT  2
#define TOFF      3
#define FLOOR_UP  12

#ifdef GFSK_PROF
struct gfsk_prof gfsk_prof;
static inline uint32_t prof_now(void)
{
	uint32_t cycles;

	__asm__ volatile("rsr.ccount %0" : "=a"(cycles));
	return cycles;
}
#define PROF_T(v) uint32_t v = prof_now()
#define PROF_ADD(field, t0) (gfsk_prof.field += prof_now() - (t0))
#else
#define PROF_T(v)
#define PROF_ADD(field, t0)
#endif

#define RM (GFSK_RING - 1U)
#define PM (GFSK_PRING - 1U)

/* Groups without signal before a rise counts as a new burst (two groups up confirm it). */
#define IDLE_RESET 8U
/* The cursor stays this many samples ahead of the burst start estimate. */
#define LEAD_IN 8U
/* Lock threshold over the tracked noise floor: x6, 7.8 dB. */
#define FLOOR_MUL 6U
/* Power compensation for the boxcar's roll-off at the deviation, in pwr counts. */
#define PWR_COMP_BLE 1
#define PWR_COMP_BR  0

_Static_assert((GFSK_RING & (GFSK_RING - 1U)) == 0U &&
		       GFSK_RING >= 4U * (GFSK_LAT_SYMS + GFSK_CHUNK) + 12U,
	       "ring holds the look-ahead and a chunk");
_Static_assert((GFSK_PRING & (GFSK_PRING - 1U)) == 0U &&
		       GFSK_PRING >= GFSK_LAT_SYMS + GFSK_CHUNK + 4U,
	       "power ring holds the look-ahead and a chunk");
/*
 * The reference counted its history up to 64 samples; the clamp in front_start() never binds
 * further back. The replay reaches 42 samples before the base of a push and its FIR 5 more.
 */
#define GFSK_HIST_MAX 64U
_Static_assert(GFSK_PRE_SAMPLES % 4U == 0U, "the replay is whole groups");

/* The offsets the assembly uses (gfsk_demod_off.h). */
#define GD_AT(field, off) (offsetof(struct gfsk_demod, field) == (off))
_Static_assert(GD_AT(mod, GD_MOD) && GD_AT(always, GD_ALWAYS) && GD_AT(pwr_thr, GD_PWR_THR) &&
		       GD_AT(hold, GD_HOLD) && GD_AT(s_close, GD_S_CLOSE) && GD_AT(f, GD_F) &&
		       GD_AT(lg, GD_LG) && GD_AT(replay_end, GD_REPLAY_END) &&
		       GD_AT(savg, GD_SAVG) && GD_AT(floor, GD_FLOOR) && GD_AT(s_gate, GD_S_GATE) &&
		       GD_AT(hold_cnt, GD_HOLD_CNT) && GD_AT(s_init, GD_S_INIT) &&
		       GD_AT(off, GD_OFF) && GD_AT(run, GD_RUN) && GD_AT(pw_c, GD_PW_C) &&
		       GD_AT(pend, GD_PEND) && GD_AT(sbase, GD_SBASE) && GD_AT(edge, GD_EDGE) &&
		       GD_AT(ph, GD_PH) && GD_AT(seeded, GD_SEEDED) && GD_AT(cur, GD_CUR) &&
		       GD_AT(cur_valid, GD_CUR_VALID) && GD_AT(sliced, GD_SLICED) &&
		       GD_AT(pring, GD_PRING) && GD_AT(wring, GD_WRING) &&
		       GD_AT(el_cnt, GD_EL_CNT) && GD_AT(el_e, GD_EL_E) && GD_AT(el_a, GD_EL_A) &&
		       GD_AT(m0, GD_M0) && GD_AT(m1, GD_M1) && GD_AT(cring, GD_CRING),
	       "gfsk_demod_off.h matches struct gfsk_demod");
_Static_assert(sizeof(((struct gfsk_demod *)0)->hold) == 2U &&
		       sizeof(((struct gfsk_demod *)0)->hold_cnt) == 2U &&
		       sizeof(((struct gfsk_demod *)0)->run) == 1U &&
		       sizeof(((struct gfsk_demod *)0)->s_init) == 1U &&
		       sizeof(((struct gfsk_demod *)0)->el_cnt) == 1U &&
		       sizeof(((struct gfsk_demod *)0)->ph) == 1U,
	       "the field sizes the assembly uses");
/*
 * The lowest sample a path reads z of is 2 before the replay's first, which is 42 before the base
 * of a push (the closed scan starts at most 3 before it); the plane's block holding it starts up
 * to 15 before that, and the vector kernel reads the 16 samples before the block.
 */
_Static_assert(GFSK_IN_HIST >= GFSK_PRE_SAMPLES + 2U + 2U + 15U + 16U,
	       "input history covers the plane");

/*
 * The FIR's output for a stretch of the push, computed ahead of the paths that read it: z of the
 * stream samples [zb, ze) in int8 units, i[ZP_HEAD + k] = z_i of sample zb + k (zb a multiple of
 * 16). The vector unit computes it in blocks of 16 (gfsk_pie.S, its scratch in the first ZP_HEAD
 * entries), elsewhere C the same values. A path asking for samples outside it computes it anew:
 * once a push in the modes, again for the replay when the squelch opens. The full path also
 * takes the discriminator of the plane's samples, e (computed on the first request after a
 * fill). One plane for every demodulator: pushes do not run concurrently.
 */
#define ZP_HEAD 8U
#define ZP_LEN  320U
static struct {
	int16_t i[ZP_HEAD + ZP_LEN] __attribute__((aligned(16)));
	int16_t q[ZP_HEAD + ZP_LEN] __attribute__((aligned(16)));
	/* e[k]: Im(z z[n-2]*) x 256 of sample zb + k (k >= 2), the reference's per sample step. */
	int32_t e[ZP_LEN] __attribute__((aligned(16)));
	uint32_t zb, ze;
	bool e_ok;
} zp ESP_SDR_DATA_F(STATE, zp, NOINIT);

/* log2(1 + (m + 0.5) / 64) * 256 */
/* gfsk_groups.S reads it too. */
const uint8_t gfsk_log2_lut[64] ESP_SDR_DATA(TABLE, gfsk_log2_lut) = {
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

uint8_t gfsk_pwr_from_s(uint32_t power_sum)
{
	unsigned int leading_zeros;
	uint32_t log2_q8;
	int32_t half_db;

	if (power_sum == 0U) {
		return 0;
	}
	leading_zeros = (unsigned int)__builtin_clz(power_sum);
	/* log2(s) in Q8: the exponent and the six bits after the leading one. */
	log2_q8 = ((31U - leading_zeros) << 8) + gfsk_log2_lut[((power_sum << leading_zeros) >> 25) & 63U];
	/* 20 log10(s) + 25.4 = 6.0206 log2(s) + 25.4 in half dB steps relative to s = 2^29. */
	half_db = (int32_t)((log2_q8 * 1541U + 1664780U + 32768U) >> 16);
	return (uint8_t)(half_db > 255 ? 255 : half_db);
}

uint32_t gfsk_s_from_pwr(uint8_t pwr)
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

static inline uint8_t pwr_of(const struct gfsk_demod *demod, uint32_t power_sum)
{
	int half_db = gfsk_pwr_from_s(power_sum) + (demod->mod == GFSK_BLE ? PWR_COMP_BLE : PWR_COMP_BR);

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

static inline uint32_t min_u32(uint32_t first, uint32_t second)
{
	return first < second ? first : second;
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

void gfsk_demod_init(struct gfsk_demod *demod, enum gfsk_modulation mod)
{
	memset(demod, 0, sizeof(*demod));
	demod->mod = (uint8_t)mod;
	demod->always = 1;
	demod->hold = 1;
	gfsk_demod_reset(demod);
}

void gfsk_demod_reset(struct gfsk_demod *demod)
{
	/* The configuration sits before n in the struct. */
	size_t keep = offsetof(struct gfsk_demod, n);

	memset((uint8_t *)demod + keep, 0, sizeof(*demod) - keep);
	demod->ph = 3;
	demod->open = demod->always ? 1U : 0U;
	demod->hold_cnt = demod->hold;
	/*
	 * The squelch's gate is configuration (without a squelch it follows the floor from the
	 * first group on). Zeroed with the stream, every group passed it after a retune: each
	 * burst's edge fell on the first group of the replay, its phase and levels came from noise.
	 */
	demod->s_gate = demod->s_thr >> 1;
}

void gfsk_demod_set_squelch(struct gfsk_demod *demod, uint8_t pwr_threshold, uint16_t hold_syms,
			    bool always_emit)
{
	demod->pwr_thr = pwr_threshold;
	demod->hold = hold_syms < 1U ? 1U : hold_syms;
	demod->always = (always_emit || pwr_threshold == 0U) ? 1U : 0U;
	if (pwr_threshold == 0U) {
		demod->s_thr = demod->s_close = demod->s_gate = 0;
	} else {
		demod->s_thr = gfsk_s_from_pwr(pwr_threshold);
		demod->s_close = demod->s_thr >> 1;
		demod->s_gate = demod->s_thr >> 1;
	}
	if (demod->always && !demod->open) {
		demod->open = 1;
		demod->front_ok = 0;
	}
	demod->hold_cnt = demod->hold;
}

uint8_t gfsk_demod_level(const struct gfsk_demod *demod)
{
	return pwr_of(demod, demod->savg);
}

uint8_t gfsk_demod_noise_floor(const struct gfsk_demod *demod)
{
	return pwr_of(demod, demod->floor);
}

int32_t gfsk_demod_cfo_hz(const struct gfsk_demod *demod)
{
	/* The mean deviation of a modulated carrier is about 0.9 of the peak. */
	int32_t dev_hz = demod->mod == GFSK_BLE ? 225000 : 144000;
	int32_t half = (demod->m0 >> 1) - (demod->m1 >> 1), mid = (demod->m0 >> 1) + (demod->m1 >> 1);

	if (!demod->seeded || half <= 0) {
		return 0;
	}
	return (int32_t)(-((int64_t)dev_hz * mid) / half);
}

uint32_t gfsk_demod_horizon(const struct gfsk_demod *demod)
{
	if (demod->open && demod->cur_valid) {
		return demod->cur - (uint32_t)TOFF - 2U;
	}
	return demod->f - GFSK_PRE_SAMPLES - 8U;
}

/* ---------------------------------------------------------------------------------------- */
/* Sampling phase, slicing                                                                  */
/* ---------------------------------------------------------------------------------------- */

/* Window sum of the discriminator ending at index c. */
static inline int32_t wsum(const struct gfsk_demod *demod, uint32_t end_index)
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
/* Once per burst: in flash (noinline keeps it out of the IRAM slicer). */
ESP_SDR_CODE(EVENT, acquire)
static __attribute__((noinline)) void acquire(struct gfsk_demod *demod)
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
 * One symbol of the early/late timing loop: the eye opening one sample later against one sample
 * earlier, summed over EL_PERIOD symbols against their mean eye opening; moves the sampling phase
 * by one sample when it is clearly better on one side. @p eye is the window sum less the threshold.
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
UBT_HOT(SAMPLE, slice_c)
static void slice_c(struct gfsk_demod *demod, struct emit *emitter, uint32_t last, bool early)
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

#ifdef GFSK_PIE
_Static_assert(sizeof(struct gfsk_sym) == 8 && offsetof(struct gfsk_sym, bit) == 4 &&
		       offsetof(struct gfsk_sym, pwr) == 5,
	       "the symbol gfsk_slice.S writes");
_Static_assert(WIN == 2 && DD_K == 5 && EL_PERIOD == 32 && EL_SHIFT == 2 && TOFF == 3 &&
		       GFSK_RING == 128U && GFSK_PRING == 32U,
	       "the parameters gfsk_slice.S has built in");
/*
 * gfsk_slice.S: the symbols up to last from op on (dropped at oend), with acq_on stopping before
 * the one whose cursor reaches acq; returns the next op.
 */
struct gfsk_sym *gfsk_slice_fast(struct gfsk_demod *d, uint32_t last, struct gfsk_sym *op,
				 struct gfsk_sym *oend, uint32_t acq_on, uint32_t acq);
#endif

/*
 * The symbols up to @p last (see slice_c()): with the early/late comparison gfsk_slice.S on the
 * S3, which stops where the burst is to be acquired; the acquisition, and the flushes, in C.
 */
UBT_HOT(SAMPLE, slice_batch)
static void slice_batch(struct gfsk_demod *demod, struct emit *emitter, uint32_t last, bool early)
{
#ifdef GFSK_PIE
	if (early) {
		for (;;) {
			struct gfsk_sym *out_next = gfsk_slice_fast(demod, last, emitter->out + emitter->n,
							      emitter->out + emitter->cap, !demod->seeded,
							      demod->edge - LEAD_IN);
			size_t emit_count = (size_t)(out_next - emitter->out);

			demod->sliced |= (uint8_t)(emit_count != emitter->n);
			emitter->n = emit_count;
			if (demod->seeded || (int32_t)(last - demod->cur) < 0 ||
			    (int32_t)(demod->cur + LEAD_IN - demod->edge) < 0) {
				return;
			}
			/* As slice_c() at this symbol: the acquisition sets the phase and the levels. */
			acquire(demod);
		}
	}
#endif
	slice_c(demod, emitter, last, early);
}

/* Emit every symbol whose window the processed samples cover. */
static void flush_pending(struct gfsk_demod *demod, struct emit *emitter)
{
	if (demod->cur_valid) {
		slice_batch(demod, emitter, demod->f - 3U, false);
	}
	demod->cur_valid = 0;
}

/* ---------------------------------------------------------------------------------------- */
/* Full path                                                                                */
/* ---------------------------------------------------------------------------------------- */

/* The input of one push: stream samples [base - GFSK_IN_HIST, end) readable. */
struct in {
	const int8_t *i, *q; /* stream sample base */
	uint32_t base, end;
	/* The vector unit may compute the plane (aligned as gfsk_demod_push() states). */
	bool vec;
};

/* z of [zb, ze) in C: the direct form of the FIR on the int8 samples (flash: the fallback). */
ESP_SDR_CODE(COLD, zp_fill_c)
static __attribute__((noinline)) void zp_fill_c(const struct in *input, uint32_t block_begin, uint32_t block_end)
{
	const int8_t *in_i = input->i + (int32_t)(block_begin - input->base), *in_q = input->q + (int32_t)(block_begin - input->base);
	int16_t *plane_i = &zp.i[ZP_HEAD], *plane_q = &zp.q[ZP_HEAD];

	/* + 2: each sample read at the middle of the floor's step, x + 1/2. */
	for (int32_t k = 0; k < (int32_t)(block_end - block_begin); k++) {
		plane_i[k] = (int16_t)(in_i[k] + in_i[k - 1] + in_i[k - 2] + in_i[k - 3] + 2);
		plane_q[k] = (int16_t)(in_q[k] + in_q[k - 1] + in_q[k - 2] + in_q[k - 3] + 2);
	}
}

/* The plane from the block holding @p low_index on, as far as it reaches. */
UBT_HOT(SAMPLE, zp_fill)
static void zp_fill(const struct in *input, uint32_t low_index)
{
	uint32_t block_begin = low_index & ~15U;
	uint32_t room = input->end - block_begin;

#ifdef GFSK_PIE
	if (input->vec) {
		/* Whole blocks: up to 15 samples past the end are readable (gfsk_demod.h). */
		uint32_t nblk = (room > ZP_LEN ? ZP_LEN : room + 15U) / 16U;
		const int8_t *in_i = input->i + (int32_t)(block_begin - 16U - input->base);
		const int8_t *in_q = input->q + (int32_t)(block_begin - 16U - input->base);
		unsigned int key = arch_irq_lock();

		/* The vector registers are not part of the thread context. */
		esp_sdr_pie_enable();
		gfsk_pie_u(in_i, zp.i, nblk);
		gfsk_pie_u(in_q, zp.q, nblk);
		gfsk_pie_z(zp.i, zp.q, nblk);
		arch_irq_unlock(key);
		zp.zb = block_begin;
		zp.ze = block_begin + 16U * nblk;
		zp.e_ok = false;
		return;
	}
#endif
	zp.zb = block_begin;
	zp.ze = block_begin + (room > ZP_LEN ? ZP_LEN : room);
	zp.e_ok = false;
	zp_fill_c(input, zp.zb, zp.ze);
}

/* The discriminator of the plane's samples in C (flash: the fallback). */
ESP_SDR_CODE(COLD, zp_fill_e_c)
static __attribute__((noinline)) void zp_fill_e_c(void)
{
	const int16_t *plane_i = &zp.i[ZP_HEAD], *plane_q = &zp.q[ZP_HEAD];

	for (uint32_t k = 2; k < zp.ze - zp.zb; k++) {
		zp.e[k] = (int32_t)((uint32_t)(plane_i[k] * plane_q[k - 2] - plane_q[k] * plane_i[k - 2]) << 8);
	}
}

/* The discriminator of the plane's samples from zb + 2 on. */
UBT_HOT(SAMPLE, zp_fill_e)
static void zp_fill_e(const struct in *input)
{
#ifdef GFSK_PIE
	if (input->vec) {
		unsigned int key = arch_irq_lock();

		esp_sdr_pie_enable();
		gfsk_pie_e(&zp.i[ZP_HEAD - 8U], &zp.q[ZP_HEAD - 8U], zp.e, (zp.ze - zp.zb) / 8U);
		arch_irq_unlock(key);
		zp.e_ok = true;
		return;
	}
#else
	(void)input;
#endif
	zp_fill_e_c();
	zp.e_ok = true;
}

/* The plane covers the samples [lo, hi) (hi - lo at most ZP_LEN - 15). */
static inline void zp_need(const struct in *input, uint32_t low_index, uint32_t high_index)
{
	if (low_index - zp.zb >= zp.ze - zp.zb || high_index - zp.zb > zp.ze - zp.zb) {
		zp_fill(input, low_index);
	}
}

/* ... and the discriminator of [lo, hi), which needs z from lo - 2 on (once a batch). */
UBT_HOT(SAMPLE, zp_need_e)
static void zp_need_e(const struct in *input, uint32_t low_index, uint32_t high_index)
{
	zp_need(input, low_index - 2U, high_index);
	if (!zp.e_ok) {
		zp_fill_e(input);
	}
}

/*
 * Start the full path at index f0 (a multiple of 4): the running sum and the acquisition state.
 * The discriminator of f0 reaches back to z of f0 - 2, whose FIR reaches 3 further: f0 stays 7
 * past the first sample of the input since the last reset or gap (hist_n of them precede base),
 * as the reference's clamp has it.
 */
static void front_start(struct gfsk_demod *demod, const struct in *input, uint32_t start_index)
{
	uint32_t first = input->base - demod->hist_n;

	if ((int32_t)(start_index - (first + 7U)) < 0) {
		start_index = align_up4(first + 7U);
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
 * The sample loop: ng groups from the index d->f (a multiple of 4) on, e, zi and zq the planes'
 * entries of that sample. Per sample the running sum of the discriminator into the ring, per
 * group the power. In the reference's units: the discriminator x 256, the power x 2048 (it works
 * on the int16 stream (x << 6) + 32, with the discriminator of z >> 2 and the power halved).
 */
UBT_HOT(SAMPLE, hot)
static void hot(struct gfsk_demod *demod, const int32_t *disc, const int16_t *plane_i,
			const int16_t *plane_q, unsigned int group_count)
{
	uint32_t cum_sum = demod->cs, sample_index = demod->f;
	uint32_t *const cring = demod->cring, *const pring = demod->pring;

	/* Rolled: GCC would unroll it 8 times, 400 bytes more IRAM for a branch a group. */
#pragma GCC unroll 1
	while (group_count-- != 0U) {
		uint32_t *cum_row = &cring[sample_index & RM];

		cum_sum += (uint32_t)disc[0];
		cum_row[0] = cum_sum;
		cum_sum += (uint32_t)disc[1];
		cum_row[1] = cum_sum;
		cum_sum += (uint32_t)disc[2];
		cum_row[2] = cum_sum;
		cum_sum += (uint32_t)disc[3];
		cum_row[3] = cum_sum;
		pring[(sample_index >> 2) & PM] = (uint32_t)(plane_i[3] * plane_i[3] + plane_q[3] * plane_q[3]) << 11;
		disc += 4;
		plane_i += 4;
		plane_q += 4;
		sample_index += 4U;
	}
	demod->cs = cum_sum;
	demod->f = sample_index;
}

/* One sample of the same, any alignment. */
static void step1(struct gfsk_demod *demod, const int32_t *disc, const int16_t *plane_i, const int16_t *plane_q)
{
	uint32_t sample_index = demod->f;

	demod->cs += (uint32_t)disc[0];
	demod->cring[sample_index & RM] = demod->cs;
	demod->f = sample_index + 1U;
	if (((sample_index + 1U) & 3U) == 0U) {
		demod->pring[(sample_index >> 2) & PM] = (uint32_t)(plane_i[0] * plane_i[0] + plane_q[0] * plane_q[0]) << 11;
	}
}

#ifdef GFSK_PIE
/* gfsk_groups.S: the loop below in assembly (closing: 1). */
int gfsk_groups_fast(struct gfsk_demod *d);
_Static_assert(SQ_SHIFT == 2 && FLOOR_UP == 12 && FLOOR_MUL == 6U && IDLE_RESET == 8U &&
		       LEAD_IN == 8U && PWR_COMP_BLE == 1 && PWR_COMP_BR == 0 && GFSK_BLE == 0 &&
		       GFSK_PRING == 32U,
	       "the parameters gfsk_groups.S has built in");
#endif

/*
 * The noise floor follows the groups' power, slowly down and up, in uint32 without products: a
 * group near full scale (the receiver's start after a tune) made 4 floor wrap, and the floor never
 * came down again.
 */
static inline __attribute__((always_inline)) uint32_t track_floor(uint32_t group_power, uint32_t floor)
{
	if ((group_power >> 2) < floor) {
		if (group_power >= floor) {
			floor += (group_power - floor) >> 6;
		} else {
			floor -= (floor - group_power) >> 6;
		}
	} else {
		floor += (floor >> FLOOR_UP) + 1U;
	}
	return floor;
}

/* A burst starts at pend: acquire it anew and move the cursor up to its lead-in if it is behind. */
static inline __attribute__((always_inline)) void restart_at_edge(struct gfsk_demod *demod, uint32_t pend)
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

/*
 * Burst edge: two groups above the gate level after a pause or a step up. A step up inside a run
 * (a group 6 dB over the smoothed power before it) starts the run over: a burst that begins while
 * noise or a weaker burst holds the gate open is acquired anew, not sliced with the phase and
 * levels of what came before it.
 */
static inline __attribute__((always_inline)) void burst_edge(struct gfsk_demod *demod, bool gate_open,
							     uint32_t group_power, uint32_t savg_prev,
							     uint32_t last_group, unsigned int *run,
							     unsigned int *off, uint32_t *pend, uint32_t *sbase)
{
	if (!gate_open) {
		*run = 0;
		*off = *off < 255U ? *off + 1U : *off;
		return;
	}
	if (*run >= 2U && group_power > 4U * savg_prev) {
		*run = 0;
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

/* Squelch hold (not while replaying the pre-roll); true when the squelch closes. */
static inline __attribute__((always_inline)) bool squelch_hold(struct gfsk_demod *demod, uint32_t savg,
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
 * The per group logic of the groups the sample loop completed (the detector, the burst edge, the
 * squelch hold); returns true when the squelch closes, lg then the end of the closing group. On
 * the S3 gfsk_groups.S runs it and this is the check's oracle (flash).
 */
ESP_SDR_CODE(COLD, groups_c)
static __attribute__((noinline)) bool groups_c(struct gfsk_demod *demod)
{
	uint32_t last_group = demod->lg, sample_index = demod->f, savg = demod->savg, floor = demod->floor, sgate = demod->s_gate;
	uint32_t pend = demod->pend, sbase = demod->sbase;
	unsigned int run = demod->run, off = demod->off;
	bool closing = false;
	uint8_t pw_c = demod->pw_c;

	while ((int32_t)(sample_index - last_group) >= 4) {
		uint32_t group = last_group >> 2, group_power = demod->pring[group & PM], savg_prev = savg;
		bool gate_open;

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
		 * Burst edge: two groups above the gate level after a pause or a step up. A step up
		 * inside a run (a group 6 dB over the smoothed power before it) starts the run over:
		 * a burst that begins while noise or a weaker burst holds the gate open is acquired
		 * anew, not sliced with the phase and levels of what came before it.
		 */
		if (demod->pwr_thr == 0U) {
			/* No squelch: the gate follows the tracked noise floor. */
			floor = track_floor(group_power, floor);
			sgate = floor > UINT32_MAX / FLOOR_MUL ? UINT32_MAX : floor * FLOOR_MUL;
		}
		gate_open = group_power >= sgate;
		burst_edge(demod, gate_open, group_power, savg_prev, last_group, &run, &off, &pend, &sbase);
		if (squelch_hold(demod, savg, last_group)) {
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
	return closing;
}

/*
 * The groups the sample loop completed: the per group logic, then the decisions the cursor can
 * take. Returns true when the squelch closes (d->f is then the first sample not processed).
 */
UBT_HOT(SAMPLE, run_groups)
static bool run_groups(struct gfsk_demod *demod, struct emit *emitter)
{
#ifdef GFSK_PIE
	bool closing = gfsk_groups_fast(demod) != 0;
#else
	bool closing = groups_c(demod);
#endif
	uint32_t last_group = demod->lg;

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
		slice_batch(demod, emitter, last_group - 1U - 4U * GFSK_LAT_SYMS, true);
		PROF_ADD(slice, t2);
	}
	return false;
}

/* Returns true when the squelch closed (d->f is then the first sample not processed). */
UBT_HOT(SAMPLE, front_run)
static bool front_run(struct gfsk_demod *demod, const struct in *input, struct emit *emitter)
{
	int32_t k = (int32_t)(demod->f - input->base);
	const int32_t kend = (int32_t)(input->end - input->base);

	while (k < kend) {
		if ((demod->f & 3U) == 0U && k >= 4 && kend - k >= 4) {
			unsigned int group_count = (unsigned int)((kend - k) / 4);

			group_count = group_count > GFSK_CHUNK ? GFSK_CHUNK : group_count;
			PROF_T(t0);
			zp_need_e(input, demod->f, demod->f + 4U * group_count);
			hot(demod, &zp.e[demod->f - zp.zb], &zp.i[ZP_HEAD + (demod->f - zp.zb)],
			    &zp.q[ZP_HEAD + (demod->f - zp.zb)], group_count);
			PROF_ADD(hot, t0);
			k += 4 * (int32_t)group_count;
		} else {
			zp_need_e(input, demod->f, demod->f + 1U);
			step1(demod, &zp.e[demod->f - zp.zb], &zp.i[ZP_HEAD + (demod->f - zp.zb)],
			      &zp.q[ZP_HEAD + (demod->f - zp.zb)]);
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

/*
 * Returns true when the detector opened (d->f is then the first sample after the group): the
 * smoothed power of each group end from d->f on, groups whose FIR reaches before the first
 * sample of the input since the last reset or gap skipped.
 */
UBT_HOT(SAMPLE, closed_scan)
static bool closed_scan(struct gfsk_demod *demod, const struct in *input)
{
	uint32_t idx = demod->f + ((3U - demod->f) & 3U);
	int32_t block_offset = (int32_t)(idx - input->base);
	const int32_t kend = (int32_t)(input->end - input->base);
	const int32_t first_offset = 3 - (int32_t)demod->hist_n;
	uint32_t savg = demod->savg;
	const uint32_t thr = demod->s_thr;
	bool init = demod->s_init;

	if (block_offset < first_offset) {
		/* The groups whose FIR reaches before the first sample since the reset or gap. */
		block_offset += ((first_offset < kend ? first_offset : kend) - block_offset + 3) & ~3;
	}
	while (block_offset < kend) {
		uint32_t sample_at = input->base + (uint32_t)block_offset;
		const int16_t *plane_i, *plane_q;
		int32_t window_end;

		zp_need(input, sample_at, sample_at + 1U);
		plane_i = &zp.i[ZP_HEAD + (sample_at - zp.zb)];
		plane_q = &zp.q[ZP_HEAD + (sample_at - zp.zb)];
		window_end = (int32_t)(zp.ze - input->base);
		window_end = window_end < kend ? window_end : kend;
		for (; block_offset < window_end; block_offset += 4, plane_i += 4, plane_q += 4) {
			uint32_t group_power = (uint32_t)(plane_i[0] * plane_i[0] + plane_q[0] * plane_q[0]) << 11;

			if (!init) {
				savg = group_power;
				init = true;
			} else {
				savg = (uint32_t)((int32_t)savg + (((int32_t)(group_power - savg)) >> SQ_SHIFT));
			}
			if (savg >= thr) {
				demod->savg = savg;
				demod->s_init = 1;
				demod->f = input->base + (uint32_t)block_offset + 1U;
				return true;
			}
		}
	}
	demod->savg = savg;
	demod->s_init = init;
	demod->f = input->base + (uint32_t)block_offset - 3U;
	return false;
}

UBT_HOT(CHUNK, gfsk_demod_push)
size_t gfsk_demod_push(struct gfsk_demod *demod, const int8_t *i, const int8_t *q, size_t count,
		       struct gfsk_sym *out, size_t out_cap)
{
	struct emit emitter = {.out = out, .cap = out_cap, .n = 0};
	const struct in input = {
		.i = i,
		.q = q,
		.base = demod->n,
		.end = demod->n + (uint32_t)count,
		.vec = ((((uintptr_t)i - demod->n) | ((uintptr_t)q - demod->n)) & 15U) == 0U,
	};

	/* The plane belongs to the previous push's input. */
	zp.zb = 0;
	zp.ze = 0;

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

			if (!closed_scan(demod, &input)) {
				break;
			}
			/* Replay the pre-roll through the full path. */
			trig = demod->f;
			front_start(demod, &input, trig - GFSK_PRE_SAMPLES);
			demod->open = 1;
			demod->replay_end = trig;
			demod->hold_cnt = demod->hold;
		} else if (!demod->front_ok) {
			front_start(demod, &input, align_up4(demod->f));
		}
		PROF_T(t3);
#ifdef GFSK_PROF
		uint32_t f_before = demod->f;
#endif
		bool closed = front_run(demod, &input, &emitter);

		PROF_ADD(front, t3);
#ifdef GFSK_PROF
		gfsk_prof.open += demod->f - f_before;
		gfsk_prof.opens += closed ? 1U : 0U;
#endif
		if (!closed) {
			break;
		}
		flush_pending(demod, &emitter);
		demod->open = 0;
	}
	/* Samples of the input before the next push's base (the reference's history count). */
	demod->hist_n = (uint16_t)(demod->hist_n + count > GFSK_HIST_MAX ? GFSK_HIST_MAX : demod->hist_n + count);
	demod->n = input.end;
	return emitter.n;
}

uint32_t gfsk_demod_fir_check(uint32_t seed)
{
	uint32_t bad = 0;
#ifdef GFSK_PIE
	/* PSRAM: internal RAM is short, and the check is not timed. */
	static ESP_SDR_DATA(BULK, xi) int8_t xi[16U + ZP_LEN + 16U] __attribute__((aligned(16)));
	static ESP_SDR_DATA(BULK, xq) int8_t xq[16U + ZP_LEN + 16U] __attribute__((aligned(16)));
	static ESP_SDR_DATA(BULK, ci) int16_t ci[ZP_LEN], cq[ZP_LEN];
	static ESP_SDR_DATA(BULK, ce) int32_t ce[ZP_LEN];
	uint32_t rng_state = seed | 1U;

	for (unsigned int round = 0; round < 8U; round++) {
		/* The base a multiple of 16, as the vector unit needs the addresses. */
		struct in input = {.i = &xi[16], .q = &xq[16], .base = 4096U, .end = 4096U + ZP_LEN};

		for (size_t k = 0; k < sizeof(xi); k++) {
			rng_state = rng_state * 1664525U + 1013904223U;
			switch (round) {
			case 4: /* the extremes, anyhow */
				xi[k] = (rng_state >> 24) & 1U ? 127 : -128;
				xq[k] = (rng_state >> 25) & 1U ? 127 : -128;
				break;
			case 5: /* runs of the extremes, which reach |z| = 512 */
				xi[k] = (k & 8U) != 0U ? -128 : 127;
				xq[k] = ((k + 4U) & 8U) != 0U ? -128 : 127;
				break;
			default:
				xi[k] = (int8_t)(rng_state >> 24);
				xq[k] = (int8_t)(rng_state >> 16);
				break;
			}
		}
		input.vec = true;
		zp_fill(&input, input.base);
		zp_fill_e(&input);
		memcpy(ci, &zp.i[ZP_HEAD], sizeof(ci));
		memcpy(cq, &zp.q[ZP_HEAD], sizeof(cq));
		memcpy(ce, zp.e, sizeof(ce));
		input.vec = false;
		zp_fill(&input, input.base);
		zp_fill_e(&input);
		for (size_t k = 0; k < ZP_LEN; k++) {
			bad += (ci[k] != zp.i[ZP_HEAD + k] || cq[k] != zp.q[ZP_HEAD + k] ||
				(k >= 2U && ce[k] != zp.e[k])) ? 1U : 0U;
		}
	}
	zp.zb = 0;
	zp.ze = 0;
#else
	(void)seed;
#endif
	return bad;
}

uint32_t gfsk_demod_groups_check(uint32_t seed)
{
	uint32_t bad = 0;
#ifdef GFSK_PIE
	/* PSRAM: internal RAM is short, and the check is not timed. */
	static ESP_SDR_DATA(BULK, a) struct gfsk_demod a, b;
	/* Through a pointer: constant arguments make GCC clone it into IRAM. */
	static bool (*volatile fc)(struct gfsk_demod *) = groups_c;
	uint32_t rng_state = seed | 1U;

	for (unsigned int round = 0; round < 4000U; round++) {
		uint32_t scale;
		bool closing_c, closing_fast;

#define RND() (rng_state = rng_state * 1664525U + 1013904223U, rng_state ^ (rng_state >> 15))
		memset(&a, 0, sizeof(a));
		/* Group powers around the gate, near zero and up to the top of the range. */
		scale = 1U << (RND() % 32U);
		for (size_t k = 0; k < GFSK_PRING; k++) {
			a.pring[k] = (RND() & 7U) == 0U ? RND() : RND() % (scale | 1U);
		}
		for (size_t k = 0; k < GFSK_PRING; k++) {
			a.wring[k] = (uint8_t)RND();
		}
		a.mod = (uint8_t)(RND() & 1U);
		a.always = (uint8_t)((RND() & 3U) == 0U);
		a.pwr_thr = (uint8_t)((RND() & 1U) != 0U ? 0U : RND());
		a.hold = (uint16_t)(RND() % 40U);
		a.hold_cnt = (uint16_t)(RND() % 40U);
		a.s_close = RND() % (scale | 1U);
		a.lg = RND() & ~3U;
		a.f = a.lg + RND() % 160U;
		a.replay_end = a.lg + RND() % 64U - 32U;
		a.savg = RND() % (scale | 1U);
		a.floor = (RND() & 3U) == 0U ? 0U : RND() % (scale | 1U);
		a.s_gate = (RND() & 7U) == 0U ? UINT32_MAX : RND() % (scale | 1U);
		a.s_init = (uint8_t)((RND() & 7U) != 0U);
		a.run = (uint8_t)((RND() & 7U) == 0U ? 250U + RND() % 6U : RND() % 4U);
		a.off = (uint8_t)((RND() & 7U) == 0U ? 250U + RND() % 6U : RND() % 12U);
		a.pw_c = (uint8_t)RND();
		a.pend = RND();
		a.sbase = RND() % (scale | 1U);
		a.edge = RND();
		a.ph = (uint8_t)(RND() & 3U);
		a.seeded = (uint8_t)(RND() & 1U);
		a.cur = a.lg + RND() % 64U - 48U;
		a.cur_valid = (uint8_t)(RND() & 1U);
		a.sliced = (uint8_t)(RND() & 1U);
#undef RND
		memcpy(&b, &a, sizeof(a));
		closing_c = fc(&a);
		closing_fast = gfsk_groups_fast(&b) != 0;
		if (closing_c != closing_fast || memcmp(&a, &b, sizeof(a)) != 0) {
			bad++;
		}
	}
#else
	(void)seed;
#endif
	return bad;
}

uint32_t gfsk_demod_slice_check(uint32_t seed)
{
	uint32_t bad = 0;
#ifdef GFSK_PIE
	/* PSRAM: internal RAM is short, and the check is not timed. */
	static ESP_SDR_DATA(BULK, a) struct gfsk_demod a, b;
	static ESP_SDR_DATA(BULK, oa) struct gfsk_sym oa[24], ob[24];
	static void (*volatile fc)(struct gfsk_demod *, struct emit *, uint32_t, bool) = slice_c;
	static void (*volatile fb)(struct gfsk_demod *, struct emit *, uint32_t, bool) = slice_batch;
	uint32_t rng_state = seed | 1U;

	for (unsigned int round = 0; round < 4000U; round++) {
		struct emit emit_a = {.out = oa}, eb = {.out = ob};
		uint32_t last;

#define RND() (rng_state = rng_state * 1664525U + 1013904223U, rng_state ^ (rng_state >> 15))
		memset(&a, 0, sizeof(a));
		for (size_t k = 0; k < GFSK_RING; k++) {
			/* Window sums anywhere, and some that wrap the 32 bits of the running sum. */
			a.cring[k] = (round & 1U) != 0U ? RND() : RND() % 4096U - 2048U;
		}
		for (size_t k = 0; k < GFSK_PRING; k++) {
			a.wring[k] = (uint8_t)RND();
			/* The group powers the acquisition reads: a burst's rise somewhere. */
			uint32_t span = (RND() & 1U) != 0U ? 4096U : 65536U;

			a.pring[k] = RND() % span;
		}
		a.seeded = (uint8_t)((round & 4U) == 0U);
		a.cur = RND();
		a.edge = a.cur + RND() % 96U - 24U;
		a.start = a.edge - RND() % 64U;
		a.mod = (uint8_t)(RND() & 1U);
		a.ph = (uint8_t)(RND() & 3U);
		a.m0 = (int32_t)(RND() % 4096U) - 2048;
		a.m1 = (int32_t)(RND() % 4096U) - 2048;
		if ((round & 2U) != 0U) {
			a.m0 = (int32_t)RND();
			a.m1 = (int32_t)RND();
		}
		a.el_cnt = (uint8_t)(RND() % 40U);
		a.el_e = (int32_t)(RND() % 2048U) - 1024;
		a.el_a = RND() % 4096U;
		a.sliced = (uint8_t)(RND() & 1U);
		emit_a.cap = RND() % 25U;
		eb.cap = emit_a.cap;
		emit_a.n = eb.n = emit_a.cap != 0U ? RND() % emit_a.cap : 0U;
		last = a.cur + RND() % 80U - 8U;
		memcpy(&b, &a, sizeof(a));
		memset(oa, 0, sizeof(oa));
		memset(ob, 0, sizeof(ob));
		/* Through pointers: constant arguments make GCC clone the slicers into IRAM again. */
		fc(&a, &emit_a, last, true);
		fb(&b, &eb, last, true);
#undef RND
		if (memcmp(&a, &b, sizeof(a)) != 0 || emit_a.n != eb.n ||
		    memcmp(oa, ob, sizeof(oa)) != 0) {
			bad++;
		}
	}
#else
	(void)seed;
#endif
	return bad;
}

size_t gfsk_demod_flush(struct gfsk_demod *demod, struct gfsk_sym *out, size_t out_cap)
{
	struct emit emitter = {.out = out, .cap = out_cap, .n = 0};

	if (demod->open && demod->front_ok) {
		flush_pending(demod, &emitter);
		demod->front_ok = 0;
		demod->f = demod->n;
	}
	return emitter.n;
}

void gfsk_demod_gap(struct gfsk_demod *demod, uint32_t n_lost)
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
