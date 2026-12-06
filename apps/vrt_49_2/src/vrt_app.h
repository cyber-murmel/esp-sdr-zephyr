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

#include <esp_sdr/esp_sdr_diag16.h>
#include <esp_sdr/esp_sdr_place.h>

#include "peer.h"
#include "sum_pie.h"
#include "vrt_cells.h"
#include "vrt_pkt.h"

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

/**
 * The first node of a start in the window the library chose (`vrt level 1`, a diagnosis): the nibbles' mean (the DC) and spread
 * about it, in 1/100 of a step of the window, and the share at the window's two ends (nibbles -8 and 7), in 1/1000.
 */
struct radio_level {
	bool valid;
	/** Gain setting of the run: -1 automatic, else the index. */
	int gain;
	/** The window, bits [lsb+3:lsb] of the 10 bit values. */
	uint8_t lsb;
	int16_t mean_i, mean_q;
	uint16_t sd_i, sd_q, ends_i, ends_q;
};

/**
 * The check of an 80 MS/s run against a burst of the engine (rx_verify.c, CONFIG_APP_VRT_RX80_VERIFY): what the library's
 * start does where there is a capture bank and the half duplex layout has not (esp_sdr_diag16_ring_verify()).
 */
enum vfy_verdict {
	/** none yet in this run (or the check is not built in, or the run is not 80 MS/s) */
	VFY_NONE,
	/** asked for, not answered */
	VFY_PENDING,
	/** the run's bytes are the engine's, bit for bit */
	VFY_YES,
	/** the run is not the engine's: wrong samples at every try (the start is refused and tried again on the other edge) */
	VFY_WRONG,
	/** no verdict: every try spoilt by the timing or the MAC, the burst was flat, a burst failed or the helper did not answer */
	VFY_SKIPPED,
};

struct radio_vfy {
	bool enabled;
	enum vfy_verdict verdict;
	/** the library's result of the check, and what it found: wrong samples of the best match, tries that compared, tries skipped */
	int ret;
	uint32_t bad;
	uint8_t tried, skipped;
	int16_t burst_err;
	/** microseconds from the request to the verdict, and of those to the thread's start (it runs a step below the radio thread) */
	uint32_t us, wake_us;
	/** the checks since boot: made (YES or WRONG), wrong, without a verdict, and answers that came too late or after their run and were discarded */
	uint32_t checked, wrong, unverified, late;
};

/** What the ring's starts did: the status of `vrt status` (radio_start_get()). */
struct radio_start {
	/** Starts of the ring tried since boot, those refused (the library said no before the first node), and the give-ups. */
	uint32_t tries, refused, giveups;
	/** Refusals in a row for the settings now, and the most in a row since boot. */
	uint32_t refused_run, refused_max;
	/** The library's result of the last start (a run that went on and then ended counts too), and how long the start took. */
	int last_ret;
	uint32_t start_us;
	/** Nodes came in the run now (or the last one) / the start gave up and waits for a change of the settings. */
	bool flowing, failed;
	/** The rate of the last start, and whether the 4+4 bit mode ran it (what the library found: the clean edge, lsb). */
	uint32_t rate_hz;
	bool wide4;
	struct esp_sdr_diag16_mode md;
	/** The edge `vrt edge` forces (ESP_SDR_DIAG16_SYNC_NEG or _POS), 0: the start looks for the clean one. */
	uint8_t force_edge;
	/** The window of the last 80 MS/s start came from this (vrt_pkt.h), and the one `vrt lsb` pins (0: none). */
	enum vrt_lsb_src lsb_src;
	uint8_t lsb_pin;
	/** The level of the last start, when `vrt level` asked for it. */
	struct radio_level lvl;
	/** The check of the last 80 MS/s run against the engine (rx_verify.c), and the checks since boot. */
	struct radio_vfy vfy;
	/** The settings of the start that gave up (radio_failed()). */
	uint32_t fail_rate;
	uint64_t fail_freq;
	int fail_gain;
	uint8_t fail_epoch;
};

/** What the sink does with the node it has at the start of a run: take it (VFY_GO), drop it and wait, or drop it and end the run. */
enum vfy_step { VFY_GO, VFY_WAIT, VFY_STOP };

#if defined(CONFIG_APP_VRT_RX80_VERIFY)
/** Once, from the first receive mode's start: the thread that makes the checks (its stack and scratch are in PSRAM, CPU 0). */
int vfy_init(void);
/** At each start of the ring, before it: this run (@p wide: 80 MS/s) will be checked at its first node. */
void vfy_arm(bool wide);
/** From the sink, at every node until the first one is taken: ask for the check, then wait for it. */
enum vfy_step vfy_step(void);
/** After the run: it was found wrong (the edge it ran on is returned), once. */
bool vfy_take_wrong(unsigned int *edge);
/** After the run: wait for the thread to be done with it (none of its checks goes on into the next run). */
void vfy_settle(void);
void vfy_get(struct radio_vfy *verify);
#else
static inline int vfy_init(void) { return 0; }
static inline void vfy_arm(bool wide) { ARG_UNUSED(wide); }
static inline enum vfy_step vfy_step(void) { return VFY_GO; }
static inline bool vfy_take_wrong(unsigned int *edge) { ARG_UNUSED(edge); return false; }
static inline void vfy_settle(void) {}
static inline void vfy_get(struct radio_vfy *out) { *out = (struct radio_vfy){0}; }
#endif

/** The receive threads' start (mode.c, from the owner), once the library is up: the cells afresh, the ring consumer. */
int radio_threads_start(void);
/** The ring consumer ends once the radio is off and vrt_rx_quit is set: 0, or -EBUSY when it did not. */
int radio_threads_stop(void);
void radio_get(struct radio_state *state);
/** Each returns 0 or -EINVAL (not the radio's range). */
int radio_set_freq(uint64_t freq_hz);
int radio_set_gain(int gain);
int radio_set_rate(uint32_t freq_hz);
int radio_gain_max(void);
bool radio_rate_ok(uint32_t freq_hz);
bool radio_freq_ok(uint64_t freq_hz);
/** The settings epoch now (after the command that was just executed). */
uint8_t radio_epoch(void);
/** Is the gain automatic? */
bool radio_agc(void);
/** The stream runs while the receive mode does (mode.c). */
void radio_enable(bool enabled);
/** Frequency the LO really runs at, in Hz, or 0. */
uint64_t radio_center_hz(uint64_t want_hz);
uint32_t radio_ring_skips(void);
uint32_t radio_nodes(void);
/** Cycles the sink spends a node (copy, checksum, checks), since the last call. */
struct radio_prof {
	uint32_t node_total, node_n, node_max;
};
void radio_prof_take(struct radio_prof *profile);
/** The last error of the tuning and of the ring (0: none). */
void radio_errors(int *tune, int *ring);
/** Bumped when the stream is replanned (frequency, gain, rate): a context packet is due. */
uint32_t radio_change_count(void);
/** Restart the ring (the packet size changed). */
void radio_replan(void);
/** The receive mode's lines of `vrt mode`. */
void radio_print(const struct shell *sh);
/** The ring's start counters and findings, as of now. */
void radio_start_get(struct radio_start *start);
#if defined(CONFIG_APP_VRT_RX80)
/** Diagnosis (`vrt edge`): take the synchroniser edge @p e (0 look, 1 falling, 2 rising) at the starts from now on, without the test. */
void radio_force_edge(unsigned int edge);
/** `vrt lsb`: pin the window of the 80 MS/s items (VRT_LSB_MIN to VRT_LSB_MAX), or VRT_LSB_AUTO for the policy; restarts the ring if it changes. */
int radio_set_lsb(int lsb);
#endif
/** Diagnosis (`vrt level 1`): at every 80 MS/s start log what the run's first node looks like in the window the library chose. */
int radio_level_log(bool enabled);
/** Test hook: refuse the next @p n starts at 80 MS/s without trying (the shell's `vrt refuse`). */
void radio_fake_refuse(unsigned int count);
/** The settings of a start that gave up, and the sample time now (its clock) for the context that says so. */
struct radio_fail {
	uint32_t rate_hz;
	uint64_t freq_hz;
	int gain;
	uint8_t epoch;
	/** The number of give-ups since boot: another number is another failure. */
	uint32_t seq;
	uint64_t index;
};
/** true while the ring is given up for the settings of the radio now (the receive mode runs, nothing flows). */
bool radio_failed(struct radio_fail *failure);
/** The lines of `vrt status` about the ring's starts (mode 8+8 or 4+4, the edge, lsb, tries, give-ups). */
void radio_start_print(const struct shell *sh);

extern struct vrt_cells cells;

/* rx_send.c: the sender, the receive mode's MAC path */
struct rx_stats {
	uint32_t packets;
	uint64_t bytes;
	uint32_t context;
	/** Of those, contexts of a run that did not start (the Valid Data indicator enabled and clear). */
	uint32_t failed_context;
	uint32_t acks;
	uint32_t desc_waits;
	uint32_t errors;
	uint32_t underflow_base;
	/** cycles, summed since the last status: building frames, handing them to the MAC */
	uint32_t build_cycles, build_n, send_cycles, send_n;
	/** frames the sender passed through the PIE kernel (sum, over-range flag or both; CONFIG_APP_VRT_SUM_PIE), since boot */
	uint32_t pie_frames;
};
int rxs_init(struct net_if *iface);
/** The receive mode's start and end (mode.c): the sender's state and the control frames' slots afresh, the thread. */
int rxs_threads_start(void);
int rxs_threads_stop(void);
/** The control frames' slots (RXMODE data) are free; after a transmit run, and at the receive mode's start. */
void rxs_slots_reset(void);
uint32_t rxs_slots_busy(void);
/** Subscribe (or renew) a peer. Returns true if the stream's destination changed. */
bool rxs_subscribe(const struct peer *peer);
void rxs_unsubscribe(void);
bool rxs_active(void);
bool rxs_peer(struct peer *peer);
/** A frame of the VITA command path (acknowledges, contexts) to any peer: the MAC copies nothing. */
int rxs_send_ctl(const struct peer *destination, const void *payload, size_t len);
void rxs_get_stats(struct rx_stats *out);
void rxs_set_mtu(unsigned int mtu);
unsigned int rxs_mtu(void);
bool rxs_v6(void);
bool rxs_zero_csum(void);
/** The cells (CPU 0's copy) sum the payload for the IPv6 UDP checksum: not with zero checksum, not when PIE does it. */
static inline bool rx_cells_sum_wanted(void)
{
	return rxs_v6() && !rxs_zero_csum() && !vrt_sum_pie_ok();
}
/** The payload size packets get (for the subscriber). */
uint32_t rxs_payload_bytes(void);
/** Wake the sender: new cells. */
void rxs_kick(void);
/**
 * The 80 MS/s check's burst takes group 1, which the MAC's DMA reads the frames from: true (0) once none is in the MAC and none will
 * go until rxs_hold(false), false (-EBUSY) when the MAC did not finish in time (nothing held then). For esp_sdr_diag16_ring_verify()'s hook.
 */
int rxs_hold(bool enabled);
/** How long rxs_hold(true) waits for the MAC to finish before it says -EBUSY, in ms. */
#define RXS_HOLD_MAX_MS 20U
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
void rx_ctl_get_stats(struct vrt_cmd_stats *stats);
/** A VRT IF context packet for the receive stream, big endian, ts_valid for the time fields (vrt_cmd_context()). */
int rx_ctl_build_context(uint32_t *buf, size_t words, uint32_t rate, uint64_t freq_hz, int gain,
			 uint8_t epoch, uint32_t sec, uint64_t picoseconds, bool changed, uint8_t count);
/** The context of a run that does not start (vrt_cmd_context_failed()): the Valid Data indicator enabled and clear. */
int rx_ctl_build_context_failed(uint32_t *buf, size_t words, uint32_t rate, uint64_t freq_hz, int gain,
				uint8_t epoch, uint32_t sec, uint64_t picoseconds, bool changed, uint8_t count);
/** From net.c: may this host ask for the state again (ctl_proto_query_ok())? */
bool net_query_ok(const struct peer *peer);
/** From net.c: may this host's dry run be answered (ctl_proto_dry_ok(), a budget apart from the queries')? */
bool net_dry_ok(const struct peer *peer);

#endif /* VRT_APP_H_ */
