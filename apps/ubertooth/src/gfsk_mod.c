/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * GFSK modulator for the transmit DAC, see gfsk_mod.h for the design.
 */

#include "gfsk_mod.h"

#include <string.h>

#include "ubt_attr.h"

_Static_assert(GFSK_LUT_BITS >= 5 && GFSK_LUT_BITS <= 10,
	       "the sine table is cut from a 1024 point grid");
_Static_assert(GFSK_MOD_SPS == 40, "the Gaussian table has 40 points per symbol");

/* Phase accumulators run in 1/65536 turn; the table index is the top GFSK_LUT_BITS of them. */
#define ACC_SHIFT (16U - GFSK_LUT_BITS)
#define ACC_BIAS  (1U << (ACC_SHIFT - 1U))
#define LUT_MASK  (GFSK_LUT_SIZE - 1U)

/* Points of the sine grid the ramp and the table are cut from. */
#define GRID      1024U
#define GRID_QUAD (GRID / 4U)

/*
 * Integrated frequency pulse of a Gaussian filter with BT 0.5 and a rectangle
 * of one symbol, over three symbols (40 points each) centred on the bit,
 * normalised to rise from 0 to 1: Q15, symmetric about the middle
 * (g[i] + g[120 - i] = 32768). Generated with erfc(), see tools/txcheck.c.
 */
static const uint16_t gauss[3 * GFSK_MOD_SPS + 1] = {
	0,     0,     0,     0,     1,     1,     1,     2,     3,     4,     6,     8,     11,
	15,    20,    27,    35,    46,    60,    77,    99,    126,   159,   200,   249,   308,
	378,   461,   559,   673,   805,   956,   1130,  1326,  1547,  1795,  2070,  2373,  2706,
	3070,  3464,  3889,  4345,  4830,  5346,  5890,  6461,  7058,  7680,  8325,  8991,  9676,
	10378, 11096, 11827, 12569, 13321, 14080, 14845, 15614, 16384, 17154, 17923, 18688, 19447,
	20199, 20941, 21672, 22390, 23092, 23777, 24443, 25088, 25710, 26307, 26878, 27422, 27938,
	28423, 28879, 29304, 29698, 30062, 30395, 30698, 30973, 31221, 31442, 31638, 31812, 31963,
	32095, 32209, 32307, 32390, 32460, 32519, 32568, 32609, 32642, 32669, 32691, 32708, 32722,
	32733, 32741, 32748, 32753, 32757, 32760, 32762, 32764, 32765, 32766, 32767, 32767, 32767,
	32768, 32768, 32768, 32768,
};

/* 32768 sin(pi/2 i/256), i = 0 to 256. */
static const uint16_t qsin[GRID_QUAD + 1U] = {
	0,     201,   402,   603,   804,   1005,  1206,  1407,  1608,  1809,  2009,  2210,  2411,
	2611,  2811,  3012,  3212,  3412,  3612,  3812,  4011,  4211,  4410,  4609,  4808,  5007,
	5205,  5404,  5602,  5800,  5998,  6195,  6393,  6590,  6787,  6983,  7180,  7376,  7571,
	7767,  7962,  8157,  8351,  8546,  8740,  8933,  9127,  9319,  9512,  9704,  9896,  10088,
	10279, 10469, 10660, 10850, 11039, 11228, 11417, 11605, 11793, 11980, 12167, 12354, 12540,
	12725, 12910, 13095, 13279, 13463, 13646, 13828, 14010, 14192, 14373, 14553, 14733, 14912,
	15091, 15269, 15447, 15624, 15800, 15976, 16151, 16326, 16500, 16673, 16846, 17018, 17190,
	17361, 17531, 17700, 17869, 18037, 18205, 18372, 18538, 18703, 18868, 19032, 19195, 19358,
	19520, 19681, 19841, 20001, 20160, 20318, 20475, 20632, 20788, 20943, 21097, 21251, 21403,
	21555, 21706, 21856, 22006, 22154, 22302, 22449, 22595, 22740, 22884, 23028, 23170, 23312,
	23453, 23593, 23732, 23870, 24008, 24144, 24279, 24414, 24548, 24680, 24812, 24943, 25073,
	25202, 25330, 25457, 25583, 25708, 25833, 25956, 26078, 26199, 26320, 26439, 26557, 26674,
	26791, 26906, 27020, 27133, 27246, 27357, 27467, 27576, 27684, 27791, 27897, 28002, 28106,
	28209, 28311, 28411, 28511, 28610, 28707, 28803, 28899, 28993, 29086, 29178, 29269, 29359,
	29448, 29535, 29622, 29707, 29792, 29875, 29957, 30038, 30118, 30196, 30274, 30350, 30425,
	30499, 30572, 30644, 30715, 30784, 30853, 30920, 30986, 31050, 31114, 31177, 31238, 31298,
	31357, 31415, 31471, 31527, 31581, 31634, 31686, 31737, 31786, 31834, 31881, 31927, 31972,
	32015, 32058, 32099, 32138, 32177, 32214, 32251, 32286, 32319, 32352, 32383, 32413, 32442,
	32470, 32496, 32522, 32546, 32568, 32590, 32610, 32629, 32647, 32664, 32679, 32693, 32706,
	32718, 32729, 32738, 32746, 32753, 32758, 32762, 32766, 32767, 32768,
};

/* sin(2 pi g / 1024) in Q15 for any g (the quarter wave table mirrored). */
static int32_t sin_q15(uint32_t grid_pos)
{
	uint32_t quad = (grid_pos / GRID_QUAD) & 3U, quad_pos = grid_pos % GRID_QUAD;
	int32_t value = qsin[(quad & 1U) != 0U ? GRID_QUAD - quad_pos : quad_pos];

	return quad >= 2U ? -value : value;
}

/* amp * q / 32768 rounded half away from zero. */
static int32_t scale_q15(int32_t amp, int32_t q)
{
	int32_t product = (amp * (q < 0 ? -q : q) + 16384) >> 15;

	return q < 0 ? -product : product;
}

void gfsk_lut_init(struct gfsk_lut *lut, int amp, bool conj)
{
	if (amp < 1) {
		amp = 1;
	} else if (amp > 511) {
		amp = 511;
	}
	lut->amp = (int16_t)amp;
	for (uint32_t i = 0; i < GFSK_LUT_SIZE; i++) {
		uint32_t grid_pos = i * (GRID / GFSK_LUT_SIZE);
		int32_t cos_value = scale_q15(amp, sin_q15(grid_pos + GRID_QUAD));
		int32_t sin_value = scale_q15(amp, sin_q15(grid_pos));

		lut->w[i] = gfsk_word(cos_value, conj ? -sin_value : sin_value);
	}
}

/* 1/65536 turn of a phase in 2^-32 turn, rounded (mod 1 turn). */
static inline uint16_t round16(uint32_t value)
{
	return (uint16_t)((value + 0x8000U) >> 16);
}

void gfsk_tab_row(const struct gfsk_tab *tab, int bit_prev, int bit_cur, int bit_next, int16_t row[GFSK_MOD_SPS],
		  int32_t *phi0)
{
	uint32_t freq_acc[GFSK_MOD_SPS + 1U];
	int64_t bit_step = tab->bit_step;
	uint32_t phase_start = 0;

	/* Phase of the pulses: prev, cur, next bit are the last, middle and first third. */
	for (uint32_t k = 0; k <= GFSK_MOD_SPS; k++) {
		int32_t gauss_sum = bit_prev * (int32_t)gauss[2U * GFSK_MOD_SPS + k] +
			    bit_cur * (int32_t)gauss[GFSK_MOD_SPS + k] + bit_next * (int32_t)gauss[k];
		/* floor(d g / 2^15) modulo 2^32: the logical shift keeps the low 32 bits of the
		 * arithmetic one. */
		uint32_t phase_delta = (uint32_t)((uint64_t)(bit_step * gauss_sum) >> 15);

		if (k == 0U) {
			phase_start = phase_delta;
		}
		/* Relative to the symbol start, the IF added. */
		freq_acc[k] = phase_delta - phase_start + k * (uint32_t)tab->if_inc;
	}
	for (uint32_t k = 0; k < GFSK_MOD_SPS; k++) {
		row[k] = (int16_t)(uint16_t)(round16(freq_acc[k + 1U]) - round16(freq_acc[k]));
	}
	*phi0 = (int32_t)phase_start;
}

void gfsk_tab_init(struct gfsk_tab *tab, int32_t dev_hz, int32_t if_hz)
{
	/* Below half a turn per bit, so that the products fit; a CC2400 reaches 496 kHz. */
	if (dev_hz < 0) {
		dev_hz = 0;
	} else if (dev_hz > 499999) {
		dev_hz = 499999;
	}
	tab->bit_step = (int32_t)(((int64_t)dev_hz << 32) / (int64_t)GFSK_MOD_SYM_HZ);
	{
		int64_t num = (int64_t)if_hz * 4294967296LL, half = (int64_t)GFSK_MOD_RATE_HZ / 2;

		tab->if_inc =
			(int32_t)((num + (num < 0 ? -half : half)) / (int64_t)GFSK_MOD_RATE_HZ);
	}
	for (int history = 0; history < 8; history++) {
		gfsk_tab_row(tab, (history & 4) != 0 ? 1 : -1, (history & 2) != 0 ? 1 : -1,
			     (history & 1) != 0 ? 1 : -1, tab->inc[history], &tab->phi0[history]);
	}
}

/* ----------------------------------------------------------------- burst */

uint32_t gfsk_mod_start(struct gfsk_mod *mod, const struct gfsk_tab *tab, const struct gfsk_lut *lut,
			const struct gfsk_burst *burst)
{
	uint64_t syms;

	mod->tab = tab;
	mod->lut = lut;
	mod->b = *burst;
	mod->pos = 0;
	mod->total = 0;
	mod->ramp_step = 0;
	mod->rows = NULL;
	if (burst->kind != GFSK_BURST && burst->kind != GFSK_LOOP && burst->kind != GFSK_CARRIER) {
		return 0;
	}
	if (burst->nbits == 0U || (burst->kind != GFSK_CARRIER && burst->bits == NULL)) {
		return 0;
	}
	syms = burst->nbits;
	if (burst->kind == GFSK_BURST) {
		syms += (uint64_t)burst->lead + burst->trail;
	} else {
		mod->b.lead = 0;
		mod->b.trail = 0;
		mod->b.ramp = 0;
	}
	if (syms > (1U << 20)) {
		return 0;
	}
	mod->total = (uint32_t)syms * GFSK_MOD_SPS;
	if (mod->b.ramp > GFSK_MOD_RAMP_MAX) {
		mod->b.ramp = GFSK_MOD_RAMP_MAX;
	}
	if (2U * mod->b.ramp > mod->total) {
		mod->b.ramp = (uint16_t)(mod->total / 2U);
	}
	if (mod->b.ramp != 0U) {
		mod->ramp_step = ((GRID / 4U) << 17) / mod->b.ramp;
	}
	return mod->total;
}

static inline unsigned int pop8(unsigned int value)
{
	value = value - ((value >> 1) & 0x55U);
	value = (value & 0x33U) + ((value >> 2) & 0x33U);
	return (value + (value >> 4)) & 0x0fU;
}

/* Bit i of the burst's array. */
static inline unsigned int bit_at(const struct gfsk_burst *burst, uint32_t i)
{
	return ((unsigned int)burst->bits[i >> 3] >> ((i & 7U) ^ (burst->msb_first ? 7U : 0U))) & 1U;
}

/* Ones among the first @p word_index bits. */
static uint32_t ones_before(const struct gfsk_burst *burst, uint32_t word_index)
{
	uint32_t full = word_index >> 3, rem = word_index & 7U, cnt = 0;

	for (uint32_t i = 0; i < full; i++) {
		cnt += pop8(burst->bits[i]);
	}
	if (rem != 0U) {
		unsigned int word = burst->bits[full];

		word &= burst->msb_first ? (0xffU << (8U - rem)) & 0xffU : (1U << rem) - 1U;
		cnt += pop8(word);
	}
	return cnt;
}

/* Symbol i outside the bits of a burst, or the wrap of a loop. */
ESP_SDR_CODE(PACED_SAMPLE, sym_edge)
static int sym_edge(const struct gfsk_mod *mod, int32_t i)
{
	const struct gfsk_burst *burst = &mod->b;

	if (burst->kind == GFSK_LOOP) {
		int32_t bit_count = (int32_t)burst->nbits;

		i %= bit_count;
		if (i < 0) {
			i += bit_count;
		}
		return bit_at(burst, (uint32_t)i) != 0U ? 1 : -1;
	}
	if (i >= (int32_t)burst->lead && burst->end == GFSK_END_HOLD) {
		return bit_at(burst, burst->nbits - 1U) != 0U ? 1 : -1;
	}
	return 0;
}

/* Symbol i of the burst: +1, -1, or 0 for the carrier outside the bits. */
static inline int sym_at(const struct gfsk_mod *mod, int32_t i)
{
	uint32_t bit_index = (uint32_t)(i - (int32_t)mod->b.lead);

	if (bit_index < mod->b.nbits) {
		return bit_at(&mod->b, bit_index) != 0U ? 1 : -1;
	}
	return sym_edge(mod, i);
}

/* Sum of the symbols before x. */
ESP_SDR_CODE(PACED_SAMPLE, sym_sum)
static int32_t sym_sum(const struct gfsk_mod *mod, int32_t sym_index)
{
	const struct gfsk_burst *burst = &mod->b;
	int32_t bit_index = sym_index - (int32_t)burst->lead;
	uint32_t ones;

	if (burst->kind == GFSK_LOOP) {
		bit_index = sym_index;
	}
	if (bit_index <= 0) {
		return 0;
	}
	ones = (uint32_t)bit_index < burst->nbits ? (uint32_t)bit_index : burst->nbits;

	int32_t sum = 2 * (int32_t)ones_before(burst, ones) - (int32_t)ones;

	if (burst->kind == GFSK_BURST && (uint32_t)bit_index > burst->nbits && burst->end == GFSK_END_HOLD) {
		sum += (int32_t)((uint32_t)bit_index - burst->nbits) *
		       (bit_at(burst, burst->nbits - 1U) != 0U ? 1 : -1);
	}
	return sum;
}

/* A phase step as an unsigned addend (sign extended, so the sum wraps modulo a turn). */
static inline uint32_t inc_of(int16_t value)
{
	return (uint32_t)(int32_t)value;
}

/* Samples of a symbol run, steady amplitude: the hot loop. */
UBT_HOT(PACED_SAMPLE, emit)
static void emit(const uint32_t *lut, uint32_t acc, const int16_t *row, uint32_t cnt,
			 uint32_t *dst)
{
	uint32_t k = 0;

	for (; k + 4U <= cnt; k += 4U) {
		uint32_t acc0 = acc, acc1 = acc0 + inc_of(row[k]), acc2 = acc1 + inc_of(row[k + 1U]),
			 acc3 = acc2 + inc_of(row[k + 2U]);

		dst[k] = lut[(acc0 >> ACC_SHIFT) & LUT_MASK];
		dst[k + 1U] = lut[(acc1 >> ACC_SHIFT) & LUT_MASK];
		dst[k + 2U] = lut[(acc2 >> ACC_SHIFT) & LUT_MASK];
		dst[k + 3U] = lut[(acc3 >> ACC_SHIFT) & LUT_MASK];
		acc = acc3 + inc_of(row[k + 3U]);
	}
	for (; k < cnt; k++) {
		dst[k] = lut[(acc >> ACC_SHIFT) & LUT_MASK];
		acc += inc_of(row[k]);
	}
}

/* A whole symbol of the steady data run: 40 samples, unrolled by 8 (5 loop passes). */
static inline __attribute__((always_inline)) void emit_symbol(const uint32_t *lut, uint32_t acc,
							      const int16_t *row, uint32_t *dst)
{
	for (uint32_t k = 0; k < GFSK_MOD_SPS; k += 8U) {
		uint32_t acc1 = acc + inc_of(row[k]), acc2 = acc1 + inc_of(row[k + 1U]),
			 acc3 = acc2 + inc_of(row[k + 2U]), acc4 = acc3 + inc_of(row[k + 3U]),
			 acc5 = acc4 + inc_of(row[k + 4U]), acc6 = acc5 + inc_of(row[k + 5U]),
			 acc7 = acc6 + inc_of(row[k + 6U]);

		dst[k] = lut[(acc >> ACC_SHIFT) & LUT_MASK];
		dst[k + 1U] = lut[(acc1 >> ACC_SHIFT) & LUT_MASK];
		dst[k + 2U] = lut[(acc2 >> ACC_SHIFT) & LUT_MASK];
		dst[k + 3U] = lut[(acc3 >> ACC_SHIFT) & LUT_MASK];
		dst[k + 4U] = lut[(acc4 >> ACC_SHIFT) & LUT_MASK];
		dst[k + 5U] = lut[(acc5 >> ACC_SHIFT) & LUT_MASK];
		dst[k + 6U] = lut[(acc6 >> ACC_SHIFT) & LUT_MASK];
		dst[k + 7U] = lut[(acc7 >> ACC_SHIFT) & LUT_MASK];
		acc = acc7 + inc_of(row[k + 7U]);
	}
}

bool gfsk_rows_init(struct gfsk_rows *rows, const struct gfsk_tab *tab, const struct gfsk_lut *lut)
{
	if (tab->bit_step != (1 << 30)) {
		return false;
	}
	for (uint32_t history = 0; history < 8U; history++) {
		for (uint32_t q = 0; q < 4U; q++) {
			/* gen_steady()'s start phase without the IF part, which is whole turns. */
			uint32_t acc =
				((((q << 30) + (uint32_t)tab->phi0[history]) >> 16) + ACC_BIAS);

			emit_symbol(lut->w, acc, tab->inc[history], rows->w[history][q]);
		}
	}
	return true;
}

#if defined(__ZEPHYR__) && defined(CONFIG_SOC_SERIES_ESP32S3)
/*
 * As lib/ieee802154/ieee154_dsp.h (commit 7f60090): the vector unit may be used where the caller
 * (the DAC filler) enabled it on this CPU and holds interrupts off, as nothing saves its
 * registers.
 */
static inline bool vec_ok(void)
{
	uint32_t cpenable, ps_reg;

	__asm__ volatile("rsr.cpenable %0" : "=r"(cpenable));
	__asm__ volatile("rsr.ps %0" : "=r"(ps_reg));
	return (cpenable & (1U << 3)) != 0U && (ps_reg & 0xfU) != 0U;
}

/* One symbol, 160 bytes, both pointers 16 byte aligned: ten 128-bit loads and stores. */
static inline __attribute__((always_inline)) void copy_sym_vec(uint32_t *dst, const uint32_t *src)
{
	__asm__ volatile("ee.vld.128.ip q0, %[s], 16\n\t"
			 "ee.vld.128.ip q1, %[s], 16\n\t"
			 "ee.vld.128.ip q2, %[s], 16\n\t"
			 "ee.vst.128.ip q0, %[d], 16\n\t"
			 "ee.vld.128.ip q3, %[s], 16\n\t"
			 "ee.vst.128.ip q1, %[d], 16\n\t"
			 "ee.vld.128.ip q0, %[s], 16\n\t"
			 "ee.vst.128.ip q2, %[d], 16\n\t"
			 "ee.vld.128.ip q1, %[s], 16\n\t"
			 "ee.vst.128.ip q3, %[d], 16\n\t"
			 "ee.vld.128.ip q2, %[s], 16\n\t"
			 "ee.vst.128.ip q0, %[d], 16\n\t"
			 "ee.vld.128.ip q3, %[s], 16\n\t"
			 "ee.vst.128.ip q1, %[d], 16\n\t"
			 "ee.vld.128.ip q0, %[s], 16\n\t"
			 "ee.vst.128.ip q2, %[d], 16\n\t"
			 "ee.vst.128.ip q3, %[d], 16\n\t"
			 "ee.vst.128.ip q0, %[d], 16\n\t"
			 : [s] "+r"(src), [d] "+r"(dst)
			 :
			 : "memory");
}
#else
static inline bool vec_ok(void)
{
	return false;
}

static inline void copy_sym_vec(uint32_t *dst, const uint32_t *src)
{
	(void)dst;
	(void)src;
}
#endif

/* One symbol as groups of 4 plain word stores (a memcpy call costs more than the copy). */
static inline __attribute__((always_inline)) void copy_sym(uint32_t *dst, const uint32_t *src)
{
	for (uint32_t k = 0; k < GFSK_MOD_SPS; k += 4U) {
		uint32_t word0 = src[k], word1 = src[k + 1U], word2 = src[k + 2U], word3 = src[k + 3U];

		dst[k] = word0;
		dst[k + 1U] = word1;
		dst[k + 2U] = word2;
		dst[k + 3U] = word3;
	}
}

/* gen_steady() from the rows: pick by history and the quarter turn of the start phase, copy. */
UBT_HOT(PACED_SAMPLE, gen_replay)
static void gen_replay(const struct gfsk_mod *mod, uint32_t *dst, uint32_t symbol_index, uint32_t nsym,
		       int32_t sum)
{
	const struct gfsk_burst *burst = &mod->b;
	const bool vec = vec_ok() && ((uintptr_t)dst & 15U) == 0U;
	uint32_t bit_index = symbol_index - burst->lead, q = (uint32_t)sum & 3U;
	unsigned int history = (bit_at(burst, bit_index - 1U) << 2) | (bit_at(burst, bit_index) << 1) | bit_at(burst, bit_index + 1U);

	while (nsym-- > 0U) {
		const uint32_t *src = mod->rows->w[history][q];

		if (vec) {
			copy_sym_vec(dst, src);
		} else {
			copy_sym(dst, src);
		}
		dst += GFSK_MOD_SPS;
		/* The symbol before this one's neighbours joins the sum. */
		q = (q + ((history & 4U) != 0U ? 1U : 3U)) & 3U;
		bit_index++;
		if (nsym > 0U) {
			history = ((history << 1) & 6U) | bit_at(burst, bit_index + 1U);
		}
	}
}

/*
 * @p nsym whole symbols from symbol @p symbol_index of a burst, every one with its neighbours inside the bits
 * and clear of the ramps: the loop that matters, with the state in registers. @p sum is the sum
 * of the symbols before symbol_index - 1.
 */
UBT_HOT(PACED_SAMPLE, gen_steady)
static void gen_steady(const struct gfsk_mod *mod, uint32_t *dst, uint32_t symbol_index, uint32_t nsym,
			       int32_t sum)
{
	const struct gfsk_tab *tab = mod->tab;
	const struct gfsk_burst *burst = &mod->b;
	const uint32_t *lut = mod->lut->w;
	const uint32_t step = (uint32_t)tab->bit_step,
		       ifstep = GFSK_MOD_SPS * (uint32_t)tab->if_inc;
	uint32_t bit_index = symbol_index - burst->lead, ifb = symbol_index * ifstep, bit_step_sum = step * (uint32_t)sum;
	unsigned int history = (bit_at(burst, bit_index - 1U) << 2) | (bit_at(burst, bit_index) << 1) | bit_at(burst, bit_index + 1U);

	while (nsym-- > 0U) {
		uint32_t acc = ((ifb + bit_step_sum + (uint32_t)tab->phi0[history]) >> 16) + ACC_BIAS;

		emit_symbol(lut, acc, tab->inc[history], dst);
		dst += GFSK_MOD_SPS;
		ifb += ifstep;
		/* The symbol before this one's neighbours joins the sum. */
		bit_step_sum += (history & 4U) != 0U ? step : -step;
		bit_index++;
		if (nsym > 0U) {
			history = ((history << 1) & 6U) | bit_at(burst, bit_index + 1U);
		}
	}
}

/* Raised cosine gain of ramp sample r (0 to ramp - 1), Q15. */
static int32_t ramp_gain(const struct gfsk_mod *mod, uint32_t ramp_index)
{
	uint32_t gain = ((2U * ramp_index + 1U) * mod->ramp_step) >> 17;

	return (32768 - sin_q15(gain + GRID_QUAD)) >> 1;
}

/* A symbol run inside a ramp: samples [u, u + cnt) of the burst, per sample gain. */
UBT_HOT(PACED_SAMPLE, emit_ramp)
static void emit_ramp(const struct gfsk_mod *mod, uint32_t acc, const int16_t *row,
			      uint32_t cnt, uint32_t ramp_pos, uint32_t *dst)
{
	uint32_t ramp = mod->b.ramp, down = mod->total - ramp;

	for (uint32_t k = 0; k < cnt; k++, ramp_pos++) {
		uint32_t lut_word = mod->lut->w[(acc >> ACC_SHIFT) & LUT_MASK];

		if (ramp_pos < ramp || ramp_pos >= down) {
			int32_t gain = ramp_gain(mod, ramp_pos < ramp ? ramp_pos : mod->total - 1U - ramp_pos);
			int32_t i = (int32_t)(lut_word << 22) >> 22, q = (int32_t)(lut_word << 12) >> 22;

			lut_word = gfsk_word((i * gain + 16384) >> 15, (q * gain + 16384) >> 15);
		}
		dst[k] = lut_word;
		acc += inc_of(row[k]);
	}
}

/* Symbols *first to *last - 1 of a burst have all their neighbours in the bits and no ramp in them. */
static inline __attribute__((always_inline)) void steady_span(const struct gfsk_mod *mod, uint32_t *first,
							      uint32_t *last)
{
	*first = 1;
	*last = 0;
	if (mod->b.kind != GFSK_BURST) {
		return;
	}
	*first = (uint32_t)mod->b.lead + 1U;
	*last = (uint32_t)mod->b.lead + mod->b.nbits - 1U;
	if (mod->b.ramp != 0U) {
		uint32_t ramp_syms = (mod->b.ramp + GFSK_MOD_SPS - 1U) / GFSK_MOD_SPS;
		uint32_t down = (mod->total - mod->b.ramp) / GFSK_MOD_SPS;

		*first = *first > ramp_syms ? *first : ramp_syms;
		*last = *last < down ? *last : down;
	}
}

/* The general path's state at symbol sym_index: its three bits and the sum of those before it. */
static inline __attribute__((always_inline)) void load_bits(const struct gfsk_mod *mod, uint32_t sym_index,
							    int *bit_prev, int *bit_cur, int *bit_next,
							    int32_t *sum)
{
	*bit_prev = sym_at(mod, (int32_t)sym_index - 1);
	*bit_cur = sym_at(mod, (int32_t)sym_index);
	*bit_next = sym_at(mod, (int32_t)sym_index + 1);
	*sum = sym_sum(mod, (int32_t)sym_index - 1);
}

/* The increment row of a symbol with the given bits, and its start phase in *phi0. */
static inline __attribute__((always_inline)) const int16_t *bits_row(const struct gfsk_tab *tab, int bit_prev,
								     int bit_cur, int bit_next, int16_t *tmp,
								     int32_t *phi0)
{
	if (bit_prev != 0 && bit_cur != 0 && bit_next != 0) {
		unsigned int history =
			(bit_prev > 0 ? 4U : 0U) | (bit_cur > 0 ? 2U : 0U) | (bit_next > 0 ? 1U : 0U);

		*phi0 = tab->phi0[history];
		return tab->inc[history];
	}
	gfsk_tab_row(tab, bit_prev, bit_cur, bit_next, tmp, phi0);
	return tmp;
}

/* Words for samples [pos, pos + n) of a burst, loop or carrier, pos + n <= total. */
ESP_SDR_CODE(PACED_CHUNK, gen_range)
static void gen_range(const struct gfsk_mod *mod, uint32_t *dst, uint32_t pos, uint32_t count)
{
	const struct gfsk_tab *tab = mod->tab;
	const bool carrier = mod->b.kind == GFSK_CARRIER;
	uint32_t sym_index = pos / GFSK_MOD_SPS, sub_index = pos % GFSK_MOD_SPS;
	uint32_t ifb = sym_index * GFSK_MOD_SPS * (uint32_t)tab->if_inc;
	int bit_prev = 0, bit_cur = 0, bit_next = 0;
	int32_t sum = 0;
	int16_t zero_row[GFSK_MOD_SPS];
	int32_t zero_phi0 = 0;

	if (carrier) {
		gfsk_tab_row(tab, 0, 0, 0, zero_row, &zero_phi0);
	} else {
		load_bits(mod, sym_index, &bit_prev, &bit_cur, &bit_next, &sum);
		if (mod->b.kind == GFSK_LOOP && sym_index == 0U) {
			/* The periodic past nets to zero before bit 0: the sum up to bit -2 drops
			 * bit -1. */
			sum = -bit_prev;
		}
	}
	uint32_t s_a, s_b;

	steady_span(mod, &s_a, &s_b);
	while (count > 0U) {
		uint32_t cnt = GFSK_MOD_SPS - sub_index < count ? GFSK_MOD_SPS - sub_index : count;
		const int16_t *row;
		int16_t tmp[GFSK_MOD_SPS];
		int32_t phi0;
		uint32_t acc;

		if (sub_index == 0U && count >= GFSK_MOD_SPS && sym_index >= s_a && sym_index < s_b) {
			uint32_t nsym = count / GFSK_MOD_SPS < s_b - sym_index ? count / GFSK_MOD_SPS : s_b - sym_index;

			if (mod->rows != NULL) {
				gen_replay(mod, dst, sym_index, nsym, sum);
			} else {
				gen_steady(mod, dst, sym_index, nsym, sum);
			}
			dst += nsym * GFSK_MOD_SPS;
			pos += nsym * GFSK_MOD_SPS;
			count -= nsym * GFSK_MOD_SPS;
			sym_index += nsym;
			ifb += nsym * GFSK_MOD_SPS * (uint32_t)tab->if_inc;
			if (count > 0U) {
				/* Back to the general path: its state from the symbols at the new
				 * place. */
				load_bits(mod, sym_index, &bit_prev, &bit_cur, &bit_next, &sum);
			}
			continue;
		}
		if (carrier) {
			row = zero_row;
			phi0 = zero_phi0;
		} else {
			row = bits_row(tab, bit_prev, bit_cur, bit_next, tmp, &phi0);
		}
		acc = ((ifb + (uint32_t)tab->bit_step * (uint32_t)sum + (uint32_t)phi0) >> 16) +
		      ACC_BIAS;
		for (uint32_t k = 0; k < sub_index; k++) {
			acc += inc_of(row[k]);
		}
		row += sub_index;
		if (mod->b.ramp != 0U && (pos < mod->b.ramp || pos + cnt > mod->total - mod->b.ramp)) {
			emit_ramp(mod, acc, row, cnt, pos, dst);
		} else {
			emit(mod->lut->w, acc, row, cnt, dst);
		}
		dst += cnt;
		pos += cnt;
		count -= cnt;
		sub_index = 0;
		sym_index++;
		ifb += GFSK_MOD_SPS * (uint32_t)tab->if_inc;
		if (!carrier) {
			sum += bit_prev;
			bit_prev = bit_cur;
			bit_cur = bit_next;
			bit_next = sym_at(mod, (int32_t)sym_index + 1);
		}
	}
}

UBT_HOT(PACED_CHUNK, gfsk_mod_gen)
void gfsk_mod_gen(const struct gfsk_mod *mod, uint32_t *dst, uint64_t index, uint32_t count)
{
	if (mod->b.kind != GFSK_BURST) {
		uint32_t pos = (uint32_t)(index % mod->total);

		while (count > 0U) {
			uint32_t cnt = mod->total - pos < count ? mod->total - pos : count;

			gen_range(mod, dst, pos, cnt);
			dst += cnt;
			count -= cnt;
			pos = 0;
		}
		return;
	}
	if (index >= mod->total) {
		memset(dst, 0, (size_t)count * sizeof(*dst));
		return;
	}
	if (index + count > mod->total) {
		uint32_t cnt = mod->total - (uint32_t)index;

		gen_range(mod, dst, (uint32_t)index, cnt);
		memset(dst + cnt, 0, (size_t)(count - cnt) * sizeof(*dst));
		return;
	}
	gen_range(mod, dst, (uint32_t)index, count);
}

ESP_SDR_CODE(PACED_CHUNK, gfsk_mod_gen_cb)
void gfsk_mod_gen_cb(void *user, uint32_t *dst, uint64_t index, uint32_t count)
{
	gfsk_mod_gen(user, dst, index, count);
}

size_t gfsk_mod_fill(struct gfsk_mod *mod, uint32_t *dst, size_t count)
{
	if (mod->b.kind == GFSK_BURST) {
		if (mod->pos >= mod->total) {
			return 0;
		}
		if (count > mod->total - mod->pos) {
			count = mod->total - mod->pos;
		}
	}
	for (size_t done = 0; done < count;) {
		size_t chunk = count - done > 0x40000000U ? 0x40000000U : count - done;

		gfsk_mod_gen(mod, dst + done, mod->pos, (uint32_t)chunk);
		mod->pos = mod->b.kind == GFSK_BURST
				 ? mod->pos + (uint32_t)chunk
				 : (uint32_t)(((uint64_t)mod->pos + chunk) % mod->total);
		done += chunk;
	}
	return count;
}
