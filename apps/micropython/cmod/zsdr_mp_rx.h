/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The receive engine behind zsdr.rx_*(): the ring on CPU 1 fills a caller's buffer with
 * interleaved int16 I/Q (full scale ZSDR_RING_FULL_SCALE).
 */

#ifndef ZSDR_RX_H_
#define ZSDR_RX_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct zsdr_rx_stats {
	/* Samples stored (or counted, without a buffer); ring runs, restarts after a ring error. */
	uint64_t samples;
	uint32_t runs, errors;
	/* Holes in the output index within a run (lost input), and their samples. */
	uint32_t gaps;
	uint64_t gap_samples;
	/* The last ring error: enum zsdr_ring_status and its detail. */
	int last_status;
	uint32_t last_detail;
	/*
	 * The ring run's own counters while it runs (zsdr_ring_stats): units filtered, units
	 * dropped part filtered and their pairs, the worst switch lateness (pairs), the slowest
	 * filter slice (CPU cycles), parks for flash operations; once it has ended, the filter's
	 * cycles per pair x 100.
	 */
	uint32_t units, abandoned, lost_pairs, late_max, slice_max, stalls, cycles_x100;
};

/* Brings the radio up and starts the engine's thread (once). */
int zsdr_rx_init(void);

/* zsdr_rx_start()'s decimation for 2 MS/s from the ring's 4 MS/s subsamples, in pairs averaged. */
#define ZSDR_RX_DECIM_HALF4 8U

/*
 * Starts a capture of @p count samples (0: until zsdr_rx_stop() or the buffer is full) at
 * 16 MS/s / @p decim (ZSDR_RING_DECIM_BOX4: every 4th pair, ZSDR_RX_DECIM_HALF4: those
 * averaged in pairs). @p buf holds @p cap samples (int16 I, Q), or is NULL to only count. With
 * @p wrap the buffer is a ring: sample k lands at k % cap and the capture goes on until stopped
 * (zsdr_rx_count() tells how far it got).
 */
int zsdr_rx_start(unsigned int decim, bool shift_fs4, int16_t *buf, size_t cap, uint64_t count,
		  bool monitor, bool wrap);

/*
 * With CONFIG_ZSDR_RING_STAGE: a run at 4 MS/s (the ring's every fourth pair, with the -fs/4
 * mix), or 2 MS/s with @p halve (pairs of those averaged), into the ring stage in bank 2
 * (zsdr_ring_stage.h) for a consumer on the other CPU, until zsdr_rx_stop(). The stage is
 * cleared first, so a reader set up after this call starts at its first sample.
 */
int zsdr_rx_start_stage(bool halve);

/* Samples the capture has stored (or counted) so far. */
uint64_t zsdr_rx_count(void);

/*
 * As zsdr_rx_start(), at a native rate (enum zsdr_rate: 80, 40 or 16 MS/s on the S3) in
 * single-bank bursts of up to ZSDR_SAMPLES_MAX samples: contiguous within a burst only.
 */
int zsdr_rx_start_burst(int rate, int16_t *buf, size_t cap, uint64_t count, bool monitor);

/*
 * With monitor set, the capture also takes snapshots for displays: copies the newest @p n
 * samples (int16 I, Q; zeros before the first) of the last finished snapshot to @p dst, arms
 * the next one, and returns how many samples the capture has produced so far. A display
 * calling it once per update shows samples at most one update old.
 */
uint64_t zsdr_rx_latest(int16_t *dst, size_t n);

/* Longest snapshot in samples. */
#define ZSDR_MON_SAMPLES 8192U

/* Asks a running capture to end; zsdr_rx_busy() turns false once it has. */
void zsdr_rx_stop(void);

bool zsdr_rx_busy(void);

/* Waits up to @p timeout_ms for the capture to end; true when it has. */
bool zsdr_rx_wait(int32_t timeout_ms);

void zsdr_rx_get_stats(struct zsdr_rx_stats *stats);

#endif /* ZSDR_RX_H_ */
