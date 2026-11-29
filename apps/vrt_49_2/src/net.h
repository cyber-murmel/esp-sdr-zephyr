/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The network side of the half duplex image (net.c): UDP port 4992 for both directions, one subscriber, the
 * dispatcher of vrt_disp.c on the stack, the receive hook that takes the sample packets of UDP port 4994 in a
 * transmit run, and the thread that sends TXST and TXPO (doc/dev/txs.md, "Network protocol").
 */

#ifndef VRT_NET_H_
#define VRT_NET_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/net/net_if.h>
#include <zephyr/shell/shell.h>

/** The control port is CONFIG_APP_VRT_PORT: the source port of every packet the board sends. */

/** Open the control port, start the control thread (and the status thread, take the receive hook, in a build with the transmit mode). */
int net_init(const struct device *eth, struct net_if *iface);

/** The control path's lines of `vrt status`. */
void net_print(const struct shell *sh);

#if defined(CONFIG_APP_VRT_TX)
/** `tx arm <minutes>`: the subscriber there is now (-ENOENT without one) may ask for RF for that long; prints
 * its address, port and MAC. `tx disarm`. */
int tx_net_arm(const struct shell *sh, uint32_t minutes);
void tx_net_disarm(void);
/** Seconds of the arming left, 0: not armed. */
uint32_t tx_net_armed_s(void);

/** `tx net`. */
void tx_net_print(const struct shell *sh);
#endif

#endif /* VRT_NET_H_ */
