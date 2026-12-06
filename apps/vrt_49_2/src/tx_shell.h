/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef TX_SHELL_H_
#define TX_SHELL_H_

#include <stdbool.h>

#include <zephyr/device.h>
#include <zephyr/net/net_if.h>

#include "tx_stream.h"

void tx_shell_init(const struct device *eth, struct net_if *iface);
/** `tx init` succeeded and the library is ready (a run, RF or not, needs it). */
bool tx_shell_inited(void);
/**
 * Before a transmit run, on the mode owner's thread: the LO goes back to the frequency `tx init` set (a receive start in
 * between tuned it to the receive frequency). 0 when there is nothing to do, else the tuning call's error.
 */
int tx_shell_retune(void);
/** The carrier the run will have: what `tx init` tuned (not where the LO is now); false before a good `tx init`. */
bool tx_shell_carrier(uint32_t *mhz, int32_t *khz);
/** The RF gate on that carrier, with a tone of k cycles at msps (txs_rf_ok()): one consistent read of the record. */
bool tx_shell_rf_ok(uint32_t k, uint32_t msps);
/** The kernel and the flip tuning the shell holds (`tx kern`, `tx cfg`), into a run's configuration. */
void tx_shell_cfg(struct tx_cfg *config);
/** The report at the end of a run, on the UART shell (from the stream's control thread). */
void tx_shell_done(const struct tx_stats *stats);
/** Frames the receive hook was offered since boot (net.c). */
uint32_t tx_hook_offered(void);

#endif
