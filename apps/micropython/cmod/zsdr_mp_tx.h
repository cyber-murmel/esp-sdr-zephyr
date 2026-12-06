/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The transmit engine behind zsdr.tx_*(): a feeder thread on CPU 1 keeps the DAC stream's input
 * ring (zsdr_tx_write()) about 50 ms ahead from a signal generator or a buffer of
 * interleaved int16 I/Q, until it is stopped or the samples are done.
 */

#ifndef ZSDR_TX_H_
#define ZSDR_TX_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "zsdr_defs.h"

struct zsdr_mp_tx_stats {
	uint64_t fed, played, dropped;
	uint32_t underruns, restarts, queued, runs;
	int last_error;
	/* The DAC stream's timing: us, see struct zsdr_tx_dac_stats. */
	uint32_t errors, switches, fill_us_max, wake_late_us_max, idle_us_max, switch_us_max;
	int32_t slack_us_min, start_margin_us;
	bool simd;
};

/*
 * Starts transmitting at @p mhz + @p khz with the DAC stream: @p rate_hz input samples per
 * second, gain index @p gain. @p buf (@p len samples) is played, once or @p repeat, else the
 * generator @p gen; @p scale multiplies a buffer. @p count ends it after that many samples
 * (0: no limit). Returns once the stream is up.
 */
int zsdr_mp_tx_start(uint32_t mhz, int32_t khz, uint32_t rate_hz, int gain, const int16_t *buf,
		  size_t len, bool repeat, const struct zsdr_gen *gen, float scale,
		  uint64_t count);

void zsdr_tx_set_gen(const struct zsdr_gen *gen);
void zsdr_tx_set_scale(float scale);

void zsdr_mp_tx_stop(void);
bool zsdr_tx_busy(void);

/* Waits up to @p timeout_ms (negative: for ever) for the transmission to end; true when it has. */
bool zsdr_tx_wait(int32_t timeout_ms);

void zsdr_mp_tx_get_stats(struct zsdr_mp_tx_stats *stats);

/*
 * Loop playback at the DAC rate @p fs (40 or 80 MS/s): one period of the generator @p g (cycles
 * per DAC sample; the nearest whole number of cycles in at most ZSDR_SAMPLES_MAX samples) or
 * @p buf (@p len samples) interpolated by @p interp, until zsdr_tx_loop_stop(). Call from one
 * thread: the session holds the radio's mutex.
 */
int zsdr_mp_tx_loop_start(uint32_t mhz, int32_t khz, uint32_t fs, int gain, const int16_t *buf,
		       size_t len, uint32_t interp, const struct zsdr_gen *g, float scale);
/* After zsdr_tx_set_gen() or zsdr_tx_set_scale(): play the change. */
int zsdr_tx_loop_update(void);
void zsdr_tx_loop_stop(void);
bool zsdr_tx_looping(void);
/* The loop period for @p cycles per sample: @p k whole cycles in @p n samples. */
void zsdr_tx_period(float cycles, int32_t *k, uint32_t *n);

#endif /* ZSDR_TX_H_ */
