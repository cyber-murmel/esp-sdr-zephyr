/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * DAC transmit: samples arrive at a low rate (fit for USB) and are
 * interpolated linearly to the 40 MS/s DAC rate. The DAC runs in loop mode
 * (gapless, at exactly the DAC rate) over one of two 64 KiB dump banks; while
 * it plays one, the next block is interpolated straight into the other, with
 * the S3 vector unit on one core (or, as the C fallback, split across both
 * cores), and the bank select flips at the block's sample time. Output stays
 * locked to real time: input not there in time plays as zeros.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <esp_attr.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_tx.h>
#include <esp_sdr/esp_sdr_ring.h>
#include <esp_sdr/esp_sdr_xtensa.h>

#include "esp_sdr_priv.h"

/* Pins of this file: ESP_SDR_PIN_DATA_tx_dac_<name> (esp_sdr_place.h). */
#define ESP_SDR_PLACE_FILE tx_dac

LOG_MODULE_DECLARE(esp_sdr, CONFIG_ESP_SDR_LOG_LEVEL);

#define DAC_RATE  ESP_SDR_RATE_40MSPS
#define RING_SIZE CONFIG_ESP_SDR_TX_DAC_RING_SAMPLES

BUILD_ASSERT(IS_POWER_OF_TWO(RING_SIZE), "ring size must be a power of two");

#ifdef CONFIG_ESP_SDR_TX_DAC_RING_BANK0
/*
 * Packed input samples, I in the upper half word, in SRAM bank 0: the receive ring's dump engine
 * owns it while that runs, so the stream refuses to start then (esp_sdr_ring_bank0_free()).
 */
extern uint32_t __esp_sdr_bank0_start[];
BUILD_ASSERT(RING_SIZE * sizeof(uint32_t) == DUMP_BANK_SIZE,
	     "ESP_SDR_TX_DAC_RING_BANK0: ESP_SDR_TX_DAC_RING_SAMPLES must be 16384");
#define ring ((uint32_t *)__esp_sdr_bank0_start)
#else
/* Packed input samples, I in the upper half word. PSRAM: written by the network thread. */
ESP_SDR_BUF_DEFINE(BULK, uint32_t, ring, [RING_SIZE], 4, NONE);
#endif

#define NFILL       2
/* One full bank per block. */
#define BLOCK_WORDS ESP_SDR_SAMPLES_MAX

static K_SEM_DEFINE(start_sem, 0, 1);
static K_SEM_DEFINE(done_sem, 0, 1);
/* Per filler: session start / half job, and session done / half done. */
static struct k_sem job_sem[NFILL], ready_sem[NFILL], half_sem, half_done_sem;
static atomic_t running, stop_req;
/* The library unloads: every thread leaves its loop (esp_sdr_tx_dac_release()). */
static atomic_t quit;
/*
 * Free-running sample indices (wrap-safe differences, sessions < 2^31
 * samples): ring_w is written by write() on the network thread, ring_r is the
 * player's.
 */
static atomic_t ring_w;
/*
 * Input index the filled blocks reach (zeros included): input written below
 * it came too late to play. Kept by the leader, read by esp_sdr_dac_stream_write().
 */
static atomic_t filled_in, late_in;
static uint32_t ring_r, in_base;
static uint32_t in_rate, interp;
static struct esp_sdr_tx_dac_stats stats;

/* Generator session (esp_sdr_tx_dac_play_gen()): fill() calls it instead of interpolating. */
static esp_sdr_tx_dac_gen_t gen_fn;
static void *gen_user;
static uint64_t gen_total;
/* Set by the player when a session could not start. */
static int sess_err;

int esp_sdr_dac_stream_start(uint64_t freq_hz, uint32_t rate_hz)
{
	uint32_t dac_rate_hz = esp_sdr_tx_rate_hz(DAC_RATE);
	int ret;

	/* Integer interpolation factor of at least 2. */
	if (rate_hz == 0U || dac_rate_hz % rate_hz != 0U || dac_rate_hz / rate_hz < 2U) {
		return -EINVAL;
	}
	/* One LO for both directions: this also retunes the receiver. */
	if (freq_hz % 1000000U != 0U) {
		return -EINVAL;
	}
#ifdef CONFIG_ESP_SDR_TX_DAC_RING_BANK0
	if (!esp_sdr_ring_bank0_free()) {
		return -EBUSY;
	}
#endif
	if (!atomic_cas(&running, 0, 1)) {
		return -EBUSY;
	}
	ret = esp_sdr_set_freq((uint32_t)(freq_hz / 1000000U));
	if (ret != 0) {
		atomic_set(&running, 0);
		return ret;
	}
	in_rate = rate_hz;
	interp = dac_rate_hz / rate_hz;
	atomic_set(&ring_w, 0);
	atomic_set(&filled_in, 0);
	atomic_set(&late_in, 0);
	ring_r = 0;
	stats = (struct esp_sdr_tx_dac_stats){.interp = interp};
	atomic_set(&stop_req, 0);
	k_sem_give(&start_sem);
	LOG_INF("tx dac: %llu Hz, %u S/s in, x%u to %u S/s", (unsigned long long)freq_hz, rate_hz,
		interp, dac_rate_hz);
	return 0;
}

int esp_sdr_dac_stream_write(const struct esp_sdr_iq16 *samples, size_t count)
{
	uint32_t write_idx = (uint32_t)atomic_get(&ring_w);
	int32_t late = (int32_t)((uint32_t)atomic_get(&filled_in) - write_idx);

	/* Slots whose play time passed already: only counted, written anyway. */
	if (late > 0 && atomic_get(&running)) {
		atomic_add(&late_in, (atomic_val_t)MIN((size_t)late, count));
	}

	for (size_t j = 0; j < count; j++) {
		ring[(write_idx + j) & (RING_SIZE - 1U)] =
			((uint32_t)(uint16_t)samples[j].i << 16) | (uint16_t)samples[j].q;
	}
	/* Atomic store after the data: the player never reads unwritten slots. */
	atomic_set(&ring_w, (atomic_val_t)(write_idx + count));
	return (int)count;
}

int esp_sdr_dac_stream_stop(void)
{
	/* A generator session ends by itself; its caller waits for it. */
	if (!atomic_get(&running) || gen_fn != NULL) {
		return 0;
	}
	atomic_set(&stop_req, 1);
	k_sem_take(&done_sem, K_FOREVER);
	atomic_set(&running, 0);
	LOG_INF("tx dac: %llu played, %llu dropped, %u underruns, %u overruns",
		(unsigned long long)stats.played, (unsigned long long)stats.dropped,
		stats.underruns, stats.overruns);
	return 0;
}

/*
 * Interpolator fixed point: I in Q10, Q in Q20, so (a >> 10) puts I's integer
 * part in bits 9:0 and Q's in bits 19:10 of the DAC word; the vector routine
 * relies on this. Ten fraction bits keep the I ramp within half an LSB.
 */
#define I_FRAC 10
#define Q_FRAC 20

static inline int32_t to_fx(uint32_t half, int frac)
{
	/* int16 full scale to the DAC's 10 bits, plus half an LSB for rounding. */
	return (((int32_t)(int16_t)half) >> 6) * (1 << frac) + (1 << (frac - 1));
}

static inline uint32_t dac_word(int32_t acc_i, int32_t acc_q)
{
	return ((uint32_t)(acc_i >> I_FRAC) & 0x3ffU) |
	       ((uint32_t)(acc_q >> (Q_FRAC - 10)) & 0xffc00U);
}

#if defined(CONFIG_ESP_SDR_TX_DAC_SIMD)
void esp_sdr_pie_ramp(uint32_t *dst, uint32_t groups, const int32_t *vec);
void esp_sdr_pie_interp8(uint32_t *dst, uint32_t *raw, uint32_t nseg, const int16_t *tab,
			 int16_t *abuf, int16_t *bbuf);
#endif

/* Set by the boot self-test: the vector ramp matched the scalar one bit for bit. */
static bool pie_ok;
/* Set by the boot self-test: the whole-segment vector interpolation by 8 matched as well. */
static bool pie_fast8;

#if defined(CONFIG_ESP_SDR_TX_DAC_SIMD)
/* Lane starts and steps for the vector ramp, then its two constant masks. */
static int32_t pie_vec[24] __aligned(16) ESP_SDR_DATA(TABLE, pie_vec) = {
	[16] = 0x3ff, 0x3ff, 0x3ff, 0x3ff, 0xffc00, 0xffc00, 0xffc00, 0xffc00,
};

/*
 * Constants of esp_sdr_pie_interp8, eight int16x8 vectors: 1, 512, 4, the 0xffff word mask,
 * 64 j for j = 0..3 and 4..7 (one value per word), the lane weights (I 512, Q 8) and the
 * 0xfffff word mask.
 */
#define P8(v) (v), (v), (v), (v), (v), (v), (v), (v)
#define PJ(j) (64 * (j)), (64 * (j))
static const int16_t pie_tab8[64] __aligned(16) ESP_SDR_DATA(TABLE, pie_tab8) = {
	P8(1), P8(512), P8(4), -1, 0, -1, 0, -1, 0, -1, 0,
	PJ(0), PJ(1), PJ(2), PJ(3), PJ(4), PJ(5), PJ(6), PJ(7),
	512, 8, 512, 8, 512, 8, 512, 8, -1, 0xf, -1, 0xf, -1, 0xf, -1, 0xf,
};

/* Segments per call of the vector interpolation; the scratch below is for one caller at a time. */
#define I8_SEGS ((uint32_t)CONFIG_ESP_SDR_TX_DAC_SIMD_SEGS)
#define I8_WORDS (I8_SEGS + 4U)
static uint32_t i8_raw[I8_WORDS] __aligned(16) ESP_SDR_DATA_F(SCRATCH, i8_raw, NOINIT);
static int16_t i8_a[2 * I8_WORDS] __aligned(16) ESP_SDR_DATA_F(SCRATCH, i8_a, NOINIT);
static int16_t i8_b[2 * I8_WORDS] __aligned(16) ESP_SDR_DATA_F(SCRATCH, i8_b, NOINIT);
#endif

/*
 * The per-sample fill, the spin before a bank switch and the switch itself
 * run from IRAM on input staged in internal RAM, off the cache. A flash
 * operation on the other core parks this one in its stall interrupt wherever
 * its code runs (the fillers and the player run from flash,
 * lib/esp_sdr/place/esp32s3.h), so one can delay a block or a switch; but not
 * with interrupts locked, as they are from 5 us before a switch to
 * esp_sdr_dac_select().
 */

/* Input for the block being filled, copied from the PSRAM ring. */
#define STAGE_WORDS 512U
static uint32_t stage[STAGE_WORDS] ESP_SDR_DATA_F(SCRATCH, stage, NOINIT);
/* Where fill() reads input index i: src[(i - src_base) & src_mask]. */
static const uint32_t *src;
static uint32_t src_base, src_mask;

/* cnt DAC words of one linear segment: start (acc_i, acc_q), step (step_i, step_q) per sample. */
ESP_SDR_HOT(PACED_SAMPLE, ramp)
static void ramp(uint32_t *dst, uint32_t cnt, int32_t acc_i, int32_t acc_q, int32_t step_i,
		 int32_t step_q)
{
#if defined(CONFIG_ESP_SDR_TX_DAC_SIMD)
	uint32_t groups;

	if (!pie_ok) {
		goto scalar;
	}
	/* 128-bit stores need 16-byte alignment (always given for factors of 4). */
	while (cnt > 0U && ((uintptr_t)dst & 15U) != 0U) {
		*dst++ = dac_word(acc_i, acc_q);
		acc_i += step_i;
		acc_q += step_q;
		cnt--;
	}
	groups = cnt / 4U;
	if (groups > 0U) {
		int32_t *vec = pie_vec;

		vec[0] = acc_i;
		vec[1] = acc_i + step_i;
		vec[2] = acc_i + 2 * step_i;
		vec[3] = acc_i + 3 * step_i;
		vec[4] = acc_q;
		vec[5] = acc_q + step_q;
		vec[6] = acc_q + 2 * step_q;
		vec[7] = acc_q + 3 * step_q;
		vec[8] = vec[9] = vec[10] = vec[11] = 4 * step_i;
		vec[12] = vec[13] = vec[14] = vec[15] = 4 * step_q;
		esp_sdr_pie_ramp(dst, groups, vec);
		dst += groups * 4U;
		acc_i += (int32_t)(groups * 4U) * step_i;
		acc_q += (int32_t)(groups * 4U) * step_q;
		cnt -= groups * 4U;
	}
scalar:
#endif
	while (cnt-- > 0U) {
		*dst++ = dac_word(acc_i, acc_q);
		acc_i += step_i;
		acc_q += step_q;
	}
}

/*
 * Linear interpolation of output samples [out, out + out_count) into dst; output
 * sample o lies between input samples o / interp and o / interp + 1. One
 * division for the start, then segment by segment.
 */
ESP_SDR_HOT(PACED_SAMPLE, fill)
static void fill(uint32_t *dst, uint64_t out, uint32_t out_count)
{
	if (gen_fn != NULL) {
		gen_fn(gen_user, dst, out, out_count);
		return;
	}

	const uint32_t factor = interp;
	const uint32_t *input_words = src;
	const uint32_t mask = src_mask;
	uint32_t idx = in_base + (uint32_t)(out / factor) - src_base;
	uint32_t j = (uint32_t)(out % factor);
	uint32_t next_word, cur_word = input_words[idx & mask];

	while (out_count > 0U) {
#if defined(CONFIG_ESP_SDR_TX_DAC_SIMD)
		/* Whole segments by 8 on the vector unit: dst on a 16-byte boundary. */
		if (pie_fast8 && factor == 8U && j == 0U && out_count >= 8U &&
		    ((uintptr_t)dst & 15U) == 0U) {
			uint32_t nseg = MIN(out_count / 8U, I8_SEGS);

			for (uint32_t k = 0; k <= nseg; k++) {
				i8_raw[k] = input_words[(idx + k) & mask];
			}
			esp_sdr_pie_interp8(dst, i8_raw, nseg, pie_tab8, i8_a, i8_b);
			dst += 8U * nseg;
			out_count -= 8U * nseg;
			idx += nseg;
			cur_word = input_words[idx & mask];
			continue;
		}
#endif
		uint32_t cnt = MIN(factor - j, out_count);
		int32_t acc_i = to_fx(cur_word >> 16, I_FRAC),
			acc_q = to_fx(cur_word & 0xffffU, Q_FRAC);
		int32_t step_i, step_q;

		next_word = input_words[(idx + 1U) & mask];
		step_i = (to_fx(next_word >> 16, I_FRAC) - acc_i) / (int32_t)factor;
		step_q = (to_fx(next_word & 0xffffU, Q_FRAC) - acc_q) / (int32_t)factor;
		ramp(dst, cnt, acc_i + step_i * (int32_t)j, acc_q + step_q * (int32_t)j, step_i,
		     step_q);
		dst += cnt;
		out_count -= cnt;
		j = 0;
		idx++;
		cur_word = next_word;
	}
}

/*
 * Loop mode timeline. The engine replays BLOCK_WORDS of the selected bank;
 * loop sample s (since the trigger) sits at bank offset s % BLOCK_WORDS and
 * carries output sample out_base + s. Block k (k >= 1) owns loop samples
 * [k * LOOP_STEP, (k + 1) * LOOP_STEP): its bank is selected at the start and
 * holds the block plus LOOP_LEAD samples before it (a switch a little early
 * is harmless) and LOOP_TAIL after it (a switch up to LOOP_TAIL late is too).
 * Lead, block and tail make up exactly one bank pass.
 */
#define LOOP_LEAD 64U
#define LOOP_TAIL 2048U
#define LOOP_STEP (BLOCK_WORDS - LOOP_LEAD - LOOP_TAIL)
BUILD_ASSERT(LOOP_STEP % 4U == 0U && LOOP_LEAD % 4U == 0U && BLOCK_WORDS % 4U == 0U,
	     "loop geometry must keep 16-byte alignment");

/* Session state: real time origin, output origin of the running loop. */
static uint64_t sess_t0, out_base;
/* CCOUNT of the leader's CPU when the running loop started. */
static uint32_t loop_t0;
static uint32_t cyc_per_sample;
static uint64_t played_out, dropped_out;
/* Cycles the last loop start took to fill its bank: a cold PSRAM ring takes over 1 ms. */
static uint32_t loop_fill_cyc;
/* The first output sample is due this long after the first bank is full. */
#define START_LEAD_US 100U

static inline uint64_t out_now(void)
{
	return (k_cycle_get_64() - sess_t0) / cyc_per_sample;
}

/* Output samples [loop_sample, loop_sample + remaining) into bank at offset loop_sample %
 * BLOCK_WORDS, wrapping. */
ESP_SDR_HOT(PACED_SAMPLE, fill_wrapped)
static void fill_wrapped(uint32_t *bank, uint64_t loop_sample, uint32_t remaining, bool zero)
{
	uint32_t off = (uint32_t)(loop_sample % BLOCK_WORDS);

	while (remaining > 0U) {
		uint32_t cnt = MIN(remaining, BLOCK_WORDS - off);

		if (zero) {
			ramp(bank + off, cnt, to_fx(0, I_FRAC), to_fx(0, Q_FRAC), 0, 0);
		} else {
			fill(bank + off, out_base + loop_sample, cnt);
		}
		loop_sample += cnt;
		remaining -= cnt;
		off = 0;
	}
}

/* Second half of a block for filler 1 (C fallback only). */
static struct {
	uint32_t *bank;
	uint64_t s;
	uint32_t n, data; /* n 0: stopping; data: leading samples with input */
} half_job;

/* Loop samples [loop_sample, loop_sample + count): input for the first `data`, zeros after. */
ESP_SDR_HOT(PACED_SAMPLE, fill_part)
static void fill_part(uint32_t *bank, uint64_t loop_sample, uint32_t count, uint32_t data)
{
	data = MIN(data, count);
	fill_wrapped(bank, loop_sample, data, false);
	fill_wrapped(bank, loop_sample + data, count - data, true);
}

ESP_SDR_CODE(PACED_CHUNK, timed_fill)
static void timed_fill(int filler_idx, uint32_t *bank, uint64_t loop_sample, uint32_t count,
		       uint32_t data)
{
	uint32_t start_cycles = k_cycle_get_32();
	uint32_t elapsed_us;

#if defined(CONFIG_ESP_SDR_TX_DAC_SIMD)
	/*
	 * The vector registers are not part of the thread context: keep other
	 * threads off this core while they are live. Interrupts do not use them.
	 */
	k_sched_lock();
	esp_sdr_pie_enable();
	{
		/*
		 * Interrupts too: the USB controller and scheduler IPIs land on
		 * this CPU and stretched a 280 us fill past the block tail
		 * (measured: 375..420 us). They wait at most one fill instead.
		 */
		unsigned int key = irq_lock();

		fill_part(bank, loop_sample, count, data);
		irq_unlock(key);
	}
	k_sched_unlock();
#else
	fill_part(bank, loop_sample, count, data);
#endif
	elapsed_us = k_cyc_to_us_floor32(k_cycle_get_32() - start_cycles);
	stats.fill_us[filler_idx] += elapsed_us;
	stats.fill_us_max = MAX(stats.fill_us_max, elapsed_us);
	stats.fill_blocks[filler_idx]++;
	stats.fill_cpu[filler_idx] = arch_curr_cpu()->id;
}

/*
 * Fill loop samples [loop_sample, loop_sample + count) of bank: as much as the input has (the last
 * output sample needs input o / interp + 1), zeros for the rest. Returns the
 * zero filled count.
 */
ESP_SDR_CODE(PACED_CHUNK, fill_block)
static uint32_t fill_block(uint32_t *bank, uint64_t loop_sample, uint32_t count)
{
	if (gen_fn != NULL) {
		uint64_t first = out_base + loop_sample;
		uint32_t data =
			first < gen_total ? (uint32_t)MIN(gen_total - first, (uint64_t)count) : 0U;

		timed_fill(0, bank, loop_sample, count, data);
		barrier_dmem_fence_full();
		return count - data;
	}

	uint32_t write_idx = (uint32_t)atomic_get(&ring_w);
	uint64_t have =
		write_idx - in_base >= 2U ? (uint64_t)(write_idx - in_base - 1U) * interp : 0U;
	uint64_t first = out_base + loop_sample;
	uint32_t data = have > first ? (uint32_t)MIN(have - first, (uint64_t)count) : 0U;

	atomic_set(&filled_in, (atomic_val_t)(in_base + (uint32_t)((first + count) / interp)));

	/* Stage the block's input (plus the next sample) out of PSRAM when it fits. */
	{
		uint32_t first_input = in_base + (uint32_t)(first / interp);
		uint32_t cnt = (uint32_t)((first + count) / interp) - (first_input - in_base) + 2U;

		if (cnt <= STAGE_WORDS) {
			for (uint32_t k = 0; k < cnt; k++) {
				stage[k] = ring[(first_input + k) & (RING_SIZE - 1U)];
			}
			src = stage;
			src_base = first_input;
			src_mask = UINT32_MAX;
		} else {
			src = ring;
			src_base = 0;
			src_mask = RING_SIZE - 1U;
		}
	}

	/* Input more than a ring ahead overwrote what this block reads. */
	if ((int32_t)(write_idx - (in_base + (uint32_t)(first / interp))) >
	    (int32_t)(RING_SIZE - 2U)) {
		stats.overruns++;
	}

	if (pie_ok) {
		/*
		 * Every store is cheap for the DAC in loop mode, but one core
		 * with 128-bit stores still beats two with 32-bit ones.
		 */
		timed_fill(0, bank, loop_sample, count, data);
	} else {
		uint32_t head_count = (count / 2U) & ~3U;

		half_job.bank = bank;
		half_job.s = loop_sample + head_count;
		half_job.n = count - head_count;
		half_job.data = data > head_count ? data - head_count : 0U;
		k_sem_give(&half_sem);
		timed_fill(0, bank, loop_sample, head_count, data);
		k_sem_take(&half_done_sem, K_FOREVER);
	}
	barrier_dmem_fence_full();
	return count - data;
}

/* Spin on this core's cycle counter until target_cycles; IRAM, so a flash operation cannot stall it. */
ESP_SDR_HOT(PACED_CHUNK, spin_until)
static void spin_until(uint32_t target_cycles)
{
	while ((int32_t)(target_cycles - esp_sdr_ccount()) > 0) {
	}
}

/*
 * Sleep, then spin until cycle target_cycles (this core's CCOUNT, the leader stays on its
 * CPU); returns with interrupts locked (the key) so the caller's register
 * write lands on time.
 */
ESP_SDR_CODE(PACED_CHUNK, wait_until_locked)
static unsigned int wait_until_locked(uint32_t target_cycles)
{
	unsigned int key;
	int32_t remaining_cycles = (int32_t)(target_cycles - esp_sdr_ccount());
	int32_t late_cycles;

	/* A sleep can end up to two ticks late (100 us each at 10 kHz): wake 300 us early. */
	if (remaining_cycles > (int32_t)k_us_to_cyc_ceil32(400)) {
		k_usleep((int32_t)k_cyc_to_us_floor32((uint32_t)remaining_cycles -
						      k_us_to_cyc_ceil32(300)));
	}
	late_cycles = (int32_t)(esp_sdr_ccount() - target_cycles);
	if (late_cycles > 0) {
		stats.wake_late_us_max = MAX(stats.wake_late_us_max,
					     k_cyc_to_us_floor32((uint32_t)late_cycles));
	}
	spin_until(target_cycles - k_us_to_cyc_ceil32(5));
	key = irq_lock();
	spin_until(target_cycles);
	return key;
}

/*
 * Start a loop whose sample 0 is output sample `out` (a multiple of 4), at
 * the real time that output sample is due. Block 0 has no lead.
 */
ESP_SDR_CODE(PACED_CHUNK, loop_start)
static bool loop_start(uint64_t out)
{
	size_t words;
	uint32_t *bank = esp_sdr_dac_buf(0, &words);
	uint64_t due_cycles;
	int64_t due_in_cycles;
	unsigned int key;
	uint32_t zero_filled, zeros;

	uint32_t fill_start_cyc = k_cycle_get_32();

	out_base = out;
	/* Outside MIN(): it evaluates its arguments twice, which filled the bank a second time. */
	zero_filled = fill_block(bank, 0, LOOP_STEP + LOOP_TAIL);
	loop_fill_cyc = k_cycle_get_32() - fill_start_cyc;
	if (out == 0U) {
		/*
		 * The session's origin follows the first fill, however long it took: set ahead of
		 * it, a slow fill missed the start and each restart missed again (a whole frame
		 * went by unplayed).
		 */
		sess_t0 = k_cycle_get_64() + k_us_to_cyc_ceil64(START_LEAD_US);
	}
	zeros = MIN(zero_filled, LOOP_STEP);
	played_out -= zeros;
	/* Real time on the 64-bit clock, to this core's CCOUNT for the spin. */
	due_cycles = sess_t0 + out * cyc_per_sample;
	due_in_cycles = (int64_t)(due_cycles - k_cycle_get_64());
	if (out == 0U) {
		stats.start_margin_us = (int32_t)(due_in_cycles / (int64_t)k_us_to_cyc_ceil64(1));
	}
	if (due_in_cycles < (int64_t)k_us_to_cyc_ceil64(10)) {
		return false;
	}
	key = wait_until_locked(esp_sdr_ccount() + (uint32_t)due_in_cycles);
	esp_sdr_dac_loop(0, BLOCK_WORDS);
	loop_t0 = esp_sdr_ccount();
	irq_unlock(key);
	played_out += LOOP_STEP;
	return true;
}

/* Output sample to (re)start at: 1 ms or twice the last loop fill from now, a multiple of 4. */
static uint64_t restart_point(void)
{
	uint64_t lead = MAX((uint64_t)esp_sdr_tx_rate_hz(DAC_RATE) / 1000U,
			    2U * (uint64_t)loop_fill_cyc / cyc_per_sample);

	return ROUND_UP(out_now() + lead, 4U);
}

/*
 * A generator waveform restarted mid-way would radiate the middle of a
 * frame: end it instead (the restart plays one block of silence, and
 * esp_sdr_tx_dac_play_gen() reports -EIO).
 */
static void gen_abort(void)
{
	if (gen_fn != NULL) {
		gen_total = 0;
	}
}

/* The old bank's tail ran out: halt, count the error and restart at a later output sample. */
static ALWAYS_INLINE void leader_restart(uint64_t played_to, uint32_t *switch_cycles)
{
	uint64_t next;

	esp_sdr_dac_halt();
	stats.errors++;
	stats.restarts++;
	gen_abort();
	do {
		next = restart_point();
		dropped_out += next - played_to;
		played_to = next;
	} while (!loop_start(next));
	*switch_cycles = k_cycle_get_32();
}

/* The bank switch just happened: time since the last one, then the new reference. */
static ALWAYS_INLINE void note_switch(uint32_t *switch_cycles)
{
	if (stats.switches > 0U) {
		uint32_t switch_us = k_cyc_to_us_floor32(k_cycle_get_32() - *switch_cycles);

		stats.switch_us_sum += switch_us;
		stats.switch_us_max = MAX(stats.switch_us_max, switch_us);
	}
	*switch_cycles = k_cycle_get_32();
	stats.switches++;
}

/* Filler 0 leads: fills each block into the idle bank and switches on time. */
static void leader(void)
{
	uint64_t block_idx = 0;
	uint32_t switch_cycles = 0;
	bool first = true;

	/* loop_start(0) sets the origin once its bank is full. */
	if (!loop_start(0)) {
		do {
			stats.restarts++;
			gen_abort();
		} while (!loop_start(restart_point()));
	}
	switch_cycles = k_cycle_get_32();
	/* A generator session ends once its last sample is in the running block. */
	while (!atomic_get(&stop_req) &&
	       !(gen_fn != NULL && out_base + (block_idx + 1U) * LOOP_STEP >= gen_total)) {
		size_t words;
		int bank_idx = (int)((block_idx + 1U) & 1U);
		uint32_t *bank = esp_sdr_dac_buf(bank_idx, &words);
		uint64_t loop_sample = (block_idx + 1U) * LOOP_STEP;
		uint32_t due_cycles = loop_t0 + (uint32_t)(loop_sample * cyc_per_sample);
		uint32_t zeros;

		stats.idle_us_max = MAX(stats.idle_us_max,
					k_cyc_to_us_floor32(k_cycle_get_32() - switch_cycles));
		zeros = fill_block(bank, loop_sample - LOOP_LEAD, BLOCK_WORDS);
		int32_t slack = (int32_t)(due_cycles - esp_sdr_ccount());
		int32_t slack_us = slack / (int32_t)k_us_to_cyc_ceil32(1);

		stats.slack_us_min = first ? slack_us : MIN(stats.slack_us_min, slack_us);
		first = false;
		if (slack < -(int32_t)((LOOP_TAIL - 64U) * cyc_per_sample)) {
			/* Past the old bank's tail: stale samples are playing. Start over. */
			leader_restart(out_base + loop_sample, &switch_cycles);
			block_idx = 0;
			continue;
		}
		{
			unsigned int key = wait_until_locked(due_cycles);

			esp_sdr_dac_select(bank_idx);
			irq_unlock(key);
		}
		note_switch(&switch_cycles);
		/* Input ran out in this block (not counted again while idle). */
		if (zeros > 0U && zeros < BLOCK_WORDS) {
			stats.underruns++;
		}
		/* The block just handed over, minus its zero filled share. */
		played_out += LOOP_STEP - MIN(zeros, LOOP_STEP);
		stats.played = played_out / interp;
		stats.dropped = dropped_out / interp + (uint64_t)atomic_get(&late_in);
		block_idx++;
	}
	/* Let the running block play out (a generator: up to its last sample), then stop. */
	{
		uint64_t end = (block_idx + 1U) * LOOP_STEP;

		if (gen_fn != NULL && gen_total > out_base && gen_total - out_base < end) {
			end = gen_total - out_base;
		}
		unsigned int key = wait_until_locked(loop_t0 + (uint32_t)(end * cyc_per_sample));

		esp_sdr_dac_halt();
		irq_unlock(key);
	}
	half_job.n = 0;
	k_sem_give(&half_sem); /* release filler 1 */
}

/* Filler 1: the second half of each block, on the other core (C fallback). */
static void helper(void)
{
	for (;;) {
		k_sem_take(&half_sem, K_FOREVER);
		if (half_job.n == 0U) {
			return;
		}
		timed_fill(1, half_job.bank, half_job.s, half_job.n, half_job.data);
		barrier_dmem_fence_full();
		k_sem_give(&half_done_sem);
	}
}

ESP_SDR_CODE(PACED_CHUNK, filler)
static void filler(void *p1, void *p2, void *p3)
{
	int filler_idx = (int)(intptr_t)p1;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		k_sem_take(&job_sem[filler_idx], K_FOREVER); /* session start */
		if (atomic_get(&quit)) {
			return;
		}
		if (filler_idx == 0) {
			leader();
		} else {
			helper();
		}
		k_sem_give(&ready_sem[filler_idx]); /* session done */
	}
}

/* Session manager: front end and lock around the fillers' run. */
ESP_SDR_CODE(PACED_CHUNK, player)
static void player(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		uint32_t prebuf;

		k_sem_take(&start_sem, K_FOREVER);
		if (atomic_get(&quit)) {
			return;
		}
		prebuf = gen_fn != NULL ? 0U
					: MAX(in_rate / 1000U * CONFIG_ESP_SDR_TX_DAC_PREBUF_MS,
					      2U * BLOCK_WORDS / interp + 4U);
		while (!atomic_get(&stop_req) && (uint32_t)atomic_get(&ring_w) - ring_r < prebuf) {
			k_sleep(K_MSEC(1));
		}
		if (atomic_get(&stop_req) || esp_sdr_dac_begin(DAC_RATE) != 0) {
			sess_err = -EIO;
			k_sem_give(&done_sem);
			continue;
		}
		in_base = ring_r;
		atomic_set(&filled_in, (atomic_val_t)in_base);
		atomic_set(&late_in, 0);
		played_out = 0;
		dropped_out = 0;
		cyc_per_sample = sys_clock_hw_cycles_per_sec() / esp_sdr_tx_rate_hz(DAC_RATE);
		k_sem_reset(&half_sem);
		k_sem_reset(&half_done_sem);
		sess_t0 = k_cycle_get_64();
		for (int filler_idx = 0; filler_idx < NFILL; filler_idx++) {
			k_sem_give(&job_sem[filler_idx]);
		}
		while (gen_fn == NULL && !atomic_get(&stop_req)) {
			k_sleep(K_MSEC(5));
			/* The leader puts sess_t0 a little ahead at the start. */
			stats.elapsed_us = (uint32_t)k_cyc_to_us_floor64(
				(uint64_t)MAX((int64_t)(k_cycle_get_64() - sess_t0), 0));
		}
		for (int filler_idx = 0; filler_idx < NFILL; filler_idx++) {
			k_sem_take(&ready_sem[filler_idx], K_FOREVER);
		}
		esp_sdr_dac_end();
		k_sem_give(&done_sem);
	}
}

static Z_KERNEL_STACK_DEFINE_IN(player_stack, CONFIG_ESP_SDR_TX_DAC_STACK_SIZE,
				ESP_SDR_DATA_F(STACK, player_stack, NOINIT));
static struct k_thread player_thread;

/* The fill loop needs little stack; internal RAM is tight. */
#define FILLER_STACK_SIZE 1536
static Z_KERNEL_STACK_ARRAY_DEFINE_IN(filler_stacks, NFILL, FILLER_STACK_SIZE,
				      ESP_SDR_DATA_F(STACK, filler_stacks, NOINIT));
static struct k_thread filler_threads[NFILL];

#if defined(CONFIG_ESP_SDR_TX_DAC_SIMD)
/* Vector ramp against the scalar one: odd alignment, both slopes, full scale. */
static bool pie_selftest(void)
{
	/* Scratch in the transmit bank, idle at boot. */
	uint32_t *got = __esp_sdr_bank1_start, *want = __esp_sdr_bank1_start + 256;
	static const int32_t cases[][4] = {
		{-512 << I_FRAC, 511 << Q_FRAC, 5 << (I_FRAC - 2), -(7 << (Q_FRAC - 3))},
		{511 << I_FRAC, -512 << Q_FRAC, -(1022 << I_FRAC) / 200, (1022 << Q_FRAC) / 200},
		{3 << (I_FRAC - 1), -(5 << (Q_FRAC - 1)), 1, -1},
	};

	esp_sdr_pie_enable();
	for (size_t case_idx = 0; case_idx < ARRAY_SIZE(cases); case_idx++) {
		for (uint32_t off = 0; off < 4U; off++) {
			uint32_t ramp_count = 199U;

			pie_ok = false;
			ramp(want + off, ramp_count, cases[case_idx][0], cases[case_idx][1],
			     cases[case_idx][2], cases[case_idx][3]);
			pie_ok = true;
			ramp(got + off, ramp_count, cases[case_idx][0], cases[case_idx][1],
			     cases[case_idx][2], cases[case_idx][3]);
			if (memcmp(got + off, want + off, ramp_count * sizeof(uint32_t)) != 0) {
				pie_ok = false;
				LOG_ERR("tx dac: vector ramp mismatch (case %u, offset %u), using "
					"C",
					(unsigned int)case_idx, off);
				return false;
			}
		}
	}
	LOG_INF("tx dac: vector ramp self-test passed");
	return true;
}

/*
 * The vector interpolation by 8 against the scalar fill: random and full scale input (both
 * signs, the largest steps), a start inside a segment, a count ending inside one, an input ring
 * that wraps, more segments than one call takes. Needs pie_ok; leaves the globals as found.
 */
static bool pie_fast8_selftest(void)
{
	uint32_t *got = __esp_sdr_bank1_start, *want = __esp_sdr_bank1_start + 2048;
	const uint32_t saved_interp = interp, saved_in_base = in_base, saved_src_base = src_base,
		       saved_src_mask = src_mask;
	const uint32_t *const saved_src = src;
	uint32_t rng = 12345U;
	bool passed = true;

	interp = 8U;
	in_base = 100U;
	src = stage;
	src_base = 0U;
	src_mask = 127U; /* the ring wraps inside the test */
	pie_fast8 = false;
	for (uint32_t pattern = 0; pattern < 4U && passed; pattern++) {
		for (uint32_t k = 0; k < 128U; k++) {
			rng = rng * 1664525U + 1013904223U;
			switch (pattern) {
			case 0:
				stage[k] = rng;
				break;
			case 1: /* largest steps */
				stage[k] = (k & 1U) ? 0x7fff8000U : 0x80007fffU;
				break;
			case 2: /* full scale, a few sign changes */
				stage[k] = ((rng & 0x100U) ? 0x7fff0000U : 0x80000000U) |
					   ((rng & 0x200U) ? 0x7fffU : 0x8000U);
				break;
			default: /* small steps around zero and the rounding edges */
				stage[k] = ((rng >> 8) & 0x003f003fU) | ((rng & 0x20U) ? 0xffc0ffc0U : 0U);
				break;
			}
		}
		for (uint32_t trial = 0; trial < 6U && passed; trial++) {
			static const uint32_t starts[] = {0, 3, 8, 21};
			static const uint32_t counts[] = {8, 61, 200, 520, 1000, 640};
			static const uint32_t offs[] = {0, 4, 8, 1, 12, 16};
			uint32_t start = starts[trial & 3U], cnt = counts[trial],
				 off = offs[trial];

			pie_fast8 = false;
			memset(want, 0xa5, 1100U * sizeof(uint32_t));
			fill(want + off, start, cnt);
			pie_fast8 = true;
			memset(got, 0xa5, 1100U * sizeof(uint32_t));
			fill(got + off, start, cnt);
			if (memcmp(got, want, 1100U * sizeof(uint32_t)) != 0) {
				LOG_ERR("tx dac: vector interpolation mismatch (pattern %u, trial "
					"%u), using the scalar one",
					pattern, trial);
				passed = false;
			}
		}
	}
	pie_fast8 = false;
	interp = saved_interp;
	in_base = saved_in_base;
	src = saved_src;
	src_base = saved_src_base;
	src_mask = saved_src_mask;
	if (passed) {
		LOG_INF("tx dac: vector interpolation self-test passed");
	}
	return passed;
}
#endif

/* One filler per core: both cores interpolate each block. */
static int fillers_init(void)
{
#if defined(CONFIG_ESP_SDR_TX_DAC_SIMD)
	pie_ok = pie_selftest();
	pie_fast8 = pie_ok && pie_fast8_selftest();
#endif
	k_sem_init(&half_sem, 0, 1);
	k_sem_init(&half_done_sem, 0, 1);
	k_thread_create(&player_thread, player_stack, K_KERNEL_STACK_SIZEOF(player_stack), player,
			NULL, NULL, NULL, CONFIG_ESP_SDR_TX_DAC_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&player_thread, "esp_sdr_dac_player");
	for (int filler_idx = 0; filler_idx < NFILL; filler_idx++) {
		k_sem_init(&job_sem[filler_idx], 0, 1);
		k_sem_init(&ready_sem[filler_idx], 0, 1);
		k_thread_create(&filler_threads[filler_idx], filler_stacks[filler_idx],
				K_KERNEL_STACK_SIZEOF(filler_stacks[filler_idx]), filler,
				(void *)(intptr_t)filler_idx, NULL, NULL,
				CONFIG_ESP_SDR_TX_DAC_FILLER_PRIORITY, 0, K_FOREVER);
		k_thread_name_set(&filler_threads[filler_idx],
				  filler_idx == 0 ? "dac_fill0" : "dac_fill1");
#if defined(CONFIG_SCHED_CPU_MASK)
		if (arch_num_cpus() > 1) {
			/* Filler 0 leads, the helper takes the other CPU. */
			k_thread_cpu_pin(&filler_threads[filler_idx],
					 filler_idx == 0 ? CONFIG_ESP_SDR_TX_DAC_LEADER_CPU
							 : !CONFIG_ESP_SDR_TX_DAC_LEADER_CPU);
		}
#endif
		k_thread_start(&filler_threads[filler_idx]);
	}
	return 0;
}

SYS_INIT(fillers_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

int esp_sdr_tx_dac_play_gen(esp_sdr_tx_dac_gen_t gen, void *user, uint64_t samples)
{
	if (gen == NULL || samples == 0U) {
		return -EINVAL;
	}
	if (!atomic_cas(&running, 0, 1)) {
		return -EBUSY;
	}
	gen_fn = gen;
	gen_user = user;
	gen_total = samples;
	in_rate = esp_sdr_tx_rate_hz(DAC_RATE);
	interp = 1U;
	stats = (struct esp_sdr_tx_dac_stats){.interp = 1U};
	sess_err = 0;
	atomic_set(&stop_req, 0);
	k_sem_give(&start_sem);
	k_sem_take(&done_sem, K_FOREVER);
	gen_fn = NULL;
	atomic_set(&running, 0);
	return sess_err != 0 || stats.restarts != 0U ? -EIO : 0;
}

int esp_sdr_tx_dac_release(void)
{
	int ret = 0;

	if (atomic_get(&quit)) {
		return 0;
	}
	/* A session ends at a stop request (a generator too); its player gives the done signal. */
	if (atomic_get(&running)) {
		atomic_set(&stop_req, 1);
		if (k_sem_take(&done_sem, K_SECONDS(2)) != 0) {
			return -EBUSY;
		}
	}
	atomic_set(&quit, 1);
	k_sem_give(&start_sem);
	for (int filler_idx = 0; filler_idx < NFILL; filler_idx++) {
		k_sem_give(&job_sem[filler_idx]);
	}
	if (k_thread_join(&player_thread, K_SECONDS(2)) != 0) {
		ret = -EBUSY;
	}
	for (int filler_idx = 0; filler_idx < NFILL; filler_idx++) {
		if (k_thread_join(&filler_threads[filler_idx], K_SECONDS(2)) != 0) {
			ret = -EBUSY;
		}
	}
	atomic_set(&running, 0);
	return ret;
}

uint32_t esp_sdr_tx_dac_queued(void)
{
	int32_t q = (int32_t)((uint32_t)atomic_get(&ring_w) - (uint32_t)atomic_get(&filled_in));

	return q > 0 ? (uint32_t)q : 0U;
}

void esp_sdr_tx_dac_get_stats(struct esp_sdr_tx_dac_stats *out)
{
	*out = stats;
#if defined(CONFIG_ESP_SDR_TX_DAC_SIMD)
	out->simd = pie_ok;
	out->simd8 = pie_fast8;
#endif
}
