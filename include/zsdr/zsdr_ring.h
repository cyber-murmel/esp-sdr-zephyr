/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief zsdr continuous receive: gapless, decimated I/Q from the 16 MS/s ring.
 *
 * The dump engine runs in circular mode and rotates through three SRAM
 * banks; a two-stage decimating FIR (vector unit) filters every finished
 * bank. Needs CONFIG_ZSDR_RING, which reserves SRAM banks 0 to 2.
 */

#ifndef ZSDR_ZSDR_RING_H_
#define ZSDR_ZSDR_RING_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <zsdr/zsdr.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @addtogroup zsdr_ring
 * @{
 */

/** Ring sample rate; outputs come at this rate divided by the decimation. */
#define ZSDR_RING_RATE_HZ 16000000U

/** Decimation limits (powers of two). */
#define ZSDR_RING_DECIM_MIN 32U
#define ZSDR_RING_DECIM_MAX 1024U

/** Output full scale: the raw 10-bit full scale times 32. */
#define ZSDR_RING_FULL_SCALE 16384

/**
 * Decimation by 4 (4 MS/s) for signals about 2 MHz wide, such as IEEE
 * 802.15.4: the optional -fs/4 mix and a boxcar of 4 instead of the FIR
 * chain, which cannot keep up at this rate. Aliasing is only suppressed by
 * the boxcar's nulls (about 13 dB at +-1 MHz from them); full scale
 * ZSDR_RING_BOX4_FULL_SCALE. Needs CONFIG_ZSDR_RING_BOX4 (else
 * zsdr_ring_run() returns -EINVAL for it).
 */
#define ZSDR_RING_DECIM_BOX4       4U
#define ZSDR_RING_BOX4_FULL_SCALE  8192

/**
 * No decimation: the sink gets the whole 16 MS/s stream, unpacked to int16
 * (the raw 10-bit words times 64, full scale ZSDR_RING_RAW_FULL_SCALE)
 * in chunks of up to 512 pairs, the optional -fs/4 mix applied; the index
 * is the pair index. The unpack costs about 3 of the 15 cycles per pair
 * (4.6 with the mix): the sink has the rest, so it copies and counts, and
 * leaves the processing to the other CPU. Needs CONFIG_ZSDR_RING_RAW.
 *
 * The ZSDR_RING_RAW_HISTORY pairs before i[0] and q[0] are readable too: the stream's
 * previous pairs (stale after a gap or at the start of a run), for a sink that filters in
 * place. i and q are 16-byte aligned, and n and the index are multiples of 8.
 */
#define ZSDR_RING_DECIM_RAW        1U
#define ZSDR_RING_RAW_FULL_SCALE   32768
#define ZSDR_RING_RAW_HISTORY      64U

/**
 * Output callback, called from the ring loop with interrupts masked on its
 * CPU: copy the samples and return quickly, never block. @p index is the
 * output sample index of i[0] and q[0] since zsdr_ring_run() started;
 * a jump from the previous call's index + n is a gap (lost input).
 */
typedef void (*zsdr_ring_sink_t)(void *user, const int16_t *i, const int16_t *q, size_t n,
				    uint64_t index);

struct zsdr_ring_cfg {
	/**
	 * ZSDR_RING_DECIM_MIN to ZSDR_RING_DECIM_MAX, a power of two, or
	 * ZSDR_RING_DECIM_BOX4 or ZSDR_RING_DECIM_RAW.
	 */
	unsigned int decim;
	/**
	 * Mix by -fs/4 before filtering: the output is centred 4 MHz above
	 * the LO, keeping the LO leakage and the 1/f noise at 0 Hz out of it.
	 */
	bool shift_fs4;
	zsdr_ring_sink_t sink;
	void *user;
	/**
	 * With ZSDR_RING_DECIM_BOX4 and shift_fs4: take every 4th pair
	 * instead of summing 4 (where the mix is 1, so the band 4 MHz above
	 * the LO lands at 0 Hz). About 1 cycle per pair against about 14 for
	 * the sums, which do not keep up at 16 MS/s, for about 6 dB more
	 * noise; the LO leakage folds onto 0 Hz as a constant offset.
	 */
	bool subsample;
	/**
	 * Unit length in ring pairs (0: ZSDR_RING_UNIT_DEFAULT): how often
	 * the engine changes banks, and so how long after a pair arrives the
	 * sink gets it at the latest (unit length plus the filter's lag).
	 * Shorter units cost more per pair. A multiple of 64 from
	 * ZSDR_RING_UNIT_MIN.
	 */
	uint32_t unit_pairs;
	/**
	 * Rotate through banks 0 and 1 only and keep bank 2 for bursts
	 * (zsdr_ring_burst_arm()). Needs a unit length of at most about
	 * 3000 pairs (-EINVAL otherwise).
	 */
	bool spare_bank;
	/**
	 * Like spare_bank, but bank 2 is the app's for the run
	 * (zsdr_ring_burst_buf() gives its address): no bursts, the ring
	 * neither reads nor writes it.
	 */
	bool spare_bank_app;
	/**
	 * Never re-force the gain during the run. The re-force (every second in a run that only
	 * receives, 14 to 51 us with interrupts masked) is for the gain a transmission loses; it
	 * costs a unit's pairs now and then, a hole in the stream every second. For a receiver that
	 * never transmits.
	 */
	bool no_gain_refresh;
};

/** Default unit length: 768 us at 16 MS/s. */
#define ZSDR_RING_UNIT_DEFAULT 12288U
/** Shortest unit: 64 us. */
#define ZSDR_RING_UNIT_MIN     1024U

/** Why a run ended early. */
enum zsdr_ring_status {
	ZSDR_RING_OK = 0,
	/** A bank switch came later than the ring allows (detail: pairs written). */
	ZSDR_RING_LATE,
	/** A bank was held longer than the ring allows (detail: cycles). */
	ZSDR_RING_AGE,
	/** A unit did not start where the previous one ended. */
	ZSDR_RING_START,
	/** A unit's end was not inside its sentinel window. */
	ZSDR_RING_END,
	/** A unit of implausible length (detail: pairs). */
	ZSDR_RING_LENGTH,
	/**
	 * Not a failure: the run ended at the end of its radio window (CONFIG_ZSDR_ARB: the
	 * deadline of zsdr_arb_claim() passed, or Wi-Fi woke). zsdr_ring_run() returns 0. The
	 * next run restarts the output index at 0; the time between windows is the gap.
	 */
	ZSDR_RING_WINDOW,
};

/**
 * Lateness histogram bins: 0, 1, 2-3, 4-7, ... 1024-2047, 2048 and more (pairs late).
 * Bin 0 is the exact threshold; bin n is [2^(n-1), 2^n - 1].
 */
#define ZSDR_RING_LATE_BINS 13U

/** The bin of a lateness of @p late pairs. */
static inline unsigned int zsdr_ring_late_bin(uint32_t late)
{
	unsigned int n = late == 0U ? 0U : 32U - (unsigned int)__builtin_clz(late);

	return n < ZSDR_RING_LATE_BINS ? n : ZSDR_RING_LATE_BINS - 1U;
}

/**
 * Format the non-empty bins of @p hist (ZSDR_RING_LATE_BINS counts) as "0:12 2-3:7 ...",
 * "-" when all are empty.
 */
static inline int zsdr_ring_late_hist_str(const uint32_t *hist, char *buf, size_t len)
{
	size_t n = 0;

	if (len == 0U) {
		return 0;
	}
	buf[0] = '\0';
	for (unsigned int i = 0; i < ZSDR_RING_LATE_BINS && n + 1U < len; i++) {
		unsigned int lo = i == 0U ? 0U : 1U << (i - 1U), hi = i == 0U ? 0U : (1U << i) - 1U;
		int w;

		if (hist[i] == 0U) {
			continue;
		}
		if (i == ZSDR_RING_LATE_BINS - 1U) {
			w = snprintf(buf + n, len - n, "%s%u+:%u", n ? " " : "", lo, hist[i]);
		} else if (lo == hi) {
			w = snprintf(buf + n, len - n, "%s%u:%u", n ? " " : "", lo, hist[i]);
		} else {
			w = snprintf(buf + n, len - n, "%s%u-%u:%u", n ? " " : "", lo, hi, hist[i]);
		}
		n += w > 0 ? (size_t)w : 0U;
	}
	if (n == 0U) {
		snprintf(buf, len, "-");
	}
	return (int)n;
}

struct zsdr_ring_stats {
	/** Ring pairs captured, output samples delivered. */
	uint64_t pairs, samples;
	uint64_t elapsed_us;
	/** Bank visits; units dropped unfiltered, and their pairs. */
	uint32_t units, abandoned, lost_pairs;
	/** Worst switch lateness in pairs past the threshold. */
	uint32_t late_max;
	/** Switch lateness histogram, one count a unit: see zsdr_ring_late_bin(). */
	uint32_t late_hist[ZSDR_RING_LATE_BINS];
	/** Longest filter slice in CPU cycles, and filter cycles per pair x 100. */
	uint32_t slice_max, cycles_x100;
	/** Forced gain re-applied during the run. */
	uint32_t gain_refreshed;
	/** Times the other CPU parked this one for a flash operation. */
	uint32_t stalls;
	/** Interrupt windows opened for pending interrupts (timer, IPIs). */
	uint32_t irq_windows;
	/** The CPU interrupt lines that were pending in those windows (bit n: line n). */
	uint32_t irq_lines;
	enum zsdr_ring_status status;
	uint32_t detail;
	/* Added last so that the offsets above stay (a module built before shares this struct). */
	/** CPU cycles of poll rounds in which the loop did nothing at all (what the CPU has to spare). */
	uint64_t idle_cycles;
	/** CPU cycles in the idle job's calls (zsdr_ring_set_idle()). */
	uint64_t idle_job_cycles;
};

/**
 * @brief Stream until zsdr_ring_stop() or a ring failure.
 *
 * Runs on the calling thread with interrupts masked on its CPU, except for
 * short windows between polls in which pending interrupts run (the kernel
 * timer may be armed on this CPU, and IPIs; the Wi-Fi MAC interrupt waits
 * until the run ends), and holds the radio for the
 * whole run: call it from a thread pinned to a CPU that nothing else needs
 * meanwhile (cooperative, or a higher-priority thread made ready by such an
 * interrupt preempts the run, which then ends late), and change frequency
 * or gain between runs.
 * A flash write on the other CPU parks this one (the loop answers the stall
 * request) and usually ends the run with ZSDR_RING_LATE.
 *
 * @retval 0 after zsdr_ring_stop().
 * @retval -EINVAL for a bad configuration.
 * @retval -EAGAIN if zsdr_init() has not run.
 * @retval -EBUSY with CONFIG_ZSDR_ARB if the SDR holds no radio claim (zsdr_arb_claim()). A
 *         run then ends at the window's deadline (stats status ZSDR_RING_WINDOW, return 0).
 * @retval -EIO if the ring failed (@p stats says why).
 */
int zsdr_ring_run(const struct zsdr_ring_cfg *cfg, struct zsdr_ring_stats *stats);

struct zsdr_ring_bench_result {
	uint32_t pairs, samples;
	/*
	 * Filter cycles per input pair x 100: all, and unpack, stage 1, stage 2, sink. Raw mode:
	 * unpack, the sink, nothing, the history kept for the sink.
	 */
	uint32_t cycles_x100, stage_x100[4];
};

/**
 * @brief Time the filter on synthetic data in bank 0, the engine idle.
 *
 * Runs @p units ring units (12288 pairs each) through the filter and @p cfg's
 * sink with interrupts masked on the calling CPU. Not while a run is active.
 */
int zsdr_ring_bench(const struct zsdr_ring_cfg *cfg, unsigned int units,
		       struct zsdr_ring_bench_result *res);

/**
 * @brief Ask a running zsdr_ring_run() to return; safe from any thread or ISR.
 *
 * A request made while no run is active is discarded when the next run
 * starts. A caller that must not lose one (a settings change racing the
 * start of a run) repeats it, or calls it again from the sink once it
 * sees the change.
 */
void zsdr_ring_stop(void);

/**
 * @brief Work for the idle polls of a run (a second job for the run's CPU).
 *
 * Called from the poll loop of zsdr_ring_run(), on its CPU with interrupts masked, when a
 * poll finds nothing else to do and a call of the longest recent cost (a few thousand cycles at
 * most: keep each call short) still ends before the unit must be switched. Returns whether it did
 * something (false: nothing to do, the poll goes on). Set before a run or while one is active;
 * NULL removes it. The function runs inside the run's time budget: it must not block, take
 * locks or call anything that can reschedule.
 */
typedef bool (*zsdr_ring_idle_t)(void *user);
void zsdr_ring_set_idle(zsdr_ring_idle_t fn, void *user);

/** @return Whether zsdr_ring_run() is running. */
bool zsdr_ring_active(void);

/** @return Whether SRAM bank 0 is the CPUs' (no run, dump engine off bank 0). */
bool zsdr_ring_bank0_free(void);

/**
 * @brief The running ring's position, from any CPU.
 *
 * @param pair The index of the pair the engine writes now, counted from the
 *             run's first pair (output sample k of a decimating run is pair
 *             k times the decimation).
 * @return false outside a run, before its first unit has been located, or
 *         if the position kept changing while read.
 */
bool zsdr_ring_now(uint64_t *pair);

/**
 * @defgroup zsdr_ring_burst Bursts inside a run
 *
 * A run with zsdr_ring_cfg::spare_bank can interrupt its capture for one
 * transmitted burst (an 802.15.4 ACK) from bank 2: armed with the pair at
 * which a received frame ends, the run stops the capture at the first unit
 * boundary at or after it, hands the last unit to the sink, turns the front
 * end to TX and waits; fired, it plays the bank once at 40 MS/s from the
 * given pair on; then it turns back to RX and restarts the capture (the
 * output index jumps over the gap, the pair index keeps counting real
 * time). All pairs are on the run's pair index (zsdr_ring_now()).
 * @{
 */

/** Writes DAC words [index, index + n) of the burst to dst (zsdr_tx_word()). */
typedef void (*zsdr_ring_gen_t)(void *user, uint32_t *dst, uint64_t index, uint32_t n);

/**
 * @brief The burst bank, the CPUs' to write while no burst is armed and
 * outside its waveform's [from, words) once armed.
 */
uint32_t *zsdr_ring_burst_buf(size_t *words);

/**
 * @brief Arm a burst (from another CPU than the run's).
 *
 * @param end_pair The capture runs at least until this pair.
 * @param limit_pair Without a fire by this pair the burst is dropped, and a
 *                   fire seen later is skipped.
 * @param gen Builds words [from, words) of the bank between polls before the
 *            stop, and the rest after it; words below @p from are kept.
 * @param user Passed to @p gen.
 * @param from First word @p gen builds; the caller has written those before it.
 * @param words Length of the burst in DAC words, ZSDR_SAMPLES_MIN to
 *              ZSDR_SAMPLES_MAX.
 * @return 0, -EINVAL, or -EBUSY when no run with a spare bank is active or
 *         a burst is armed already.
 */
int zsdr_ring_burst_arm(uint64_t end_pair, uint64_t limit_pair, zsdr_ring_gen_t gen,
			   void *user, uint32_t from, uint32_t words);

/**
 * @brief Play the armed burst with its first sample at @p at_pair (at once
 * if that has passed). @return false if no burst was armed (dropped).
 */
bool zsdr_ring_burst_fire(uint64_t at_pair);

/** @brief Drop the armed burst; the capture goes on or restarts. */
void zsdr_ring_burst_cancel(void);

/** @return Whether a burst is armed or running. */
bool zsdr_ring_burst_busy(void);

/** Burst counters of the running or last run; positions in pairs after the burst's end pair. */
struct zsdr_ring_burst_stats {
	uint32_t fired, cancelled, timeouts, skipped;
	/** Fired more than 2 us after the fire pair; of those, with the front end the later one. */
	uint32_t late, late_tx;
	/** Armed after the unit holding the end pair had been switched away. */
	uint32_t arm_late;
	/** Where the first sample went out: last, min, max. */
	int32_t fire_last_pairs, fire_min_pairs, fire_max_pairs;
	/** Last burst: capture stopped, front end in TX, fire seen, capture restarted. */
	int32_t stop_last_pairs, ready_last_pairs, seen_last_pairs, rx_back_last_pairs;
	/** Last burst's DAC pass in CPU cycles (0: no done flag). */
	uint32_t dac_last_cyc;
	/** Latest front end ready and fire seen; longest pass through the wait's poll (cycles). */
	int32_t ready_max_pairs, seen_max_pairs;
	uint32_t window_max_cyc;
	/** Most waveform words still to build at a stop. */
	uint32_t gen_left_max;
	/** Longest waveform slice (GEN_SLICE words) between two polls of the ring, in CPU cycles. */
	uint32_t gen_slice_max_cyc;
};

void zsdr_ring_burst_get_stats(struct zsdr_ring_burst_stats *stats);

/** @} */

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* ZSDR_ZSDR_RING_H_ */
