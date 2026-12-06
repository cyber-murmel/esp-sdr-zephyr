/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Transmit stream, flip scheduler: see txs_flip.h.
 */

#include <string.h>

#include <esp_sdr/esp_sdr_place.h>

#include "txs_flip.h"

int txs_flip_init(struct txs_flip *flip, const struct txs_flip_cfg *cfg, uint64_t first)
{
	if ((first & (TXS_GROUP_WORDS - 1U)) != 0U || cfg->cost <= cfg->zcost || cfg->chunk == 0U ||
	    cfg->write_lat > cfg->lock_lead ||
	    cfg->margin < cfg->lock_lead + cfg->chunk * cfg->zcost + cfg->overhead) {
		return -1;
	}
	memset(flip, 0, sizeof(*flip));
	flip->cfg = *cfg;
	flip->mode = TXS_RUN;
	flip->reason = TXS_STOP_NONE;
	atomic_init(&flip->req, 0);
	flip->next = first;
	flip->dac_group = txs_group_of(first - TXS_GROUP_WORDS);
	return 0;
}

/* Cycles left to the point of no return, negative when it has passed. */
ESP_SDR_CODE(PACED_CHUNK, cycles_to_pnr)
static int64_t cycles_to_pnr(const struct txs_flip *flip, const struct txs_pos *pos, uint64_t fill)
{
	uint64_t rest = txs_flip_hi(flip) - fill;
	int64_t zero_cycles;

	/* a window's rest and a cost per word are small: one 32 bit multiply, no 64 bit one */
	if (rest <= 0xffffU && flip->cfg.zcost <= 0xffffU) {
		zero_cycles = (int64_t)((uint32_t)rest * flip->cfg.zcost);
	} else {
		zero_cycles = (int64_t)(rest * flip->cfg.zcost);
	}
	return txs_pos_cycles_to(pos, flip->next) - zero_cycles - (int64_t)flip->cfg.margin;
}

ESP_SDR_CODE(PACED_CHUNK, txs_flip_poll)
enum txs_op txs_flip_poll(struct txs_flip *flip, const struct txs_pos *pos, uint64_t fill)
{
	bool final;
	int64_t to_due;
	/* a load first: the exchange (an atomic operation) only when another core asked */
	if (atomic_load_explicit(&flip->req, memory_order_relaxed) != 0U) {
		uint32_t req = atomic_exchange_explicit(&flip->req, 0, memory_order_acquire);

		if (req != 0U) {
			txs_flip_stop(flip, (enum txs_stop)req);
		}
	}
	final = flip->mode == TXS_DRAIN && flip->drain_left == 0U;
	if (flip->mode == TXS_OFF) {
		return TXS_OP_OFF;
	}
	to_due = txs_pos_cycles_to(pos, flip->next);
	if (to_due <= (int64_t)flip->cfg.lock_lead) {
		if (final) {
			flip->mode = TXS_OFF;
			flip->reason = TXS_STOP_DRAINED;
			return TXS_OP_OFF;
		}
		return TXS_OP_FLIP;
	}
	if (final || fill >= txs_flip_hi(flip)) {
		return TXS_OP_IDLE;
	}
	if (flip->mode == TXS_DRAIN || cycles_to_pnr(flip, pos, fill) <= 0) {
		return TXS_OP_ZERO;
	}
	return TXS_OP_FILL;
}

ESP_SDR_CODE(PACED_CHUNK, may_write_wide)
static bool may_write_wide(const struct txs_flip *flip, const struct txs_pos *pos, uint64_t fill,
			uint64_t from_word, uint64_t end_word)
{
	uint64_t window_end = txs_flip_hi(flip), gap = 0, above, below = 0, from, cur_after;

	if (end_word <= from_word || end_word <= flip->next || from_word >= window_end) {
		return true;
	}
	if (flip->mode != TXS_RUN || from_word < flip->next || end_word > window_end) {
		return false;
	}
	if (from_word < fill) {
		below = (end_word < fill ? end_word : fill) - from_word;
	}
	from = from_word > fill ? from_word : fill;
	gap = from_word > fill ? from_word - fill : 0;
	above = end_word > from ? end_word - from : 0;
	cur_after = end_word > fill ? end_word : fill;
	return txs_pos_cycles_to(pos, flip->next) >
	       (int64_t)((below + above) * flip->cfg.cost +
			 (gap + (window_end - cur_after)) * flip->cfg.zcost + flip->cfg.margin);
}

ESP_SDR_CODE(PACED_CHUNK, txs_flip_may_write)
bool txs_flip_may_write(const struct txs_flip *flip, const struct txs_pos *pos, uint64_t fill,
			uint64_t from_word, uint64_t end_word)
{
	uint64_t window_end = txs_flip_hi(flip);
	uint32_t from_off, end_off, fill_off, below, from, gap, above, cur_after, work;

	if (end_word <= from_word || end_word <= flip->next || from_word >= window_end) {
		return true;
	}
	if (flip->mode != TXS_RUN || from_word < flip->next || end_word > window_end) {
		return false;
	}
	if (fill < flip->next || fill > window_end || flip->cfg.cost > 0x7fffU ||
	    flip->cfg.zcost > 0x7fffU) {
		return may_write_wide(flip, pos, fill, from_word, end_word);
	}
	/* Everything lies in the window: offsets from its start are 32 bit, so are the products
	 * (at most 32768 words x 32767 cycles, twice).
	 */
	from_off = (uint32_t)(from_word - flip->next);
	end_off = (uint32_t)(end_word - flip->next);
	fill_off = (uint32_t)(fill - flip->next);
	below = from_off < fill_off ? (end_off < fill_off ? end_off : fill_off) - from_off : 0U;
	from = from_off > fill_off ? from_off : fill_off;
	gap = from_off > fill_off ? from_off - fill_off : 0U;
	above = end_off > from ? end_off - from : 0U;
	cur_after = end_off > fill_off ? end_off : fill_off;
	work = (below + above) * flip->cfg.cost +
	       (gap + TXS_GROUP_WORDS - cur_after) * flip->cfg.zcost;
	return txs_pos_cycles_to(pos, flip->next) > (int64_t)work + (int64_t)flip->cfg.margin;
}

ESP_SDR_CODE(PACED_CHUNK, txs_flip_fit)
uint64_t txs_flip_fit(const struct txs_flip *flip, const struct txs_pos *pos, uint64_t fill,
		      uint64_t from_word, uint64_t end)
{
	uint64_t window_end = txs_flip_hi(flip);
	uint64_t clip_from = from_word > flip->next ? from_word : flip->next;
	uint64_t best, top;

	if (end <= clip_from || clip_from >= window_end) {
		return end;
	}
	best = clip_from;
	top = end < window_end ? end : window_end;
	/* usually the whole range fits: one test instead of a search */
	if (txs_flip_may_write(flip, pos, fill, clip_from, top)) {
		return top;
	}
	while (best < top) {
		uint64_t mid = best + (top - best + 1U) / 2U;

		if (txs_flip_may_write(flip, pos, fill, clip_from, mid)) {
			best = mid;
		} else {
			top = mid - 1U;
		}
	}
	return best;
}

ESP_SDR_CODE(PACED_CHUNK, txs_flip_aim)
uint32_t txs_flip_aim(const struct txs_flip *flip, const struct txs_pos *pos)
{
	return txs_pos_counter_at(pos, flip->next) - flip->cfg.write_lat;
}

ESP_SDR_CODE(PACED_CHUNK, txs_flip_done)
uint32_t txs_flip_done(struct txs_flip *flip, uint64_t play, uint64_t fill, uint32_t data)
{
	int64_t lateness_words = (int64_t)(play - flip->next);
	uint32_t groups = 1;
	uint64_t window_end = txs_flip_hi(flip);

	flip->flips++;
	if (lateness_words > 0) {
		if ((uint64_t)lateness_words > flip->cfg.tol) {
			flip->late_flips++;
		} else {
			flip->slack_flips++;
		}
		if ((uint64_t)lateness_words > flip->late_worst) {
			flip->late_worst = (uint64_t)lateness_words;
		}
	} else if (lateness_words < 0) {
		flip->early_flips++;
		if ((uint64_t)-lateness_words > flip->early_worst) {
			flip->early_worst = (uint64_t)-lateness_words;
		}
	}
	if (lateness_words >= (int64_t)TXS_GROUP_WORDS) {
		/* Whole groups went by: the old window was never played from its own group and the
		 * window playing now was never refilled.
		 */
		groups = (uint32_t)(((uint64_t)lateness_words >> TXS_GROUP_SHIFT) + 1U);
		flip->missed_flips += groups - 1U;
		flip->stale_words += (uint64_t)groups << TXS_GROUP_SHIFT;
	} else if (lateness_words >= 0) {
		/* the late words, then whatever of the window was not written */
		uint64_t played_from = flip->next + (uint64_t)lateness_words;
		uint64_t from = fill > played_from ? fill : played_from;

		flip->stale_words +=
			(uint64_t)lateness_words + (from < window_end ? window_end - from : 0U);
	} else {
		flip->stale_words +=
			(uint64_t)-lateness_words + (fill < window_end ? window_end - fill : 0U);
	}
	flip->dac_group = txs_group_of(play > flip->next ? play : flip->next);
	flip->next += (uint64_t)groups << TXS_GROUP_SHIFT;

	if (data == 0U) {
		flip->zero_passes++;
	} else {
		flip->zero_passes = 0;
	}
	if (flip->mode == TXS_DRAIN) {
		if (groups > 1U) {
			flip->mode = TXS_OFF;
			flip->reason = TXS_STOP_MISSED;
		} else if (flip->drain_left != 0U) {
			flip->drain_left--;
		}
	} else if (flip->mode == TXS_RUN && flip->cfg.hang_passes != 0U &&
		   flip->zero_passes >= flip->cfg.hang_passes) {
		flip->mode = TXS_OFF;
		flip->reason = TXS_STOP_HANG;
	}
	return groups;
}

ESP_SDR_CODE(PACED_CHUNK, txs_flip_stop)
void txs_flip_stop(struct txs_flip *flip, enum txs_stop how)
{
	if (flip->mode == TXS_OFF) {
		return;
	}
	if (how == TXS_STOP_NOW) {
		flip->reason = TXS_STOP_NOW;
		flip->mode = TXS_OFF;
	} else if (how == TXS_STOP_DRAIN && flip->mode == TXS_RUN) {
		/* the countdown first: nothing may see DRAIN with a stale count */
		flip->drain_left = 2;
		flip->reason = TXS_STOP_DRAIN;
		flip->mode = TXS_DRAIN;
	}
}

void txs_flip_request(struct txs_flip *flip, enum txs_stop how)
{
	uint32_t old = atomic_load_explicit(&flip->req, memory_order_relaxed);

	/* the stronger request stays: NONE < DRAIN < NOW */
	while (old < (uint32_t)how &&
	       !atomic_compare_exchange_weak_explicit(&flip->req, &old, (uint32_t)how,
						      memory_order_release, memory_order_relaxed)) {
	}
}
