/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Fixed-point polyphase channelizer and burst detector on quads (esdr_pfbq.h).
 *
 * The bank is esdr_pfb.h's, as the tests' float reference tests/common/src/esdr_pfb_ref.c
 * computes it (see there for the split into branch sums and a DFT), here for the four frames of
 * a quad at once: a vector of 8 int16 holds one complex value of each frame, so that every step
 * of the FFT is the scalar algorithm on vectors.
 *
 * Branch sums: for the frame with newest pair N and the branches r = 4 g .. 4 g + 3, tap p
 * reads the pairs N - 4 g - 3 - p M .. N - 4 g - p M, four consecutive pairs of the history: one
 * vector, against a vector of the four branches' taps (each twice, for I and Q), T multiply-adds
 * into the 40-bit accumulators. Frames are D apart and M is a multiple of 4, so with pair i at
 * a history position of i + 3 mod 4 the loads of frames 0 and 2 are aligned, and those of frames
 * 1 and 3 when D is a multiple of 4 too; for M = 20 (D = 10) they are 8 bytes off, which the
 * PIE kernels allow (esdr_pfbq_pie_on()) at 3 to 4 cycles a load. The four frames' vectors are
 * transposed (lanes become frames) and stored at their branches' FFT input positions.
 *
 * DFT: every frame uses an even frame's input order ((M - r) mod M, digit reversed); an odd
 * frame's channel k then comes out (-1)^k times its value, which a pass over the odd channels
 * undoes.
 *
 * The C kernels here are the reference: each step is the arithmetic of the PIE instruction that
 * does it in esdr_pfbq_pie.S (exact products and sums, shifts that floor, saturation to int16),
 * so both compute the same values.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/toolchain.h>

#include <esp_sdr/esp_sdr_dsp.h>

#include "esdr_pfb_impl.h"
#include <esp_sdr/esdr_pfbq.h>

#define ALIGN16(x) (((x) + 15U) & ~(size_t)15U)

/* int16 in a vector: 4 frames, I and Q. */
#define VEC 8U

/* thr[] of a channel open or learning: below any power, the channel takes the slow path. */
#define THR_SLOW -1.0f

/* The power kernel's sums are shifted down by this much to fit 32 bits (4 quads). */
#define POWER_SHIFT 6U

/* Radix-5 butterfly constants, Q14, in the lanes the kernels select: 1, cos(tau / 5),
 * cos(2 tau / 5), sin(tau / 5), sin(2 tau / 5), their negatives; its rounding addend; -j, Q15.
 */
enum { K5_ONE, K5_C1, K5_C2, K5_S1, K5_S2, K5_NS1, K5_NS2 };
#define R5_SHIFT 14U

struct consts {
	int16_t k5[VEC], r5[VEC], j[VEC], sign[VEC];
};

static const struct consts kc __attribute__((aligned(16))) = {
	.k5 = {16384, 5063, -13255, 15582, 9630, -15582, -9630, 0},
	.r5 = {8192, 8192, 8192, 8192, 8192, 8192, 8192, 8192},
	.j = {0, -32768, 0, -32768, 0, -32768, 0, -32768},
	.sign = {1, 1, -1, -1, 1, 1, -1, -1},
};

/* ---- kernels ---- */

/* Arguments of the branch kernel; esdr_pfbq_pie.S reads them at these offsets (ILP32). */
struct bk_args {
	const int16_t *x0;
	int16_t *work;
	const int16_t *taps;
	const uint16_t *off;
	const int16_t *rnd;
	int32_t dstep, tstep;
	uint32_t groups, t, sh;
};

struct esdr_pfbq_kern {
	/* pairs int8 pairs to int16: item * kv[0] + kv[8] (I) or kv[9] (Q). */
	void (*conv)(int16_t *dst, const int8_t *src, uint32_t pairs, const int16_t *kv);
	void (*branch)(const struct bk_args *a);
	/* First FFT stages of radix 5 and 4: n butterflies of consecutive vectors, src to dst. */
	void (*r5)(int16_t *dst, const int16_t *src, uint32_t n, const struct consts *c);
	void (*r4f)(int16_t *dst, const int16_t *src, uint32_t n, const struct consts *c);
	/* Later stages in place: span vectors apart, twiddles per column j = 1 .. span - 1. */
	void (*r4)(int16_t *buf, uint32_t m, uint32_t span, const int16_t *tw,
		   const struct consts *c);
	void (*r2)(int16_t *buf, uint32_t m, uint32_t span, const int16_t *tw);
	/* The last stage, one group (span = M / radix). */
	void (*r4l)(int16_t *buf, uint32_t span, const int16_t *tw, const struct consts *c);
	void (*r2l)(int16_t *buf, uint32_t span, const int16_t *tw);
	/* Odd channels' odd frames negated. */
	void (*flip)(int16_t *buf, uint32_t m, const struct consts *c);
	/* pw[k]: channel k's I^2 + Q^2 over the four quads, >> POWER_SHIFT, saturated. */
	void (*power4)(const int16_t *const *q, uint32_t m, uint32_t *pw);
	/* n16 vectors from src down to dst (dst <= src), ascending: the history's slide. */
	void (*move)(int16_t *dst, const int16_t *src, uint32_t n16);
};

static inline int16_t sat16(int64_t value)
{
	return (int16_t)(value > INT16_MAX ? INT16_MAX : value < INT16_MIN ? INT16_MIN : value);
}

/* v >> s rounding down, as the PIE shifts do (C leaves >> of negatives to the compiler). */
static inline int64_t asr(int64_t value, unsigned int shift)
{
	return value >= 0 ? value >> shift : -(int64_t)((uint64_t)(-(value + 1)) >> shift) - 1;
}

static void conv_c(int16_t *dst, const int8_t *src, uint32_t pairs, const int16_t *conv_vec)
{
	for (uint32_t i = 0; i < 2U * pairs; i++) {
		dst[i] = sat16((int32_t)sat16((int32_t)src[i] * conv_vec[0]) + conv_vec[8U + (i & 1U)]);
	}
}

/* The taps' multiply-accumulate of one quad, one lane per int16 of a vector. */
static ALWAYS_INLINE void branch_mac(int64_t acc[VEC], const int16_t *tap_vec,
				     const int16_t *sample_vec, uint32_t taps, ptrdiff_t tap_stride)
{
	for (uint32_t tap_index = 0; tap_index < taps; tap_index++, tap_vec += VEC) {
		for (unsigned int i = 0; i < VEC; i++) {
			acc[i] += (int32_t)tap_vec[i] * sample_vec[i];
		}
		sample_vec += tap_stride;
	}
}

static void branch_c(const struct bk_args *args)
{
	const ptrdiff_t quad_stride = args->dstep / 2, tap_stride = args->tstep / 2;

	for (uint32_t group = 0; group < args->groups; group++) {
		for (unsigned int q = 0; q < 4U; q++) {
			const int16_t *sample_vec =
				args->x0 + (ptrdiff_t)q * quad_stride - 8 * (ptrdiff_t)group;
			const int16_t *tap_vec = args->taps + (size_t)group * args->t * VEC;
			int64_t acc[VEC];

			for (unsigned int i = 0; i < VEC; i++) {
				acc[i] = args->rnd[i];
			}
			branch_mac(acc, tap_vec, sample_vec, args->t, tap_stride);
			for (unsigned int j = 0; j < 4U; j++) {
				int16_t *out_pair = args->work + args->off[4U * group + j] / 2U + 2U * q;

				out_pair[0] = sat16(asr(acc[2U * j], args->sh));
				out_pair[1] = sat16(asr(acc[2U * j + 1U], args->sh));
			}
		}
	}
}

static void v_add(int16_t *dst, const int16_t *lhs, const int16_t *rhs)
{
	for (unsigned int i = 0; i < VEC; i++) {
		dst[i] = sat16((int32_t)lhs[i] + rhs[i]);
	}
}

static void v_sub(int16_t *dst, const int16_t *lhs, const int16_t *rhs)
{
	for (unsigned int i = 0; i < VEC; i++) {
		dst[i] = sat16((int32_t)lhs[i] - rhs[i]);
	}
}

/* d = a b per complex lane, b in Q15 (the cmul's two halves at SAR 15). */
static void v_cmul(int16_t *dst, const int16_t *lhs, const int16_t *rhs)
{
	int16_t out_vec[VEC];

	for (unsigned int lane = 0; lane < VEC; lane += 2U) {
		int64_t lhs_re = lhs[lane], lhs_im = lhs[lane + 1U], rhs_re = rhs[lane], rhs_im = rhs[lane + 1U];

		out_vec[lane] = sat16(asr(lhs_re * rhs_re - lhs_im * rhs_im, 15U));
		out_vec[lane + 1U] = sat16(asr(lhs_re * rhs_im + lhs_im * rhs_re, 15U));
	}
	memcpy(dst, out_vec, sizeof(out_vec));
}

/*
 * Radix 4: X0 = even_sum + odd_sum, X2 = even_sum - odd_sum, X1 = even_diff - j odd_diff,
 * X3 = even_diff + j odd_diff (even = leg0 +/- rot2, odd = rot1 +/- rot3).
 */
static void bf4_c(int16_t *leg0, int16_t *leg1, int16_t *leg2, int16_t *leg3,
		  const int16_t *twiddles, const struct consts *kconsts)
{
	int16_t rot1[VEC], rot2[VEC], rot3[VEC], even_sum[VEC], even_diff[VEC], odd_sum[VEC], odd_diff[VEC];

	memcpy(rot1, leg1, sizeof(rot1));
	memcpy(rot2, leg2, sizeof(rot2));
	memcpy(rot3, leg3, sizeof(rot3));
	if (twiddles != NULL) {
		v_cmul(rot1, rot1, twiddles);
		v_cmul(rot2, rot2, twiddles + VEC);
		v_cmul(rot3, rot3, twiddles + 2U * VEC);
	}
	v_add(even_sum, leg0, rot2);
	v_sub(even_diff, leg0, rot2);
	v_add(odd_sum, rot1, rot3);
	v_sub(odd_diff, rot1, rot3);
	v_cmul(odd_diff, odd_diff, kconsts->j);
	v_add(leg0, even_sum, odd_sum);
	v_sub(leg2, even_sum, odd_sum);
	v_add(leg1, even_diff, odd_diff);
	v_sub(leg3, even_diff, odd_diff);
}

static void r4f_c(int16_t *dst, const int16_t *src, uint32_t butterflies, const struct consts *kconsts)
{
	for (uint32_t bfly = 0; bfly < butterflies; bfly++, src += 4U * VEC, dst += 4U * VEC) {
		memmove(dst, src, 4U * VEC * sizeof(int16_t));
		bf4_c(dst, dst + VEC, dst + 2U * VEC, dst + 3U * VEC, NULL, kconsts);
	}
}

static void r4_c(int16_t *buf, uint32_t channels, uint32_t span, const int16_t *twiddles,
		 const struct consts *kconsts)
{
	const size_t stride = (size_t)span * VEC;

	for (uint32_t j = 0; j < span; j++) {
		const int16_t *col_tw = j == 0U ? NULL : twiddles + (size_t)(j - 1U) * 3U * VEC;

		for (uint32_t group = j; group < channels; group += 4U * span) {
			int16_t *group_ptr = buf + (size_t)group * VEC;

			bf4_c(group_ptr, group_ptr + stride, group_ptr + 2U * stride, group_ptr + 3U * stride, col_tw, kconsts);
		}
	}
}

static void r2_c(int16_t *buf, uint32_t channels, uint32_t span, const int16_t *twiddles)
{
	const size_t stride = (size_t)span * VEC;

	for (uint32_t j = 0; j < span; j++) {
		for (uint32_t group = j; group < channels; group += 2U * span) {
			int16_t *group_ptr = buf + (size_t)group * VEC, scratch_vec[VEC];

			memcpy(scratch_vec, group_ptr + stride, sizeof(scratch_vec));
			if (j != 0U) {
				v_cmul(scratch_vec, scratch_vec, twiddles + (size_t)(j - 1U) * VEC);
			}
			v_sub(group_ptr + stride, group_ptr, scratch_vec);
			v_add(group_ptr, group_ptr, scratch_vec);
		}
	}
}

/* One output lane of a radix-5 butterfly: the five products summed exactly, rounded once. */
static inline int16_t r5_lane(const struct consts *kconsts, int16_t in0, int16_t sum14, int sum14_coef, int16_t sum23,
			      int sum23_coef, int16_t rot14, int rot14_coef, int16_t rot23, int rot23_coef)
{
	int64_t acc = kconsts->r5[0];

	acc += (int32_t)in0 * kconsts->k5[K5_ONE];
	acc += (int32_t)sum14 * kconsts->k5[sum14_coef];
	acc += (int32_t)sum23 * kconsts->k5[sum23_coef];
	acc += (int32_t)rot14 * kconsts->k5[rot14_coef];
	acc += (int32_t)rot23 * kconsts->k5[rot23_coef];
	return sat16(asr(acc, R5_SHIFT));
}

/*
 * Radix 5 (esdr_pfb_ref.c's bfly5): with sum14, diff14 = a1 +/- a4, sum23, diff23 = a2 +/- a3
 * and rot14, rot23 = -j diff14, -j diff23 (in0 = a0): X1, X4 = in0 + C1 sum14 + C2 sum23 +/-
 * (S1 rot14 + S2 rot23), X2, X3 = in0 + C2 sum14 + C1 sum23 +/- (S2 rot14 - S1 rot23).
 */
static void r5_c(int16_t *dst, const int16_t *src, uint32_t butterflies, const struct consts *kconsts)
{
	for (uint32_t bfly = 0; bfly < butterflies; bfly++, src += 5U * VEC, dst += 5U * VEC) {
		const int16_t *in0 = src;
		int16_t sum14[VEC], diff14[VEC], sum23[VEC], diff23[VEC], dc_out[VEC];

		v_add(sum14, src + VEC, src + 4U * VEC);
		v_sub(diff14, src + VEC, src + 4U * VEC);
		v_add(sum23, src + 2U * VEC, src + 3U * VEC);
		v_sub(diff23, src + 2U * VEC, src + 3U * VEC);
		v_cmul(diff14, diff14, kconsts->j);
		v_cmul(diff23, diff23, kconsts->j);
		v_add(dc_out, in0, sum14);
		v_add(dc_out, dc_out, sum23);
		for (unsigned int i = 0; i < VEC; i++) {
			int16_t out1 = r5_lane(kconsts, in0[i], sum14[i], K5_C1, sum23[i], K5_C2, diff14[i], K5_S1, diff23[i],
					     K5_S2);
			int16_t out4 = r5_lane(kconsts, in0[i], sum14[i], K5_C1, sum23[i], K5_C2, diff14[i], K5_NS1,
					     diff23[i], K5_NS2);
			int16_t out2 = r5_lane(kconsts, in0[i], sum14[i], K5_C2, sum23[i], K5_C1, diff14[i], K5_S2, diff23[i],
					     K5_NS1);
			int16_t out3 = r5_lane(kconsts, in0[i], sum14[i], K5_C2, sum23[i], K5_C1, diff14[i], K5_NS2,
					     diff23[i], K5_S1);

			dst[VEC + i] = out1;
			dst[4U * VEC + i] = out4;
			dst[2U * VEC + i] = out2;
			dst[3U * VEC + i] = out3;
		}
		memcpy(dst, dc_out, sizeof(dc_out));
	}
}

static void flip_c(int16_t *buf, uint32_t channels, const struct consts *kconsts)
{
	for (uint32_t k = 1; k < channels; k += 2U) {
		int16_t *vec = buf + (size_t)k * VEC;

		for (unsigned int i = 0; i < VEC; i++) {
			vec[i] = sat16((int32_t)vec[i] * kconsts->sign[i]);
		}
	}
}

static void power4_c(const int16_t *const *q, uint32_t channels, uint32_t *power)
{
	for (uint32_t k = 0; k < channels; k++) {
		int64_t acc = 0;

		for (unsigned int j = 0; j < 4U; j++) {
			const int16_t *vec = q[j] + (size_t)k * VEC;

			for (unsigned int i = 0; i < VEC; i++) {
				acc += (int32_t)vec[i] * vec[i];
			}
		}
		acc = asr(acc, POWER_SHIFT);
		power[k] = acc > INT32_MAX ? (uint32_t)INT32_MAX : (uint32_t)acc;
	}
}

static void r4l_c(int16_t *buf, uint32_t span, const int16_t *twiddles, const struct consts *kconsts)
{
	r4_c(buf, 4U * span, span, twiddles, kconsts);
}

static void r2l_c(int16_t *buf, uint32_t span, const int16_t *twiddles)
{
	r2_c(buf, 2U * span, span, twiddles);
}

static void move_c(int16_t *dst, const int16_t *src, uint32_t n16)
{
	memmove(dst, src, (size_t)n16 * VEC * sizeof(int16_t));
}

static const struct esdr_pfbq_kern kern_c = {
	.conv = conv_c,
	.branch = branch_c,
	.r5 = r5_c,
	.r4f = r4f_c,
	.r4 = r4_c,
	.r2 = r2_c,
	.r4l = r4l_c,
	.r2l = r2l_c,
	.flip = flip_c,
	.power4 = power4_c,
	.move = move_c,
};

#if defined(ESDR_PFBQ_PIE)
/* esdr_pfbq_pie.S */
void esdr_pfbq_pie_conv(int16_t *dst, const int8_t *src, uint32_t pairs, const int16_t *kv);
void esdr_pfbq_pie_branch(const struct bk_args *a);
void esdr_pfbq_pie_r5(int16_t *dst, const int16_t *src, uint32_t n, const struct consts *c);
void esdr_pfbq_pie_r4f(int16_t *dst, const int16_t *src, uint32_t n, const struct consts *c);
void esdr_pfbq_pie_r4(int16_t *buf, uint32_t m, uint32_t span, const int16_t *tw,
		      const struct consts *c);
void esdr_pfbq_pie_r2(int16_t *buf, uint32_t m, uint32_t span, const int16_t *tw);
void esdr_pfbq_pie_r4l(int16_t *buf, uint32_t span, const int16_t *tw, const struct consts *c);
void esdr_pfbq_pie_r2l(int16_t *buf, uint32_t span, const int16_t *tw);
void esdr_pfbq_pie_flip(int16_t *buf, uint32_t m, const struct consts *c);
void esdr_pfbq_pie_power4(const int16_t *const *q, uint32_t m, uint32_t *pw);
void esdr_pfbq_pie_move(int16_t *dst, const int16_t *src, uint32_t n16);

/* PIE and the hardware loops on for this core, unaligned vector access allowed. */
void esdr_pfbq_pie_on(void);

static const struct esdr_pfbq_kern kern_pie = {
	.conv = esdr_pfbq_pie_conv,
	.branch = esdr_pfbq_pie_branch,
	.r5 = esdr_pfbq_pie_r5,
	.r4f = esdr_pfbq_pie_r4f,
	.r4 = esdr_pfbq_pie_r4,
	.r2 = esdr_pfbq_pie_r2,
	.r4l = esdr_pfbq_pie_r4l,
	.r2l = esdr_pfbq_pie_r2l,
	.flip = esdr_pfbq_pie_flip,
	.power4 = esdr_pfbq_pie_power4,
	.move = esdr_pfbq_pie_move,
};
#define KERN (&kern_pie)
#else
#define KERN (&kern_c)
#endif

bool esdr_pfbq_pie(void)
{
	return KERN != &kern_c;
}

void esdr_pfbq_core_init(void)
{
#if defined(ESDR_PFBQ_PIE)
	esdr_pfbq_pie_on();
#endif
}

int esdr_pfbq_kernels(struct esdr_pfbq *pfb, bool pie)
{
	if (pie && !esdr_pfbq_pie()) {
		return -ENOTSUP;
	}
	pfb->k = pie ? KERN : &kern_c;
	return 0;
}

/* ---- set-up ---- */

struct layout {
	size_t taps, hist, work, ring, tw, off, rnd, total;
	uint32_t cap;
};

static bool check_cfg(const struct esdr_pfbq_cfg *cfg, unsigned int *taps_per_branch, uint8_t radix[4],
		      unsigned int *stages)
{
	*taps_per_branch = cfg->taps != 0U ? cfg->taps : ESDR_PFB_T_DEFAULT;
	*stages = esdr_pfb_plan(cfg->channels, radix);
	return *stages != 0U && *taps_per_branch % 4U == 0U && *taps_per_branch <= ESDR_PFBQ_T_MAX && cfg->stop_db >= 0.0f &&
	       cfg->gain >= 0.0f && (cfg->chunk == 0U || cfg->chunk >= 4U * cfg->channels) &&
	       cfg->chunk <= (1U << 24);
}

static bool get_layout(const struct esdr_pfbq_cfg *cfg, struct layout *layout)
{
	uint8_t radix[4];
	unsigned int taps_per_branch, stages;
	size_t channels, length_taps, hop_pairs, chunk, quads, twiddle_vecs = 0;

	if (cfg == NULL || !check_cfg(cfg, &taps_per_branch, radix, &stages)) {
		return false;
	}
	channels = cfg->channels;
	length_taps = channels * taps_per_branch;
	hop_pairs = channels / 2U;
	chunk = cfg->chunk != 0U ? cfg->chunk : 2U * length_taps;
	quads = cfg->quads != 0U ? cfg->quads : 1U;
	for (unsigned int stage = 0; stage < stages; stage++) {
		twiddle_vecs += esdr_pfb_tw_count(radix, stage);
	}
	/* A run's first quad reaches 4 D before its start; 3 pairs of alignment. */
	layout->cap = (uint32_t)(length_taps - 1U + 4U * hop_pairs + 3U + chunk);
	layout->taps = 0;
	layout->hist = layout->taps + ALIGN16(channels * taps_per_branch * 2U * sizeof(int16_t));
	/* A flush writes up to 4 D zeros past the fill; the prototype is designed in here. */
	layout->work = layout->hist + ALIGN16(2U * (layout->cap + 4U * hop_pairs) * sizeof(int16_t) + length_taps * sizeof(float));
	layout->ring = layout->work + channels * VEC * sizeof(int16_t);
	layout->tw = layout->ring + quads * channels * VEC * sizeof(int16_t);
	layout->off = layout->tw + twiddle_vecs * VEC * sizeof(int16_t);
	layout->rnd = layout->off + ALIGN16(channels * sizeof(uint16_t));
	layout->total = layout->rnd + VEC * sizeof(int16_t);
	return true;
}

size_t esdr_pfbq_mem_size(const struct esdr_pfbq_cfg *cfg)
{
	struct layout layout;

	return get_layout(cfg, &layout) ? layout.total + 16U : 0U;
}

static int16_t q15(double value)
{
	double scaled = floor(value * 32768.0 + 0.5);

	return (int16_t)(scaled > 32767.0 ? 32767 : scaled < -32768.0 ? -32768 : (int)scaled);
}

/* The largest scale up to 14 that keeps the taps in int16 (the rounding addend too), or -EINVAL. */
static int taps_scale_shift(const float *proto, unsigned int length_taps)
{
	float top = 0.0f;
	unsigned int tap_shift;

	for (unsigned int tap_index = 0; tap_index < length_taps; tap_index++) {
		top = fabsf(proto[tap_index]) > top ? fabsf(proto[tap_index]) : top;
	}
	for (tap_shift = 14U;
	     tap_shift > 0U && (double)top * (double)(1U << tap_shift) > 32767.0; tap_shift--) {
	}
	if ((double)top * (double)(1U << tap_shift) > 32767.0) {
		return -EINVAL;
	}
	return (int)tap_shift;
}

/* The taps in the branch kernel's order: groups of 4 channels, I and Q lanes alike. */
static void quantize_taps(struct esdr_pfbq *pfb, const float *proto, unsigned int tap_shift)
{
	for (unsigned int group = 0; group < pfb->m / 4U; group++) {
		for (unsigned int k = 0; k < pfb->t; k++) {
			int16_t *tap_vec = pfb->taps + (size_t)(group * pfb->t + k) * VEC;

			for (unsigned int j = 0; j < 4U; j++) {
				double scaled = (double)proto[4U * group + 3U - j + k * pfb->m] *
						(double)(1U << tap_shift);
				int16_t tap = (int16_t)floor(scaled + 0.5);

				tap_vec[2U * j] = tap;
				tap_vec[2U * j + 1U] = tap;
			}
		}
	}
}

/* One stage's twiddles (columns 1 .. span - 1, then 1 .. radix - 1), each replicated over the 4
 * frames; returns where the next stage starts.
 */
static int16_t *stage_twiddles(int16_t *twiddles, unsigned int span, unsigned int radix)
{
	const unsigned int stage_span = span * radix;

	for (unsigned int j = 1; j < span; j++) {
		for (unsigned int branch = 1; branch < radix; branch++) {
			double angle = -ESP_SDR_TAU * (double)((branch * j) % stage_span) / (double)stage_span;
			int16_t cos_q15 = q15(cos(angle)), sin_q15 = q15(sin(angle));

			for (unsigned int i = 0; i < VEC; i += 2U) {
				twiddles[i] = cos_q15;
				twiddles[i + 1U] = sin_q15;
			}
			twiddles += VEC;
		}
	}
	return twiddles;
}

/* Twiddles of the stages after the first, each stage's start in tws[]. */
static void init_twiddles(struct esdr_pfbq *pfb)
{
	int16_t *twiddles = pfb->tw;

	for (unsigned int stage = 0, span = 1; stage < pfb->stages;
	     span *= pfb->radix[stage], stage++) {
		pfb->tws[stage] = twiddles;
		twiddles = stage_twiddles(twiddles, span, pfb->radix[stage]);
	}
}

/* Where each channel's FFT output lands in the work vectors (digit reversal). */
static void init_offsets(struct esdr_pfbq *pfb)
{
	for (unsigned int group = 0; group < pfb->m / 4U; group++) {
		for (unsigned int j = 0; j < 4U; j++) {
			unsigned int channel = 4U * group + 3U - j;
			unsigned int pos = esdr_pfb_digit_rev(pfb->radix, pfb->stages,
							      (pfb->m - channel) % pfb->m);

			pfb->off[4U * group + j] = (uint16_t)(pos * VEC * sizeof(int16_t));
		}
	}
}

int esdr_pfbq_init(struct esdr_pfbq *pfb, const struct esdr_pfbq_cfg *cfg, void *mem, size_t len)
{
	struct layout layout;
	unsigned int taps_per_branch, stages;
	uint8_t *base;
	float *proto;
	int tap_shift;

	if (pfb == NULL || mem == NULL || ((uintptr_t)mem & 3U) != 0U ||
	    !get_layout(cfg, &layout)) {
		return -EINVAL;
	}
	base = (uint8_t *)ALIGN16((uintptr_t)mem);
	if ((size_t)(base - (uint8_t *)mem) + layout.total > len) {
		return -ENOMEM;
	}
	memset(pfb, 0, sizeof(*pfb));
	(void)check_cfg(cfg, &taps_per_branch, pfb->radix, &stages);
	pfb->stages = (uint8_t)stages;
	pfb->m = cfg->channels;
	pfb->d = (uint16_t)(pfb->m / 2U);
	pfb->t = (uint16_t)taps_per_branch;
	pfb->l = (uint16_t)(pfb->m * taps_per_branch);
	pfb->quads = cfg->quads != 0U ? cfg->quads : 1U;
	pfb->cap = layout.cap;
	pfb->taps = (int16_t *)(base + layout.taps);
	pfb->hist = (int16_t *)(base + layout.hist);
	pfb->work = (int16_t *)(base + layout.work);
	pfb->ring = (int16_t *)(base + layout.ring);
	pfb->tw = (int16_t *)(base + layout.tw);
	pfb->off = (uint16_t *)(base + layout.off);

	/* The prototype, in the history's room (scratch until the first push). */
	proto = (float *)(void *)(pfb->hist + 2U * (pfb->cap + 4U * pfb->d));
	esdr_pfb_proto(proto, pfb->m, taps_per_branch, cfg->stop_db != 0.0f ? cfg->stop_db : 60.0f,
		       cfg->gain != 0.0f ? cfg->gain : 1.0f);
	tap_shift = taps_scale_shift(proto, pfb->l);
	if (tap_shift < 0) {
		return tap_shift;
	}
	pfb->sh = (uint8_t)(tap_shift + 1U);
	quantize_taps(pfb, proto, (unsigned int)tap_shift);
	pfb->rnd = (int16_t *)(base + layout.rnd);
	for (unsigned int i = 0; i < VEC; i++) {
		pfb->rnd[i] = (int16_t)(1U << (pfb->sh - 1U));
	}
	init_twiddles(pfb);
	init_offsets(pfb);
#if defined(ESDR_PFBQ_PIE)
	esdr_pfbq_pie_on();
#endif
	pfb->k = KERN;
	return 0;
}

int16_t esdr_pfbq_tap(const struct esdr_pfbq *pfb, unsigned int tap_index)
{
	unsigned int channel = tap_index % pfb->m, k = tap_index / pfb->m;

	if (tap_index >= pfb->l) {
		return 0;
	}
	return pfb->taps[(size_t)((channel / 4U) * pfb->t + k) * VEC + 2U * (3U - channel % 4U)];
}

unsigned int esdr_pfbq_qt(const struct esdr_pfbq *pfb)
{
	return pfb->sh - 1U;
}

void esdr_pfbq_reset(struct esdr_pfbq *pfb)
{
	pfb->live = false;
}

/* ---- running ---- */

#if defined(ESDR_PFBQ_PROFILE)
/* Cycles in the branch sums, the FFTs, the conversion, the detector's block powers and its
 * decisions (callbacks included); the app supplies the clock.
 */
uint64_t esdr_pfbq_prof[5];
#define PROF_START() uint64_t prof_t = esdr_pfbq_now()
#define PROF_END(k)  (esdr_pfbq_prof[k] += esdr_pfbq_now() - prof_t)
#else
#define PROF_START() do { } while (0)
#define PROF_END(k)  do { } while (0)
#endif

/* The FFT of the branch sums in work into @p out, natural order, odd frames' signs undone. */
static void fft(const struct esdr_pfbq *pfb, int16_t *out)
{
	const struct esdr_pfbq_kern *k = pfb->k;
	unsigned int span = pfb->radix[0];

	if (pfb->radix[0] == 5U) {
		k->r5(out, pfb->work, pfb->m / 5U, &kc);
	} else {
		k->r4f(out, pfb->work, pfb->m / 4U, &kc);
	}
	for (unsigned int stage = 1; stage < pfb->stages; span *= pfb->radix[stage], stage++) {
		const bool last = stage + 1U == pfb->stages;

		if (pfb->radix[stage] == 4U) {
			if (last) {
				k->r4l(out, span, pfb->tws[stage], &kc);
			} else {
				k->r4(out, pfb->m, span, pfb->tws[stage], &kc);
			}
		} else if (last) {
			k->r2l(out, span, pfb->tws[stage]);
		} else {
			k->r2(out, pfb->m, span, pfb->tws[stage]);
		}
	}
	k->flip(out, pfb->m, &kc);
}

/* The quad nq: its frames' windows are in the history (or the zeros a flush put after it). */
static void quad(struct esdr_pfbq *pfb, esdr_pfbq_quad_cb callback, void *user)
{
	const uint8_t valid = (uint8_t)(~pfb->inval & 0xFU);
	const uint8_t complete = (uint8_t)(valid & ~pfb->incompl & 0xFU);
	const uint64_t first_frame = pfb->nq;

	pfb->nq += ESDR_PFBQ_FRAMES;
	pfb->inval >>= ESDR_PFBQ_FRAMES;
	pfb->incompl >>= ESDR_PFBQ_FRAMES;
	if (valid == 0U) {
		/* All in a gap: nothing to send. */
		return;
	}

	/* Position of pair first_frame D: fill less the pairs from it to next (fewer than 4 D past it). */
	const uint32_t pos = (uint32_t)((int64_t)pfb->fill - (int64_t)(pfb->next - first_frame * pfb->d));
	int16_t *out = pfb->ring + (size_t)pfb->slot * pfb->m * VEC;
	const struct bk_args args = {
		.x0 = pfb->hist + 2U * (pos - 3U),
		.work = pfb->work,
		.taps = pfb->taps,
		.off = pfb->off,
		.rnd = pfb->rnd,
		.dstep = 4 * (int32_t)pfb->d,
		.tstep = -4 * (int32_t)pfb->m,
		.groups = pfb->m / 4U,
		.t = pfb->t,
		.sh = pfb->sh,
	};

	{
		PROF_START();
		pfb->k->branch(&args);
		PROF_END(0);
	}
	{
		PROF_START();
		fft(pfb, out);
		PROF_END(1);
	}
	pfb->slot = (uint16_t)(pfb->slot + 1U == pfb->quads ? 0U : pfb->slot + 1U);
	if (callback != NULL) {
		callback(first_frame, out, valid, complete, user);
	}
}

/* The quads whose last frame's newest pair is in the history. */
static int produce(struct esdr_pfbq *pfb, esdr_pfbq_quad_cb callback, void *user)
{
	int quads_made = 0;

	while ((pfb->nq + 3U) * pfb->d < pfb->next) {
		quad(pfb, callback, user);
		quads_made++;
	}
	return quads_made;
}

/*
 * Keeps the window of the next quad: pairs from nq D - L + 1, positions moved by 4 pairs (whole
 * vectors, the last one past the fill too: the room after it is free).
 */
static void slide(struct esdr_pfbq *pfb)
{
	const uint32_t keep = (uint32_t)(pfb->next + pfb->l - 1U - pfb->nq * pfb->d);
	const uint32_t src = (pfb->fill - keep) & ~3U;

	pfb->k->move(pfb->hist, pfb->hist + 2U * src, (pfb->fill - src + 3U) / 4U);
	pfb->fill -= src;
}

/*
 * A new run from @p index: its first quad holds the first frame at or after it, the frames
 * before not valid; zeros from that quad's window on, placed so that pair i sits at a position
 * of i + 3 mod 4.
 */
static void start(struct esdr_pfbq *pfb, uint64_t index)
{
	const uint64_t first_frame = (index + pfb->d - 1U) / pfb->d;
	const uint64_t mfull = (index + pfb->l - 1U + pfb->d - 1U) / pfb->d;
	uint32_t zero_pairs, align_pairs;

	pfb->nq = first_frame - first_frame % ESDR_PFBQ_FRAMES;
	pfb->inval = (1ULL << (first_frame - pfb->nq)) - 1U;
	pfb->incompl = (1ULL << (mfull - pfb->nq)) - 1U;
	zero_pairs = (uint32_t)(index - pfb->nq * pfb->d) + pfb->l - 1U;
	align_pairs = ((uint32_t)(index & 3U) + 7U - (zero_pairs & 3U)) & 3U;
	memset(pfb->hist, 0, 2U * (align_pairs + zero_pairs) * sizeof(int16_t));
	pfb->fill = align_pairs + zero_pairs;
	pfb->next = index;
	pfb->live = true;
}

/* A gap shorter than L up to @p index: zeros; its frames not valid, those after not complete. */
static int fill_gap(struct esdr_pfbq *pfb, uint64_t index, esdr_pfbq_quad_cb callback, void *user)
{
	uint32_t gap_pairs = (uint32_t)(index - pfb->next);
	int quads_made = 0;

	for (uint64_t frame = (pfb->next + pfb->d - 1U) / pfb->d; frame * pfb->d < index + pfb->l - 1U; frame++) {
		uint64_t frame_bit = frame - pfb->nq;

		if (frame_bit < 64U) {
			pfb->incompl |= 1ULL << frame_bit;
			if (frame * pfb->d < index) {
				pfb->inval |= 1ULL << frame_bit;
			}
		}
	}
	while (gap_pairs > 0U) {
		uint32_t zero_pairs;

		if (pfb->fill == pfb->cap) {
			slide(pfb);
		}
		zero_pairs = pfb->cap - pfb->fill < gap_pairs ? pfb->cap - pfb->fill : gap_pairs;
		memset(pfb->hist + 2U * pfb->fill, 0, 2U * zero_pairs * sizeof(int16_t));
		pfb->fill += zero_pairs;
		pfb->next += zero_pairs;
		gap_pairs -= zero_pairs;
		quads_made += produce(pfb, callback, user);
	}
	return quads_made;
}

int esdr_pfbq_flush(struct esdr_pfbq *pfb, esdr_pfbq_quad_cb callback, void *user)
{
	uint32_t ext;

	if (!pfb->live || pfb->nq * pfb->d >= pfb->next) {
		return 0;
	}
	/* Zeros past the fill, up to the quad's last pair; the input will overwrite them. */
	ext = (uint32_t)((pfb->nq + 3U) * pfb->d + 1U - pfb->next);
	for (unsigned int q = 0; q < ESDR_PFBQ_FRAMES; q++) {
		if ((pfb->nq + q) * pfb->d >= pfb->next) {
			pfb->inval |= 1ULL << q;
		}
	}
	memset(pfb->hist + 2U * pfb->fill, 0, 2U * ext * sizeof(int16_t));
	quad(pfb, callback, user);
	return 1;
}

/* Twice the raw units: item * 2^(shift + 1) + 2^shift - 1 - 2 dc. */
static void kv_set(int16_t *conv_vec, unsigned int shift, int32_t dc_i, int32_t dc_q)
{
	const int32_t half = (int32_t)(1U << shift) - 1;

	for (unsigned int i = 0; i < VEC; i += 2U) {
		conv_vec[i] = (int16_t)(2U << shift);
		conv_vec[i + 1U] = (int16_t)(2U << shift);
		conv_vec[VEC + i] = sat16(half - 2 * (int64_t)dc_i);
		conv_vec[VEC + i + 1U] = sat16(half - 2 * (int64_t)dc_q);
	}
}

/* @p pairs pairs to the history at the fill: the kernel for whole aligned vectors, C for the ends. */
static void convert(struct esdr_pfbq *pfb, const int8_t *src, uint32_t pairs, const int16_t *conv_vec)
{
	int16_t *dst = pfb->hist + 2U * pfb->fill;
	uint32_t head = (uint32_t)((16U - ((uintptr_t)dst & 15U)) & 15U) / 4U, body;

	head = head < pairs ? head : pairs;
	conv_c(dst, src, head, conv_vec);
	dst += 2U * head;
	src += 2U * head;
	pairs -= head;
	body = pairs & ~7U;
	if (body != 0U) {
		pfb->k->conv(dst, src, body, conv_vec);
	}
	conv_c(dst + 2U * body, src + 2U * body, pairs - body, conv_vec);
}

int esdr_pfbq_push(struct esdr_pfbq *pfb, uint64_t index, const int8_t *src_iq, size_t pairs,
		   unsigned int shift, int32_t dc_i, int32_t dc_q, esdr_pfbq_quad_cb callback, void *user)
{
	int16_t conv_vec[2U * VEC] __attribute__((aligned(16)));
	int quads = 0;

	if (shift > ESDR_PFBQ_SHIFT_MAX) {
		return -EINVAL;
	}
	if (pairs == 0U) {
		return 0;
	}
	if (!pfb->live) {
		start(pfb, index);
	} else if (index != pfb->next) {
		if (index < pfb->next) {
			return -ERANGE;
		}
		if (index - pfb->next >= pfb->l) {
			quads += esdr_pfbq_flush(pfb, callback, user);
			start(pfb, index);
		} else {
			quads += fill_gap(pfb, index, callback, user);
		}
	}
	kv_set(conv_vec, shift, dc_i, dc_q);
	while (pairs > 0U) {
		uint32_t chunk_pairs;

		if (pfb->fill == pfb->cap) {
			slide(pfb);
		}
		chunk_pairs = (uint32_t)(pfb->cap - pfb->fill < pairs ? pfb->cap - pfb->fill : pairs);
		{
			PROF_START();
			convert(pfb, src_iq, chunk_pairs, conv_vec);
			PROF_END(2);
		}
		pfb->fill += chunk_pairs;
		pfb->next += chunk_pairs;
		src_iq += 2U * chunk_pairs;
		pairs -= chunk_pairs;
		quads += produce(pfb, callback, user);
	}
	return quads;
}

/* ---- burst detector ---- */

struct det_layout {
	size_t slot, sent, use, zero, scratch, floor, thr, learn, pw, sum, loud, quiet, learnt, open,
		total;
};

static bool det_layout(const struct esdr_detq_cfg *cfg, struct det_layout *layout)
{
	size_t channels, block_frames, slot_count;

	if (cfg == NULL || cfg->channels == 0U || cfg->channels > ESDR_PFB_M_MAX ||
	    cfg->channels % 4U != 0U || cfg->block % 4U != 0U || cfg->block > 1024U ||
	    cfg->open_ratio < 0.0f) {
		return false;
	}
	channels = cfg->channels;
	block_frames = cfg->block != 0U ? cfg->block : 16U;
	slot_count = 2U * block_frames / ESDR_PFBQ_FRAMES;
	layout->slot = 0;
	layout->sent = layout->slot + ALIGN16(slot_count * sizeof(struct esdr_detq_slot));
	layout->use = layout->sent + ALIGN16(channels * sizeof(uint64_t));
	layout->zero = layout->use + ALIGN16(slot_count * sizeof(const int16_t *));
	/* Masked copies: a block holds B / 4 quads. */
	layout->scratch = layout->zero + channels * VEC * sizeof(int16_t);
	layout->floor = layout->scratch + (block_frames / ESDR_PFBQ_FRAMES) * channels * VEC * sizeof(int16_t);
	layout->thr = layout->floor + ALIGN16(channels * sizeof(float));
	layout->learn = layout->thr + ALIGN16(channels * sizeof(float));
	layout->pw = layout->learn + ALIGN16(channels * ESDR_DET_LEARN * sizeof(float));
	layout->sum = layout->pw + ALIGN16(channels * sizeof(float));
	layout->loud = layout->sum + ALIGN16(channels * sizeof(uint32_t));
	layout->quiet = layout->loud + ALIGN16(channels * sizeof(uint32_t));
	layout->learnt = layout->quiet + ALIGN16(channels * sizeof(uint16_t));
	layout->open = layout->learnt + ALIGN16(channels);
	layout->total = layout->open + ALIGN16(channels);
	return true;
}

size_t esdr_detq_mem_size(const struct esdr_detq_cfg *cfg)
{
	struct det_layout layout;

	return det_layout(cfg, &layout) ? layout.total + 16U : 0U;
}

int esdr_detq_init(struct esdr_detq *det, const struct esdr_detq_cfg *cfg, void *mem, size_t len)
{
	struct det_layout layout;
	uint8_t *base;

	if (det == NULL || mem == NULL || ((uintptr_t)mem & 3U) != 0U || !det_layout(cfg, &layout)) {
		return -EINVAL;
	}
	base = (uint8_t *)ALIGN16((uintptr_t)mem);
	if ((size_t)(base - (uint8_t *)mem) + layout.total > len) {
		return -ENOMEM;
	}
	memset(det, 0, sizeof(*det));
	det->m = cfg->channels;
	det->b = cfg->block != 0U ? cfg->block : 16U;
	det->hang = cfg->hang != 0U ? cfg->hang : 4U;
	det->nslot = (uint16_t)(2U * det->b / ESDR_PFBQ_FRAMES);
	det->ratio = cfg->open_ratio != 0.0f ? cfg->open_ratio : 4.0f;
	det->slot = (struct esdr_detq_slot *)(base + layout.slot);
	det->sent = (uint64_t *)(base + layout.sent);
	det->use = (const int16_t **)(base + layout.use);
	det->zero = (int16_t *)(base + layout.zero);
	memset(det->zero, 0, det->m * VEC * sizeof(int16_t));
	det->scratch = (int16_t *)(base + layout.scratch);
	det->floor = (float *)(base + layout.floor);
	det->thr = (float *)(base + layout.thr);
	det->learn = (float *)(base + layout.learn);
	det->pw = (float *)(base + layout.pw);
	det->sum = (uint32_t *)(base + layout.sum);
	det->loud = (uint32_t *)(base + layout.loud);
	det->quiet = (uint16_t *)(base + layout.quiet);
	det->learnt = base + layout.learnt;
	det->open = base + layout.open;
	esdr_detq_reset(det);
#if defined(ESDR_PFBQ_PIE)
	esdr_pfbq_pie_on();
#endif
	return 0;
}

void esdr_detq_reset(struct esdr_detq *det)
{
	for (unsigned int k = 0; k < det->m; k++) {
		det->floor[k] = 0.0f;
		det->thr[k] = THR_SLOW;
		det->learnt[k] = 0;
		det->open[k] = 0;
		det->quiet[k] = 0;
		det->loud[k] = 0;
		det->sent[k] = 0;
	}
	det->have_cur = false;
	det->have_prev = false;
	det->have_last = false;
	det->wr = 0;
}

static inline uint16_t det_wrap(const struct esdr_detq *det, uint32_t slot_index)
{
	return (uint16_t)(slot_index >= det->nslot ? slot_index - det->nslot : slot_index);
}

/*
 * Mean power per channel over the complete frames of the current block (@p n of them), quads
 * four at a time by the kernel (the zero quad fills a short group); a quad with frames that are
 * not complete goes in as a copy with those zeroed.
 */
static void block_power(struct esdr_detq *det, unsigned int complete_frames)
{
	const float scale = (float)(1U << POWER_SHIFT) / (float)complete_frames;
	unsigned int nuse = 0, nscratch = 0;

	for (unsigned int i = 0; i < det->cur_n; i++) {
		const struct esdr_detq_slot *slot = &det->slot[det_wrap(det, det->cur_first + i)];
		uint32_t keep[ESDR_PFBQ_FRAMES];
		const uint32_t *src;
		uint32_t *dst;

		if (slot->complete == 0xFU) {
			det->use[nuse++] = slot->iq;
			continue;
		}
		if (slot->complete == 0U) {
			continue;
		}
		/* A frame's I and Q are one word of each channel's vector. */
		for (unsigned int q = 0; q < ESDR_PFBQ_FRAMES; q++) {
			keep[q] = (slot->complete & (1U << q)) != 0U ? UINT32_MAX : 0U;
		}
		src = (const uint32_t *)(const void *)slot->iq;
		dst = (uint32_t *)(void *)(det->scratch + (size_t)nscratch++ * det->m * VEC);
		for (unsigned int k = 0; k < det->m; k++, src += 4, dst += 4) {
			dst[0] = src[0] & keep[0];
			dst[1] = src[1] & keep[1];
			dst[2] = src[2] & keep[2];
			dst[3] = src[3] & keep[3];
		}
		det->use[nuse++] = (const int16_t *)(const void *)(dst - 4U * det->m);
	}
	/* A block of B frames is B / 4 quads: one group of four for the usual B of 16. */
	for (unsigned int i = 0; i < nuse; i += 4U) {
		const int16_t *q[4];

		for (unsigned int j = 0; j < 4U; j++) {
			q[j] = i + j < nuse ? det->use[i + j] : det->zero;
		}
		KERN->power4(q, det->m, det->sum);
		for (unsigned int k = 0; k < det->m; k++) {
			float channel_power = (float)det->sum[k] * scale;

			det->pw[k] = i == 0U ? channel_power : det->pw[k] + channel_power;
		}
	}
}

/*
 * Channel @p k's quads of the current block, with @p pre the block before too, less what it
 * sent already.
 */
static void det_send(struct esdr_detq *det, unsigned int k, uint16_t flags, bool pre, float power,
		     esdr_detq_cb callback, void *user)
{
	struct esdr_detq_ev event = {
		.chan = (uint16_t)k,
		.flags = flags,
		.first = pre ? det->prev_first : det->cur_first,
		.n = pre ? (uint32_t)det->prev_n + det->cur_n : det->cur_n,
		.power = power,
		.floor = det->floor[k],
	};

	/* A channel that closed and opened again: those quads went out. */
	while (event.n > 0U && det->slot[event.first].m0 < det->sent[k]) {
		event.first = det_wrap(det, event.first + 1U);
		event.n--;
	}
	if (callback != NULL) {
		callback(det, &event, user);
	}
	det->sent[k] = det->cur_start + det->b;
	if ((flags & ESDR_DET_CLOSE) != 0U) {
		det->open[k] = 0;
		det->thr[k] = det->learnt[k] == ESDR_DET_LEARN ? det->floor[k] * det->ratio : THR_SLOW;
	}
}

/* The complete frames of the current block. */
static ALWAYS_INLINE unsigned int count_complete_frames(const struct esdr_detq *det)
{
	unsigned int complete_frames = 0;

	for (unsigned int i = 0; i < det->cur_n; i++) {
		uint8_t complete_mask = det->slot[det_wrap(det, det->cur_first + i)].complete;

		complete_frames += (complete_mask & 1U) + ((complete_mask >> 1) & 1U) +
				   ((complete_mask >> 2) & 1U) + ((complete_mask >> 3) & 1U);
	}
	return complete_frames;
}

/*
 * Most channels, most of the time, are closed, learnt and quiet: they only move their floor.
 * All of them first, against thr[] (floor * ratio, THR_SLOW for a channel open or learning: one
 * comparison a channel), the others after, one by one, in channel order. A quiet block far below
 * the floor replaces it: the floor came from bursts (a pruned stream may hold nothing quieter at
 * first). The channels that need a decision go to @p slow; returns how many.
 */
static ALWAYS_INLINE unsigned int follow_floors(struct esdr_detq *det, uint8_t *slow)
{
	const float *const power = det->pw;
	float *const floors = det->floor, *const thr = det->thr;
	const float ratio = det->ratio, follow = 1.0f / DET_FOLLOW;
	const unsigned int channels = det->m;
	unsigned int slow_count = 0;

	/*
	 * Four channels at a time, written out so that their float latencies overlap (the core
	 * issues in order): when all four are quiet and none is far below its floor, one branch.
	 * Otherwise the four again, one by one; nothing was stored yet.
	 */
	for (unsigned int k = 0; k < channels; k += 4U) {
		const float power0 = power[k], power1 = power[k + 1U], power2 = power[k + 2U];
		const float power3 = power[k + 3U];
		const float floor0 = floors[k], floor1 = floors[k + 1U], floor2 = floors[k + 2U];
		const float floor3 = floors[k + 3U];
		const float next0 = floor0 + (power0 - floor0) * follow;
		const float next1 = floor1 + (power1 - floor1) * follow;
		const float next2 = floor2 + (power2 - floor2) * follow;
		const float next3 = floor3 + (power3 - floor3) * follow;
		const bool loud = (power0 > thr[k]) | (power1 > thr[k + 1U]) |
				  (power2 > thr[k + 2U]) | (power3 > thr[k + 3U]);
		const bool low = (power0 * DET_SNAP < floor0) | (power1 * DET_SNAP < floor1) |
				 (power2 * DET_SNAP < floor2) | (power3 * DET_SNAP < floor3);

		if (__builtin_expect(!(loud | low), 1)) {
			floors[k] = next0;
			floors[k + 1U] = next1;
			floors[k + 2U] = next2;
			floors[k + 3U] = next3;
			thr[k] = next0 * ratio;
			thr[k + 1U] = next1 * ratio;
			thr[k + 2U] = next2 * ratio;
			thr[k + 3U] = next3 * ratio;
			continue;
		}
		for (unsigned int j = k; j < k + 4U; j++) {
			const float channel_power = power[j], channel_floor = floors[j];
			float next_floor;

			if (channel_power > thr[j]) {
				slow[slow_count++] = (uint8_t)j;
				continue;
			}
			next_floor = channel_power * DET_SNAP < channel_floor ?
					     channel_power :
					     channel_floor + (channel_power - channel_floor) * follow;
			floors[j] = next_floor;
			thr[j] = next_floor * ratio;
		}
	}
	return slow_count;
}

/* A block that decides nothing: only the open channels need their events. */
static ALWAYS_INLINE unsigned int collect_open_channels(const struct esdr_detq *det, uint8_t *slow)
{
	unsigned int slow_count = 0;

	for (unsigned int k = 0; k < det->m; k++) {
		if (det->open[k] != 0U) {
			slow[slow_count++] = (uint8_t)k;
		}
	}
	return slow_count;
}

/* A closed channel's power joins its learning blocks; the last one sets floor and threshold. */
static ALWAYS_INLINE void learn_block(struct esdr_detq *det, unsigned int k, float channel_power)
{
	det->learn[k * ESDR_DET_LEARN + det->learnt[k]++] = channel_power;
	if (det->learnt[k] == ESDR_DET_LEARN) {
		det->floor[k] = esdr_det_lower_quartile(&det->learn[k * ESDR_DET_LEARN]);
		det->thr[k] = det->floor[k] * det->ratio;
	}
}

/* One channel's decision for the block, and its event if it has one. */
static ALWAYS_INLINE void decide_channel(struct esdr_detq *det, unsigned int k, bool valid,
					 bool adjacent, esdr_detq_cb callback, void *user)
{
	const float channel_power = valid ? det->pw[k] : 0.0f;
	const bool loud = channel_power > det->floor[k] * det->ratio;
	uint16_t flags = 0;

	if (det->open[k] == 0U) {
		if (!valid) {
			return;
		}
		if (det->learnt[k] < ESDR_DET_LEARN) {
			learn_block(det, k, channel_power);
			return;
		}
		det->open[k] = 1;
		det->thr[k] = THR_SLOW;
		det->quiet[k] = 0;
		det->loud[k] = 1;
		flags = ESDR_DET_OPEN;
	} else if (!valid) {
		/* Nothing to decide: the quads go out. */
	} else if (loud) {
		det->quiet[k] = 0;
		if (++det->loud[k] >= DET_RELEARN) {
			/* Loud for too long: what it hears is the floor now. */
			det->learnt[k] = 0;
			flags = ESDR_DET_CLOSE;
		}
	} else if (++det->quiet[k] >= det->hang) {
		flags = ESDR_DET_CLOSE;
	}
	det_send(det, k, flags, adjacent && flags == ESDR_DET_OPEN, channel_power, callback, user);
}

/* The current block's decisions and events; it becomes the previous one. */
static void finish(struct esdr_detq *det, esdr_detq_cb callback, void *user)
{
	const bool adjacent = det->have_prev && det->prev_start + det->b == det->cur_start;
	const unsigned int complete_frames = count_complete_frames(det);
	/* Blocks of mostly transients (a run's first frames) decide nothing. */
	const bool valid = 2U * complete_frames >= det->b;

	if (valid) {
		PROF_START();
		block_power(det, complete_frames);
		PROF_END(3);
		det->decided++;
		det->decided_start = det->cur_start;
	}
	PROF_START();
	uint8_t slow[ESDR_PFB_M_MAX];
	unsigned int slow_count = valid ? follow_floors(det, slow) : collect_open_channels(det, slow);

	for (unsigned int i = 0; i < slow_count; i++) {
		decide_channel(det, slow[i], valid, adjacent, callback, user);
	}
	PROF_END(4);
	det->prev_start = det->cur_start;
	det->prev_first = det->cur_first;
	det->prev_n = det->cur_n;
	det->have_prev = true;
	det->have_cur = false;
}

void esdr_detq_quad(struct esdr_detq *det, uint64_t first_frame, const int16_t *quad_iq, uint8_t valid,
		    uint8_t complete, esdr_detq_cb callback, void *user)
{
	if (det->have_last && first_frame <= det->last_m) {
		/* The stream went back (a new stream): no block or quad of before applies. */
		if (det->have_cur) {
			finish(det, callback, user);
		}
		det->have_prev = false;
		for (unsigned int k = 0; k < det->m; k++) {
			det->sent[k] = 0;
		}
	} else if (det->have_cur && first_frame >= det->cur_start + det->b) {
		finish(det, callback, user);
	}
	if (!det->have_cur) {
		uint64_t pend = det->prev_start + det->b;

		det->cur_start = det->have_prev && first_frame >= pend && first_frame < pend + det->b ? pend : first_frame - first_frame % det->b;
		det->cur_first = det->wr;
		det->cur_n = 0;
		det->have_cur = true;
	}
	det->slot[det->wr] = (struct esdr_detq_slot){
		.iq = quad_iq, .m0 = first_frame, .valid = valid, .complete = complete,
	};
	det->wr = det_wrap(det, det->wr + 1U);
	det->cur_n++;
	det->last_m = first_frame;
	det->have_last = true;
}

void esdr_detq_flush(struct esdr_detq *det, esdr_detq_cb callback, void *user)
{
	if (det->have_cur) {
		finish(det, callback, user);
	}
}

uint32_t esdr_detq_decided(const struct esdr_detq *det, uint64_t *start)
{
	if (start != NULL) {
		*start = det->decided_start;
	}
	return det->decided;
}

const float *esdr_detq_power(const struct esdr_detq *det)
{
	return det->pw;
}

const float *esdr_detq_floor(const struct esdr_detq *det)
{
	return det->floor;
}

const uint8_t *esdr_detq_open(const struct esdr_detq *det)
{
	return det->open;
}

bool esdr_detq_block(const struct esdr_detq *det, unsigned int k, int16_t *out_iq)
{
	const size_t channel_offset = (size_t)k * VEC;
	uint32_t *out_words = (uint32_t *)(void *)out_iq;

	if (k >= det->m || det->cur_n != det->b / ESDR_PFBQ_FRAMES) {
		return false;
	}
	for (unsigned int i = 0; i < det->cur_n; i++) {
		const struct esdr_detq_slot *slot = &det->slot[det_wrap(det, det->cur_first + i)];
		const uint32_t *words = (const uint32_t *)(const void *)&slot->iq[channel_offset];

		if (slot->valid != 0xFU || slot->complete != 0xFU ||
		    slot->m0 != det->cur_start + ESDR_PFBQ_FRAMES * i) {
			return false;
		}
		out_words[4U * i] = words[0];
		out_words[4U * i + 1U] = words[1];
		out_words[4U * i + 2U] = words[2];
		out_words[4U * i + 3U] = words[3];
	}
	return true;
}

unsigned int esdr_detq_take(const struct esdr_detq *det, const struct esdr_detq_ev *event,
			    uint32_t *pos, int16_t *out_iq, unsigned int max, uint64_t *first_frame,
			    uint32_t *flags)
{
	const size_t channel_offset = (size_t)event->chan * VEC;
	const uint32_t end = event->n * ESDR_PFBQ_FRAMES;
	unsigned int taken = 0;
	uint64_t want = 0;
	bool done = false;

	while (*pos < end && taken < max) {
		const struct esdr_detq_slot *slot = &det->slot[det_wrap(det, event->first + *pos / 4U)];
		const unsigned int q = *pos % 4U;
		uint64_t frame = slot->m0 + q;
		bool comp;

		/* A whole quad of one completeness, all valid: its 4 samples at once. */
		if (q == 0U && slot->valid == 0xFU && (slot->complete == 0U || slot->complete == 0xFU) &&
		    max - taken >= 4U) {
			comp = slot->complete != 0U;
			if (taken == 0U) {
				*first_frame = frame;
				*flags = comp ? ESDR_PFB_COMPLETE : 0U;
				done = comp;
			} else if (frame != want || comp != done) {
				break;
			}
			/* Words: the build's memcpy() is slow (the P4's ROM). */
			const uint32_t *words = (const uint32_t *)(const void *)&slot->iq[channel_offset];
			uint32_t *out_words = (uint32_t *)(void *)&out_iq[2U * taken];

			out_words[0] = words[0];
			out_words[1] = words[1];
			out_words[2] = words[2];
			out_words[3] = words[3];
			taken += 4U;
			want = frame + 4U;
			*pos += 4U;
			continue;
		}
		comp = (slot->complete & (1U << q)) != 0U;
		if ((slot->valid & (1U << q)) == 0U) {
			if (taken > 0U) {
				break;
			}
			(*pos)++;
			continue;
		}
		if (taken == 0U) {
			*first_frame = frame;
			*flags = comp ? ESDR_PFB_COMPLETE : 0U;
			done = comp;
		} else if (frame != want || comp != done) {
			break;
		}
		out_iq[2U * taken] = slot->iq[channel_offset + 2U * q];
		out_iq[2U * taken + 1U] = slot->iq[channel_offset + 2U * q + 1U];
		taken++;
		want = frame + 1U;
		(*pos)++;
	}
	return taken;
}
