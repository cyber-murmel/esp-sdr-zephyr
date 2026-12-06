/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The radio's output staged in internal RAM (esp_sdr_ring_stage.h): the S3's SRAM bank 2, the
 * S31's capture bank. Everything lives in the stage itself: its header (the counts, the hole
 * log, the sink's own state) and the words. The sink writes its claim (the count the put will
 * reach), the words, its position and then (after a barrier) the count; a reader keeps its own
 * count and word position, which agree, takes the newest count to see what is new and trusts
 * the words it read while the claim stays within a stage of them. Internal SRAM is not cached
 * on either, so the two CPUs see the same bytes.
 */

#include <stddef.h>
#include <string.h>

#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_ring_stage.h>

#ifdef ESP_SDR_STAGE_HOST
/* tests/host/test_ring_stage.py: the stage in the test's buffer, built with the host compiler. */
#define ALWAYS_INLINE                 inline __attribute__((always_inline))
#define ARG_UNUSED(x)                 (void)(x)
#define MIN(a, b)                     ((a) < (b) ? (a) : (b))
#define BUILD_ASSERT(c, m)            _Static_assert(c, m)
#define barrier_dmem_fence_full()     __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define STAGE_SPACE                   0x10000U
extern unsigned char esp_sdr_stage_host_bank[];
#define STAGE_BANK                    ((void *)esp_sdr_stage_host_bank)
#else
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#include <esp_attr.h>

#include "esp_sdr_priv.h"

#if defined(CONFIG_SOC_SERIES_ESP32S31)
/*
 * The capture bank (TCM group 3) past the dump ring's words there (its RING, 32 KiB, from the
 * bank's start). During a ring run group 2 is the engine's but for the turns, so the CPUs see
 * none of it (measured: reads give the engine's words, writes are lost); group 3 is theirs but
 * for the turns, which park the other core. No burst lands in the bank meanwhile. Not cached,
 * as the S3's banks are not.
 */
#define STAGE_OFFSET 0x8000U
#define STAGE_BANK   ((void *)((uintptr_t)__esp_sdr_bank_start + STAGE_OFFSET))
#define STAGE_SPACE  (0x1A010U - STAGE_OFFSET)
#else
/* Bank 2: the burst bank the ring leaves alone with spare_bank_app. */
#define STAGE_BANK  ((void *)(DUMP_BANK0_ADDR + 2U * DUMP_BANK_SIZE))
#define STAGE_SPACE DUMP_BANK_SIZE
#endif
#endif

#define STAGE_HOLES 32U

struct hole {
	/* The written count of the hole's first sample, and that sample's stream index. */
	uint32_t at, rsvd;
	uint64_t index;
};

struct stage {
	/*
	 * Samples written (modulo 2^32), hole log entries written, where the next word goes, and
	 * the count a put under way will reach (its words may be overwritten already).
	 */
	volatile uint32_t written, holes, wpos, claim;
	/* The sink's: the ring's next output index (before halving), the stream index of the next
	 * sample, the held half of a pair and its ring index. */
	uint8_t halve, have, fresh, rsvd;
	uint64_t expect, next, h_at;
	int16_t hi, hq;
	/* Counts esp_sdr_stage_init() calls: a reader of an earlier one starts over. */
	volatile uint32_t gen;
	struct hole hole[STAGE_HOLES];
	uint32_t w[ESP_SDR_STAGE_WORDS];
};

BUILD_ASSERT(sizeof(struct stage) <= STAGE_SPACE, "stage: larger than its room");

#define STAGE ((struct stage *)STAGE_BANK)

void esp_sdr_stage_init(bool halve)
{
	struct stage *stage = STAGE;

	/*
	 * The new generation last: a reader that sees it sees the header ready (published first,
	 * a reader restarted on the old counts; one that meets the new counts under the old
	 * generation is caught by the generation's change before it trusts anything).
	 */
	memset(stage, 0, offsetof(struct stage, gen));
	memset(stage->hole, 0, sizeof(stage->hole));
	stage->halve = halve ? 1U : 0U;
	/* Sample 0 is stream index 0. */
	stage->hole[0] = (struct hole){.at = 0U, .index = 0U};
	stage->holes = 1U;
	barrier_dmem_fence_full();
	stage->gen = stage->gen + 1U;
	barrier_dmem_fence_full();
}

void esp_sdr_stage_run_start(void)
{
	struct stage *stage = STAGE;

	stage->have = 0U;
	stage->fresh = stage->written != 0U ? 1U : 0U;
}

uint32_t esp_sdr_stage_written(void)
{
	return STAGE->written;
}

/*
 * @p count samples whose first has (halved) ring index @p index into the words: from I and Q apart, or
 * (i NULL) from words that are I, Q pairs already (q then points at them).
 */
static ALWAYS_INLINE void put(struct stage *stage, const int16_t *i, const int16_t *q,
			      uint32_t count, uint64_t index)
{
	uint32_t written_count = stage->written, wpos = stage->wpos;

	if (stage->fresh != 0U || index != stage->expect) {
		/* A hole: the samples lost move the stream on (a new run: by one). */
		if (stage->fresh == 0U && index > stage->expect) {
			stage->next += index - stage->expect;
		} else {
			stage->next += 1U;
		}
		stage->fresh = 0U;
		stage->hole[stage->holes % STAGE_HOLES] = (struct hole){.at = written_count, .index = stage->next};
		barrier_dmem_fence_full();
		stage->holes = stage->holes + 1U;
	}
	stage->expect = index + count;
	/* Before the words: a reader's advance() then knows them overwritten. */
	stage->claim = written_count + count;
	barrier_dmem_fence_full();
	for (uint32_t k = 0; k < count;) {
		uint32_t run = MIN(count - k, ESP_SDR_STAGE_WORDS - wpos);
		uint32_t *dest = &stage->w[wpos];

		if (i == NULL) {
			const uint32_t *src = (const uint32_t *)(const void *)q + k;

			for (uint32_t j = 0; j < run; j++) {
				dest[j] = src[j];
			}
		} else {
			for (uint32_t j = 0; j < run; j++) {
				dest[j] = (uint32_t)(uint16_t)i[k + j] |
				       ((uint32_t)(uint16_t)q[k + j] << 16);
			}
		}
		k += run;
		wpos += run;
		if (wpos == ESP_SDR_STAGE_WORDS) {
			wpos = 0U;
		}
	}
	stage->next += count;
	stage->wpos = wpos;
	barrier_dmem_fence_full();
	stage->written = written_count + count;
}

/* Samples averaged a call at most (on the ring thread's stack). */
#define HALF_CHUNK 64U
/* Words a put writes at most (the S31's decimator: GL_OUT): a reader closer to a lap stops. */
#define PUT_MAX 128U

ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_stage_sink)
void esp_sdr_stage_sink(void *user, const int16_t *i, const int16_t *q, size_t count,
				  uint64_t index)
{
	struct stage *stage = STAGE;
	int16_t halved_i[HALF_CHUNK], halved_q[HALF_CHUNK];
	size_t k = 0;

	ARG_UNUSED(user);
	if (stage->halve == 0U) {
		put(stage, i, q, (uint32_t)count, index);
		return;
	}
	/* Samples k and k + 1 (k even) as one, their mean; a pair cut by a hole is dropped. */
	if (stage->have != 0U && (count == 0U || index != stage->h_at + 1U)) {
		stage->have = 0U;
	}
	while (k < count) {
		uint64_t ring_index = index + k;
		uint32_t halved_count = 0;

		if (stage->have != 0U) {
			halved_i[halved_count] = (int16_t)(((int32_t)stage->hi + i[k]) >> 1);
			halved_q[halved_count] = (int16_t)(((int32_t)stage->hq + q[k]) >> 1);
			halved_count++;
			k++;
			ring_index = stage->h_at;
			stage->have = 0U;
		} else if ((ring_index & 1U) != 0U) {
			k++;
			continue;
		}
		for (; halved_count < HALF_CHUNK && k + 1U < count; halved_count++, k += 2U) {
			halved_i[halved_count] = (int16_t)(((int32_t)i[k] + i[k + 1U]) >> 1);
			halved_q[halved_count] = (int16_t)(((int32_t)q[k] + q[k + 1U]) >> 1);
		}
		if (halved_count != 0U) {
			put(stage, halved_i, halved_q, halved_count, ring_index / 2U);
		}
		if (k + 1U == count) {
			stage->hi = i[k];
			stage->hq = q[k];
			stage->h_at = index + k;
			stage->have = 1U;
			k++;
		}
	}
}

ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_stage_put)
void esp_sdr_stage_put(const int16_t *pairs, size_t count, uint64_t index)
{
	put(STAGE, NULL, pairs, (uint32_t)count, index);
}

/* The newest hole the reader has not applied that starts at or before @p pos, as a count (else its own). */
static ALWAYS_INLINE uint32_t hole_newest_before(const struct stage *stage,
						 const struct esp_sdr_stage_reader *reader,
						 uint32_t hole_count, uint32_t pos)
{
	uint32_t k;

	for (k = hole_count; k > reader->holes; k--) {
		if (stage->hole[(k - 1U) % STAGE_HOLES].at - reader->pos <= pos - reader->pos) {
			break;
		}
	}
	return k;
}

/*
 * The reader at @p back samples before the newest. Its index follows from its own place, whose
 * distances to the new place and to the holes it has not applied stay small however long the
 * run (a test against the written count alone went wrong once the newest hole was 2^31 samples
 * old): the newest such hole at or before the new place gives it, else it moves on by the
 * distance. When the log lost holes it had not applied, it goes to the oldest one kept (and laps
 * again at the next peek). Slot k of the log holds hole k until the sink logs hole
 * k + STAGE_HOLES, which it writes before it counts it: what was read stands while the count
 * stays below that afterwards.
 */
static void place(struct esp_sdr_stage_reader *reader, uint32_t back)
{
	const struct stage *stage = STAGE;

	for (;;) {
		uint32_t written_count, hole_count, first, pos, applied, low_hole;
		uint64_t index;

		if (stage->gen != reader->gen) {
			/* Started over meanwhile: the caller's next try restarts the reader. */
			return;
		}
		written_count = stage->written;
		barrier_dmem_fence_full();
		hole_count = stage->holes;
		first = hole_count >= STAGE_HOLES ? hole_count - STAGE_HOLES + 1U : 0U;
		back = MIN(back, written_count - reader->pos);
		pos = written_count - back;
		if (reader->holes < first) {
			const struct hole *hole_entry = &stage->hole[first % STAGE_HOLES];

			low_hole = first;
			pos = hole_entry->at;
			index = hole_entry->index;
			applied = first + 1U;
		} else {
			const uint32_t newest = hole_newest_before(stage, reader, hole_count, pos);

			low_hole = reader->holes;
			if (newest > reader->holes) {
				const struct hole *hole_entry = &stage->hole[(newest - 1U) % STAGE_HOLES];

				index = hole_entry->index + (pos - hole_entry->at);
				applied = newest;
			} else {
				index = reader->index + (pos - reader->pos);
				applied = reader->holes;
			}
		}
		barrier_dmem_fence_full();
		if (stage->holes - low_hole >= STAGE_HOLES) {
			continue;
		}
		/* Its word from its own place, which agrees with its count (the sink's wpos may
		 * already be a put ahead of the written count read). */
		reader->rpos = (reader->rpos + (pos - reader->pos) % ESP_SDR_STAGE_WORDS) % ESP_SDR_STAGE_WORDS;
		reader->pos = pos;
		reader->index = index;
		reader->holes = applied;
		return;
	}
}

/* A reader of the stage as esp_sdr_stage_init() left it: at its oldest sample. */
static void restart(struct esp_sdr_stage_reader *reader)
{
	const uint32_t lapped = reader->lapped;

	*reader = (struct esp_sdr_stage_reader){.gen = STAGE->gen, .lapped = lapped};
	place(reader, ESP_SDR_STAGE_WORDS);
}

void esp_sdr_stage_reader_init(struct esp_sdr_stage_reader *reader)
{
	*reader = (struct esp_sdr_stage_reader){0};
	restart(reader);
}

ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_stage_peek)
uint32_t esp_sdr_stage_peek(struct esp_sdr_stage_reader *reader, const uint32_t **words,
			    uint64_t *index, uint32_t max)
{
	const struct stage *stage = STAGE;

	/* Again after a lap, or after a log slot the sink reused under the reader. */
	for (uint32_t tries = 0; tries < 3U; tries++) {
		uint32_t written_count, avail, holes;
		bool reused = false;

		if (stage->gen != reader->gen) {
			/* The stage started over (esp_sdr_stage_init() again). */
			reader->lapped++;
			restart(reader);
		}
		written_count = stage->written;
		barrier_dmem_fence_full();
		avail = written_count - reader->pos;
		holes = stage->holes;
		if (avail > ESP_SDR_STAGE_WORDS - PUT_MAX || holes - reader->holes >= STAGE_HOLES) {
			/* Lapped (or too many holes to follow): on from half a stage back. */
			reader->lapped++;
			place(reader, ESP_SDR_STAGE_WORDS / 2U);
			continue;
		}
		/* Holes at this position: the index jumps; the next one ends the run. */
		while (reader->holes < holes) {
			const struct hole *hole_entry = &stage->hole[reader->holes % STAGE_HOLES];
			const uint32_t words_to_hole = hole_entry->at - reader->pos;
			const uint64_t to_index = hole_entry->index;

			barrier_dmem_fence_full();
			if (stage->holes - reader->holes >= STAGE_HOLES) {
				reused = true;
				break;
			}
			if (words_to_hole != 0U) {
				avail = MIN(avail, words_to_hole);
				break;
			}
			reader->index = to_index;
			reader->holes++;
		}
		if (reused) {
			reader->lapped++;
			place(reader, ESP_SDR_STAGE_WORDS / 2U);
			continue;
		}
		avail = MIN(avail, MIN(max, ESP_SDR_STAGE_WORDS - reader->rpos));
		*words = &stage->w[reader->rpos];
		*index = reader->index;
		return avail;
	}
	return 0U;
}

ESP_SDR_CODE(PACED_SAMPLE, esp_sdr_stage_advance)
bool esp_sdr_stage_advance(struct esp_sdr_stage_reader *reader, uint32_t count)
{
	uint32_t claim_count;
	bool same;

	/* The words were read before the count that tells whether they still stood: the claim of
	 * a put under way, whose words may be overwritten already. */
	barrier_dmem_fence_full();
	claim_count = STAGE->claim;
	same = STAGE->gen == reader->gen;
	reader->pos += count;
	reader->index += count;
	reader->rpos += count;
	if (reader->rpos >= ESP_SDR_STAGE_WORDS) {
		reader->rpos -= ESP_SDR_STAGE_WORDS;
	}
	/* What was read is good while the sink has not come round to it (nor started over). */
	return same && claim_count - (reader->pos - count) <= ESP_SDR_STAGE_WORDS;
}
