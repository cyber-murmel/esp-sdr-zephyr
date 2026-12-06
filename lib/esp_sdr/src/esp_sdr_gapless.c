/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Gapless receive on the ESP32-C6 (esp_sdr_gapless.h): the dump engine's ring
 * switched between SRAM blocks 1 and 2 (upstream ring_capture.c, after
 * h0m3us3r/eSpDR capture.c), the IQ estimator's windows deciding what is
 * kept, kept windows copied raw into staging while their block can be read
 * (a ring in block 3, then the idle upper halves of blocks 1 and 2) and
 * packed to int8 into the caller's sink from there (or, with width sorting,
 * a record in place of a wide chunk's samples), and two servos (threshold,
 * gain) keeping headroom on the link and at the converter. A burst is kept
 * whole or not at all, as far as staging and the copy allow: one that
 * cannot start with room goes, and one cut short loses its rest (up to what
 * a window's staging can reach; what goes on past that is a new burst).
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_gapless.h>
#include <esp_sdr/esp_sdr_paced.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_rx.h>

#include "esp_sdr_gapless_servo.h"
#include "esp_sdr_gapless_sort.h"
#include "esp_sdr_mark.h"
#include "esp_sdr_priv.h"

extern uint32_t __esp_sdr_bank2_start[];

#define RING_MASK   (ESP_SDR_GAPLESS_RING - 1U)
#define THRESHOLD   ESP_SDR_GAPLESS_UNIT
/*
 * Marker windows: from a unit's predicted start and end on, in the block it
 * will be written to. The switch may come up to LATE_LIMIT samples (5 us)
 * after the threshold; with the run in IRAM it comes within 30. Half
 * upstream's C6 values: the markers cost half as much.
 */
#define START_GUARD     512U
#define END_GUARD       1024U
#define LATE_LIMIT      400U
#define UNIT0_GUARD     3072U
#define UNIT0_END_GUARD 1024U
#define MIN_PAIRS       THRESHOLD
#define MAX_PAIRS       (THRESHOLD + LATE_LIMIT + 64U)

BUILD_ASSERT(START_GUARD + THRESHOLD <= ESP_SDR_GAPLESS_RING, "start window overlaps");
BUILD_ASSERT(END_GUARD + THRESHOLD <= ESP_SDR_GAPLESS_RING, "end window overlaps unit start");
BUILD_ASSERT(2U * LATE_LIMIT + 64U < END_GUARD && LATE_LIMIT + 64U < START_GUARD, "guards");

/* Block usage: one-hot in bits 11:8 (block 1 = bit 9) and bit 16, as upstream clears them. */
#define USAGE_CLEAR        0x10f00U
#define USAGE_BLOCK1       9U

/*
 * CPU cycles a sample: 2 at 80 MS/s, 4 with the engine at 40 MS/s (esp_sdr_gapless_cfg.half_rate,
 * rs.cpp). The settling after a switch, a block's age limit and the preparation's lead in samples
 * follow from it at the run's start.
 */
#define CPP_FULL    (ESP_SDR_CPU_HZ / ESP_SDR_GAPLESS_RATE_HZ)
#define WINDOW_CYC  (ESP_SDR_GAPLESS_WINDOW_US * (ESP_SDR_CPU_HZ / 1000000U))
/* The estimator restarts every 10 windows: its sums stay below 2^31 at full scale. */
#define RESTART_CYC (WINDOW_CYC * 10U)
/* Marker preparation of a block: 1536 stores, measured 2050 cycles. */
#define PREP_CYC    3000U
/*
 * A window's length comes from the ring's index, so a reading may wait for a slice to end:
 * slices run up to SLICE_LATE cycles past a window's due time, and no reading starts closer
 * to a deadline than WINDOW_GUARD_CYC.
 */
#define SLICE_CYC_MAX    WINDOW_CYC
#define SLICE_CYC_MIN    150U
#define SLICE_LATE       400U
#define WINDOW_GUARD_CYC 1200U
/* The sink's service() runs whenever nothing else waits, and at least this often. */
#define SERVICE_CYC      (4U * WINDOW_CYC)
/* What a service() call may take until measured. */
#define SERVICE_CYC_START 3000U

#define LEARN_WINDOWS   64U
#define RELEARN_WINDOWS 1000U
#define BASE_FOLLOW     256
#define DC_FOLLOW_SHIFT 4

/* Windows remembered for the keep decision; pre + post + 1 must fit. */
#define WIN_HIST 16U
#define PREPOST_MAX 4U
BUILD_ASSERT(2U * PREPOST_MAX + 2U <= WIN_HIST);
/* Kept runs waiting to be copied. */
#define JOBS 32U

/*
 * Samples kept per unit, at most: a unit can be read only until its block is prepared again,
 * one unit later, so what the CPU cannot copy in that time is lost anyway. Better to keep a
 * burst's start than to lose most of it: past the cap a unit's windows are dropped. The cap
 * shrinks by an eighth after a unit that lost samples, and grows while units end with free
 * time left. CAP_START is the 80 MS/s value (twice that at 40).
 */
#define CAP_START    4000U
#define CAP_MIN      512U
#define CAP_MAX      12000U
#define CAP_STEP     64U
#define CAP_IDLE_CYC 3000U

/*
 * Threshold servo: every SERVO_UNITS units (2.5 ms) the bytes kept are held against the
 * budget; the threshold over the baseline steps in Q8: +1 dB (323 / 256), +2 dB (406 / 256)
 * when over the budget or when more samples were lost than
 * CONFIG_ESP_SDR_GAPLESS_THR_LOST_PCT allows, -0.5 dB (241 / 256).
 */
#define SERVO_UNITS   16U
#define THR_UP        323U
#define THR_UP_FAST   406U
#define THR_DOWN      241U
#define THR_MAX_Q8    (1U << 24)
/* Bytes a segment header costs on the link (esdr_seg_hdr). */
#define SEG_OVERHEAD  16U

/*
 * Gain servo: a window's peak is taken as its DC plus 4 rms per component (12 dB crest).
 * Down as soon as a window passes full scale less the low headroom (up to 6 steps by the
 * excess, at most once per GAIN_DOWN_UNITS: 0.6 ms); up one step (about 1 dB) only when for
 * GAIN_UP_UNITS no window came within the high headroom of full scale with a step's margin,
 * and only while the quiet baseline stays below NOISE_MAX (more gain would not lift the
 * signal over the receiver's own noise, it would only eat headroom).
 */
#define FULL_SCALE      511
#define CREST           4
#define GAIN_DOWN_UNITS 4U
/* About 150 ms: the gain follows a band's bursts down at once, its rests slowly. */
#define GAIN_UP_UNITS   1000U
/* 1 dB in amplitude, Q8 (287 / 256 = 1.12). */
#define GAIN_STEP_Q8    287
#define NOISE_MAX       64U
/* The gain applied before the servo had a say, if none was forced. */
#define GAIN_START      60
/* A gain step costs this many cycles until measured. */
#define GAIN_CYC_START  4000U

/* The staging ring, and the runs of it waiting to be packed. */
#define STAGE_WORDS (CONFIG_ESP_SDR_GAPLESS_STAGE_KB * 256U)
#define STAGED      64U
/*
 * The ring writes the lower 64 KiB of its block: the upper half of each is staging too, readable
 * while the engine writes the other block. Canary words at both ends of each half prove that the
 * engine leaves them alone: the halves are used once both have come back intact from the engine,
 * and every return is checked again.
 */
#define STORES          3U
#define CANARY          0x6b1e5a3cU
#define CANARY_WORDS    8U
#define SPARE_WORDS     (ESP_SDR_GAPLESS_RING - 2U * CANARY_WORDS)
BUILD_ASSERT(CANARY != ESP_SDR_MARK, "canary and marker words differ");
/* A burst starts only with this share of the staging free (1 / 8): one about to be cut goes. */
#define START_FREE_SHIFT 3U
/* Copy and pack costs per sample until measured, Q4 cycles. */
#define COPY_CPP_Q4_START (3U * 16U)
#define PACK_CPP_Q4_START (14U * 16U)
/* A pack slice's fixed cost until measured. */
#define PACK_OVH_START    600U
/* A width-sorting point's cost until measured, Q4 cycles (measured 103 on the C6). */
#define SORT_POINT_Q4_START (128U * 16U)
/* What a chunk's verdict and record cost, at most: no slice judges one with less left. */
#define SORT_DECIDE_CYC     600U
/* Bytes a width record costs on the link: its segment header and payload. */
#define WIDE_BYTES (SEG_OVERHEAD + 2U * ESP_SDR_GAPLESS_WIDE_PAIRS)
BUILD_ASSERT(sizeof(struct esp_sdr_gapless_wide) == 2U * ESP_SDR_GAPLESS_WIDE_PAIRS,
	     "a width record fills its pairs");

struct unit {
	uint64_t abs;
	uint32_t first, count;
	bool valid;
};

struct window {
	uint64_t s, e;
	uint32_t power;
	bool loud;
};

/* A kept run on the run's axis (80 or 40 MS/s), waiting to be copied. */
struct job {
	uint64_t s;
	uint32_t left;
	uint8_t shift, flags, gain;
	int8_t dc_i, dc_q;
	int16_t dbfs;
};

/* A run of raw words in a staging store, waiting to be packed. */
struct staged {
	uint64_t index;
	uint32_t at, pairs;
	/* The store it is in (0: block 3, 1 + k: the upper half of block k). */
	uint8_t store;
	uint8_t shift, flags, gain;
	int8_t dc_i, dc_q;
	int16_t dbfs;
	/*
	 * Width sorting: samples at the front judged already, whether they are wide (they go as a
	 * width record), and the verdict on the run's last loud chunk (quiet ones take it).
	 */
	uint32_t cls_left;
	bool wide, last_wide;
	/* In a half whose canaries failed: dropped unread. */
	bool bad;
};

/* Pins of this file: ESP_SDR_PIN_*_gapless_<name>; GL_HOT: the run's code (esp_sdr_place.h). */
#define ESP_SDR_PLACE_FILE gapless
#define GL_HOT(cat, fn) ESP_SDR_HOT_WITH(cat, fn, hot)

static uint32_t stage[STAGE_WORDS] __aligned(16) ESP_SDR_DATA_F(STATE, stage, NOINIT);

/* A staging store: a ring of words whose runs never wrap. */
struct store {
	uint32_t *base;
	uint32_t words, head, tail, used;
};

/* Run state, in one place so that the hot loop reaches it with one base register. */
static struct {
	const struct esp_sdr_gapless_cfg *cfg;
	const struct esp_sdr_gapless_sink *sink;
	struct esp_sdr_gapless_stats st;
	struct unit u[2];
	/* Windows: hist[n % WIN_HIST] is window n; nwin counted, ndec decided. */
	struct window hist[WIN_HIST];
	uint32_t nwin, ndec;
	/* Loud bits of the latest windows, bit 0 = window nwin - 1. */
	uint32_t loud_bits;
	/* End of the decided windows: kept or not, nothing before it is waited for. */
	uint64_t decided_to;
	struct job jobs[JOBS];
	uint32_t job_head, job_tail;
	/* Samples the queued jobs still hold. */
	uint32_t job_pairs;
	/*
	 * Flags for the next segment: of windows dropped when decided (they go on the next job, in
	 * stream order: jobs kept before them are still being copied) and of samples lost later,
	 * when copied or packed (they go on the next run).
	 */
	uint8_t decide_flags, pending_flags;
	/* DC in raw units, Q4. */
	int32_t dc_i, dc_q;
	/* Keep threshold and quiet threshold, window power per sample. */
	uint32_t thr, quiet;
	/* Threshold over the baseline (Q8), its floor, bytes kept and samples lost this period. */
	uint32_t thr_q8, thr_floor_q8;
	uint64_t servo_bytes, servo_pairs, servo_lost;
	uint32_t servo_units;
	/* Peak limits per component: the low headroom's, and the high headroom's less a step. */
	int32_t lim_hot, lim_warm;
	/* Gain servo: the gain, its range, units since a warm window or a step, a step due. */
	int gain, gain_lo, gain_hi;
	uint32_t since_warm, since_step;
	int gain_due;
	uint32_t gain_cyc;
	/* Windows to leave out of the baseline after a gain step. */
	uint32_t settle_windows;
	/*
	 * The per unit cap; what the unit being written and the one before kept (by where the
	 * window lies, not when it was decided), the start of the unit being written; whether
	 * this unit hit the cap or lost samples.
	 */
	uint32_t cap, kept_cur, kept_prev;
	uint64_t cur_abs;
	bool unit_capped, unit_lost;
	/*
	 * Staging: runs, the stores, words in use and in service over all of them; the block the
	 * engine writes (its upper half is out of reach), whether the halves are in service, which
	 * halves came back intact.
	 */
	struct staged sq[STAGED];
	uint32_t sq_head, sq_tail;
	struct store sto[STORES];
	uint32_t st_used, st_words;
	unsigned int eng;
	bool spare_ok;
	uint8_t spare_seen;
	/*
	 * Drop policy: the last decided window was kept; the burst it belongs to lost a window, and
	 * the samples dropped since.
	 */
	bool in_burst, burst_cut;
	uint32_t cut_pairs;
	/*
	 * Copy cost per sample and pack cost per sample by shift (0 and 1 share a path), Q4 cycles;
	 * a pack slice's fixed cost (the sink's reserve() and commit()), cycles.
	 */
	uint32_t copy_cpp_q4, pack_cpp_q4[2], pack_ovh;
	/*
	 * Width sorting: the front run's chunk being judged (its samples, the next point, the
	 * sums), the verdict's record and power, a point's cost (Q4 cycles), and the bytes width
	 * records saved this servo period.
	 */
	struct {
		uint32_t n, pos;
		struct sort_acc acc;
		struct esp_sdr_gapless_wide rec;
		int16_t dbfs;
		bool active;
	} sort;
	uint32_t sort_point_q4;
	uint64_t servo_saved;
	/* This unit's cycles by activity; the longest window reading and service() call. */
	uint32_t ucyc[ESP_SDR_GAPLESS_ACTIVITIES];
	uint32_t window_cyc_max, service_cyc;
	/* The last step: its activity, when it began, the cycles it had before the deadline. */
	uint32_t last_activity, last_t, last_room;
	/*
	 * Rate: CPU cycles a sample, samples a microsecond, the estimator's inputs (80 MHz) a
	 * sample; what follows from it (a switch's settling, a block's age limit, the preparation's
	 * lead); width sorting (off at 40 MS/s: its lags are 80 MS/s ones).
	 */
	uint32_t cpp, pairs_us, inputs_per;
	uint32_t settle_cyc, max_age_cyc, prep_pairs;
	bool wide;
} rs ESP_SDR_DATA(STATE, rs);

/* Quiet baseline, window power per sample, Q8 (a plain integer IIR stalls at small values). */
static uint32_t baseline_q8;
static uint32_t learnt;
static uint32_t loud_run;
static uint32_t learn_pw[LEARN_WINDOWS];

static ALWAYS_INLINE uint32_t *bank_ptr(unsigned int block)
{
	return block == 0U ? (uint32_t *)__esp_sdr_bank_start : __esp_sdr_bank2_start;
}

static ALWAYS_INLINE uint32_t write_index(void)
{
	return sys_read32(DUMP_MODE_REG) & RING_MASK;
}

static ALWAYS_INLINE void select_blocks(uint32_t saved, unsigned int mask)
{
	sys_write32((saved & ~USAGE_CLEAR) | (mask << USAGE_BLOCK1), DUMP_USAGE_REG);
	/* The switch must land before the next store or poll. */
	__asm__ volatile("fence rw, rw" ::: "memory");
	(void)sys_read32(DUMP_USAGE_REG);
}

/* ---- markers ---- */

GL_HOT(PACED_CHUNK, fill_marks)
static void fill_marks(unsigned int block, uint32_t start_index, uint32_t count)
{
	start_index &= RING_MASK;
	while (count != 0U) {
		uint32_t run_words = MIN(ESP_SDR_GAPLESS_RING - start_index, count);
		volatile uint32_t *cursor = bank_ptr(block) + start_index;

		count -= run_words;
		start_index = 0;
		for (; run_words >= 8U; run_words -= 8U, cursor += 8) {
			cursor[0] = ESP_SDR_MARK;
			cursor[1] = ESP_SDR_MARK;
			cursor[2] = ESP_SDR_MARK;
			cursor[3] = ESP_SDR_MARK;
			cursor[4] = ESP_SDR_MARK;
			cursor[5] = ESP_SDR_MARK;
			cursor[6] = ESP_SDR_MARK;
			cursor[7] = ESP_SDR_MARK;
		}
		for (; run_words != 0U; run_words--) {
			*cursor++ = ESP_SDR_MARK;
		}
	}
	__asm__ volatile("fence rw, rw" ::: "memory");
}

/* The first written sample in [origin, origin + guard): markers up to the unit's start, data on. */
GL_HOT(PACED_CHUNK, find_first)
static uint32_t find_first(unsigned int block, uint32_t origin, uint32_t guard)
{
	return esp_sdr_mark_first(bank_ptr(block), RING_MASK, origin, guard);
}

/* One past the last written sample in [origin, origin + guard), from the last index seen on. */
GL_HOT(PACED_CHUNK, find_end)
static uint32_t find_end(unsigned int block, uint32_t origin, uint32_t write_idx,
					     uint32_t guard)
{
	return esp_sdr_mark_end(bank_ptr(block), RING_MASK, origin, write_idx, guard);
}

/* Markers into block @p block where the unit after the one from @p expected on starts and ends. */
GL_HOT(PACED_CHUNK, prepare)
static void prepare(unsigned int block, uint32_t expected, uint32_t *start_probe,
					uint32_t *end_probe)
{
	rs.u[block].valid = false;
	start_probe[block] = (expected + THRESHOLD) & RING_MASK;
	end_probe[block] = (start_probe[block] + THRESHOLD) & RING_MASK;
	fill_marks(block, start_probe[block], START_GUARD);
	fill_marks(block, end_probe[block], END_GUARD);
}

/* ---- estimator ---- */

struct est {
	uint64_t abs;
	uint32_t p, si, sq;
};

/* The sums and where the ring is: @p ref is a ring index whose absolute index is @p ref_abs. */
static ALWAYS_INLINE void est_read(struct est *reading, uint32_t ref, uint64_t ref_abs)
{
	reading->si = sys_read32(IQE_SUM_I_REG);
	reading->sq = sys_read32(IQE_SUM_Q_REG);
	reading->p = sys_read32(IQE_POW_REG);
	reading->abs = ref_abs + ((write_index() - ref) & RING_MASK);
}

/*
 * The power of the inputs between two readings about their mean (sum of I^2 + Q^2 less
 * (sum I)^2 + (sum Q)^2 over their count), per input; the count from the ring's index. One
 * hardware division (the count's reciprocal, Q24), the rest products: with m = round(s / n),
 * s^2 / n = m (2 s - n m) + n d^2 where d = s / n - m, so the error is d^2 <= 1/4 per input
 * (a little more where the reciprocal rounds m the other way). A window's sums stay far
 * below 2^31 (up to 4096 inputs of 10 bits).
 */
GL_HOT(PACED_CHUNK, est_power)
static uint32_t est_power(const struct est *from_reading, const struct est *to_reading,
					      int32_t *mean_i, int32_t *mean_q)
{
	uint32_t inputs = MIN((uint32_t)(to_reading->abs - from_reading->abs) * rs.inputs_per, 4096U);
	int32_t sum_i = (int32_t)(to_reading->si - from_reading->si) / 64;
	int32_t sum_q = (int32_t)(to_reading->sq - from_reading->sq) / 64;
	uint32_t power_x8 = (to_reading->p - from_reading->p) * 8U;
	uint32_t inv, sub;
	int32_t dc_pow_i, dc_pow_q;

	if (inputs == 0U) {
		*mean_i = *mean_q = 0;
		return 0U;
	}
	inv = ((1U << 24) + inputs / 2U) / inputs;
	*mean_i = (int32_t)(((int64_t)sum_i * (int32_t)inv + (1 << 23)) >> 24);
	*mean_q = (int32_t)(((int64_t)sum_q * (int32_t)inv + (1 << 23)) >> 24);
	dc_pow_i = MAX(*mean_i * (2 * sum_i - (int32_t)inputs * *mean_i), 0);
	dc_pow_q = MAX(*mean_q * (2 * sum_q - (int32_t)inputs * *mean_q), 0);
	sub = (uint32_t)dc_pow_i + (uint32_t)dc_pow_q;
	return power_x8 > sub ? (uint32_t)(((uint64_t)(power_x8 - sub) * inv + (1U << 23)) >> 24) : 0U;
}

/* ---- numbers ---- */

/* Does DC @p dc_offset plus CREST rms of a window of @p power per sample stay within @p lim? */
GL_HOT(PACED_CHUNK, peak_within)
static bool peak_within(uint32_t power, int32_t dc_offset, int32_t lim)
{
	int32_t room = lim - (dc_offset < 0 ? -dc_offset : dc_offset);

	/* rms per component = sqrt(power / 2): CREST^2 * power / 2 <= room^2. */
	return room > 0 && (uint64_t)power * (CREST * CREST / 2) <= (uint64_t)room * room;
}

/*
 * The int8 shift for a window of @p power per sample about its mean and DC @p dc_i, @p dc_q:
 * the smallest that keeps the DC plus CREST rms per component below full scale.
 */
GL_HOT(PACED_CHUNK, seg_shift)
static unsigned int seg_shift(uint32_t power, int32_t dc_i, int32_t dc_q)
{
	int32_t dc_peak = MAX(dc_i < 0 ? -dc_i : dc_i, dc_q < 0 ? -dc_q : dc_q);

	for (unsigned int shift_try = 0; shift_try < 2U; shift_try++) {
		if (peak_within(power, dc_peak, 127 << shift_try)) {
			return shift_try;
		}
	}
	return 2U;
}

/* Index of the highest set bit of @p value > 0; __builtin_clz() would call libgcc. */
static ALWAYS_INLINE int32_t msb32(uint32_t value)
{
	int32_t msb = 0;

	if (value >= 1U << 16) {
		value >>= 16;
		msb += 16;
	}
	if (value >= 1U << 8) {
		value >>= 8;
		msb += 8;
	}
	if (value >= 1U << 4) {
		value >>= 4;
		msb += 4;
	}
	if (value >= 1U << 2) {
		value >>= 2;
		msb += 2;
	}
	return msb + (value >= 2U ? 1 : 0);
}

/* @p power per sample (raw units squared) in dB below full scale, times 10. */
GL_HOT(PACED_CHUNK, dbfs_x10)
static int16_t dbfs_x10(uint32_t power)
{
	/* log2(1 + k / 16) in Q8. */
	static const ESP_SDR_DATA(TABLE, frac) uint8_t frac[16] = {0, 22, 43, 63, 82, 101, 118, 135,
						   151, 167, 182, 196, 210, 224, 237, 249};
	int32_t msb, log2_q8;

	if (power == 0U) {
		return -1000;
	}
	msb = msb32(power);
	log2_q8 = msb * 256 + frac[msb >= 4 ? (power >> (msb - 4)) & 15U : (power << (4 - msb)) & 15U];
	/* Full scale per sample: 2 * 512^2 = 2^19; 10 log10(2) * 10 / 256 = 7706 / 65536. */
	return (int16_t)(((log2_q8 - 19 * 256) * 7706) >> 16);
}

/* ---- packing ---- */

/* Shifts 0 and 1 through tables of the saturated value of each 10-bit code, built once. */
static uint8_t sat_lut[2][1024] ESP_SDR_DATA(TABLE, sat_lut);

static void sat_lut_init(void)
{
	if (sat_lut[1][1023] != 0U) {
		return;
	}
	for (unsigned int shift = 0; shift < 2U; shift++) {
		for (int32_t code = 0; code < 1024; code++) {
			int32_t value = (code >= 512 ? code - 1024 : code) >> shift;

			sat_lut[shift][code] = (uint8_t)CLAMP(value, -128, 127);
		}
	}
}

static ALWAYS_INLINE uint32_t pack_lut(uint32_t word, const uint8_t *lut)
{
	return lut[(word >> 10) & 0x3ffU] | ((uint32_t)lut[word & 0x3ffU] << 8);
}

/*
 * esp_sdr_rx_iq8() of a word into the low or the high half: masked to I[9:2] and Q[9:2], the
 * multiply's shifts by 4 and 22 put I at bits 16..23 and Q at 24..31 with nothing in between to
 * carry. 3 operations a sample instead of 5; the same for every one of the 2^32 words (checked).
 */
#define IQ8_FIELDS 0xff3fcU
#define IQ8_SPREAD 0x400010U

static ALWAYS_INLINE uint32_t iq8_low(uint32_t word)
{
	return ((word & IQ8_FIELDS) * IQ8_SPREAD) >> 16;
}

static ALWAYS_INLINE uint32_t iq8_high(uint32_t word)
{
	return ((word & IQ8_FIELDS) * IQ8_SPREAD) & 0xffff0000U;
}

GL_HOT(PACED_SAMPLE, pack_run)
static __attribute__((optimize("O3"))) void
pack_run(const uint32_t *words, uint32_t count, uint16_t *out, unsigned int shift)
{
	uint32_t *o32;

	if (shift >= 2U) {
		/* A sample's top 8 bits always fit. Two samples per 32-bit store where aligned. */
		if (((uintptr_t)out & 2U) != 0U && count > 0U) {
			*out++ = (uint16_t)esp_sdr_rx_iq8(*words++);
			count--;
		}
		o32 = (uint32_t *)out;
		for (; count >= 4U; count -= 4U, words += 4) {
			uint32_t word_0 = words[0], word_1 = words[1], word_2 = words[2], word_3 = words[3];

			o32[0] = iq8_low(word_0) | iq8_high(word_1);
			o32[1] = iq8_low(word_2) | iq8_high(word_3);
			o32 += 2;
		}
		out = (uint16_t *)o32;
		for (; count > 0U; count--) {
			*out++ = (uint16_t)esp_sdr_rx_iq8(*words++);
		}
		return;
	}
	const uint8_t *lut = sat_lut[shift];

	if (((uintptr_t)out & 2U) != 0U && count > 0U) {
		*out++ = (uint16_t)pack_lut(*words++, lut);
		count--;
	}
	o32 = (uint32_t *)out;
	for (; count >= 4U; count -= 4U, words += 4) {
		uint32_t word_0 = words[0], word_1 = words[1], word_2 = words[2], word_3 = words[3];

		o32[0] = pack_lut(word_0, lut) | (pack_lut(word_1, lut) << 16);
		o32[1] = pack_lut(word_2, lut) | (pack_lut(word_3, lut) << 16);
		o32 += 2;
	}
	out = (uint16_t *)o32;
	for (; count > 0U; count--) {
		*out++ = (uint16_t)pack_lut(*words++, lut);
	}
}

/* ---- servos ---- */

GL_HOT(PACED_CHUNK, thr_update)
static void thr_update(void)
{
	if (rs.cfg->level != 0U) {
		rs.thr = rs.quiet = rs.cfg->level;
		return;
	}
	if (learnt < LEARN_WINDOWS) {
		rs.thr = rs.quiet = UINT32_MAX;
		return;
	}
	rs.thr = (uint32_t)MIN((uint64_t)baseline_q8 * rs.thr_q8 >> 16, UINT32_MAX);
	rs.quiet = (uint32_t)MIN((uint64_t)baseline_q8 * rs.thr_floor_q8 >> 16, UINT32_MAX);
}

GL_HOT(PACED_CHUNK, baseline_update)
static void baseline_update(uint32_t power)
{
	if (rs.cfg->level != 0U) {
		return;
	}
	if (rs.settle_windows > 0U) {
		rs.settle_windows--;
		return;
	}
	if (learnt < LEARN_WINDOWS) {
		/* Kept sorted as it fills: the lower quartile is then one read. */
		uint32_t j = learnt++;

		for (; j > 0U && learn_pw[j - 1U] > power; j--) {
			learn_pw[j] = learn_pw[j - 1U];
		}
		learn_pw[j] = power;
		if (learnt == LEARN_WINDOWS) {
			baseline_q8 = MAX(learn_pw[LEARN_WINDOWS / 4U], 1U) << 8;
			thr_update();
		}
	} else if (power <= rs.quiet) {
		loud_run = 0;
		baseline_q8 = (uint32_t)((int32_t)baseline_q8 +
					 ((int32_t)(MIN(power, 0x7fffffU) << 8) - (int32_t)baseline_q8) /
						 BASE_FOLLOW);
		baseline_q8 = MAX(baseline_q8, 256U);
		thr_update();
	} else if (++loud_run >= RELEARN_WINDOWS) {
		learnt = 0;
		loud_run = 0;
		thr_update();
	}
}

/* Once per unit of @p count samples: the threshold against the link's budget. */
GL_HOT(PACED_CHUNK, thr_servo)
static void thr_servo(uint32_t count, uint32_t headroom_lo_pct, uint32_t headroom_hi_pct)
{
	enum thr_step step;
	uint32_t budget, kept, bytes, lost;

	rs.servo_pairs += count;
	if (++rs.servo_units < SERVO_UNITS) {
		return;
	}
	/* budget_bps * pairs / 80e6 in 32 bits: (bytes per ms) * (pairs per 80) / 1000. */
	budget = (rs.cfg->budget_bps / 1000U) * (uint32_t)(rs.servo_pairs / rs.pairs_us) / 1000U;
	kept = (uint32_t)MIN(rs.servo_bytes, UINT32_MAX / 100U);
	/* Width records went out in place of samples counted when their windows were kept. */
	bytes = (uint32_t)MIN(rs.servo_bytes - MIN(rs.servo_saved, rs.servo_bytes),
			      UINT32_MAX / 100U);
	lost = (uint32_t)MIN(rs.servo_lost * 2U, UINT32_MAX / 100U);
	/*
	 * Over the budget or losing samples: up fast; past the low headroom: up; below the high
	 * headroom: down. Windows dropped for want of room in staging do not count: a burst longer
	 * than staging drops its tail whatever the threshold, and a band that bursts and rests would
	 * only push it up for the rests. (Holding it while staging drops windows was tried: it rose
	 * further and decoded a third fewer Bluetooth LE packets at 40 MS/s.)
	 */
	step = thr_servo_step(kept, bytes, lost, budget, headroom_lo_pct, headroom_hi_pct,
			      CONFIG_ESP_SDR_GAPLESS_THR_LOST_PCT);
	if (step == THR_STEP_UP_FAST) {
		rs.thr_q8 = (uint32_t)MIN((uint64_t)rs.thr_q8 * THR_UP_FAST >> 8, THR_MAX_Q8);
	} else if (step == THR_STEP_UP) {
		rs.thr_q8 = (uint32_t)MIN((uint64_t)rs.thr_q8 * THR_UP >> 8, THR_MAX_Q8);
	} else if (step == THR_STEP_DOWN) {
		rs.thr_q8 = MAX((uint32_t)((uint64_t)rs.thr_q8 * THR_DOWN >> 8), rs.thr_floor_q8);
	}
	rs.servo_units = 0;
	rs.servo_pairs = 0;
	rs.servo_bytes = 0;
	rs.servo_saved = 0;
	rs.servo_lost = 0;
	thr_update();
}

/* A window's peak against the limits; the gain servo's input. */
GL_HOT(PACED_CHUNK, gain_watch)
static void gain_watch(uint32_t power)
{
	int32_t dc_offset = MAX(abs(rs.dc_i), abs(rs.dc_q)) >> 4;

	if (!peak_within(power, dc_offset, rs.lim_hot)) {
		int32_t room = MAX(rs.lim_hot - dc_offset, 1);
		/* Excess in powers of 4 (6 dB): 1, 3 or 6 steps down. */
		uint64_t over = (uint64_t)power * (CREST * CREST / 2);
		uint64_t room_sq = (uint64_t)room * room;
		int steps = over > 16U * room_sq ? 6 : over > 4U * room_sq ? 3 : 1;

		rs.st.hot_windows++;
		rs.since_warm = 0;
		rs.gain_due = MIN(rs.gain_due, -steps);
	} else if (!peak_within(power, dc_offset, rs.lim_warm)) {
		rs.since_warm = 0;
	}
}

/* Once per unit: is a step up due? (Steps down come from gain_watch().) */
GL_HOT(PACED_CHUNK, gain_servo)
static void gain_servo(void)
{
	rs.since_warm++;
	rs.since_step++;
	if (rs.gain_due < 0) {
		if (rs.gain <= rs.gain_lo) {
			rs.gain_due = 0;
		}
		return;
	}
	if (rs.since_warm >= GAIN_UP_UNITS && rs.since_step >= GAIN_UP_UNITS &&
	    rs.gain < rs.gain_hi && learnt >= LEARN_WINDOWS && baseline_q8 < (NOISE_MAX << 8)) {
		rs.gain_due = 1;
	}
}

/* Apply a due step, if @p room cycles allow it. */
GL_HOT(PACED_CHUNK, gain_step)
static bool gain_step(uint32_t room)
{
	int new_gain;
	uint32_t step_cycles;

	if (room < rs.gain_cyc || rs.since_step < GAIN_DOWN_UNITS) {
		return false;
	}
	new_gain = CLAMP(rs.gain + rs.gain_due, rs.gain_lo, rs.gain_hi);
	rs.gain_due = 0;
	if (new_gain == rs.gain) {
		return false;
	}
	step_cycles = esp_sdr_paced_cycles();
	(void)esp_sdr_rx_gain_force_locked(new_gain);
	step_cycles = esp_sdr_paced_cycles() - step_cycles;
	rs.gain_cyc = MAX(rs.gain_cyc, step_cycles + step_cycles / 4U);
	rs.st.gain_cycles_max = MAX(rs.st.gain_cycles_max, step_cycles);
	/* The baseline follows the step (about 1 dB a step in power: 323 / 256 per step up). */
	for (int k = rs.gain; k < new_gain; k++) {
		baseline_q8 = (uint32_t)MIN((uint64_t)baseline_q8 * 323U >> 8, 0x7fffffffU);
	}
	for (int k = new_gain; k < rs.gain; k++) {
		baseline_q8 = MAX((uint32_t)((uint64_t)baseline_q8 * 203U >> 8), 256U);
	}
	thr_update();
	rs.gain = new_gain;
	rs.since_step = 0;
	rs.since_warm = 0;
	rs.settle_windows = 2U;
	rs.st.gain_steps++;
	return true;
}

/* ---- staging stores ---- */

/* Store @p k can be read and written now (the engine owns the block it writes, upper half too). */
static ALWAYS_INLINE bool store_ready(unsigned int k)
{
	return k == 0U || k - 1U != rs.eng;
}

static ALWAYS_INLINE uint32_t *run_ptr(const struct staged *entry)
{
	return rs.sto[entry->store].base + entry->at;
}

static ALWAYS_INLINE uint32_t store_free(unsigned int k)
{
	return rs.sto[k].words - rs.sto[k].used;
}

/*
 * Words free that every queued job can reach, less what they will copy: a unit's windows go to
 * block 3 or to their own block's half, so only the smaller half counts (then the jobs of both
 * blocks fit, whichever copies first).
 */
static ALWAYS_INLINE uint32_t stage_free(void)
{
	uint32_t free_words = store_free(0U);

	if (rs.spare_ok) {
		free_words += MIN(store_free(1U), store_free(2U));
	}
	return free_words > rs.job_pairs ? free_words - rs.job_pairs : 0U;
}

/* The most stage_free() can give, what a burst's start is held against. */
static ALWAYS_INLINE uint32_t stage_reach(void)
{
	return rs.sto[0].words + (rs.spare_ok ? SPARE_WORDS : 0U);
}

static void canaries_set(void)
{
	for (unsigned int k = 0; k < 2U; k++) {
		volatile uint32_t *half = bank_ptr(k) + ESP_SDR_GAPLESS_RING;

		for (unsigned int i = 0; i < CANARY_WORDS; i++) {
			half[i] = CANARY;
			half[ESP_SDR_GAPLESS_RING - 1U - i] = CANARY;
		}
	}
}

/*
 * Block @p k came back from the engine: are its upper half's canaries intact? Both blocks once:
 * the halves go into service. Any later failure takes them out (the samples in them are suspect).
 */
GL_HOT(PACED_CHUNK, canaries_check)
static void canaries_check(unsigned int k)
{
	const volatile uint32_t *half = bank_ptr(k) + ESP_SDR_GAPLESS_RING;
	bool intact = true;

	for (unsigned int i = 0; i < CANARY_WORDS; i++) {
		intact = intact && half[i] == CANARY && half[ESP_SDR_GAPLESS_RING - 1U - i] == CANARY;
	}
	if (!intact) {
		rs.st.spare_errors++;
		if (rs.spare_ok) {
			rs.spare_ok = false;
			rs.st_words = rs.sto[0].words;
		}
		rs.spare_seen = 0xffU;
		for (uint32_t i = rs.sq_head; i != rs.sq_tail; i++) {
			if (rs.sq[i % STAGED].store == 1U + k) {
				rs.sq[i % STAGED].bad = true;
			}
		}
		return;
	}
	if (rs.spare_seen != 0xffU) {
		rs.spare_seen |= (uint8_t)BIT(k);
		if (rs.spare_seen == 3U && !rs.spare_ok) {
			rs.spare_ok = true;
			rs.st_words = rs.sto[0].words + 2U * SPARE_WORDS;
		}
	}
}

/* ---- keep decision ---- */

GL_HOT(PACED_CHUNK, job_add)
static bool job_add(uint64_t start, uint64_t end, unsigned int shift, uint8_t flags,
					uint32_t power)
{
	struct job *last = &rs.jobs[(rs.job_tail - 1U) % JOBS];
	uint32_t pairs = (uint32_t)(end - start);
	uint32_t *kept = start >= rs.cur_abs ? &rs.kept_cur : &rs.kept_prev;

	/*
	 * Admitted only with room for it in staging, counting what the queued jobs will copy: a
	 * burst longer than staging keeps its start, and nothing kept is lost later. The cap is
	 * the other limit: what the CPU can copy before the block is needed again.
	 */
	if (pairs > stage_free()) {
		rs.st.dropped_pairs += pairs;
		rs.decide_flags |= ESP_SDR_GAPLESS_SEG_DROPPED;
		return false;
	}
	if (*kept >= rs.cap || rs.job_tail - rs.job_head >= JOBS) {
		rs.unit_capped = true;
		rs.st.dropped_pairs += pairs;
		rs.decide_flags |= ESP_SDR_GAPLESS_SEG_DROPPED;
		return false;
	}
	*kept += pairs;
	rs.job_pairs += pairs;
	rs.servo_bytes += pairs * 2U;
	if (rs.job_tail != rs.job_head && last->s + last->left == start && last->shift == shift &&
	    last->gain == (uint8_t)rs.gain && rs.decide_flags == 0U) {
		last->left += pairs;
		return true;
	}
	rs.servo_bytes += SEG_OVERHEAD;
	rs.jobs[rs.job_tail % JOBS] = (struct job){
		.s = start, .left = pairs, .shift = (uint8_t)shift, .flags = flags | rs.decide_flags,
		.gain = (uint8_t)rs.gain,
		.dc_i = (int8_t)CLAMP((rs.dc_i + 8) >> 4, INT8_MIN, INT8_MAX),
		.dc_q = (int8_t)CLAMP((rs.dc_q + 8) >> 4, INT8_MIN, INT8_MAX),
		.dbfs = dbfs_x10(power)};
	rs.job_tail++;
	rs.decide_flags = 0U;
	return true;
}

/* Decide @p window_index (all windows up to it + @p pre are in), queueing it if kept. */
GL_HOT(PACED_CHUNK, decide)
static void decide(uint32_t window_index, uint32_t pre, uint32_t span)
{
	/* Bit k of loud_bits is window nwin - 1 - k: window_index is bit nwin - 1 - window_index. */
	uint32_t bit_index = rs.nwin - 1U - window_index;
	uint32_t near = (rs.loud_bits >> (bit_index - pre)) & BIT_MASK(span);
	const struct window *win = &rs.hist[window_index % WIN_HIST];
	uint32_t pmax = 0;

	rs.decided_to = win->e;
	if (near == 0U) {
		/* A burst ends at a window not kept. */
		rs.in_burst = false;
		rs.burst_cut = false;
		return;
	}
	if (!rs.in_burst) {
		rs.in_burst = true;
		rs.st.bursts++;
		/* A burst starts only with room to grow: one that would be cut at once goes whole. */
		if (stage_free() < stage_reach() >> START_FREE_SHIFT) {
			rs.st.bursts_refused++;
			rs.burst_cut = true;
			rs.cut_pairs = 0;
		}
	}
	if (rs.burst_cut) {
		/*
		 * A burst that lost a window loses its rest: a piece without its start decodes nothing.
		 * After as many samples as a window's staging can reach (block 3 and one half), with an
		 * eighth of it free again, what goes on counts as a new burst: a band that never rests
		 * would drop everything.
		 */
		rs.cut_pairs += (uint32_t)(win->e - win->s);
		if (rs.cut_pairs < stage_reach() ||
		    stage_free() < stage_reach() >> START_FREE_SHIFT) {
			rs.st.dropped_pairs += (uint32_t)(win->e - win->s);
			rs.decide_flags |= ESP_SDR_GAPLESS_SEG_DROPPED;
			return;
		}
		rs.burst_cut = false;
		rs.st.bursts++;
	}
	/* The loudest window around sets the shift, so a burst and its edges share one. */
	for (uint32_t k = 0, idx = window_index + pre; k < span && idx + 1U > 0U; k++, idx--) {
		if (rs.nwin - idx <= WIN_HIST) {
			pmax = MAX(pmax, rs.hist[idx % WIN_HIST].power);
		}
	}
	rs.st.kept_windows++;
	if (!job_add(win->s, win->e, seg_shift(pmax, rs.dc_i >> 4, rs.dc_q >> 4),
		     win->loud ? ESP_SDR_GAPLESS_SEG_LOUD : 0U, win->power)) {
		rs.st.bursts_cut++;
		rs.burst_cut = true;
		rs.cut_pairs = 0;
	}
}

GL_HOT(PACED_CHUNK, window_done)
static void window_done(const struct est *from_reading, const struct est *to_reading)
{
	struct window *win = &rs.hist[rs.nwin % WIN_HIST];
	uint32_t pre = MIN(rs.cfg->pre, PREPOST_MAX);
	uint32_t span = pre + MIN(rs.cfg->post, PREPOST_MAX) + 1U;
	int32_t mean_i, mean_q;
	uint32_t power = est_power(from_reading, to_reading, &mean_i, &mean_q);

	/* Windows tile the axis: one starts where the last ended (restarts leave a few samples out). */
	win->s = rs.nwin == 0U ? from_reading->abs : rs.hist[(rs.nwin - 1U) % WIN_HIST].e;
	win->e = to_reading->abs;
	win->power = power;
	win->loud = power > rs.thr;
	rs.dc_i += ((mean_i << 4) - rs.dc_i) >> DC_FOLLOW_SHIFT;
	rs.dc_q += ((mean_q << 4) - rs.dc_q) >> DC_FOLLOW_SHIFT;
	rs.loud_bits = (rs.loud_bits << 1) | (win->loud ? 1U : 0U);
	rs.nwin++;
	rs.st.windows++;
	rs.st.loud_windows += win->loud ? 1U : 0U;
	if (rs.cfg->gain_servo) {
		gain_watch(power);
	}
	baseline_update(power);
	while (rs.ndec + pre < rs.nwin) {
		decide(rs.ndec++, pre, span);
	}
}

/* ---- copy and pack ---- */

enum slice_result {
	SLICE_IDLE,
	SLICE_DONE,
	/* No room: in the staging ring (the samples wait in their block) or in the sink. */
	SLICE_FULL,
};

/* Contiguous free words at @p store's write position; runs never wrap. */
GL_HOT(PACED_CHUNK, stage_contig)
static uint32_t stage_contig(struct store *store)
{
	if (store->used == 0U) {
		store->head = store->tail = 0;
		return store->words;
	}
	if (store->used == store->words) {
		return 0U;
	}
	if (store->head == store->words) {
		if (store->tail == 0U) {
			return 0U;
		}
		store->head = 0;
	}
	return store->head >= store->tail ? store->words - store->head : store->tail - store->head;
}

GL_HOT(PACED_SAMPLE, copy_words)
static __attribute__((optimize("O3"))) void
copy_words(uint32_t *dst, const uint32_t *src, uint32_t count)
{
	for (; count >= 8U; count -= 8U, src += 8, dst += 8) {
		uint32_t word_0 = src[0], word_1 = src[1], word_2 = src[2], word_3 = src[3];
		uint32_t word_4 = src[4], word_5 = src[5], word_6 = src[6], word_7 = src[7];

		dst[0] = word_0;
		dst[1] = word_1;
		dst[2] = word_2;
		dst[3] = word_3;
		dst[4] = word_4;
		dst[5] = word_5;
		dst[6] = word_6;
		dst[7] = word_7;
	}
	for (; count > 0U; count--) {
		*dst++ = *src++;
	}
}

/* The valid unit holding sample @p index, NULL once its block was prepared again. */
static ALWAYS_INLINE const struct unit *unit_find(uint64_t index)
{
	const struct unit *found = NULL;

	for (unsigned int block = 0; block < 2U; block++) {
		const struct unit *candidate = &rs.u[block];

		if (candidate->valid && index >= candidate->abs &&
		    index < candidate->abs + candidate->count) {
			found = candidate;
		}
	}
	return found;
}

/* @p pairs of @p job leave the queue: copied, or given up. */
static ALWAYS_INLINE void job_advance(struct job *job, uint32_t pairs)
{
	rs.job_pairs -= pairs;
	job->s += pairs;
	job->left -= pairs;
	if (job->left == 0U) {
		rs.job_head++;
	}
}

/* The front job's block was needed again before it was copied: give up what it lost. */
static ALWAYS_INLINE enum slice_result job_abandon(struct job *job, uint64_t cur_abs)
{
	uint64_t older = UINT64_MAX;
	uint32_t pairs;

	if (job->s >= cur_abs) {
		/* Still being written. */
		return SLICE_IDLE;
	}
	/* Up to the oldest valid unit. */
	for (unsigned int block = 0; block < 2U; block++) {
		if (rs.u[block].valid && rs.u[block].abs > job->s) {
			older = MIN(older, rs.u[block].abs);
		}
	}
	pairs = (uint32_t)MIN((uint64_t)job->left, MIN(older, cur_abs) - job->s);
	rs.st.abandoned_pairs += pairs;
	rs.servo_lost += pairs;
	rs.unit_lost = true;
	rs.pending_flags |= ESP_SDR_GAPLESS_SEG_DROPPED;
	job_advance(job, pairs);
	return SLICE_DONE;
}

/* Does the run staged last continue into @p job's samples at @p dst's write position? */
static ALWAYS_INLINE bool staged_extends(const struct staged *last, const struct job *job,
					 unsigned int store_index, const struct store *dst)
{
	return rs.sq_tail != rs.sq_head && last->index + last->pairs == job->s &&
	       last->store == store_index && last->at + last->pairs == dst->head &&
	       last->shift == job->shift && last->gain == job->gain && rs.pending_flags == 0U &&
	       (job->flags & ESP_SDR_GAPLESS_SEG_DROPPED) == 0U;
}

/* Copy @p pairs words from @p unit_block's ring index @p start_index, timed for the estimate. */
static ALWAYS_INLINE void copy_ring_run(const struct store *dst, unsigned int unit_block,
					uint32_t start_index, uint32_t pairs)
{
	uint32_t start_cycles = esp_sdr_paced_cycles();
	/* Up to the ring's end, then from its start. */
	uint32_t first_run = MIN(pairs, ESP_SDR_GAPLESS_RING - start_index);
	uint32_t copy_cycles;

	copy_words(dst->base + dst->head, bank_ptr(unit_block) + start_index, first_run);
	if (first_run < pairs) {
		copy_words(dst->base + dst->head + first_run, bank_ptr(unit_block),
			   pairs - first_run);
	}
	copy_cycles = esp_sdr_paced_cycles() - start_cycles;
	if (pairs >= 64U) {
		uint32_t cost_q4 = copy_cycles * 16U / pairs;

		rs.copy_cpp_q4 = cost_q4 > rs.copy_cpp_q4
					 ? cost_q4
					 : rs.copy_cpp_q4 - (rs.copy_cpp_q4 - cost_q4) / 8U;
		rs.copy_cpp_q4 = MAX(rs.copy_cpp_q4, 8U);
	}
}

/* Queue the copied run, or grow the one before it. */
static ALWAYS_INLINE void staged_push(struct job *job, const struct store *dst,
				      unsigned int store_index, uint32_t pairs)
{
	rs.sq[rs.sq_tail % STAGED] = (struct staged){
		.index = job->s, .at = dst->head, .pairs = pairs, .store = (uint8_t)store_index,
		.shift = job->shift, .flags = job->flags | rs.pending_flags, .gain = job->gain,
		.dc_i = job->dc_i, .dc_q = job->dc_q, .dbfs = job->dbfs};
	rs.sq_tail++;
	rs.pending_flags = 0U;
	/* Only the first run of a job carries its flags. */
	job->flags &= ~(ESP_SDR_GAPLESS_SEG_LOUD | ESP_SDR_GAPLESS_SEG_DROPPED);
}

/*
 * Copy from the front job into the staging ring as far as @p budget cycles go; @p cur_abs is
 * the first sample of the unit being written, which cannot be read yet. This is the step
 * with a deadline: a unit's block is readable until it is prepared again.
 */
GL_HOT(PACED_CHUNK, copy_slice)
static enum slice_result copy_slice(uint32_t budget, uint64_t cur_abs)
{
	struct job *job;
	const struct unit *unit;
	struct staged *last;
	struct store *dst;
	uint32_t pairs, room;
	unsigned int unit_block, store_index = 0U;
	bool extend;

	if (rs.job_head == rs.job_tail) {
		return SLICE_IDLE;
	}
	job = &rs.jobs[rs.job_head % JOBS];
	unit = unit_find(job->s);
	if (unit == NULL) {
		return job_abandon(job, cur_abs);
	}
	pairs = MIN(job->left, (uint32_t)(unit->abs + unit->count - job->s));
	pairs = MIN(pairs, MAX(budget * 14U / rs.copy_cpp_q4, 16U));
	/* Block 3 first; else the upper half of the unit's own block, which the CPU owns now. */
	unit_block = (unsigned int)(unit - rs.u);
	room = stage_contig(&rs.sto[0]);
	if (room == 0U && rs.spare_ok) {
		store_index = 1U + unit_block;
		room = stage_contig(&rs.sto[store_index]);
	}
	dst = &rs.sto[store_index];
	pairs = MIN(pairs, room);
	last = &rs.sq[(rs.sq_tail - 1U) % STAGED];
	extend = staged_extends(last, job, store_index, dst);
	if (pairs == 0U || (!extend && rs.sq_tail - rs.sq_head >= STAGED)) {
		return SLICE_FULL;
	}
	copy_ring_run(dst, unit_block, (unit->first + (uint32_t)(job->s - unit->abs)) & RING_MASK,
		      pairs);
	if (extend) {
		last->pairs += pairs;
	} else {
		staged_push(job, dst, store_index, pairs);
	}
	dst->head += pairs;
	dst->used += pairs;
	rs.st_used += pairs;
	rs.st.stage_peak = MAX(rs.st.stage_peak, rs.st_used);
	job_advance(job, pairs);
	return SLICE_DONE;
}

/* ---- width sorting ---- */

/*
 * Judge (part of) the next chunk of the front run @p run as far as @p budget cycles go. A chunk
 * is a window's length, judged once that many samples are staged (or the run is complete:
 * not the last one staged, or no job continues it); a run too short for a point is narrow.
 */
GL_HOT(PACED_CHUNK, sort_slice)
static enum slice_result sort_slice(struct staged *run, uint32_t budget)
{
	struct sort_result res;
	uint32_t start_cycles, slice_cycles, max, before;
	bool wide;

	if (!rs.sort.active) {
		bool complete = rs.sq_tail - rs.sq_head > 1U || rs.job_head == rs.job_tail ||
				rs.jobs[rs.job_head % JOBS].s != run->index + run->pairs;

		if (run->pairs < SORT_CHUNK && !complete) {
			return SLICE_IDLE;
		}
		rs.sort.n = MIN(run->pairs, SORT_CHUNK);
		if (rs.sort.n <= SORT_LAG_C) {
			run->cls_left = rs.sort.n;
			run->wide = false;
			return SLICE_DONE;
		}
		rs.sort.pos = SORT_LAG_C;
		rs.sort.acc = (struct sort_acc){0};
		rs.sort.active = true;
	}
	/* An eighth of the budget is margin, as for packing; the verdict needs its share. */
	if (budget <= SORT_DECIDE_CYC + (2U * rs.sort_point_q4 >> 4)) {
		return SLICE_IDLE;
	}
	max = (budget - SORT_DECIDE_CYC) * 14U / rs.sort_point_q4;
	start_cycles = esp_sdr_paced_cycles();
	before = rs.sort.acc.points;
	rs.sort.pos = sort_points(&rs.sort.acc, run_ptr(run), rs.sort.pos, rs.sort.n, max,
				  run->dc_i, run->dc_q);
	if (rs.sort.pos >= rs.sort.n) {
		wide = sort_decide(&rs.sort.acc, baseline_q8 >> 8, rs.thr, run->last_wide, &res);
		rs.st.sort_chunks++;
		if (res.loud) {
			run->last_wide = wide;
			rs.st.sort_hist[MAX(MAX(res.rho[0], res.rho[1]), res.rho[2]) >> 5]++;
		}
		rs.sort.rec = (struct esp_sdr_gapless_wide){
			.span = (uint16_t)rs.sort.n, .r1_i = res.r1_i, .r1_q = res.r1_q,
			.rho4 = res.rho[0], .rho6 = res.rho[1], .rho10 = res.rho[2],
			.points = (uint8_t)MIN(rs.sort.acc.points, 255U)};
		rs.sort.dbfs = dbfs_x10(res.power);
		run->cls_left = rs.sort.n;
		run->wide = wide;
		rs.sort.active = false;
	}
	slice_cycles = esp_sdr_paced_cycles() - start_cycles;
	/* Running estimate of a point's cost; it rises at once. */
	if (rs.sort.acc.points - before >= 8U) {
		uint32_t cost_q4 = slice_cycles * 16U / (rs.sort.acc.points - before);

		rs.sort_point_q4 = cost_q4 > rs.sort_point_q4 ? cost_q4 : rs.sort_point_q4 -
							   (rs.sort_point_q4 - cost_q4) / 8U;
		rs.sort_point_q4 = MAX(rs.sort_point_q4, 16U);
	}
	/* The run loop books the whole slice as packing. */
	rs.ucyc[ESP_SDR_GAPLESS_SORT] += slice_cycles;
	rs.ucyc[ESP_SDR_GAPLESS_PACK] -= slice_cycles;
	return SLICE_DONE;
}

/*
 * The judged chunk at the front of @p run is wide: its record goes out, its samples go. The
 * sink's reserve() costs what a pack slice's fixed part does (it may finish a block).
 */
GL_HOT(PACED_CHUNK, wide_slice)
static enum slice_result wide_slice(struct staged *run, uint32_t budget)
{
	struct esp_sdr_gapless_seg seg = {
		.index = run->index,
		.pairs = ESP_SDR_GAPLESS_WIDE_PAIRS,
		.shift = run->shift,
		.flags = run->flags | ESP_SDR_GAPLESS_SEG_WIDE,
		.gain = run->gain,
		.dc_i = run->dc_i,
		.dc_q = run->dc_q,
		.power_dbfs_x10 = rs.sort.dbfs,
	};
	uint32_t chunk_pairs = run->cls_left, got, start_cycles, ovh;
	int8_t *dst;

	if (budget <= rs.pack_ovh + 64U) {
		return SLICE_IDLE;
	}
	start_cycles = esp_sdr_paced_cycles();
	got = rs.sink->reserve(&seg, &dst, rs.sink->user);
	if (got < ESP_SDR_GAPLESS_WIDE_PAIRS) {
		/* A sink that grants part of a record breaks the contract: what it granted is zeros,
		 * a record of the wrong length readers drop. The record waits for room. */
		if (got != 0U) {
			memset(dst, 0, 2U * got);
			rs.sink->commit(got, rs.sink->user);
		}
		return SLICE_FULL;
	}
	memcpy(dst, &rs.sort.rec, sizeof(rs.sort.rec));
	rs.sink->commit(ESP_SDR_GAPLESS_WIDE_PAIRS, rs.sink->user);
	/* The fixed cost rises at once, falls slowly (as pack_slice() keeps it). */
	ovh = esp_sdr_paced_cycles() - start_cycles;
	rs.pack_ovh = ovh > rs.pack_ovh ? ovh : rs.pack_ovh - (rs.pack_ovh - ovh) / 16U;
	rs.st.wide_chunks++;
	rs.st.wide_pairs += chunk_pairs;
	rs.servo_saved += 2U * chunk_pairs > WIDE_BYTES ? 2U * chunk_pairs - WIDE_BYTES : 0U;
	run->flags = 0U;
	run->index += chunk_pairs;
	run->at += chunk_pairs;
	run->pairs -= chunk_pairs;
	run->cls_left = 0U;
	rs.sto[run->store].tail = run->at;
	rs.sto[run->store].used -= chunk_pairs;
	rs.st_used -= chunk_pairs;
	if (run->pairs == 0U) {
		rs.sq_head++;
	}
	return SLICE_DONE;
}

/* The front run is in a half whose canaries failed: dropped unread, its successor marked. */
GL_HOT(PACED_CHUNK, drop_front)
static void drop_front(struct staged *run)
{
	rs.st.dropped_pairs += run->pairs;
	rs.sto[run->store].tail = run->at + run->pairs;
	rs.sto[run->store].used -= run->pairs;
	rs.st_used -= run->pairs;
	rs.sort.active = false;
	rs.sq_head++;
	if (rs.sq_head != rs.sq_tail) {
		rs.sq[rs.sq_head % STAGED].flags |= ESP_SDR_GAPLESS_SEG_DROPPED;
	} else {
		rs.pending_flags |= ESP_SDR_GAPLESS_SEG_DROPPED;
	}
}

/* Pack from the front staged run into the sink as far as @p budget cycles go: no deadline. */
GL_HOT(PACED_CHUNK, pack_slice)
static enum slice_result pack_slice(uint32_t budget)
{
	struct staged *run;
	struct esp_sdr_gapless_seg seg;
	uint32_t packed_pairs, t_all, run_start_cycles, run_cycles, ovh, *cpp;
	int8_t *dst;

	if (rs.sq_head == rs.sq_tail) {
		return SLICE_IDLE;
	}
	run = &rs.sq[rs.sq_head % STAGED];
	if (run->bad) {
		drop_front(run);
		return SLICE_DONE;
	}
	/* In the half of the block the engine writes: it waits (the order is the stream's). */
	if (!store_ready(run->store)) {
		return SLICE_IDLE;
	}
	if (rs.wide) {
		if (run->cls_left == 0U) {
			return sort_slice(run, budget);
		}
		if (run->wide) {
			return wide_slice(run, budget);
		}
	}
	cpp = &rs.pack_cpp_q4[run->shift >= 2U ? 1 : 0];
	/* Not even a few samples fit after the slice's fixed cost: not now. */
	if (budget <= rs.pack_ovh + (8U * *cpp >> 4)) {
		return SLICE_IDLE;
	}
	t_all = esp_sdr_paced_cycles();
	/* An eighth of what is left is margin: the estimate is an average. */
	seg = (struct esp_sdr_gapless_seg){
		.index = run->index,
		.pairs = MIN(rs.wide ? run->cls_left : run->pairs,
			     MAX((budget - rs.pack_ovh) * 14U / *cpp, 8U)),
		.shift = run->shift,
		.flags = run->flags,
		.gain = run->gain,
		.dc_i = run->dc_i,
		.dc_q = run->dc_q,
		.power_dbfs_x10 = run->dbfs,
	};
	packed_pairs = rs.sink->reserve(&seg, &dst, rs.sink->user);
	if (packed_pairs == 0U) {
		return SLICE_FULL;
	}
	packed_pairs = MIN(packed_pairs, seg.pairs);
	run_start_cycles = esp_sdr_paced_cycles();
	pack_run(run_ptr(run), packed_pairs, (uint16_t *)dst, run->shift);
	run_cycles = esp_sdr_paced_cycles() - run_start_cycles;
	rs.sink->commit(packed_pairs, rs.sink->user);
	/* The fixed cost rises at once, falls slowly. */
	ovh = (esp_sdr_paced_cycles() - t_all) - run_cycles;
	rs.pack_ovh = ovh > rs.pack_ovh ? ovh : rs.pack_ovh - (rs.pack_ovh - ovh) / 16U;
	rs.st.kept_pairs += packed_pairs;
	rs.st.pack_cycles_max = MAX(rs.st.pack_cycles_max, run_cycles);
	/* Running estimate of the cost per sample, for the budget; it rises at once. */
	if (packed_pairs >= 32U) {
		uint32_t cost_q4 = run_cycles * 16U / packed_pairs;

		*cpp = cost_q4 > *cpp ? cost_q4 : *cpp - (*cpp - cost_q4) / 8U;
		*cpp = MAX(*cpp, 16U);
	}
	/* The rest of the run is no segment start: no flags. */
	run->flags = 0U;
	run->index += packed_pairs;
	run->at += packed_pairs;
	run->pairs -= packed_pairs;
	if (rs.wide) {
		run->cls_left -= MIN(packed_pairs, run->cls_left);
	}
	rs.sto[run->store].tail = run->at;
	rs.sto[run->store].used -= packed_pairs;
	rs.st_used -= packed_pairs;
	if (run->pairs == 0U) {
		rs.sq_head++;
	}
	return SLICE_DONE;
}

/* Nothing waits for @p unit any more: no job and no undecided window reaches into it. */
GL_HOT(PACED_CHUNK, unit_done)
static bool unit_done(const struct unit *unit)
{
	uint64_t end = unit->abs + unit->count;

	if (!unit->valid) {
		return true;
	}
	if (rs.decided_to < end) {
		return false;
	}
	return rs.job_head == rs.job_tail || rs.jobs[rs.job_head % JOBS].s >= end;
}

/* ---- run ---- */

void esp_sdr_gapless_reset(void)
{
	baseline_q8 = 0;
	learnt = 0;
	loud_run = 0;
}

static void run_init(const struct esp_sdr_gapless_cfg *cfg, const struct esp_sdr_gapless_sink *sink,
		     uint32_t headroom_lo_pct, uint32_t headroom_hi_pct)
{
	int gmax = esp_sdr_rx_gain_max();

	memset(&rs, 0, sizeof(rs));
	sat_lut_init();
	rs.cfg = cfg;
	rs.sink = sink;
	rs.inputs_per = cfg->half_rate ? 2U : 1U;
	rs.cpp = CPP_FULL * rs.inputs_per;
	rs.pairs_us = ESP_SDR_GAPLESS_RATE_HZ / 1000000U / rs.inputs_per;
	rs.settle_cyc = 16U * rs.cpp;
	rs.max_age_cyc = (ESP_SDR_GAPLESS_RING - 128U) * rs.cpp;
	rs.prep_pairs = PREP_CYC / rs.cpp + 256U;
	rs.wide = cfg->wide && !cfg->half_rate;
	rs.service_cyc = SERVICE_CYC_START;
	rs.pack_ovh = PACK_OVH_START;
	rs.pack_cpp_q4[0] = PACK_CPP_Q4_START;
	rs.pack_cpp_q4[1] = PACK_CPP_Q4_START;
	rs.copy_cpp_q4 = COPY_CPP_Q4_START;
	rs.sort_point_q4 = SORT_POINT_Q4_START;
	rs.st.idle_cycles_min = UINT32_MAX;
	/* At 40 MS/s a unit lasts twice as long: twice the copy time. */
	rs.cap = CAP_START * rs.inputs_per;
	rs.sto[0] = (struct store){.base = stage, .words = STAGE_WORDS};
	for (unsigned int k = 0; k < 2U; k++) {
		rs.sto[1U + k] = (struct store){
			.base = bank_ptr(k) + ESP_SDR_GAPLESS_RING + CANARY_WORDS, .words = SPARE_WORDS};
	}
	rs.st_words = STAGE_WORDS;
	rs.thr_floor_q8 = (cfg->ratio_x16 != 0U ? cfg->ratio_x16 : 64U) * 16U;
	rs.thr_q8 = rs.thr_floor_q8;
	rs.lim_hot = FULL_SCALE * (int32_t)(100U - headroom_lo_pct) / 100;
	/* The high headroom's limit, a step (1 dB) back: a step up must not cross it. */
	rs.lim_warm = (FULL_SCALE * (int32_t)(100U - headroom_hi_pct) / 100) * 256 / GAIN_STEP_Q8;
	rs.gain_lo = cfg->gain_min;
	rs.gain_hi = cfg->gain_max != 0U ? MIN((int)cfg->gain_max, gmax) : gmax;
	rs.gain = esp_sdr_rx_get_gain();
	rs.gain_cyc = GAIN_CYC_START;
	rs.since_step = GAIN_UP_UNITS;
	if (cfg->gain_servo) {
		if (rs.gain < 0) {
			rs.gain = MIN(GAIN_START, rs.gain_hi);
		}
		rs.gain = CLAMP(rs.gain, rs.gain_lo, rs.gain_hi);
		(void)esp_sdr_rx_gain_force_locked(rs.gain);
	}
	/* Without the servo an automatic gain stays so: segments say 255. */
	thr_update();
}

/* What the run carries from poll to poll and from unit to unit. */
struct run_ctx {
	/* Point at locals of esp_sdr_gapless_run: prepare() is not inlined, and an array inside the
	 * struct would hand it the struct's address, which keeps every field out of registers. */
	uint32_t *start_probe, *end_probe;
	/* The ring's index when the dump started, the last write index seen, samples written past
	 * the expected start of the next unit. */
	uint32_t first_write_idx, write_idx, written;
	uint32_t epoch, expected;
	uint32_t t_win, t_restart, t_service, t_unit;
	/* Cycles this unit spent working, as opposed to waiting. */
	uint32_t busy;
	uint32_t window_mode;
	/* Where the unit just ended starts and ends in its block, and its length. */
	uint32_t first, end, count;
	uint64_t base;
	unsigned int block, next;
	bool prepared, stop;
};

/* The servos' headroom limits: the host's band holds for both, else each has its own. */
struct headroom {
	uint32_t gain_lo_pct, gain_hi_pct, thr_lo_pct, thr_hi_pct;
};

static ALWAYS_INLINE struct headroom headroom_of(const struct esp_sdr_gapless_cfg *cfg)
{
	const bool band = cfg->headroom_lo != 0U || cfg->headroom_hi != 0U;
	struct headroom headroom;

	headroom.gain_lo_pct = band ? cfg->headroom_lo : 5U;
	headroom.gain_hi_pct = band ? cfg->headroom_hi : 10U;
	headroom.thr_lo_pct = band ? cfg->headroom_lo : 100U - CONFIG_ESP_SDR_GAPLESS_THR_LINK_PCT;
	headroom.thr_hi_pct = band ? cfg->headroom_hi : headroom.thr_lo_pct + 5U;
	return headroom;
}

/* Arguments and hardware state the run needs; the dump's block usage comes back in @p usage. */
static ALWAYS_INLINE int run_check_start(const struct esp_sdr_gapless_cfg *cfg,
					 const struct esp_sdr_gapless_sink *sink, uint32_t *usage)
{
	if (cfg == NULL || sink == NULL || sink->reserve == NULL || sink->commit == NULL ||
	    sink->service == NULL || sink->stop == NULL || cfg->pre > PREPOST_MAX ||
	    cfg->post > PREPOST_MAX || cfg->headroom_lo > cfg->headroom_hi ||
	    cfg->headroom_hi >= 50U) {
		return -EINVAL;
	}
	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
	if (esp_sdr_bank_usage(usage) != 0 ||
	    (uintptr_t)__esp_sdr_bank_start != DUMP_BANK0_ADDR + DUMP_BANK_SIZE) {
		return -EINVAL;
	}
	return 0;
}

/* Arm and start the dump with interrupts off; returns the usage register to restore. */
static ALWAYS_INLINE uint32_t run_start_dump(struct run_ctx *ctx, struct est *first_reading,
					     uint32_t usage, uint32_t rate)
{
	uint32_t saved = esp_sdr_dump_arm(usage);

	/* As upstream: a pulse of the done bit, then the ring runs on block 1. */
	sys_write32(DUMP_CTRL_CIRCULAR | DUMP_CTRL_DONE | rate, DUMP_CTRL_REG);
	sys_write32(DUMP_CTRL_CIRCULAR | rate, DUMP_CTRL_REG);
	select_blocks(saved, BIT(0));
	sys_write32(DUMP_CTRL_CIRCULAR | DUMP_CTRL_RUN | rate, DUMP_CTRL_REG);
	ctx->epoch = ctx->t_unit = ctx->t_service = esp_sdr_paced_cycles();
	ctx->first_write_idx = write_index();
	/* Unit 0 starts near the first index, found exactly after the first switch; index 0 is
	 * 256 before it. */
	ctx->expected = (ctx->first_write_idx - 256U) & RING_MASK;
	ctx->base = 0;
	iqe_restart(ctx->window_mode);
	ctx->t_win = ctx->t_restart = esp_sdr_paced_cycles();
	est_read(first_reading, ctx->expected, ctx->base);
	return saved;
}

/* What ran last, how long, with how much room: the first poll that finds the ring late. */
static ALWAYS_INLINE void run_note_poll(uint32_t written, uint32_t now_cycles)
{
	rs.st.polls++;
	if (unlikely(written >= THRESHOLD + LATE_LIMIT / 2U) && rs.st.overrun_activity == 0U) {
		/* A budget it overran. */
		rs.st.overrun_activity = rs.last_activity + 1U;
		rs.st.overrun_cycles = now_cycles - rs.last_t;
		rs.st.overrun_room = rs.last_room;
	}
}

static ALWAYS_INLINE void activity_begin(uint32_t activity, uint32_t start_cycles, uint32_t room)
{
	rs.last_activity = activity;
	rs.last_t = start_cycles;
	rs.last_room = room;
}

/* Book the cycles since @p start_cycles to @p activity and to this unit's busy time. */
static ALWAYS_INLINE uint32_t activity_book(struct run_ctx *ctx, uint32_t activity,
					    uint32_t start_cycles)
{
	uint32_t spent_cycles = esp_sdr_paced_cycles() - start_cycles;

	ctx->busy += spent_cycles;
	rs.ucyc[activity] += spent_cycles;
	return spent_cycles;
}

/* The ring reached the switch point unprepared: forced, the old unit's leftovers are lost. */
static ALWAYS_INLINE void run_prepare_forced(struct run_ctx *ctx)
{
	if (ctx->prepared) {
		return;
	}
	prepare(ctx->next, ctx->expected, ctx->start_probe, ctx->end_probe);
	ctx->prepared = true;
	ctx->write_idx = write_index();
	ctx->written = (ctx->write_idx - ctx->expected) & RING_MASK;
}

static ALWAYS_INLINE void run_prepare_early(struct run_ctx *ctx)
{
	uint32_t start_cycles = esp_sdr_paced_cycles();

	activity_begin(ESP_SDR_GAPLESS_PREP, start_cycles, 0U);
	prepare(ctx->next, ctx->expected, ctx->start_probe, ctx->end_probe);
	ctx->prepared = true;
	(void)activity_book(ctx, ESP_SDR_GAPLESS_PREP, start_cycles);
}

static ALWAYS_INLINE void run_read_window(struct run_ctx *ctx, struct est *prev_reading,
					  struct est *cur_reading, uint32_t now_cycles,
					  uint32_t room)
{
	uint32_t start_cycles = esp_sdr_paced_cycles();

	activity_begin(ESP_SDR_GAPLESS_WINDOWS, start_cycles, room);
	est_read(cur_reading, ctx->expected, ctx->base);
	ctx->t_win = now_cycles;
	window_done(prev_reading, cur_reading);
	if (now_cycles - ctx->t_restart >= RESTART_CYC) {
		iqe_restart(ctx->window_mode);
		ctx->t_restart = now_cycles;
		est_read(cur_reading, ctx->expected, ctx->base);
	}
	*prev_reading = *cur_reading;
	/* MAX evaluates its arguments twice, and activity_book books the cycles it returns. */
	uint32_t window_cycles = activity_book(ctx, ESP_SDR_GAPLESS_WINDOWS, start_cycles);

	rs.window_cyc_max = MAX(rs.window_cyc_max, window_cycles);
}

/*
 * service() cannot stop half way: it runs only where the longest call seen so far still fits
 * before the deadline.
 */
static ALWAYS_INLINE void run_service(struct run_ctx *ctx, const struct esp_sdr_gapless_sink *sink,
				      uint32_t now_cycles, uint32_t room, uint32_t budget)
{
	uint32_t start_cycles, spent_cycles;
	bool did;

	if (room < rs.service_cyc + SLICE_CYC_MIN) {
		return;
	}
	ctx->t_service = now_cycles;
	start_cycles = esp_sdr_paced_cycles();
	rs.last_activity = ESP_SDR_GAPLESS_SERVICE;
	did = sink->service(MIN(room - rs.service_cyc, budget), sink->user);
	spent_cycles = esp_sdr_paced_cycles() - start_cycles;
	rs.service_cyc = MAX(rs.service_cyc, spent_cycles + spent_cycles / 4U);
	if (did) {
		ctx->busy += spent_cycles;
		rs.ucyc[ESP_SDR_GAPLESS_SERVICE] += spent_cycles;
		rs.st.service_cycles_max = MAX(rs.st.service_cycles_max, spent_cycles);
	}
}

/* One slice of work before the deadline: a gain step, copying, packing or the link's service. */
static ALWAYS_INLINE void run_slice(struct run_ctx *ctx, const struct esp_sdr_gapless_sink *sink,
				    uint32_t now_cycles, uint32_t room)
{
	uint32_t since_window_cycles = now_cycles - ctx->t_win;
	uint32_t budget, start_cycles;

	/* Slices end by the deadline and at most SLICE_LATE after the next window. */
	budget = since_window_cycles < WINDOW_CYC + SLICE_LATE
			 ? WINDOW_CYC + SLICE_LATE - since_window_cycles
			 : 0U;
	budget = MIN(MIN(budget, room), SLICE_CYC_MAX);
	if (budget < SLICE_CYC_MIN) {
		return;
	}
	start_cycles = esp_sdr_paced_cycles();
	activity_begin(ESP_SDR_GAPLESS_SWITCH, start_cycles, room);
	if (rs.gain_due != 0 && rs.cfg->gain_servo && gain_step(room)) {
		(void)activity_book(ctx, ESP_SDR_GAPLESS_SWITCH, start_cycles);
		return;
	}
	/*
	 * Copying first (its samples expire with their block), then packing; the link gets a turn
	 * when neither has work, and at least every SERVICE_CYC.
	 */
	rs.last_activity = ESP_SDR_GAPLESS_COPY;
	if (copy_slice(budget, ctx->base) == SLICE_DONE) {
		(void)activity_book(ctx, ESP_SDR_GAPLESS_COPY, start_cycles);
		return;
	}
	if (now_cycles - ctx->t_service < SERVICE_CYC) {
		rs.last_activity = ESP_SDR_GAPLESS_PACK;
		if (pack_slice(budget) == SLICE_DONE) {
			(void)activity_book(ctx, ESP_SDR_GAPLESS_PACK, start_cycles);
			return;
		}
	}
	run_service(ctx, sink, now_cycles, room, budget);
}

/* Wait for the ring to reach the switch point, working meanwhile; false on an error. */
static ALWAYS_INLINE bool run_wait_for_switch(struct run_ctx *ctx,
					      const struct esp_sdr_gapless_sink *sink,
					      struct est *prev_reading, struct est *cur_reading)
{
	bool stop_checked = false;

	for (;;) {
		uint32_t now_cycles, limit, room;

		ctx->write_idx = write_index();
		ctx->written = (ctx->write_idx - ctx->expected) & RING_MASK;
		now_cycles = esp_sdr_paced_cycles();
		run_note_poll(ctx->written, now_cycles);
		if (unlikely(now_cycles - ctx->epoch > rs.max_age_cyc)) {
			rs.st.error = ESP_SDR_GAPLESS_ERR_AGE;
			rs.st.detail = now_cycles - ctx->epoch;
			return false;
		}
		if (ctx->written >= THRESHOLD) {
			run_prepare_forced(ctx);
			return true;
		}
		if (!stop_checked && ctx->written >= THRESHOLD / 2U) {
			stop_checked = true;
			ctx->stop = sink->stop(sink->user);
		}
		/* The next deadline: the switch, or else the preparation before it. */
		limit = ctx->prepared ? THRESHOLD : THRESHOLD - rs.prep_pairs - LATE_LIMIT;
		if (!ctx->prepared && (ctx->written >= limit || unit_done(&rs.u[ctx->next]))) {
			run_prepare_early(ctx);
			continue;
		}
		if (ctx->written + 64U >= limit) {
			continue;
		}
		room = (limit - ctx->written - 64U) * rs.cpp;
		if (now_cycles - ctx->t_win >= WINDOW_CYC &&
		    room > rs.window_cyc_max + WINDOW_GUARD_CYC / 2U) {
			run_read_window(ctx, prev_reading, cur_reading, now_cycles, room);
			continue;
		}
		run_slice(ctx, sink, now_cycles, room);
	}
}

/* Switch the dump to the next block, or stop it; false when the switch came too late. */
static ALWAYS_INLINE bool run_switch_block(struct run_ctx *ctx, uint32_t saved, uint32_t rate)
{
	uint32_t late = ctx->written - THRESHOLD;

	rs.st.late_max = MAX(rs.st.late_max, late);
	if (late > LATE_LIMIT) {
		rs.st.error = ESP_SDR_GAPLESS_ERR_LATE;
		rs.st.detail = ctx->written;
		return false;
	}
	if (ctx->stop) {
		sys_write32(DUMP_CTRL_CIRCULAR | rate, DUMP_CTRL_REG);
		select_blocks(saved, 0U);
	} else {
		select_blocks(saved, BIT(ctx->next));
		ctx->epoch = esp_sdr_paced_cycles();
	}
	return true;
}

/* Find the unit just ended in its block, after the switch settled; false on an error. */
static ALWAYS_INLINE bool run_locate_unit(struct run_ctx *ctx, uint32_t unit_number)
{
	uint32_t settle_start_cycles = esp_sdr_paced_cycles();

	while (esp_sdr_paced_cycles() - settle_start_cycles < rs.settle_cyc) {
	}
	if (unit_number == 0U) {
		ctx->first = find_first(ctx->block, (ctx->first_write_idx - 1024U) & RING_MASK,
					UNIT0_GUARD);
		ctx->end = find_end(ctx->block, ctx->write_idx, ctx->write_idx, UNIT0_END_GUARD);
	} else {
		ctx->first = find_first(ctx->block, ctx->start_probe[ctx->block], START_GUARD);
		ctx->end = find_end(ctx->block, ctx->end_probe[ctx->block], ctx->write_idx,
				    END_GUARD);
	}
	if (ctx->first == ESP_SDR_MARK_NOT_FOUND ||
	    (unit_number != 0U && ctx->first != ctx->expected)) {
		rs.st.error = ESP_SDR_GAPLESS_ERR_START;
		rs.st.detail = (ctx->first & 0xffffU) | (ctx->expected << 16);
		return false;
	}
	if (ctx->end == ESP_SDR_MARK_NOT_FOUND) {
		rs.st.error = ESP_SDR_GAPLESS_ERR_END;
		rs.st.detail = ctx->write_idx;
		return false;
	}
	ctx->count = (ctx->end - ctx->first) & RING_MASK;
	/* Unit 0 starts anywhere in its search window: its length varies by as much. */
	if (unit_number != 0U ? ctx->count < MIN_PAIRS || ctx->count > MAX_PAIRS
			      : ctx->count < MIN_PAIRS - 1024U || ctx->count > MAX_PAIRS + UNIT0_GUARD) {
		rs.st.error = ESP_SDR_GAPLESS_ERR_LENGTH;
		rs.st.detail = ctx->count;
		return false;
	}
	return true;
}

/* The unit just located is the CPU's to read: record it and run the servos on it. */
static ALWAYS_INLINE void run_accept_unit(struct run_ctx *ctx,
					  const struct esp_sdr_gapless_cfg *cfg,
					  const struct headroom *headroom)
{
	rs.u[ctx->block] = (struct unit){.abs = ctx->base + ((ctx->first - ctx->expected) & RING_MASK),
					 .first = ctx->first, .count = ctx->count, .valid = true};
	/* The block is the CPU's again: its upper half's canaries. */
	canaries_check(ctx->block);
	ctx->base += (ctx->end - ctx->expected) & RING_MASK;
	ctx->expected = ctx->end;
	rs.st.units++;
	rs.st.pairs += ctx->count;
	if (cfg->budget_bps != 0U) {
		thr_servo(ctx->count, headroom->thr_lo_pct, headroom->thr_hi_pct);
	}
	if (cfg->gain_servo) {
		gain_servo();
	}
}

/* What this unit lost or left over sets the cap. */
static ALWAYS_INLINE void run_adapt_cap(uint32_t idle_cycles)
{
	rs.st.idle_cycles_min = MIN(rs.st.idle_cycles_min, idle_cycles);
	if (rs.unit_lost) {
		rs.cap = MAX(rs.cap - rs.cap / 8U, CAP_MIN);
	} else if (rs.unit_capped && idle_cycles > CAP_IDLE_CYC) {
		rs.cap = MIN(rs.cap + CAP_STEP, CAP_MAX);
	}
}

/* Close the books of the unit just handled; @p switch_cycles is when its switch began. */
static ALWAYS_INLINE void run_book_unit(struct run_ctx *ctx, uint32_t switch_cycles)
{
	uint32_t now_cycles = esp_sdr_paced_cycles();
	uint32_t unit_cycles = now_cycles - ctx->t_unit;

	run_adapt_cap(unit_cycles - MIN(ctx->busy, unit_cycles));
	rs.kept_prev = rs.kept_cur;
	rs.kept_cur = 0;
	rs.cur_abs = ctx->base;
	rs.unit_capped = false;
	rs.unit_lost = false;
	rs.ucyc[ESP_SDR_GAPLESS_SWITCH] += esp_sdr_paced_cycles() - switch_cycles;
	for (int k = 0; k < ESP_SDR_GAPLESS_ACTIVITIES; k++) {
		rs.st.cycles[k] += rs.ucyc[k];
	}
	if (rs.st_used > rs.st_words / 2U) {
		rs.st.busy_units++;
		for (int k = 0; k < ESP_SDR_GAPLESS_ACTIVITIES; k++) {
			rs.st.busy_cycles[k] += rs.ucyc[k];
		}
	}
	memset(rs.ucyc, 0, sizeof(rs.ucyc));
	ctx->t_unit = now_cycles;
	ctx->prepared = false;
	ctx->block = ctx->next;
}

/* What the run's end fills in, once the dump is off. */
static ALWAYS_INLINE void run_finish(struct esp_sdr_gapless_stats *stats)
{
	rs.st.baseline = baseline_q8 >> 8;
	rs.st.ratio_x16 = rs.thr_q8 / 16U;
	rs.st.gain = (uint32_t)rs.gain;
	rs.st.cap = rs.cap;
	rs.st.stage_words = rs.st_words;
	if (stats != NULL) {
		*stats = rs.st;
	}
}

/* All of the run is hot: with interrupts off a flash cache miss stalls the ring's deadlines. */
GL_HOT(PACED_CHUNK, esp_sdr_gapless_run)
int esp_sdr_gapless_run(const struct esp_sdr_gapless_cfg *cfg,
					    const struct esp_sdr_gapless_sink *sink,
					    struct esp_sdr_gapless_stats *stats)
{
	uint32_t start_probe[2] = {0}, end_probe[2] = {0};
	struct run_ctx ctx = {.start_probe = start_probe, .end_probe = end_probe};
	struct headroom headroom;
	struct est prev_reading, cur_reading;
	uint32_t usage, saved, rate, switch_cycles;
	unsigned int irq_key;
	int ret = run_check_start(cfg, sink, &usage);

	if (ret != 0) {
		return ret;
	}
	headroom = headroom_of(cfg);
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	(void)esp_sdr_rx_gain_refresh();
	run_init(cfg, sink, headroom.gain_lo_pct, headroom.gain_hi_pct);
	esp_sdr_paced_cycles_enable();
	fill_marks(0, 0, ESP_SDR_GAPLESS_RING);
	fill_marks(1, 0, ESP_SDR_GAPLESS_RING);
	canaries_set();

	ctx.window_mode = iqe_window_mode();
	irq_key = irq_lock();
	rate = cfg->half_rate ? DUMP_CTRL_40MSPS : 0U;
	saved = run_start_dump(&ctx, &prev_reading, usage, rate);
	for (uint32_t unit_number = 0;; unit_number++) {
		ctx.next = ctx.block ^ 1U;
		ctx.busy = 0U;
		rs.eng = ctx.block;
		if (!run_wait_for_switch(&ctx, sink, &prev_reading, &cur_reading)) {
			break;
		}
		switch_cycles = esp_sdr_paced_cycles();
		if (!run_switch_block(&ctx, saved, rate) || !run_locate_unit(&ctx, unit_number)) {
			break;
		}
		run_accept_unit(&ctx, cfg, &headroom);
		run_book_unit(&ctx, switch_cycles);
		if (ctx.stop) {
			break;
		}
	}
	sys_write32(0, DUMP_CTRL_REG);
	esp_sdr_dump_disarm(saved);
	irq_unlock(irq_key);
	ret = rs.st.error != ESP_SDR_GAPLESS_OK ? -EIO : 0;
	run_finish(stats);
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

/* From the sink's callbacks too, with interrupts off: what the run's end fills in, now. */
GL_HOT(PACED_EVENT, esp_sdr_gapless_peek)
void esp_sdr_gapless_peek(struct esp_sdr_gapless_stats *stats)
{
	*stats = rs.st;
	stats->baseline = baseline_q8 >> 8;
	stats->ratio_x16 = rs.thr_q8 / 16U;
	stats->gain = (uint32_t)rs.gain;
	stats->cap = rs.cap;
	stats->stage_words = rs.st_words;
}
