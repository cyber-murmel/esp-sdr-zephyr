/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The receive mode of the half duplex image (what the receive-only predecessor was): the radio and its ring consumer
 * (rx_radio.c), the sender and the MAC path (rx_send.c), the VITA 49.2 commands and the context packet
 * (rx_ctl.c). The transmit mode is tx_*.c; mode.c owns the switch between them (mode.h).
 */

#ifndef VRT_APP_H_
#define VRT_APP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/net/net_if.h>
#include <zephyr/shell/shell.h>

#include <esp_sdr/esp_sdr_place.h>

#include "peer.h"
#include "vrt_cells.h"

/* Pin a thread (before it starts) to a CPU: SMP with the CPU mask only (onecore.conf has neither). */
#if defined(CONFIG_SMP) && defined(CONFIG_SCHED_CPU_MASK)
#define VRT_PIN(t, cpu) ((void)k_thread_cpu_pin((t), (cpu)))
#else
#define VRT_PIN(t, cpu) ((void)0)
#endif

/**
 * The shell is up before main() has made what its commands read (the receive path, the mode owner, the network): a
 * command typed in the first seconds of the boot is refused ("not started yet") by this, true once main() is done.
 * When main() gave up instead (no Ethernet interface, the receive path did not initialize), it said why with
 * vrt_app_failed() and the refusal is "start failed: <reason>" for good.
 */
bool vrt_app_up(const struct shell *sh);
void vrt_app_set_up(void);
void vrt_app_failed(const char *reason);

/* rx_radio.c */
struct radio_state {
	uint64_t freq_hz;
	int gain; /* -1 auto */
	uint32_t rate_hz;
	bool on;
	/** Settings epoch, see vrt_pkt.h */
	uint8_t epoch;
};

/** The receive threads' start (mode.c, from the owner), once the library is up: the cells afresh, the ring consumer. */
int radio_threads_start(void);
/** The ring consumer ends once the radio is off and vrt_rx_quit is set: 0, or -EBUSY when it did not. */
int radio_threads_stop(void);
void radio_get(struct radio_state *s);
/** Each returns 0 or -EINVAL (not the radio's range). */
int radio_set_freq(uint64_t hz);
int radio_set_gain(int gain);
int radio_set_rate(uint32_t hz);
int radio_gain_max(void);
bool radio_rate_ok(uint32_t hz);
bool radio_freq_ok(uint64_t hz);
/** The settings epoch now (after the command that was just executed). */
uint8_t radio_epoch(void);
/** Is the gain automatic? */
bool radio_agc(void);
/** The stream runs while the receive mode does (mode.c). */
void radio_enable(bool on);
/** Frequency the LO really runs at, in Hz, or 0. */
uint64_t radio_center_hz(uint64_t want_hz);
uint32_t radio_ring_skips(void);
uint32_t radio_nodes(void);
/** Cycles the sink spends a node (copy, checksum, checks), since the last call. */
struct radio_prof {
	uint32_t node_total, node_n, node_max;
};
void radio_prof_take(struct radio_prof *p);
/** The last error of the tuning and of the ring (0: none). */
void radio_errors(int *tune, int *ring);
/** Bumped when the stream is replanned (frequency, gain, rate): a context packet is due. */
uint32_t radio_change_count(void);
/** Restart the ring (the packet size changed). */
void radio_replan(void);
/** The receive mode's lines of `vrt status`. */
void radio_print(const struct shell *sh);

extern struct vrt_cells cells;

/* rx_send.c: the sender, the receive mode's MAC path */
struct rx_stats {
	uint32_t packets;
	uint64_t bytes;
	uint32_t context;
	uint32_t acks;
	uint32_t desc_waits;
	uint32_t errors;
	uint32_t underflow_base;
	/** cycles, summed since the last status: building frames, handing them to the MAC */
	uint32_t build_cycles, build_n, send_cycles, send_n;
};
int rxs_init(struct net_if *iface);
/** The receive mode's start and end (mode.c): the sender's state and the control frames' slots afresh, the thread. */
int rxs_threads_start(void);
int rxs_threads_stop(void);
/** The control frames' slots (RXMODE data) are free; after a transmit run, and at the receive mode's start. */
void rxs_slots_reset(void);
uint32_t rxs_slots_busy(void);
/** Subscribe (or renew) a peer. Returns true if the stream's destination changed. */
bool rxs_subscribe(const struct peer *p);
void rxs_unsubscribe(void);
bool rxs_active(void);
bool rxs_peer(struct peer *p);
/** A frame of the VITA command path (acknowledges, contexts) to any peer: the MAC copies nothing. */
int rxs_send_ctl(const struct peer *to, const void *payload, size_t len);
void rxs_get_stats(struct rx_stats *s);
void rxs_set_mtu(unsigned int mtu);
unsigned int rxs_mtu(void);
bool rxs_v6(void);
bool rxs_zero_csum(void);
/** The payload size packets get (for the subscriber). */
uint32_t rxs_payload_bytes(void);
/** Wake the sender: new cells. */
void rxs_kick(void);
/** The sender noted a stop of the ring: rate changed etc. Starts a new context packet. */
void rxs_context_due(void);
const struct device *rxs_dev(void);
uint32_t rxs_underflows(void);
void rxs_print(const struct shell *sh);

/* rx_ctl.c: VITA 49.2 command packets (vrt_cmd.c) on the board: settings of the subscriber in the receive mode, the
 * state to any host in every mode */
struct vrt_cmd_stats;
void rx_ctl_init(void);
/** One command packet from net.c's dispatcher. */
void rx_cmd(const struct peer *from, const uint8_t *data, size_t len, bool is_sub);
void rx_ctl_get_stats(struct vrt_cmd_stats *o);
/** A VRT IF context packet for the receive stream, big endian, ts_valid for the time fields (vrt_cmd_context()). */
int rx_ctl_build_context(uint32_t *buf, size_t words, uint32_t rate, uint64_t freq_hz, int gain,
			 uint8_t epoch, uint32_t sec, uint64_t ps, bool changed, uint8_t count);
/** From net.c: may this host ask for the state again (ctl_proto_query_ok())? */
bool net_query_ok(const struct peer *p);

#endif /* VRT_APP_H_ */
