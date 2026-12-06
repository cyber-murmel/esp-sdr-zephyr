/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The transmit carrier of the half duplex image. The radio's LO is shared: every receive start tunes it to the receive
 * frequency, so a transmit run cannot assume it is where `tx init` left it. `tx init` records its frequency here and
 * the mode owner puts the LO back there before each run. Plain C (the radio's tuning call is passed in), so the unit
 * test feeds it a fake radio.
 */

#ifndef TX_TUNE_H_
#define TX_TUNE_H_

#include <stdbool.h>
#include <stdint.h>

struct tx_tune {
	bool valid;
	uint32_t mhz;
	int32_t khz;
};

/** What `tx init` tuned (the whole MHz and the LO offset in kHz); clear: tx_tune_clear(). */
void tx_tune_set(struct tx_tune *t, uint32_t mhz, int32_t khz);
void tx_tune_clear(struct tx_tune *t);

/**
 * Before a transmit run: put the LO where the record says. `cur_mhz`/`cur_khz` are what the radio is tuned to now, `set_lo`
 * tunes it (esp_sdr_set_lo()). Nothing is done (0) when there is no record or the radio is there already.
 * Returns 0, or what set_lo() returned.
 */
int tx_tune_apply(const struct tx_tune *t, uint32_t cur_mhz, int32_t cur_khz, int (*set_lo)(uint32_t mhz, int32_t khz));

#endif
