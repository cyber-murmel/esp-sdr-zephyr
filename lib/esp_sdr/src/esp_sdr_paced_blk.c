/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Paced transmit, blocks ahead (esp_sdr_paced_blk.h). The fill runs phase by phase over a
 * block's inputs: the eight coefficients of a phase stay in registers, a word costs the loads
 * of two windows, 16 multiplies and the packing, and no state is kept between words.
 */

#include <string.h>

#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr_place.h>

#include "esp_sdr_paced_blk.h"

/* One word, each component clamped to +-511 and packed as esp_sdr_tx_word() does. */
static inline uint32_t pack(int32_t i, int32_t q)
{
	if (unlikely((uint32_t)(i + 511) > 1022U)) {
		i = i < 0 ? -511 : 511;
	}
	if (unlikely((uint32_t)(q + 511) > 1022U)) {
		q = q < 0 ? -511 : 511;
	}
	return ((uint32_t)i & 0x3ffU) | (((uint32_t)q & 0x3ffU) << 10);
}

/*
 * The word of phase @p phase at input @p input_idx: the coefficients loaded where they are used,
 * which keeps the register pressure low enough to spend no callee-saved registers (a step of one
 * word is the common one: it fits in a gap between two stores).
 */
ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_paced_blk_word)
__attribute__((optimize("O3"))) static void esp_sdr_paced_blk_word(struct esp_sdr_paced_blk *blk,
								   uint32_t phase,
								   uint32_t input_idx,
								   uint32_t word_idx)
{
	const int16_t *coef = blk->coef[phase];
	const int16_t *hist_i = &blk->xi[input_idx], *hist_q = &blk->xq[input_idx];
	int32_t acc_i = 0, acc_q = 0;

	/* Opaque to the optimizer: no hoisting of eight coefficients into eight saved registers. */
	__asm__ volatile("" : "+r"(coef));
	for (uint32_t k = 0; k < PBLK_TAPS; k++) {
		acc_i += coef[k] * hist_i[k];
		acc_q += coef[k] * hist_q[k];
	}
	blk->words[blk->fb][word_idx] = blk->upper | pack(acc_i >> 15, acc_q >> 15);
}

/* @p count words of phase @p phase from input @p input_idx on, the coefficients in registers. */
ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_paced_blk_run)
__attribute__((optimize("O3"))) static void esp_sdr_paced_blk_run(struct esp_sdr_paced_blk *blk,
								  uint32_t phase,
								  uint32_t input_idx,
								  uint32_t count, uint32_t word_idx)
{
	const int16_t *coef = blk->coef[phase];
	const int32_t coef0 = coef[0], coef1 = coef[1], coef2 = coef[2], coef3 = coef[3],
		      coef4 = coef[4], coef5 = coef[5], coef6 = coef[6], coef7 = coef[7];
	const int16_t *hist_i = &blk->xi[input_idx], *hist_q = &blk->xq[input_idx];
	uint32_t *out = &blk->words[blk->fb][word_idx];
	const uint32_t upper = blk->upper, interp = blk->l;

	for (uint32_t k = 0; k < count; k++) {
		int32_t acc_i = coef0 * hist_i[0] + coef1 * hist_i[1] + coef2 * hist_i[2] +
				coef3 * hist_i[3] + coef4 * hist_i[4] + coef5 * hist_i[5] +
				coef6 * hist_i[6] + coef7 * hist_i[7];
		int32_t acc_q = coef0 * hist_q[0] + coef1 * hist_q[1] + coef2 * hist_q[2] +
				coef3 * hist_q[3] + coef4 * hist_q[4] + coef5 * hist_q[5] +
				coef6 * hist_q[6] + coef7 * hist_q[7];

		*out = upper | pack(acc_i >> 15, acc_q >> 15);
		out += interp;
		hist_i++;
		hist_q++;
	}
}

/* Inputs @p units more, from the callback: the words themselves when there is no interpolation. */
ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_paced_blk_pull)
__attribute__((optimize("O3"))) static void esp_sdr_paced_blk_pull(struct esp_sdr_paced_blk *blk,
								   uint32_t units)
{
	const uint32_t block_inputs = blk->b, fill_block = blk->fb;
	uint32_t input_idx = blk->pulled, end = MIN(block_inputs, input_idx + units);

	if (input_idx == 0U) {
		for (uint32_t k = 0; k < ARRAY_SIZE(blk->miss[fill_block]); k++) {
			blk->miss[fill_block][k] = 0;
		}
		blk->miss_n[fill_block] = 0;
	}
	for (; input_idx < end; input_idx++) {
		int16_t i = 0, q = 0;

		if (!blk->input(blk->user, &i, &q)) {
			i = 0;
			q = 0;
			blk->miss[fill_block][input_idx / 32U] |= 1U << (input_idx % 32U);
			blk->miss_n[fill_block]++;
		}
		/* Full scale 32767 to the DAC's 511. */
		blk->xi[PBLK_TAPS - 1U + input_idx] = (int16_t)(i >> 6);
		blk->xq[PBLK_TAPS - 1U + input_idx] = (int16_t)(q >> 6);
		if (blk->l == 1U) {
			/* No interpolation: the input goes to the DAC as it is. */
			blk->words[fill_block][input_idx] = blk->upper | pack(i >> 6, q >> 6);
		}
	}
	blk->pulled = input_idx;
}

ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_paced_blk_fill)
void esp_sdr_paced_blk_fill(struct esp_sdr_paced_blk *blk, uint32_t units)
{
	if (!esp_sdr_paced_blk_work(blk)) {
		return;
	}
	if (blk->pulled < blk->b) {
		esp_sdr_paced_blk_pull(blk, units);
	} else if (blk->l > 1U && blk->ph < blk->l) {
		uint32_t cnt = MIN(units, blk->b - blk->n);

		if (cnt == 1U) {
			esp_sdr_paced_blk_word(blk, blk->ph, blk->n, blk->wi);
		} else {
			esp_sdr_paced_blk_run(blk, blk->ph, blk->n, cnt, blk->wi);
		}
		blk->n += cnt;
		blk->wi += cnt * blk->l;
		if (blk->n == blk->b) {
			blk->n = 0;
			blk->ph++;
			blk->wi = blk->ph;
		}
	} else {
		/* Done, a step of its own: the next block's history is the last inputs of this one.
		 */
		for (uint32_t k = 0; k < PBLK_TAPS - 1U; k++) {
			blk->xi[k] = blk->xi[blk->b + k];
			blk->xq[k] = blk->xq[blk->b + k];
		}
		/* The words and the miss map first, then the block is the play side's. */
		__atomic_store_n(&blk->state[blk->fb], PBLK_READY, __ATOMIC_RELEASE);
		blk->fb = blk->fb + 1U == PBLK_N ? 0U : blk->fb + 1U;
		blk->pulled = 0;
		blk->ph = 0;
		blk->n = 0;
		blk->wi = 0;
	}
}

ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_paced_blk_swap)
uint32_t esp_sdr_paced_blk_swap(struct esp_sdr_paced_blk *blk)
{
	uint32_t next_block = blk->pb + 1U == PBLK_N ? 0U : blk->pb + 1U;

	blk->idx = 0;
	if (blk->primed &&
	    __atomic_load_n(&blk->state[next_block], __ATOMIC_ACQUIRE) == PBLK_READY) {
		blk->done_in += blk->b;
		blk->done_miss += blk->miss_n[blk->pb];
		blk->replay = false;
		/* Our last read of the block is done: the fill side may take it. */
		__atomic_store_n(&blk->state[blk->pb], PBLK_FREE, __ATOMIC_RELEASE);
		__atomic_store_n(&blk->state[next_block], PBLK_PLAYING, __ATOMIC_RELAXED);
		blk->pb = next_block;
		blk->cur = blk->words[next_block];
	} else {
		/* Not primed (no sync, or its prefill late): the idle block again. */
		blk->starved++;
		blk->replay = true;
	}
	return blk->starved;
}

void esp_sdr_paced_blk_init(struct esp_sdr_paced_blk *blk, uint32_t interp, uint32_t words,
			    int16_t coef[][PBLK_TAPS], uint32_t upper,
			    esp_sdr_tx_paced_input_t input, void *user)
{
	memset(blk, 0, sizeof(*blk));
	blk->input = input;
	blk->user = user;
	blk->upper = upper;
	blk->l = interp;
	blk->w = words;
	blk->b = words / interp;
	for (uint32_t phase = 0; phase < interp; phase++) {
		for (uint32_t k = 0; k < PBLK_TAPS; k++) {
			blk->coef[phase][k] = coef[phase][PBLK_TAPS - 1U - k];
		}
	}
	for (uint32_t k = 0; k < PBLK_MAX_WORDS; k++) {
		blk->idle[k] = upper;
	}
	blk->cur = blk->idle;
	/* The first pop is a swap, which replays the idle block until the play. */
	blk->idx = blk->w;
}

void esp_sdr_paced_blk_prefill(struct esp_sdr_paced_blk *blk)
{
	while (__atomic_load_n(&blk->state[0], __ATOMIC_ACQUIRE) != PBLK_READY ||
	       __atomic_load_n(&blk->state[1], __ATOMIC_ACQUIRE) != PBLK_READY) {
		esp_sdr_paced_blk_fill(blk, blk->w);
	}
}

void esp_sdr_paced_blk_play(struct esp_sdr_paced_blk *blk)
{
	blk->pb = 0;
	blk->idx = 0;
	blk->cur = blk->words[0];
	blk->replay = false;
	__atomic_store_n(&blk->state[0], PBLK_PLAYING, __ATOMIC_RELAXED);
	blk->primed = true;
}

void esp_sdr_paced_blk_prime(struct esp_sdr_paced_blk *blk)
{
	esp_sdr_paced_blk_prefill(blk);
	esp_sdr_paced_blk_play(blk);
}

void esp_sdr_paced_blk_stats(const struct esp_sdr_paced_blk *blk, uint64_t *samples,
			     uint32_t *events)
{
	/* The per-word path takes an input with the first word of its phases. */
	uint32_t played_inputs =
		blk->replay ? blk->b : MIN(blk->b, (blk->idx + blk->l - 1U) / blk->l);
	uint32_t miss = 0;

	if (!blk->primed) {
		played_inputs = 0;
	}

	for (uint32_t input_idx = 0; input_idx < played_inputs; input_idx++) {
		miss += (blk->miss[blk->pb][input_idx / 32U] >> (input_idx % 32U)) & 1U;
	}
	*samples = (uint64_t)blk->done_in + played_inputs;
	*events = blk->done_miss + miss;
}
