/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Soft LoRa transmitter, see include/esp_sdr/lora_tx.h. The chirp phase follows up_phase() of
 * apps/lora/tools/lora_ref.py: for a chirp of value s the phase in turns at chip time t is
 *   P(t) = (s / N - 1 / 2) t + t^2 / (2 N), minus t from the fold at t = N - s on,
 * with t = a + j r for sample j of the chirp: a the chip time of its first sample (below r) and
 * r = bw / fs the chips per sample. P is a quadratic in j, so the phase advances by a frequency
 * word that grows by a constant step. All the fractions are Q64 (a whole turn is 2^64, the wrap
 * of the unsigned type is the wrap of the phase).
 */

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <esp_sdr/lora_tx.h>
#include <esp_sdr/esp_sdr_place.h>

/* Samples between two closed form evaluations of the phase: the 32 bit loop loses under 1e-5 of a
 * turn in that time at the smallest step it can hold, and the 64 bit evaluation costs about 100
 * cycles. */
#define LORA_TX_BLOCK 256U
#define LORA_TX_TURN 1024U
#define LORA_TX_TAU 6.283185307179586
#define LORA_TX_NO_FOLD UINT32_MAX
/* 0.45 of the sample rate: the band edge of the receiver's front end filter. */
#define LORA_TX_BAND_NUM 9U
#define LORA_TX_BAND_DEN 20U

static uint64_t mul_high_q64(uint64_t factor_a, uint64_t factor_b)
{
	uint64_t low_low = (uint64_t)(uint32_t)factor_a * (uint32_t)factor_b;
	uint64_t low_high = (uint64_t)(uint32_t)factor_a * (factor_b >> 32);
	uint64_t high_low = (factor_a >> 32) * (uint32_t)factor_b;
	uint64_t high_high = (factor_a >> 32) * (factor_b >> 32);
	uint64_t middle = (low_low >> 32) + (uint32_t)low_high + (uint32_t)high_low;

	return high_high + (low_high >> 32) + (high_low >> 32) + (middle >> 32);
}

/* floor(num / bw) by the reciprocal: the product is at most one or two short, so no 64 bit divide. */
static uint64_t divide_by_bandwidth(const struct lora_tx_state *gen, uint64_t num)
{
	uint64_t quotient = mul_high_q64(num, gen->inv_bw_q64);
	uint64_t rest = num - quotient * gen->bw_hz;

	while (rest >= gen->bw_hz) {
		quotient++;
		rest -= gen->bw_hz;
	}
	return quotient;
}

static uint64_t ceil_divide_by_bandwidth(const struct lora_tx_state *gen, uint64_t num)
{
	return divide_by_bandwidth(gen, num + gen->bw_hz - 1U);
}

static uint64_t negate_q64(uint64_t value, bool negate)
{
	return negate ? 0U - value : value;
}

static int16_t table_round(double value)
{
	return (int16_t)lrint(value);
}

static void table_build(struct lora_tx_state *gen, int16_t amp)
{
	int16_t quarter[LORA_TX_TURN / 4 + 1];

	for (unsigned int i = 0; i < sizeof(quarter) / sizeof(quarter[0]); i++) {
		quarter[i] = table_round(amp * cos(LORA_TX_TAU * i / LORA_TX_TURN));
	}
	for (unsigned int i = 0; i < LORA_TX_TABLE_SIZE; i++) {
		unsigned int turn_pos = i & (LORA_TX_TURN - 1U);

		if (turn_pos <= LORA_TX_TURN / 4) {
			gen->table[i] = quarter[turn_pos];
		} else if (turn_pos <= LORA_TX_TURN / 2) {
			gen->table[i] = -quarter[LORA_TX_TURN / 2 - turn_pos];
		} else if (turn_pos <= LORA_TX_TURN * 3 / 4) {
			gen->table[i] = -quarter[turn_pos - LORA_TX_TURN / 2];
		} else {
			gen->table[i] = quarter[LORA_TX_TURN - turn_pos];
		}
	}
}

void lora_tx_cfg_defaults(struct lora_tx_cfg *cfg)
{
	*cfg = (struct lora_tx_cfg){.sf = 7, .cr = 1, .crc = true, .ldro = LORA_LDRO_AUTO,
				    .sync = LORA_TX_SYNC_DEFAULT,
				    .preamble = LORA_TX_PREAMBLE_DEFAULT, .bw_hz = 812500,
				    .fs_hz = 4000000, .amp = 16384};
}

static int cfg_check(const struct lora_tx_cfg *cfg)
{
	int64_t offset_hz = (int64_t)cfg->if_hz + cfg->cfo_hz;
	uint64_t edge_hz;

	if (cfg->sf < 5 || cfg->sf > 12 || cfg->cr < 1 || cfg->cr > 4 || cfg->ldro > LORA_LDRO_ON ||
	    cfg->amp < 1 || cfg->preamble < 1 || cfg->bw_hz == 0 || cfg->fs_hz == 0) {
		return -EINVAL;
	}
	edge_hz = (uint64_t)(offset_hz < 0 ? -offset_hz : offset_hz) + cfg->bw_hz / 2U;
	if (edge_hz * LORA_TX_BAND_DEN >= (uint64_t)cfg->fs_hz * LORA_TX_BAND_NUM) {
		return -EINVAL;
	}
	return 0;
}

static void rates_setup(struct lora_tx_state *gen, const struct lora_tx_cfg *cfg)
{
	int64_t offset_hz = (int64_t)cfg->if_hz + cfg->cfo_hz;
	uint64_t magnitude;

	gen->bw_hz = cfg->bw_hz;
	gen->fs_hz = cfg->fs_hz;
	gen->inv_fs_q64 = UINT64_MAX / cfg->fs_hz;
	gen->inv_bw_q64 = UINT64_MAX / cfg->bw_hz;
	gen->rate_q64 = (uint64_t)cfg->bw_hz * gen->inv_fs_q64;
	gen->rate_sq_q64 = mul_high_q64(gen->rate_q64, gen->rate_q64);
	magnitude = (uint64_t)(offset_hz < 0 ? -offset_hz : offset_hz) * gen->inv_fs_q64;
	gen->carrier_q64 = negate_q64(magnitude, offset_hz < 0);
}

int lora_tx_init(struct lora_tx_state *gen, const struct lora_tx_cfg *cfg, const uint8_t *payload,
		 size_t len)
{
	uint64_t chips;
	int nsyms;
	int config_error = cfg_check(cfg);

	if (config_error != 0) {
		return config_error;
	}
	if (len > LORA_PHY_MAX_PAYLOAD) {
		return -EMSGSIZE;
	}
	nsyms = lora_phy_encode(payload, len, cfg->sf, cfg->cr, cfg->crc,
				(enum lora_phy_ldro)cfg->ldro, gen->syms, LORA_PHY_MAX_SYMBOLS);
	if (nsyms < 0) {
		return nsyms;
	}
	gen->chirp_open = false;
	gen->chirp_pos = 0;
	gen->start_rem = 0;
	gen->start_sample = 0;
	gen->sf = cfg->sf;
	gen->invert = cfg->iq_invert;
	gen->preamble = cfg->preamble;
	gen->nsyms = (uint16_t)nsyms;
	gen->gap = cfg->sf < 7 ? 2 : 0;
	gen->sync_a = (uint16_t)(((cfg->sync >> 4) << 3) & ((1U << cfg->sf) - 1U));
	gen->sync_b = (uint16_t)(((cfg->sync & 15U) << 3) & ((1U << cfg->sf) - 1U));
	gen->chirp_next = 0;
	gen->chirp_count = (uint16_t)(cfg->preamble + 5 + gen->gap + nsyms);
	rates_setup(gen, cfg);
	table_build(gen, cfg->amp);
	chips = ((uint64_t)cfg->preamble + 4U + gen->gap + (uint64_t)nsyms) << cfg->sf;
	chips += (1ULL << cfg->sf) / 4U;
	gen->total_samples = (chips * cfg->fs_hz + cfg->bw_hz - 1U) / cfg->bw_hz;
	return (int)gen->total_samples;
}

/* ------------------------------------------------------------------ chirps */

/* Value, direction and length in chips of chirp number index: preamble, two sync chirps, two
 * downchirps and a quarter one, the gap of SF5 and SF6, then the symbols. */
static void chirp_describe(const struct lora_tx_state *gen, uint16_t index, uint16_t *value,
			   bool *down, uint32_t *chips)
{
	uint32_t symbol_chips = 1U << gen->sf;
	uint16_t after_preamble = index - gen->preamble;

	*value = 0;
	*down = false;
	*chips = symbol_chips;
	if (index < gen->preamble) {
		return;
	}
	if (after_preamble < 2) {
		*value = after_preamble == 0 ? gen->sync_a : gen->sync_b;
		return;
	}
	if (after_preamble < 5) {
		*down = true;
		*chips = after_preamble == 4 ? symbol_chips / 4U : symbol_chips;
		return;
	}
	if (after_preamble >= 5U + gen->gap) {
		*value = gen->syms[after_preamble - 5U - gen->gap];
	} else {
		/* The SX1280 sends the two gap chirps at value 1 (the Gray symbol offset, measured on
		 * 12 SF5/6 recordings), not 0. */
		*value = 1;
	}
}

/* Phase and frequency word of the chirp at its first sample, from its start time a (Q64 chips). */
static void chirp_start_terms(const struct lora_tx_state *gen, uint64_t start_q64, uint16_t value,
			      uint64_t *phase, uint64_t *freq)
{
	int32_t slope = 2 * (int32_t)value - (1 << gen->sf);
	uint64_t slope_q64 = (uint64_t)abs(slope) << (63 - gen->sf);
	bool negative = slope < 0;
	uint64_t slope_start = negate_q64(mul_high_q64(start_q64, slope_q64), negative);
	uint64_t slope_rate = negate_q64(mul_high_q64(gen->rate_q64, slope_q64), negative);
	uint64_t cross = mul_high_q64(start_q64, gen->rate_q64);

	*phase = slope_start + (mul_high_q64(start_q64, start_q64) >> (gen->sf + 1));
	*freq = slope_rate + (gen->rate_sq_q64 >> (gen->sf + 1)) + (cross >> gen->sf);
}

/* Where the chirp of value folds down by the bandwidth: the first sample at or after chip N - s. */
static void chirp_fold_setup(struct lora_tx_state *gen, uint16_t value, bool down)
{
	uint64_t fold_time;
	uint64_t fold_sample;

	gen->fold_pos = LORA_TX_NO_FOLD;
	if (down || value == 0) {
		return;
	}
	fold_time = ((uint64_t)((1U << gen->sf) - value)) * gen->fs_hz - gen->start_rem;
	fold_sample = ceil_divide_by_bandwidth(gen, fold_time);
	if (fold_sample >= gen->chirp_samples) {
		return;
	}
	gen->fold_pos = (uint32_t)fold_sample;
	gen->fold_eps_q64 = (fold_sample * gen->bw_hz - fold_time) * gen->inv_fs_q64;
}

static void chirp_open(struct lora_tx_state *gen)
{
	uint64_t start_q64 = gen->start_rem * gen->inv_fs_q64;
	uint64_t phase, freq, step, chip_time;
	uint32_t chips;
	uint16_t value;
	bool down;

	chirp_describe(gen, gen->chirp_next, &value, &down, &chips);
	chip_time = (uint64_t)chips * gen->fs_hz - gen->start_rem;
	gen->chirp_samples = (uint32_t)ceil_divide_by_bandwidth(gen, chip_time);
	chirp_start_terms(gen, start_q64, value, &phase, &freq);
	step = gen->rate_sq_q64 >> gen->sf;
	gen->chirp_negated = down != gen->invert;
	phase = negate_q64(phase, gen->chirp_negated) + gen->carrier_q64 * gen->start_sample;
	freq = negate_q64(freq, gen->chirp_negated) + gen->carrier_q64;
	gen->seg_step_q64 = negate_q64(step, gen->chirp_negated);
	gen->seg_phase_q64 = phase;
	gen->seg_freq_q64 = freq;
	gen->seg_pos = 0;
	gen->chirp_pos = 0;
	gen->block_left = LORA_TX_BLOCK;
	gen->phase = (uint32_t)(phase >> 32);
	gen->freq = (uint32_t)(freq >> 32);
	gen->step = (uint32_t)(gen->seg_step_q64 >> 32);
	chirp_fold_setup(gen, value, down);
	gen->chirp_open = true;
	/* the next chirp starts where this one's last sample leaves the time */
	gen->start_rem = gen->start_rem + (uint64_t)gen->chirp_samples * gen->bw_hz -
			(uint64_t)chips * gen->fs_hz;
	gen->start_sample += gen->chirp_samples;
	gen->chirp_next++;
}

/* Phase and frequency word at the sample pos of the chirp, from the segment constants. */
static void segment_evaluate(const struct lora_tx_state *gen, uint64_t *phase, uint64_t *freq)
{
	uint64_t since = gen->chirp_pos - gen->seg_pos;
	uint64_t pairs = (since * (since - 1U)) >> 1;

	*phase = gen->seg_phase_q64 + gen->seg_freq_q64 * since + gen->seg_step_q64 * pairs;
	*freq = gen->seg_freq_q64 + gen->seg_step_q64 * since;
}

static void segment_load(struct lora_tx_state *gen)
{
	gen->phase = (uint32_t)(gen->seg_phase_q64 >> 32);
	gen->freq = (uint32_t)(gen->seg_freq_q64 >> 32);
	gen->block_left = LORA_TX_BLOCK;
}

/* Re-anchor the 32 bit loop on the closed form at the current sample. */
static void segment_resync(struct lora_tx_state *gen)
{
	uint64_t phase, freq;

	segment_evaluate(gen, &phase, &freq);
	gen->phase = (uint32_t)(phase >> 32);
	gen->freq = (uint32_t)(freq >> 32);
	gen->block_left = LORA_TX_BLOCK;
}

/* The fold: the phase gives back the time since the fold, the frequency drops by the bandwidth
 * (a mirrored or down chirp runs the other way). */
static void segment_fold(struct lora_tx_state *gen)
{
	uint64_t phase, freq;

	segment_evaluate(gen, &phase, &freq);
	gen->seg_phase_q64 = phase + negate_q64(gen->fold_eps_q64, !gen->chirp_negated);
	gen->seg_freq_q64 = freq + negate_q64(gen->rate_q64, !gen->chirp_negated);
	gen->seg_pos = gen->chirp_pos;
	gen->fold_pos = LORA_TX_NO_FOLD;
	segment_load(gen);
}

/* ------------------------------------------------------------------ samples */

/* The inner loop: interpolated table lookup, then the two accumulators. */
ESP_SDR_HOT_WITH(PACED_SAMPLE, lora_tx_synthesize, noinline, noclone)
static void lora_tx_synthesize(const int16_t *table, uint32_t *phase_inout, uint32_t *freq_inout,
			       uint32_t step, struct esp_sdr_iq16 *out, uint32_t count)
{
	uint32_t phase = *phase_inout;
	uint32_t freq = *freq_inout;

	for (uint32_t i = 0; i < count; i++) {
		const int16_t *entry = table + (phase >> 22);
		int32_t fraction = (phase >> 6) & 0xFFFFU;
		int32_t cos_low = entry[0];
		int32_t sin_low = entry[768];

		out[i].i = (int16_t)(cos_low + (((entry[1] - cos_low) * fraction) >> 16));
		out[i].q = (int16_t)(sin_low + (((entry[769] - sin_low) * fraction) >> 16));
		phase += freq;
		freq += step;
	}
	*phase_inout = phase;
	*freq_inout = freq;
}

static uint32_t run_length(const struct lora_tx_state *gen, size_t room)
{
	uint32_t run = gen->chirp_samples - gen->chirp_pos;

	if (gen->block_left < run) {
		run = gen->block_left;
	}
	if (gen->fold_pos != LORA_TX_NO_FOLD && gen->fold_pos - gen->chirp_pos < run) {
		run = gen->fold_pos - gen->chirp_pos;
	}
	return room < run ? (uint32_t)room : run;
}

static size_t chirp_render(struct lora_tx_state *gen, struct esp_sdr_iq16 *out, size_t room)
{
	uint32_t run;

	if (gen->chirp_pos == gen->fold_pos) {
		segment_fold(gen);
	} else if (gen->block_left == 0) {
		segment_resync(gen);
	}
	run = run_length(gen, room);
	lora_tx_synthesize(gen->table, &gen->phase, &gen->freq, gen->step, out, run);
	gen->chirp_pos += run;
	gen->block_left -= run;
	if (gen->chirp_pos == gen->chirp_samples) {
		gen->chirp_open = false;
	}
	return run;
}

size_t lora_tx_render(struct lora_tx_state *gen, struct esp_sdr_iq16 *out, size_t count)
{
	size_t written = 0;

	while (written < count) {
		if (!gen->chirp_open) {
			if (gen->chirp_next == gen->chirp_count) {
				break;
			}
			chirp_open(gen);
		}
		written += chirp_render(gen, out + written, count - written);
	}
	return written;
}
