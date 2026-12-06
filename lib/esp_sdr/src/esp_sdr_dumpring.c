/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Gapless receive on the ESP32-S31 through the dump engine alone (esp_sdr_dumpring.h).
 *
 * A turn: while group 2 is the engine's, the writer fills a unit of UNIT words there and the
 * CPU, interrupts on, gives the sink what it has: the words the writer put into group 3 during
 * the turn before last, read where they are, and the last unit, copied out of group 2. Once the
 * unit is written, interrupts off and the other core parked, it hands the writer group 3, finds
 * the unit's ends, copies it out, marks group 2 for the next unit and hands the writer group 2
 * again. The writer never stops: its index runs on in either group, so group 3's words of a turn
 * run from where one unit ended to where the next one starts, both found in group 2.
 *
 * Marks: a sentinel no sample word has (their upper bits are the receiver's state). Before a unit
 * is written its start guard and end guard hold marks; afterwards the first word that is no mark
 * is its first and the first mark after its end its end. Group 3 needs none, which matters: the
 * CPU has some 16 cycles a word at 20 MS/s, and marking or scanning there cost it near 4.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <esp_attr.h>
#include <esp_cpu.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_dumpring.h>
#include <esp_sdr/esp_sdr_place.h>

#include "esp_sdr_priv.h"

/* The writer's ring, in both groups: well below group 3's ROM data, inside the capture bank. */
#define RING        8192U
#define RING_MASK   (RING - 1U)
/* A unit in group 2, and how far past it the writer may get before the turn. */
#define UNIT        1536U
#define LATE_MAX    256U
/* The most words group 3 takes in a turn. */
#define TURN_MAX    768U
/* Group 2: marks from where the writer is in group 3 on, then around the next unit's end. */
#define START_GUARD 128U
#define END_LEAD    64U
#define END_GUARD   (END_LEAD + LATE_MAX + 64U)
/* The writer's first words are the engine settling. */
#define FIRST_WORD  256U
/* A unit copied out of group 2, at most. */
#define COPY_MAX    (UNIT + LATE_MAX + 64U)
/* Words a turn waits for those in flight to land before reading the group the writer left. */
#define SETTLE      16U
/* The writer silent this long: the run ends. */
#define STALL_US    2000U
#define MARK        0xa5c33c5aU

BUILD_ASSERT(RING * 4U <= 0x1A010U, "the ring fits the capture bank");
BUILD_ASSERT(2U * (UNIT + LATE_MAX + TURN_MAX) + START_GUARD + END_GUARD < RING,
	     "group 3's words wait a turn: the writer comes back to them a turn after that");

#if defined(CONFIG_ESP_SDR_RING_STAGE)
BUILD_ASSERT(RING * 4U <= 0x8000U,
	     "the ring stage (esp_sdr_ring_stage.c) starts 32 KiB into the capture bank");
#endif

#define G2 ((volatile uint32_t *)__esp_sdr_group2_start)
#define G3 ((volatile uint32_t *)__esp_sdr_bank_start)

/* A unit lands at copy_buf + (its start & 3), so that both sides share their alignment. */
static uint32_t copy_buf[COPY_MAX + 3U] __aligned(16) ESP_SDR_DATA(STATE, copy_buf);
static atomic_t stop_req;
static bool running;
/* The run is on CPU 1, the S31's only core with PIE: copies and marks 4 words a load or store. */
static bool use_pie;
/* In DRAM, not flash: the turn reads it. */
static uint32_t marks4[4] __aligned(16) ESP_SDR_DATA(TABLE, marks4) = {MARK, MARK, MARK, MARK};

static const struct {
	enum esp_sdr_rate rate;
	uint8_t code;
	uint32_t hz;
} rates[] = {
	{ESP_SDR_RATE_20MSPS, 3U, 20000000U},
	{ESP_SDR_RATE_10MSPS, 5U, 10000000U},
	{ESP_SDR_RATE_8MSPS, 7U, 8000000U},
	{ESP_SDR_RATE_4MSPS, 9U, 4000000U},
};

static ALWAYS_INLINE void own(uint32_t usage)
{
	REG_WRITE(DUMP_USAGE_REG, usage);
	__asm__ volatile("fence" ::: "memory");
}

static ALWAYS_INLINE uint32_t writer_at(void)
{
	return REG_READ(DUMP_MODE_REG) & RING_MASK;
}

static ALWAYS_INLINE uint32_t cycles(void)
{
	return (uint32_t)esp_cpu_get_cycle_count();
}

/*
 * Plain loads and stores, unrolled: about 2.4 CPU cycles a word copied, 3 a word marked, against 7
 * through a volatile pointer with the index masked (measured). The turn's fences keep them inside.
 */
static ALWAYS_INLINE void fill(uint32_t *dst, uint32_t words)
{
	uint32_t k = 0U;

	for (; k + 8U <= words; k += 8U) {
		dst[k] = MARK;
		dst[k + 1U] = MARK;
		dst[k + 2U] = MARK;
		dst[k + 3U] = MARK;
		dst[k + 4U] = MARK;
		dst[k + 5U] = MARK;
		dst[k + 6U] = MARK;
		dst[k + 7U] = MARK;
	}
	for (; k < words; k++) {
		dst[k] = MARK;
	}
}

static ALWAYS_INLINE void copy(uint32_t *dst, const uint32_t *src, uint32_t words)
{
	uint32_t k = 0U;

	for (; k + 8U <= words; k += 8U) {
		uint32_t word0 = src[k], word1 = src[k + 1U], word2 = src[k + 2U],
			 word3 = src[k + 3U];
		uint32_t word4 = src[k + 4U], word5 = src[k + 5U], word6 = src[k + 6U],
			 word7 = src[k + 7U];

		dst[k] = word0;
		dst[k + 1U] = word1;
		dst[k + 2U] = word2;
		dst[k + 3U] = word3;
		dst[k + 4U] = word4;
		dst[k + 5U] = word5;
		dst[k + 6U] = word6;
		dst[k + 7U] = word7;
	}
	for (; k < words; k++) {
		dst[k] = src[k];
	}
}

/*
 * PIE (CPU 1 only), as words: the SDK's assembler knows no esp.* (encodings from Espressif's,
 * -march=rv32imafc_xespv2p2). esp.vld.128.ip qN, a0, 16 and esp.vst.128.ip qN, a1, 16, q0 to q3;
 * esp.vld.128.ip q4, a2, 0 and esp.vst.128.ip q4, a1, 16. Both pointers 16-byte aligned. The turn
 * has interrupts off and nothing else on this core uses the q registers.
 */
static ALWAYS_INLINE void pie_copy16(uint32_t *dst_words, const uint32_t *src_words,
				     uint32_t blocks)
{
	register const uint32_t *src __asm__("a0") = src_words;
	register uint32_t *dst __asm__("a1") = dst_words;

	for (uint32_t block_idx = 0; block_idx < blocks; block_idx++) {
		__asm__ volatile(".word 0x0311009f\n.word 0x0311049f\n.word 0x0311089f\n"
				 ".word 0x03110c9f\n.word 0x8311809f\n.word 0x8311849f\n"
				 ".word 0x8311889f\n.word 0x83118c9f"
				 : "+r"(src), "+r"(dst)
				 :
				 : "memory");
	}
}

static ALWAYS_INLINE void pie_fill16(uint32_t *dst_words, uint32_t blocks)
{
	register uint32_t *dst __asm__("a1") = dst_words;
	register const uint32_t *marks_reg __asm__("a2") = marks4;

	__asm__ volatile(".word 0x0312101f" : : "r"(marks_reg) : "memory");
	for (uint32_t block_idx = 0; block_idx < blocks; block_idx++) {
		__asm__ volatile(".word 0x8311909f\n.word 0x8311909f\n.word 0x8311909f\n"
				 ".word 0x8311909f"
				 : "+r"(dst)
				 :
				 : "memory");
	}
}

/* Words to the next 16-byte boundary of ptr, at most words. */
static ALWAYS_INLINE uint32_t to_align(const void *ptr, uint32_t words)
{
	return MIN(words, ((16U - ((uintptr_t)ptr & 15U)) & 15U) / 4U);
}

/* As copy(), dst and src with the same alignment: the middle 16 words at a time. */
ESP_SDR_CODE(PACED_SAMPLE, copy_fast)
static __noinline void copy_fast(uint32_t *dst, const uint32_t *src, uint32_t words)
{
	uint32_t head = to_align(src, words), blocks;

	if (!use_pie) {
		copy(dst, src, words);
		return;
	}
	copy(dst, src, head);
	dst += head;
	src += head;
	words -= head;
	blocks = words / 16U;
	pie_copy16(dst, src, blocks);
	copy(dst + 16U * blocks, src + 16U * blocks, words - 16U * blocks);
}

ESP_SDR_CODE(PACED_SAMPLE, fill_fast)
static __noinline void fill_fast(uint32_t *dst, uint32_t words)
{
	uint32_t head = to_align(dst, words), blocks;

	if (!use_pie) {
		fill(dst, words);
		return;
	}
	fill(dst, head);
	dst += head;
	words -= head;
	blocks = words / 16U;
	pie_fill16(dst, blocks);
	fill(dst + 16U * blocks, words - 16U * blocks);
}

/* Marks over a number of words of a group's ring from from_word, around its end. */
static ALWAYS_INLINE void mark(volatile uint32_t *group, uint32_t from_word, uint32_t words)
{
	uint32_t first_part = MIN(words, RING - from_word);

	fill_fast((uint32_t *)&group[from_word], first_part);
	fill_fast((uint32_t *)group, words - first_part);
}

/*
 * The first word of [from_word, from_word + words) that is a mark (or not), for a range that
 * turns exactly once: UINT32_MAX when it starts turned or never turns.
 */
static ALWAYS_INLINE uint32_t turn_point(volatile uint32_t *group, uint32_t from_word,
					 uint32_t words, bool to_mark)
{
	uint32_t low = 0U, high = words - 1U;

	if ((group[from_word & RING_MASK] == MARK) == to_mark ||
	    (group[(from_word + high) & RING_MASK] == MARK) != to_mark) {
		return UINT32_MAX;
	}
	while (low < high) {
		uint32_t mid = (low + high) / 2U;

		if ((group[(from_word + mid) & RING_MASK] == MARK) == to_mark) {
			high = mid;
		} else {
			low = mid + 1U;
		}
	}
	return (from_word + low) & RING_MASK;
}

struct turn {
	/* In: where group 2's start guard begins; out: the next one's. */
	uint32_t expected;
	uint32_t cycles_per_word;
	bool first;
	/* Out: the unit's ends, its words at copy_buf + off, and the turn's cycles. */
	uint32_t start, end, words, off, cycles_spent;
};

/*
 * Group 3 to the writer and back; meanwhile nothing may read it, the ROM's data included: this
 * core's interrupts are off, the other core waits, and this code, its data and its stack are below
 * group 2. -EIO when the unit's ends are not where the marks say.
 */
ESP_SDR_CODE(PACED_CHUNK, turn)
static __noinline int turn(struct turn *turn_state)
{
	unsigned int key = esp_sdr_s31_group_take();
	uint32_t start_cycles = cycles(), writer_pos;
	const uint32_t *src = (const uint32_t *)__esp_sdr_group2_start;
	int ret = 0;

	own(DUMP_USAGE_OWN);
	while (cycles() - start_cycles < SETTLE * turn_state->cycles_per_word) {
	}
	turn_state->start = turn_state->first ? FIRST_WORD : turn_point(G2, turn_state->expected, START_GUARD, false);
	turn_state->end = turn_point(G2, (turn_state->expected + UNIT - END_LEAD) & RING_MASK, END_GUARD, true);
	turn_state->words = (turn_state->end - turn_state->start) & RING_MASK;
	if (turn_state->start == UINT32_MAX || turn_state->end == UINT32_MAX || turn_state->words > COPY_MAX) {
		ret = -EIO;
	} else {
		/* The unit out of group 2, around the ring's end; no library call in here. */
		uint32_t first_part = MIN(turn_state->words, RING - turn_state->start);

		turn_state->off = turn_state->start & 3U;
		copy_fast(&copy_buf[turn_state->off], &src[turn_state->start], first_part);
		copy_fast(&copy_buf[turn_state->off + first_part], src, turn_state->words - first_part);
	}
	/* The writer is in group 3 from here on until the turn back: the next unit starts later. */
	writer_pos = writer_at();
	mark(G2, writer_pos, START_GUARD);
	mark(G2, (writer_pos + UNIT - END_LEAD) & RING_MASK, END_GUARD);
	turn_state->expected = writer_pos;
	own(DUMP_USAGE_DAC);
	turn_state->cycles_spent = cycles() - start_cycles;
	esp_sdr_s31_group_give(key);
	return ret;
}

/* Words at group[from], around the ring's end, to the sink. */
ESP_SDR_CODE(PACED_CHUNK, give)
static void give(const struct esp_sdr_dumpring_cfg *cfg, volatile uint32_t *group, uint32_t from,
		 uint32_t words)
{
	while (words > 0U) {
		uint32_t chunk_words = MIN(words, RING - from);

		cfg->sink(cfg->user, (const uint32_t *)&group[from], chunk_words);
		from = (from + chunk_words) & RING_MASK;
		words -= chunk_words;
	}
}

/*
 * Group 2 is the writer's: group 3's words, then the last unit (at copy_buf + the turn's off),
 * to the sink. The turn goes by pointer: an off passed by value is read before give() and
 * kept across its callback, one more spill per unit.
 */
static ALWAYS_INLINE void deliver_pending(const struct esp_sdr_dumpring_cfg *cfg,
					  const struct turn *turn_state,
					  uint32_t g3_from, uint32_t g3_words,
					  uint32_t copied_words,
					  struct esp_sdr_dumpring_stats *run_stats)
{
	if (g3_words > 0U) {
		give(cfg, G3, g3_from, g3_words);
		run_stats->words += g3_words;
	}
	if (copied_words > 0U) {
		cfg->sink(cfg->user, &copy_buf[turn_state->off], copied_words);
		run_stats->words += copied_words;
	}
}

/*
 * In IRAM like its sink should be: the other core's work through the shared cache slows code in
 * flash (the turns would not wait for it, the units would). Not inlined into its flash caller,
 * which IRAM_ATTR alone allows (give() may be, into this).
 */
ESP_SDR_CODE(PACED_CHUNK, run_locked)
static __noinline int run_locked(const struct esp_sdr_dumpring_cfg *cfg, uint32_t rate_hz,
				 unsigned int code, struct esp_sdr_dumpring_stats *run_stats)
{
	struct turn turn_state = {
		.expected = 0U, .cycles_per_word = ESP_SDR_CPU_HZ / rate_hz, .first = true};
	const uint32_t stall = STALL_US * (ESP_SDR_CPU_HZ / 1000000U);
	/* Group 3's words of the turn before last, and where the last unit ended. */
	uint32_t g3_from = 0U, g3_n = 0U, last_end = 0U, copied = 0U;
	uint32_t prev, unit0;
	int ret;

	/* Every word a mark: group 2 has nothing of the writer's yet. */
	use_pie = arch_curr_cpu()->id == 1U;
	if (use_pie) {
		/* PIE on, on this core: Zephyr leaves its state CSR off. */
		__asm__ volatile("csrw 0x7f2, %0" : : "r"(1));
	}
	mark(G2, 0U, RING);
	ret = esp_sdr_s31_ring_start(code, RING);
	if (ret != 0) {
		return ret;
	}
	prev = cycles();
	unit0 = prev;
	for (;;) {
		uint32_t written, last = writer_at(), since = cycles();

		deliver_pending(cfg, &turn_state, g3_from, g3_n, copied, run_stats);
		g3_n = 0U;
		copied = 0U;
		/* By the clock, not the index: an index that went round the ring looks early. */
		if ((cycles() - unit0) / turn_state.cycles_per_word > UNIT + LATE_MAX) {
			ret = -ENOBUFS;
			break;
		}
		do {
			uint32_t now = writer_at();

			written = (now - turn_state.expected) & RING_MASK;
			if (now != last) {
				last = now;
				since = cycles();
			} else if (cycles() - since > stall) {
				ret = -ETIMEDOUT;
				break;
			}
		} while (written < UNIT && atomic_get(&stop_req) == 0);
		if (ret != 0 || atomic_get(&stop_req) != 0) {
			break;
		}
		if (written > UNIT + LATE_MAX) {
			ret = -ENOBUFS;
			break;
		}
		run_stats->late_max = MAX(run_stats->late_max, written - UNIT);
		ret = turn(&turn_state);
		unit0 = cycles();
		run_stats->cycles += unit0 - prev;
		prev = unit0;
		run_stats->turns++;
		run_stats->turn_cycles += turn_state.cycles_spent;
		run_stats->turn_cycles_max = MAX(run_stats->turn_cycles_max, turn_state.cycles_spent);
		if (ret != 0) {
			break;
		}
		if (!turn_state.first) {
			/* The last turn's words: from the last unit's end to this one's start. */
			g3_from = last_end;
			g3_n = (turn_state.start - last_end) & RING_MASK;
			if (g3_n == 0U || g3_n > TURN_MAX) {
				ret = -EIO;
				break;
			}
		}
		turn_state.first = false;
		last_end = turn_state.end;
		copied = turn_state.words;
	}
	esp_sdr_s31_ring_stop();
	run_stats->cycles += cycles() - prev;
	return ret;
}

int esp_sdr_dumpring_run(const struct esp_sdr_dumpring_cfg *cfg,
			 struct esp_sdr_dumpring_stats *stats)
{
	struct esp_sdr_dumpring_stats run_stats = {0};
	int ret = -EINVAL;

	for (size_t k = 0; k < ARRAY_SIZE(rates) && cfg->sink != NULL; k++) {
		if (rates[k].rate != cfg->rate) {
			continue;
		}
		if (!esp_sdr_ready) {
			return -EAGAIN;
		}
		k_mutex_lock(&esp_sdr_lock, K_FOREVER);
		if (running) {
			k_mutex_unlock(&esp_sdr_lock);
			return -EBUSY;
		}
		running = true;
		atomic_set(&stop_req, 0);
		ret = run_locked(cfg, rates[k].hz, rates[k].code, &run_stats);
		running = false;
		k_mutex_unlock(&esp_sdr_lock);
		break;
	}
	if (stats != NULL) {
		*stats = run_stats;
	}
	return ret;
}

void esp_sdr_dumpring_stop(void)
{
	atomic_set(&stop_req, 1);
}
