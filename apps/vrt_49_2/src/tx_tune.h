/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The transmit carrier of the half duplex image. The radio's LO is shared: every receive start tunes it to the receive
 * frequency, so a transmit run cannot assume it is where `tx init` left it. `tx init` records its frequency here and
 * the mode owner puts the LO back there before each run. Plain C (the radio's tuning call is passed in), so the unit
 * test feeds it a fake radio. Not locked: tx_shell.c holds its mutex around every call.
 */

#ifndef TX_TUNE_H_
#define TX_TUNE_H_

#include <stdbool.h>
#include <stdint.h>

struct tx_tune {
	/** `tx init` tuned successfully: mhz and khz are the carrier. */
	bool valid;
	/** The last tuning to the carrier succeeded (set_lo() stores the frequency also when it says -ERANGE). */
	bool lo_ok;
	uint32_t mhz;
	int32_t khz;
};

typedef int (*tx_tune_set_lo_t)(uint32_t mhz, int32_t khz);

/** `tx init`: forget the record, tune to exactly `mhz` (offset 0, not the last receive offset); valid when that worked. */
int tx_tune_init(struct tx_tune *tune, uint32_t mhz, tx_tune_set_lo_t set_lo);
void tx_tune_clear(struct tx_tune *tune);

/**
 * Before a transmit run: put the LO where the record says. `cur_mhz`/`cur_khz` are what the radio is tuned to now. Nothing
 * is done (0) when there is no record, or the radio is there and the last tuning there was good. Returns 0, or what
 * set_lo() returned (the next call tunes again).
 */
int tx_tune_apply(struct tx_tune *tune, uint32_t cur_mhz, int32_t cur_khz, tx_tune_set_lo_t set_lo);

/** The RF gate for a run on the record's carrier: false without a record, else what `ok` (txs_rf_ok()) says. */
bool tx_tune_rf_ok(const struct tx_tune *tune, bool (*ok)(uint32_t mhz, int32_t khz, uint32_t k, uint32_t msps), uint32_t k,
		   uint32_t msps);

#endif
