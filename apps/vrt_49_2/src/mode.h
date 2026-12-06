/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The mode owner of the half duplex image: one thread that owns every transition between the receive mode
 * (the diag16 ring in TCM group 2, the staging cells and the sender in group 1, the receive-only predecessor's work), the
 * transmit mode (the DAC engine plays groups 1 and 2, the transmit-only predecessor's work) and neither. The control
 * code (net.c, the shell) only reports facts and asks; this thread does it, one step at a time, in the order
 * the machine of vrt_mode.h gives:
 *
 *   rx -> tx   the ring stops, the receive threads end, the MAC has sent what it held, the ring is not
 *              active: only then groups 1 and 2 are the DAC's and the run starts
 *   tx -> rx   the run ended and the stream is idle: the slots of the receive mode are made afresh, the
 *              canaries checked, and the receive mode comes back if the subscriber is still there
 *
 * Nothing touches groups 1 and 2 while the ring is active or a run goes on; the receive mode's data is
 * made again at each start (rx_radio.c, rx_send.c).
 */

#ifndef VRT_MODE_OWNER_H_
#define VRT_MODE_OWNER_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/net/net_if.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>

#include "vrt_mode.h"

/** Set while the receive threads are to end (the mode changes). */
extern atomic_t vrt_rx_quit;

/** Time stamps of a switch (once per request: a request clears its mode's stamps). */
enum mode_stamp {
	MODE_T_RX_REQ,     /* the owner starts the receive mode */
	MODE_T_RX_THREADS, /* the receive threads run */
	MODE_T_RX_NODE,    /* the ring's first node reached the consumer (the phase search is over) */
	MODE_T_RX_FRAME,   /* the first data frame went to the MAC */
	MODE_T_TX_REQ,     /* a transmit run is asked for */
	MODE_T_TX_QUIET,   /* the receive mode is stopped, groups 1 and 2 are the DAC's */
	MODE_T_TX_READY,   /* the engine plays */
	MODE_T_TX_FLIP,    /* the first whole-group flip was published */
	MODE_T_TX_END,     /* the run's engine and chain are off */
	MODE_T_N
};
void mode_stamp(enum mode_stamp stamp);

/** Once from main(), with the network up: the owner thread; it brings the library up and starts the first mode. */
void mode_init(struct net_if *iface);

/** The subscriber came (a new one or a takeover) or went. */
void mode_sub(bool live);
/** `vrt rx start` and `vrt rx stop`. */
void mode_rx_enable(bool enabled);
enum vrt_mode_state mode_state(void);

/**
 * Hold the owner off, and say the mode: it starts and stops nothing until mode_release(). For what needs the radio
 * and the layout alone, as `tx init` (which retunes) does: it is refused unless the board is idle.
 */
enum vrt_mode_state mode_hold(void);
void mode_release(void);

/**
 * Settings of the receive mode are changed between these two; false (nothing to leave) when the board is not
 * in the receive mode. The owner does not stop the receive mode while a command is inside.
 */
bool mode_rx_enter(void);
void mode_rx_leave(void);

#if defined(CONFIG_APP_VRT_TX)
struct tx_cfg;
struct tx_stats;

/**
 * Start a transmit run: the receive mode stops first. Blocks until the owner has done it (a few ms; up to a
 * second or two when the receive threads are slow to leave): 0, -EBUSY (a run goes on or is asked, or the
 * receive mode would not stop), -EACCES (the RF gate, asked again at the start, refused: a `tx init`
 * changed the carrier), the retune's error to the `tx init` frequency (-ERANGE, -EINVAL, ...), -ETIMEDOUT (the owner did not answer
 * in 15 s: cancelled), or what tx_stream_start() says. `done(stats)` runs on the stream's control
 * thread at the end of the run, as for tx_stream_start().
 */
int mode_tx_start(const struct tx_cfg *cfg, void (*done)(const struct tx_stats *s));
/** A transmit run is asked and not yet started (`tx init` is refused meanwhile: its carrier would change under the gate). */
bool mode_tx_pending(void);
/** From the status thread's wake: stamps the engine's start and the first flip. */
void mode_tx_poll(void);
#endif

/** `vrt mode`. */
void mode_print(const struct shell *sh);
/** The canaries of group 3's foot and (in the receive mode) of group 1 above the receive data: words changed. */
unsigned int mode_check(const char *when);

#endif /* VRT_MODE_OWNER_H_ */
