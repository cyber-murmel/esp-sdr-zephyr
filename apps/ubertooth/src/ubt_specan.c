/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Spectrum analyser math of the SPECAN mode, see ubt_specan.h.
 */

#include "ubt_specan.h"

#include <errno.h>
#include <string.h>

#include "ubt_attr.h"

#define HALF     (UBT_SPECAN_N / 2U)
/* Bin cell width 5/16 MHz and channel width 1 MHz in 1/32 MHz units. */
#define CELL_32  10
#define CHAN_32  32
#define LOG2_PTS 32U

/* 32768 (1 - cos(2 pi n / 256)) / 2 for n = 0 to 128: the periodic Hann window, Q15. */
static const uint16_t hann[HALF + 1U] = {
	0,     5,     20,    44,    79,    123,   177,   241,   315,   398,   491,   593,   705,
	827,   958,   1098,  1247,  1406,  1573,  1749,  1935,  2128,  2331,  2542,  2761,  2989,
	3224,  3468,  3719,  3978,  4244,  4518,  4799,  5087,  5381,  5682,  5990,  6304,  6624,
	6950,  7282,  7619,  7961,  8308,  8661,  9018,  9379,  9745,  10114, 10487, 10864, 11245,
	11628, 12014, 12403, 12794, 13188, 13583, 13980, 14378, 14778, 15179, 15580, 15982, 16384,
	16786, 17188, 17589, 17990, 18390, 18788, 19185, 19580, 19974, 20365, 20754, 21140, 21523,
	21904, 22281, 22654, 23023, 23389, 23750, 24107, 24460, 24807, 25149, 25486, 25818, 26144,
	26464, 26778, 27086, 27387, 27681, 27969, 28250, 28524, 28790, 29049, 29300, 29544, 29779,
	30007, 30226, 30437, 30640, 30833, 31019, 31195, 31362, 31521, 31670, 31810, 31941, 32063,
	32175, 32277, 32370, 32453, 32527, 32591, 32645, 32689, 32724, 32748, 32763, 32768,
};

/* 65536 log2(1 + i / 32). */
static const uint32_t log2_tab[LOG2_PTS + 1U] = {
	0,     2909,  5732,  8473,  11136, 13727, 16248, 18704, 21098, 23433, 25711,
	27936, 30109, 32234, 34312, 36346, 38336, 40286, 42196, 44068, 45904, 47705,
	49472, 51207, 52911, 54584, 56229, 57845, 59434, 60997, 62534, 64047, 65536,
};

const int16_t ubt_specan_w256[UBT_SPECAN_N] __attribute__((aligned(16))) = {
	32767, 0,     0,      32767, 23170, 23170, -23170, 23170, 30273, 12539, -12539, 30273,
	12539, 30273, -30273, 12539, 32137, 6393,  -6393,  32137, 18204, 27245, -27245, 18204,
	27245, 18204, -18204, 27245, 6393,  32137, -32137, 6393,  32609, 3212,  -3212,  32609,
	20787, 25329, -25329, 20787, 28898, 15446, -15446, 28898, 9512,  31356, -31356, 9512,
	31356, 9512,  -9512,  31356, 15446, 28898, -28898, 15446, 25329, 20787, -20787, 25329,
	3212,  32609, -32609, 3212,  32728, 1608,  -1608,  32728, 22005, 24279, -24279, 22005,
	29621, 14010, -14010, 29621, 11039, 30852, -30852, 11039, 31785, 7962,  -7962,  31785,
	16846, 28105, -28105, 16846, 26319, 19519, -19519, 26319, 4808,  32412, -32412, 4808,
	32412, 4808,  -4808,  32412, 19519, 26319, -26319, 19519, 28105, 16846, -16846, 28105,
	7962,  31785, -31785, 7962,  30852, 11039, -11039, 30852, 14010, 29621, -29621, 14010,
	24279, 22005, -22005, 24279, 1608,  32728, -32728, 1608,  32757, 804,   -804,   32757,
	22594, 23731, -23731, 22594, 29956, 13279, -13279, 29956, 11793, 30571, -30571, 11793,
	31971, 7179,  -7179,  31971, 17530, 27683, -27683, 17530, 26790, 18868, -18868, 26790,
	5602,  32285, -32285, 5602,  32521, 4011,  -4011,  32521, 20159, 25832, -25832, 20159,
	28510, 16151, -16151, 28510, 8739,  31580, -31580, 8739,  31113, 10278, -10278, 31113,
	14732, 29268, -29268, 14732, 24811, 21403, -21403, 24811, 2410,  32678, -32678, 2410,
	32678, 2410,  -2410,  32678, 21403, 24811, -24811, 21403, 29268, 14732, -14732, 29268,
	10278, 31113, -31113, 10278, 31580, 8739,  -8739,  31580, 16151, 28510, -28510, 16151,
	25832, 20159, -20159, 25832, 4011,  32521, -32521, 4011,  32285, 5602,  -5602,  32285,
	18868, 26790, -26790, 18868, 27683, 17530, -17530, 27683, 7179,  31971, -31971, 7179,
	30571, 11793, -11793, 30571, 13279, 29956, -29956, 13279, 23731, 22594, -22594, 23731,
	804,   32757, -32757, 804,
};

void ubt_specan_fft_ref(int16_t *iq_data)
{
	const int16_t *window = ubt_specan_w256;
	unsigned int stride = 1;

	for (unsigned int half_size = HALF; half_size > 0U; half_size >>= 1, stride <<= 1) {
		unsigned int index_a = 0;

		for (unsigned int j = 0; j < stride; j++, index_a += half_size) {
			int64_t twiddle_re = window[2U * j], twiddle_im = window[2U * j + 1U];

			for (unsigned int i = 0; i < half_size; i++, index_a++) {
				int16_t *pair_a = &iq_data[2U * index_a], *pair_b = &iq_data[2U * (index_a + half_size)];
				int64_t prod_re = twiddle_re * pair_b[0] + twiddle_im * pair_b[1], prod_im = twiddle_re * pair_b[1] - twiddle_im * pair_b[0];
				int64_t acc_re = (int64_t)pair_a[0] * 0x7fff, acc_im = (int64_t)pair_a[1] * 0x7fff;

				/* (a -+ t) / 2 with the kernel's rounding: sum + 0x7fff, then
				 * >> 16. */
				pair_b[0] = (int16_t)((acc_re - prod_re + 0x7fff) >> 16);
				pair_b[1] = (int16_t)((acc_im - prod_im + 0x7fff) >> 16);
				pair_a[0] = (int16_t)((acc_re + prod_re + 0x7fff) >> 16);
				pair_a[1] = (int16_t)((acc_im + prod_im + 0x7fff) >> 16);
			}
		}
	}
}

void ubt_specan_init(struct ubt_specan *specan, ubt_specan_fft_fn fft, unsigned int in_shift)
{
	specan->fft = fft;
	specan->in_shift = (uint8_t)(in_shift > 5U ? 5U : in_shift);
	ubt_specan_begin(specan);
}

void ubt_specan_begin(struct ubt_specan *specan)
{
	specan->frames = 0;
	memset(specan->acc, 0, sizeof(specan->acc));
}

void ubt_specan_dc(const uint32_t *words, size_t count, int *dc_i, int *dc_q)
{
	int32_t sum_i = 0, sum_q = 0;
	size_t cnt = 0;

	for (size_t k = 0; k < count; k += 8U, cnt++) {
		sum_i += (int32_t)(words[k] << 12) >> 22;
		sum_q += (int32_t)(words[k] << 22) >> 22;
	}
	if (cnt == 0U) {
		*dc_i = 0;
		*dc_q = 0;
		return;
	}
	/* Rounded to nearest. */
	*dc_i = (int)((sum_i + (int32_t)(cnt / 2U) * (sum_i < 0 ? -1 : 1)) / (int32_t)cnt);
	*dc_q = (int)((sum_q + (int32_t)(cnt / 2U) * (sum_q < 0 ? -1 : 1)) / (int32_t)cnt);
}

UBT_HOT(SAMPLE, ubt_specan_decode)
void ubt_specan_decode(const uint32_t *words, int dc_i, int dc_q, unsigned int in_shift,
			       int16_t *iq_data)
{
	const unsigned int sh = 15U - in_shift;
	const int32_t rnd = 1 << (sh - 1U);

	for (unsigned int sample = 0; sample < UBT_SPECAN_N; sample++) {
		uint32_t word = words[sample];
		int32_t win = hann[sample <= HALF ? sample : UBT_SPECAN_N - sample];
		int32_t i = ((int32_t)(word << 12) >> 22) - dc_i,
			q = ((int32_t)(word << 22) >> 22) - dc_q;

		iq_data[2U * sample] = (int16_t)((i * win + rnd) >> sh);
		iq_data[2U * sample + 1U] = (int16_t)((q * win + rnd) >> sh);
	}
}

UBT_HOT(SAMPLE, ubt_specan_accum)
void ubt_specan_accum(uint32_t *acc, const int16_t *iq_data)
{
	for (unsigned int k = 0; k < UBT_SPECAN_N; k++) {
		int32_t real = iq_data[2U * k], imag = iq_data[2U * k + 1U];

		acc[k] += (uint32_t)(real * real + imag * imag);
	}
}

UBT_HOT(CHUNK, ubt_specan_frame)
bool ubt_specan_frame(struct ubt_specan *specan, const uint32_t *words, int dc_i, int dc_q)
{
	if (specan->frames >= UBT_SPECAN_FRAMES_MAX) {
		return false;
	}
	ubt_specan_decode(words, dc_i, dc_q, specan->in_shift, specan->iq);
	specan->fft(specan->iq);
	ubt_specan_accum(specan->acc, specan->iq);
	specan->frames++;
	return true;
}

unsigned int ubt_specan_capture(struct ubt_specan *specan, const uint32_t *words, size_t word_count,
				unsigned int stride, unsigned int max_frames)
{
	unsigned int done = 0;
	int dc_i, dc_q;

	if (word_count < UBT_SPECAN_N || stride == 0U) {
		return 0;
	}
	ubt_specan_dc(words, word_count, &dc_i, &dc_q);
	for (size_t offset = 0; offset + UBT_SPECAN_N <= word_count && done < max_frames; offset += stride) {
		if (!ubt_specan_frame(specan, words + offset, dc_i, dc_q)) {
			break;
		}
		done++;
	}
	return done;
}

/* ---------------------------------------------------------------- levels */

static int floor_div(int numerator, int divisor)
{
	int q = numerator / divisor;

	return (numerator % divisor != 0 && ((numerator < 0) != (divisor < 0))) ? q - 1 : q;
}

static unsigned int rev8(unsigned int value)
{
	value = ((value & 0xf0U) >> 4) | ((value & 0x0fU) << 4);
	value = ((value & 0xccU) >> 2) | ((value & 0x33U) << 2);
	return ((value & 0xaaU) >> 1) | ((value & 0x55U) << 1);
}

uint64_t ubt_specan_chan_power(const struct ubt_specan *specan, int offset_mhz,
			       const struct ubt_specan_cal *cal)
{
	int mirrored_mhz = cal != NULL && cal->mirror ? -offset_mhz : offset_mhz;
	int band_lo = (2 * mirrored_mhz - 1) * (CHAN_32 / 2), band_hi = (2 * mirrored_mhz + 1) * (CHAN_32 / 2);
	int kmin = floor_div(band_lo, CELL_32) - 1, kmax = floor_div(band_hi, CELL_32) + 1;
	uint64_t sum = 0;

	for (int k = kmin; k <= kmax; k++) {
		int cell_lo = (2 * k - 1) * (CELL_32 / 2), cell_hi = (2 * k + 1) * (CELL_32 / 2);
		int overlap = (band_hi < cell_hi ? band_hi : cell_hi) - (band_lo > cell_lo ? band_lo : cell_lo);
		unsigned int bin = (unsigned int)k & (UBT_SPECAN_N - 1U);

		if (overlap <= 0 || k < -(int)HALF || k >= (int)HALF) {
			continue;
		}
		sum += (uint64_t)specan->acc[rev8(bin)] * (uint64_t)overlap *
		       (cal != NULL && cal->flat != NULL ? cal->flat[bin] : 4096U);
	}
	return sum >> 12;
}

/* 65536 log2(x), x >= 1. */
static uint32_t log2_q16(uint64_t value)
{
	unsigned int msb = 63U - (unsigned int)__builtin_clzll(value);
	uint32_t mantissa = (uint32_t)(msb >= 31U ? value >> (msb - 31U) : value << (31U - msb)) & 0x7fffffffU;
	unsigned int idx = mantissa >> 26;
	uint32_t fraction = (mantissa >> 10) & 0xffffU;

	return (msb << 16) + log2_tab[idx] +
	       (uint32_t)(((uint64_t)(log2_tab[idx + 1U] - log2_tab[idx]) * fraction) >> 16);
}

/* 256 * 10 log10(2) * log2: 6165 / 2^19 * 65536 = 770.6. */
static int32_t db_q8(uint32_t log2q16)
{
	return (int32_t)(((uint64_t)log2q16 * 6165U) >> 19);
}

int32_t ubt_specan_dbfs_q8(uint64_t power, unsigned int frames, unsigned int in_shift)
{
	/* 256 * (10 dB for the 10 per bin weights + 10 log10(0.375 * 2^18) for a full scale tone)
	 */
	const int32_t ref = 2560 + 12781;

	if (power == 0U || frames == 0U) {
		return INT32_MIN;
	}
	/* The tone's power gains 6.0206 dB per bit of input gain. */
	return db_q8(log2_q16(power)) - db_q8(log2_q16(frames)) - ref - (int32_t)(in_shift * 1541U);
}

int8_t ubt_specan_channel_raw(const struct ubt_specan *specan, int offset_mhz,
			      const struct ubt_specan_cal *cal)
{
	int32_t level_q8 = ubt_specan_dbfs_q8(ubt_specan_chan_power(specan, offset_mhz, cal), specan->frames,
				       specan->in_shift);
	int32_t value;

	if (level_q8 == INT32_MIN) {
		return INT8_MIN;
	}
	value = (level_q8 + cal->fs_dbm_q8 + UBT_RSSI_OFFSET * 256 + 128) >> 8;
	return (int8_t)(value < INT8_MIN ? INT8_MIN : (value > INT8_MAX ? INT8_MAX : value));
}

int32_t ubt_specan_cal_fs_dbm(const struct ubt_specan *specan, int offset_mhz,
			      const struct ubt_specan_cal *cal, int32_t known_dbm_q8)
{
	int32_t level_q8 = ubt_specan_dbfs_q8(ubt_specan_chan_power(specan, offset_mhz, cal), specan->frames,
				       specan->in_shift);

	return level_q8 == INT32_MIN ? INT32_MIN : known_dbm_q8 - level_q8;
}

/* ---------------------------------------------------------------- planning */

void ubt_specan_cfg_default(struct ubt_specan_cfg *cfg)
{
	cfg->span_mhz = UBT_SPECAN_SPAN_MHZ;
	cfg->excl_mhz = UBT_SPECAN_EXCL_MHZ;
	cfg->lo_min_mhz = 1;
	cfg->lo_max_mhz = UINT16_MAX;
}

static int iabs(int value)
{
	return value < 0 ? -value : value;
}

/* Whether every channel of [low, high] has a placement among lo[0..n). */
static bool plan_covers(const struct ubt_specan_plan *plan, const int *centers, unsigned int center_count)
{
	for (int freq_mhz = plan->low; freq_mhz <= plan->high; freq_mhz++) {
		bool covered = false;

		for (unsigned int i = 0; i < center_count && !covered; i++) {
			int distance = iabs(freq_mhz - centers[i]);

			covered = distance >= plan->excl_mhz && distance <= plan->span_mhz;
		}
		if (!covered) {
			return false;
		}
	}
	return true;
}

static int clamp_lo(int value, const struct ubt_specan_cfg *cfg)
{
	return value < cfg->lo_min_mhz ? cfg->lo_min_mhz : (value > cfg->lo_max_mhz ? cfg->lo_max_mhz : value);
}

/*
 * One LO: below the range, then above it, the whole range in the window of one side.
 * On success centers[0] holds it.
 */
static bool plan_one_center(const struct ubt_specan_plan *plan, const struct ubt_specan_cfg *cfg, int *centers)
{
	int span = plan->span_mhz, excl = plan->excl_mhz, mid = (span + excl) / 2;
	int low = plan->low, high = plan->high;
	int centre = (low + high) / 2;

	for (int side = 0; side < 2; side++) {
		int value;

		if (side == 0) {
			value = centre - mid;
			value = low - value < excl ? low - excl : value;
			value = high - value > span ? high - span : value;
		} else {
			value = centre + mid;
			value = value - high < excl ? high + excl : value;
			value = value - low > span ? low + span : value;
		}
		centers[0] = clamp_lo(value, cfg);
		if (plan_covers(plan, centers, 1U)) {
			return true;
		}
	}
	return false;
}

/* center_count LOs one window apart, centred on the range; false if they do not cover it. */
static bool plan_centers(const struct ubt_specan_plan *plan, const struct ubt_specan_cfg *cfg, int *centers,
			 unsigned int center_count)
{
	int span = plan->span_mhz, excl = plan->excl_mhz, smax = span - excl + 1;
	int range = plan->high - plan->low + 1;
	int cov = 2 * span + 1 + (int)(center_count - 1U) * smax;
	int first;

	if (cov < range) {
		return false;
	}
	first = plan->low + span - (cov - range) / 2;
	for (unsigned int i = 0; i < center_count; i++) {
		centers[i] = clamp_lo(first + (int)i * smax, cfg);
	}
	return plan_covers(plan, centers, center_count);
}

int ubt_specan_plan(struct ubt_specan_plan *plan, uint16_t low, uint16_t high,
		    const struct ubt_specan_cfg *cfg)
{
	struct ubt_specan_cfg def;
	int centers[UBT_SPECAN_LO_MAX];
	int span, excl, smax, mid, range;

	if (cfg == NULL) {
		ubt_specan_cfg_default(&def);
		cfg = &def;
	}
	if (low > high || cfg->excl_mhz < 1U || cfg->span_mhz <= cfg->excl_mhz) {
		return -EINVAL;
	}
	span = cfg->span_mhz;
	excl = cfg->excl_mhz;
	smax = span - excl + 1;
	mid = (span + excl) / 2;
	range = high - low + 1;
	memset(plan, 0, sizeof(*plan));
	plan->low = low;
	plan->high = high;
	plan->span_mhz = (uint8_t)span;
	plan->excl_mhz = (uint8_t)excl;

	for (unsigned int center_count = range <= smax ? 1U : 2U; center_count <= UBT_SPECAN_LO_MAX; center_count++) {
		bool found = center_count == 1U ? plan_one_center(plan, cfg, centers)
						: plan_centers(plan, cfg, centers, center_count);

		if (!found) {
			continue;
		}
		plan->n_lo = (uint8_t)center_count;
		for (unsigned int i = 0; i < center_count; i++) {
			plan->lo_mhz[i] = (uint16_t)centers[i];
		}
		return 0;
	}
	return -ERANGE;
}

int ubt_specan_lo_for(const struct ubt_specan_plan *plan, uint16_t mhz)
{
	int best = -1, best_score = 0, mid = (plan->span_mhz + plan->excl_mhz) / 2;

	for (unsigned int i = 0; i < plan->n_lo; i++) {
		int distance = iabs((int)mhz - (int)plan->lo_mhz[i]);
		int score = iabs(distance - mid);

		if (distance >= plan->excl_mhz && distance <= plan->span_mhz &&
		    (best < 0 || score < best_score)) {
			best = (int)i;
			best_score = score;
		}
	}
	return best;
}

unsigned int ubt_specan_collect(const struct ubt_specan *specan, const struct ubt_specan_plan *plan,
				unsigned int lo_idx, const struct ubt_specan_cal *cal, int8_t *raw)
{
	unsigned int count = 0;

	for (unsigned int freq_mhz = plan->low; freq_mhz <= plan->high; freq_mhz++) {
		if (ubt_specan_lo_for(plan, (uint16_t)freq_mhz) == (int)lo_idx) {
			raw[freq_mhz - plan->low] =
				ubt_specan_channel_raw(specan, (int)freq_mhz - (int)plan->lo_mhz[lo_idx], cal);
			count++;
		}
	}
	return count;
}

/* ----------------------------------------------------------------- packets */

void ubt_specan_packer_init(struct ubt_specan_packer *packer,
			    void (*clock)(void *, uint8_t *, uint32_t *),
			    void (*emit)(void *, const usb_pkt_rx *), void *user)
{
	memset(packer, 0, sizeof(*packer));
	packer->clock = clock;
	packer->emit = emit;
	packer->user = user;
}

void ubt_specan_pack(struct ubt_specan_packer *packer, uint16_t mhz, int8_t rssi)
{
	uint8_t *dst = &packer->pkt.data[3U * packer->n];

	dst[0] = (uint8_t)(mhz >> 8);
	dst[1] = (uint8_t)mhz;
	dst[2] = (uint8_t)rssi;
	if (++packer->n < UBT_SPECAN_TRIPLES) {
		return;
	}
	packer->n = 0;
	/* Upstream enqueue() for SPECAN sets only these; bytes 48 and 49 are never written. */
	packer->pkt.pkt_type = SPECAN;
	packer->pkt.status = 0;
	packer->pkt.channel = 0;
	packer->pkt.clkn_high = 0;
	packer->pkt.clk100ns = 0;
	packer->pkt.rssi_max = 0;
	packer->pkt.rssi_min = 0;
	packer->pkt.rssi_avg = 0;
	packer->pkt.rssi_count = 0;
	packer->pkt.reserved[0] = 0;
	packer->pkt.reserved[1] = 0;
	packer->pkt.data[3U * UBT_SPECAN_TRIPLES] = 0;
	packer->pkt.data[3U * UBT_SPECAN_TRIPLES + 1U] = 0;
	if (packer->clock != NULL) {
		packer->clock(packer->user, &packer->pkt.clkn_high, &packer->pkt.clk100ns);
	}
	if (packer->emit != NULL) {
		packer->emit(packer->user, &packer->pkt);
	}
}

void ubt_specan_pack_sweep(struct ubt_specan_packer *packer, uint16_t low, uint16_t high,
			   const int8_t *raw)
{
	for (unsigned int freq_mhz = low; freq_mhz <= high; freq_mhz++) {
		ubt_specan_pack(packer, (uint16_t)freq_mhz, raw[freq_mhz - low]);
	}
}

/* -------------------------------------------------------------- cost model */

uint32_t ubt_specan_sweep_us(unsigned int n_lo, unsigned int frames,
			     const struct ubt_specan_model *model)
{
	uint32_t retune_capture_us = model->retune_us + model->capture_us;
	uint32_t dsp = frames * (model->decode_us + model->fft_us + model->accum_us);

	if (model->overlap) {
		return n_lo * (retune_capture_us > dsp ? retune_capture_us : dsp);
	}
	return n_lo * (retune_capture_us + dsp) + model->sweep_us;
}
