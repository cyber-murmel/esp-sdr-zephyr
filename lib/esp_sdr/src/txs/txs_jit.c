/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Transmit stream, jitter cursor and loss handling: see txs_jit.h.
 */

#include <string.h>

#include <esp_sdr/esp_sdr_place.h>

#include "txs_jit.h"

int txs_jit_init(struct txs_jit *jit, const struct txs_flip *flip, uint32_t ahead, uint32_t depth)
{
	if (ahead < depth) {
		return -1;
	}
	memset(jit, 0, sizeof(*jit));
	jit->ahead = ahead;
	txs_jit_flip(jit, flip);
	return 0;
}

ESP_SDR_CODE(PACED_CHUNK, txs_jit_flip)
void txs_jit_flip(struct txs_jit *jit, const struct txs_flip *flip)
{
	if (!jit->closed && jit->started && jit->cursor < jit->hi) {
		jit->underruns++;
		jit->unfilled += jit->hi - jit->cursor;
	}
	jit->lo = flip->next;
	jit->hi = txs_flip_hi(flip);
	if (jit->cursor < jit->lo) {
		jit->cursor = jit->lo;
	}
	jit->closed = false;
	jit->win_data = 0;
	jit->nholes = 0;
}

ESP_SDR_CODE(PACED_CHUNK, hole_drop)
static void hole_drop(struct txs_jit *jit, uint32_t i)
{
	memmove(&jit->holes[i], &jit->holes[i + 1U],
		(jit->nholes - i - 1U) * sizeof(jit->holes[0]));
	jit->nholes--;
}

ESP_SDR_CODE(PACED_CHUNK, hole_add)
static void hole_add(struct txs_jit *jit, uint64_t from_word, uint64_t to_word)
{
	if (jit->nholes == TXS_HOLES) {
		hole_drop(jit, 0);
	}
	jit->holes[jit->nholes].lo = from_word;
	jit->holes[jit->nholes].hi = to_word;
	jit->nholes++;
}

/* Take [from_word, to_word) out of the holes. @return the words that were in them. */
ESP_SDR_CODE(PACED_CHUNK, hole_carve)
static uint64_t hole_carve(struct txs_jit *jit, uint64_t from_word, uint64_t to_word)
{
	uint64_t got = 0;

	for (uint32_t i = 0; i < jit->nholes;) {
		struct txs_span hole = jit->holes[i];

		if (hole.hi <= from_word || hole.lo >= to_word) {
			i++;
			continue;
		}
		got += (hole.hi < to_word ? hole.hi : to_word) -
		       (hole.lo > from_word ? hole.lo : from_word);
		hole_drop(jit, i);
		if (hole.lo < from_word) {
			hole_add(jit, hole.lo, from_word);
		}
		if (hole.hi > to_word) {
			hole_add(jit, to_word, hole.hi);
		}
		/* the pieces lie outside [from_word, to_word): start over, the order moved */
		i = 0;
	}
	return got;
}

/* The hull of the holes within [from_word, to_word) and their words. */
ESP_SDR_CODE(PACED_CHUNK, hole_hull)
static uint64_t hole_hull(const struct txs_jit *jit, uint64_t from_word, uint64_t to_word,
			  struct txs_span *hull)
{
	uint64_t got = 0;

	hull->lo = to_word;
	hull->hi = from_word;
	for (uint32_t i = 0; i < jit->nholes; i++) {
		uint64_t clip_from = jit->holes[i].lo > from_word ? jit->holes[i].lo : from_word;
		uint64_t clip_to = jit->holes[i].hi < to_word ? jit->holes[i].hi : to_word;

		if (clip_from >= clip_to) {
			continue;
		}
		got += clip_to - clip_from;
		hull->lo = clip_from < hull->lo ? clip_from : hull->lo;
		hull->hi = clip_to > hull->hi ? clip_to : hull->hi;
	}
	return got;
}

ESP_SDR_CODE(PACED_CHUNK, txs_jit_packet)
void txs_jit_packet(struct txs_jit *jit, uint64_t idx, uint32_t count_words, struct txs_place *out)
{
	uint64_t end = idx + count_words, clip_from, clip_to, cur = jit->cursor;

	memset(out, 0, sizeof(*out));
	if (count_words == 0U || end < idx) {
		out->verdict = TXS_PK_BAD;
		return;
	}
	if (end <= jit->lo) {
		jit->late += count_words;
		out->verdict = TXS_PK_LATE;
		out->used = count_words;
		return;
	}
	if (idx >= jit->hi) {
		if (idx - jit->hi >= jit->ahead) {
			jit->far += count_words;
			out->verdict = TXS_PK_FAR;
			out->used = count_words;
		} else {
			out->verdict = TXS_PK_WAIT;
		}
		return;
	}
	clip_from = idx > jit->lo ? idx : jit->lo;
	clip_to = end < jit->hi ? end : jit->hi;
	out->used = (uint32_t)(clip_to - idx);
	jit->late += clip_from - idx;
	if (jit->closed) {
		jit->late += clip_to - clip_from;
		out->verdict = TXS_PK_LATE;
		return;
	}
	out->verdict = TXS_PK_PLACE;
	if (clip_from >= cur) {
		if (clip_from > cur) {
			out->zero.lo = cur;
			out->zero.hi = clip_from;
			jit->lost += clip_from - cur;
			hole_add(jit, cur, clip_from);
		}
		out->put.lo = clip_from;
		out->put.hi = clip_to;
		jit->cursor = clip_to;
		jit->placed += clip_to - clip_from;
		jit->win_data += (uint32_t)(clip_to - clip_from);
		jit->started = true;
		return;
	}
	/* Below the cursor: a hole to fill, or a duplicate. */
	{
		struct txs_span hull;
		uint64_t below = (clip_to < cur ? clip_to : cur);
		uint64_t ovl = hole_hull(jit, clip_from, below, &hull);
		uint64_t fresh = clip_to > cur ? clip_to - cur : 0;

		if (ovl == 0U && fresh == 0U) {
			jit->dup += clip_to - clip_from;
			out->verdict = TXS_PK_DUP;
			return;
		}
		out->put.lo = ovl != 0U ? hull.lo : cur;
		out->put.hi = fresh != 0U ? clip_to : hull.hi;
		hole_carve(jit, clip_from, below);
		jit->recovered += ovl;
		jit->dup += (below - clip_from) - ovl;
		jit->placed += ovl + fresh;
		jit->win_data += (uint32_t)(ovl + fresh);
		jit->started = true;
		if (clip_to > cur) {
			jit->cursor = clip_to;
		}
	}
}

ESP_SDR_CODE(PACED_CHUNK, txs_jit_close)
void txs_jit_close(struct txs_jit *jit, bool drain, struct txs_span *zero)
{
	zero->lo = zero->hi = jit->cursor;
	if (jit->closed) {
		return;
	}
	if (jit->cursor < jit->hi) {
		zero->hi = jit->hi;
		jit->zeroed += jit->hi - jit->cursor;
		if (!drain && jit->started) {
			jit->underruns++;
		}
	}
	jit->cursor = jit->hi;
	jit->closed = true;
}
