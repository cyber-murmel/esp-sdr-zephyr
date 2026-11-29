/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief ESP-SDR gapless receive on the ESP32-S31 through the modem diagnostic bus.
 *
 * The bus carries I and Q, 10 bits each. The GPIO matrix loops the upper 8 of each through 16 pads
 * into the PARLIO receiver, a GDMA ring collects them without the CPU. The method is ESPARGOS
 * esp-sdr's S31 streaming firmware (main/targets/esp32s31/streaming).
 *
 * Bytes: signed I[9:2], then signed Q[9:2], usable as I + jQ. A lower rate takes every n-th sample
 * of the 80 MS/s bus: there is no digital filter, and the analog low-pass does not go below some
 * 13 MHz, so 10 and 5 MS/s alias.
 *
 * The 16 pads are driven as outputs that toggle at up to 40 MHz: nothing may drive them, whatever
 * they reach gets all that, and a slow pad spoils its bits (doc/samples/rings.md).
 *
 * The PARLIO clock comes from 160 MHz, the bus runs at 80 MHz: a start samples the bus either in the
 * middle of its bit or on its edge, about one start in two, whatever the rate or clock edge. On the
 * edge some lines take the next sample's bits: a value crossing zero comes out far from zero. Every
 * run looks first with the receiver off, where such values cannot be real, and slips the clock until
 * there are none and Q crossed zero often enough to tell; I's crossings do not count. Where the LO's
 * DC keeps Q off zero, it then looks with the receiver on, in moments with nothing on the air.
 *
 * 80 MS/s (cfg.wide4, CONFIG_ESP_SDR_DIAG16_WIDE4): all of the bus at 80 MHz does not fit 8+8 bits
 * into PARLIO, so a byte is one sample, I[lsb+3:lsb] in its high nibble and Q[lsb+3:lsb] in the low
 * one (the window of 4 of the 10 bits, lsb 2 to 6). Each of the 8 bits is on two pads, one through
 * the GPIO input synchroniser's first stage, one through its first and second: PARLIO reads both at
 * 40 MHz, the older sample in the low byte of its word, so memory holds the stream in time order,
 * 80 MB/s. The synchroniser has two clock edges, and after each boot one of them is clean and the
 * other is not: a start tries both with a burst of the dump engine, and keeps the clean one (the
 * pads' drive strength stays at 0: stronger lines couple into the receiver). Every start tests
 * again, the edge that was clean last first (3 windows, 27 ms from the call to the first node on the CoreBoard, when it
 * still is; 135 ms with the other edge), also after a
 * transmit run in the half duplex layout (tried with the transmit chain off only: with it on, the PLL and the LO
 * may move, untested). On some boots neither edge is clean for a while: the start then fails with -EIO, and
 * may be tried again. There is no phase search and no DC servo in this mode.
 * esp_sdr_diag16_ring_burst() checks a run's bytes against the engine while it goes.
 */

#ifndef ESP_SDR_ESP_SDR_DIAG16_H_
#define ESP_SDR_ESP_SDR_DIAG16_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @addtogroup esp_sdr_diag16
 * @{
 */

/** Pads, and data lines of the receiver. */
#define ESP_SDR_DIAG16_PINS 16U

/** A ring node. A sink gets the whole node: the samples start ESP_SDR_DIAG16_HOLE into it. */
#define ESP_SDR_DIAG16_NODE 4096U

/**
 * The DMA leaves this many bytes at the start of every node, for a header in front of the samples:
 * nodes side by side are then a run of blocks that needs no copying.
 */
#define ESP_SDR_DIAG16_HOLE 16U

/** Sample bytes in a node. */
#define ESP_SDR_DIAG16_PAYLOAD (ESP_SDR_DIAG16_NODE - ESP_SDR_DIAG16_HOLE)

/** Sample rate of the 4+4 bit mode: cfg.rate_hz with cfg.wide4. */
#define ESP_SDR_DIAG16_WIDE4_RATE_HZ 80000000U

/** cfg.lsb: the window follows the level of a burst at the start (as esp_sdr_diag_level()). */
#define ESP_SDR_DIAG16_LSB_AUTO (-1)
/** The lowest and highest window: bits [lsb+3:lsb] of the 10-bit values. */
#define ESP_SDR_DIAG16_LSB_MIN 2
#define ESP_SDR_DIAG16_LSB_MAX 6

/** esp_sdr_diag16_mode.sync_edge: the GPIO synchroniser's clock edge the start found clean. */
#define ESP_SDR_DIAG16_SYNC_NEG 1U
#define ESP_SDR_DIAG16_SYNC_POS 2U

/**
 * Receives one node.
 *
 * @param user cfg.user.
 * @param node ESP_SDR_DIAG16_NODE bytes in the ring. Valid until the DMA comes round again, which
 *             esp_sdr_diag16_node_valid() tells, and the DMA does not wait; the hole is the sink's.
 * @param index Sample bytes before this node since the start; a jump from the previous index plus
 *              ESP_SDR_DIAG16_PAYLOAD means the consumer fell behind and nodes were skipped.
 */
typedef void (*esp_sdr_diag16_sink_t)(void *user, uint8_t *node, uint64_t index);

struct esp_sdr_diag16_cfg {
	/**
	 * Sixteen GPIO numbers, or NULL for the defaults: the devicetree's zephyr,user property
	 * esp-sdr-diag-pads, else the ESP32-S31-Function-CoreBoard-1's free header pins.
	 */
	const int8_t *pins;
	/**
	 * Samples per second, exactly 160 MHz over an even whole number: 40, 20, 16, 10, 8, 5, 4, 3.2,
	 * 2.5, 2, 1.6, 1.25, 1, 0.8 or 0.64 MS/s. Anything else is -EINVAL. With wide4: 80.
	 */
	uint32_t rate_hz;
	/** Sample on the falling PARLIO clock edge instead of the rising one. */
	bool falling_edge;
	/** Run time in seconds, 0 to run until esp_sdr_diag16_stop(). */
	uint32_t seconds;
	/** Wake the consumer every this many nodes, at most half the ring; 0 means 1. */
	uint8_t wake_nodes;
	/** Take the DC off with the baseband's DC DACs before the first node (a fixed gain only). */
	bool dc_correct;
	/**
	 * 80 MS/s, one byte per sample (rate_hz ESP_SDR_DIAG16_WIDE4_RATE_HZ, and only then): needs
	 * CONFIG_ESP_SDR_DIAG16_WIDE4 (-ENOTSUP without it), and no dc_correct (-EINVAL). Looks for
	 * the clean synchroniser edge first (falling_edge is PARLIO's, it does not change that).
	 */
	bool wide4;
	/**
	 * A test hook (wide4): 0, find the synchroniser's clean edge as always. ESP_SDR_DIAG16_SYNC_NEG or _POS: use
	 * that edge, without the windows, to see what a wrong one does to a run (the start's own check of the run
	 * refuses it with -EIO where there is a capture bank; the run goes on where there is none). The edge is not
	 * remembered for the next start. Anything else, or without wide4, is -EINVAL.
	 */
	uint8_t force_edge;
	/**
	 * wide4: the window of 4 bits, ESP_SDR_DIAG16_LSB_MIN to _MAX, or ESP_SDR_DIAG16_LSB_AUTO
	 * (-1): the lowest window that holds 99.9 % of the magnitudes of a burst at the start. A zero
	 * struct is lsb 0, which wide4 refuses (-EINVAL): set it.
	 */
	int8_t lsb;
	/**
	 * wide4 with lsb ESP_SDR_DIAG16_LSB_AUTO: windows to add to the one the level chose, the sum capped at
	 * ESP_SDR_DIAG16_LSB_MAX (a signal that is bursty, or a burst that is a moment's, wants room above). 0 is none; anything
	 * else without wide4 or with a fixed lsb is -EINVAL.
	 */
	uint8_t lsb_margin;
	/** Return -EIO rather than run on with stats.phase_bad set. */
	bool phase_required;
	/** Called from the thread that called esp_sdr_diag16_run(). */
	esp_sdr_diag16_sink_t sink;
	void *user;
};

/** What a wide4 start found. */
struct esp_sdr_diag16_mode {
	/** wide4: the window, bits [lsb+3:lsb]. 0 and the rest zero in 8+8. */
	uint8_t lsb;
	/** ESP_SDR_DIAG16_SYNC_NEG or _POS, the clean edge; 0 in 8+8. */
	uint8_t sync_edge;
	/** Bursts the start took (both edges), and the clean ones of the chosen edge. */
	uint8_t windows, windows_ok;
	/**
	 * Bursts with a wrong sample (the edge is taken with at most one), and bursts whose reference
	 * was not found in the stream or that failed: those of the chosen edge, or, when no edge was
	 * clean and the start is refused (-EIO), of both (see edge_dirty, edge_lost for each).
	 */
	uint8_t windows_dirty, windows_lost;
	/**
	 * Each edge the start tried ([ESP_SDR_DIAG16_SYNC_NEG - 1] and [ESP_SDR_DIAG16_SYNC_POS - 1]):
	 * wrong samples in all its windows, windows with a wrong sample, windows without the reference.
	 * All zero for an edge not tried.
	 */
	uint32_t edge_bad[2];
	uint8_t edge_dirty[2], edge_lost[2];
	/**
	 * Where the burst's reference began in the stream of the chosen edge's windows, in bytes from
	 * the stream's first (80 per microsecond): the least and the most. The stream is 12240 bytes
	 * and the reference 2048; a reference at 0 has the stream starting after it, at 10192 the
	 * stream ending before it. The start-up test starts PARLIO right before the burst's trigger,
	 * with interrupts off, and the reference begins 12.8 us (1024 bytes) after the trigger, so these
	 * sit near 1024: what could move them far is not there to do it.
	 */
	uint16_t ref_at_min, ref_at_max;
	/**
	 * The most that PARLIO started after the burst's trigger, in 0.1 us: negative, it starts before
	 * (the reference is 128 in these units behind the trigger).
	 */
	int16_t start_x10us_max;
	/** true: lsb was ESP_SDR_DIAG16_LSB_AUTO and the level chose it (with cfg.lsb_margin added to its choice). */
	bool lsb_auto;
	/**
	 * true: the start checked the run itself once against a burst of the engine, in the ring's first
	 * nodes, bit for bit, and it passed (the capture bank layouts). false: not checked, as in the
	 * half duplex layout, where the engine has no group to write that the ring's DMA is not using: the
	 * application's thread makes the check afterwards (esp_sdr_diag16_ring_verify()), or the run is not checked.
	 */
	bool verified;
	/**
	 * The wrong samples of that check's best match when it failed (the start's result is -EIO), of the 768 the burst
	 * has: all of them when the burst was not found in the stream in any try. So a check that refused the start has
	 * verify_bad above 0, and a start that was not refused by the check has 0.
	 */
	uint32_t verify_bad;
	/**
	 * Tries of that check the timing spoilt (the burst's place in the ring's nodes was too wide for the bank,
	 * or the DMA lapped the copy): they are not among the 3 that count, up to 10 in all. So a start refused
	 * with -EIO may have compared fewer than 3 times (verify_skipped says how many tries went), and one whose
	 * 10 tries were all spoilt is not refused at all: it goes through with verified false and this at 10
	 * (and a warning in the log), as in the half duplex layout, where a refusal under such a load would be worse.
	 */
	uint8_t verify_skipped;
	/** Tries of that check that compared (it stops at the first that matches, and goes on to 3 when they do not). */
	uint8_t verify_tried;
	/** Wrong samples the bursts of the last edge refused showed, 0 if none was (edge_bad has each). */
	uint32_t other_bad;
	/**
	 * esp_sdr_diag16_ring_burst() of this run: bursts taken, and bursts whose ownership of the engine's
	 * group ran past what the ring's DMA tolerates (-ETIME: the ring may have stopped). Filled in
	 * the stats of the run once it ends, and by esp_sdr_diag16_mode_get() while it goes.
	 */
	uint16_t bursts, bursts_late;
	/**
	 * The longest of those bursts held the engine's group, from the DMA's descriptor change, in us (half duplex); where
	 * there is a capture bank, the longest burst's own length from its trigger, in us.
	 */
	uint8_t burst_own_us_max;
	/**
	 * The first error a burst of the start had (a negative errno, as esp_sdr_s31_diag_burst()
	 * gives it), 0 if none. The start's own result is -EIO when no edge came out clean, whatever the
	 * bursts said.
	 */
	int16_t burst_err;
};

struct esp_sdr_diag16_stats {
	/** Sample bytes the ring received. */
	uint64_t bytes;
	/** Sample bytes handed to the sink. */
	uint64_t consumed;
	/** Times the consumer fell a ring behind and skipped ahead. */
	uint32_t skips;
	/** Nodes skipped by those. */
	uint32_t skipped_nodes;
	/** The interrupt fell a whole ring behind the hardware (data lost, run aborted). */
	bool overrun;
	/** Ring byte count against the system timer, in 0.01 ppm; 0 until some time has run. */
	int32_t ppm_x100;
	/** CPU cycles per sample byte spent in the sink, in 0.01 cycles. */
	uint32_t sink_cycles_x100;
	/** Bytes per second the PARLIO clock delivers. */
	uint32_t byte_rate;
	/** Clock slips until the sampling phase was clean. */
	uint8_t phase_tries;
	/**
	 * No clean phase was found: no look, receiver off or on at any gain, had Q crossing zero often
	 * enough with next to no large value.
	 */
	bool phase_bad;
	/** The servo's error (cfg.dc_correct); its numbers in stats. */
	int16_t dc_ret;
	/** DC before and after it, in 1/256 of an 8-bit step, I then Q. */
	int32_t dc_before[2], dc_after[2];
	/** wide4: the clean edge and the window (phase_tries counts the start's bursts then). */
	struct esp_sdr_diag16_mode mode;
	/** Debugging: ring interrupts, the raw DMA status. */
	uint32_t isrs, dma_raw;
	/**
	 * esp_sdr_diag16_slab_detach() in this run: slabs handed over, refused for want of a spare,
	 * refused because the DMA was too close to the slab, and swapped but not provably in time
	 * (the slab went back to the pool, the data was dropped).
	 */
	uint32_t slab_swaps, slab_nospare, slab_close, slab_stale;
};

/**
 * @brief Run the ring until the time is up, esp_sdr_diag16_stop() or an overrun.
 *
 * Takes the radio for the whole run; the receiver keeps its frequency, gain and filter, but not an
 * earlier DC calibration: cfg.dc_correct makes a new one.
 *
 * A sink slower than the DMA is no error: nodes get skipped (stats->skips), and the run still ends
 * on time or on a stop.
 *
 * @return 0, -EINVAL for a bad configuration (a pad twice in cfg.pins, cfg.force_edge without wide4), -EAGAIN
 *         before esp_sdr_init(), -EBUSY when already running, -ETIMEDOUT if the ring got no data or stopped
 *         getting it (with cfg.wide4 also: a burst of the start's check of the run did not come), -EOVERFLOW
 *         when the interrupt could not keep up (stats->overrun), -EIO for no clean sampling phase and
 *         cfg.phase_required, or with cfg.wide4 for no clean synchroniser edge (stats->mode.burst_err
 *         has what a failed burst said; one that fails the level look after the edge gives its error), or for
 *         a run whose bytes the start's check found not to be the engine's (stats->mode.verify_bad; where there is
 *         a capture bank; the check compares up to 3 times, fewer when the timing spoilt tries:
 *         stats->mode.verify_skipped): a refused start reports no mode and no edge in its stats, and a caller may
 *         start again; -ENOTSUP for wide4 where it is not built.
 */
int esp_sdr_diag16_run(const struct esp_sdr_diag16_cfg *cfg, struct esp_sdr_diag16_stats *stats);

/**
 * @brief Ask a running esp_sdr_diag16_run() to return.
 *
 * With no run in progress it does nothing: a run that starts just after has not seen it, so a
 * caller with a reason to stop must look at that reason again from its sink.
 */
void esp_sdr_diag16_stop(void);

/**
 * @brief What the running (or last) wide4 start found.
 *
 * Valid from the first sink call on, until the next start; every start clears it first, so that a
 * start that found no edge, or that was not wide4, reports none.
 *
 * @param[out] mode The edge and the window; may be NULL.
 * @return true if the last start was wide4 and found an edge.
 */
bool esp_sdr_diag16_mode_get(struct esp_sdr_diag16_mode *mode);

/** Words esp_sdr_diag16_ring_burst() takes at most. */
#define ESP_SDR_DIAG16_BURST_MAX 1024U

/**
 * @brief A burst of the dump engine beside the running 80 MS/s ring, to check the ring's stream by.
 *
 * Needs CONFIG_ESP_SDR_DIAG16_RING_BURST (off by default, -ENOTSUP without it). The start of a run has a check
 * of its own where there is a capture bank (esp_sdr_diag16_mode.verified); in the half duplex layout, which has none,
 * esp_sdr_diag16_ring_verify() is that check, and this is for it, for tests and for bring-up.
 *
 * The other path from the same modem word the pads carry: a run's bytes (I[lsb+3:lsb] in the high
 * nibble, Q's in the low) must be found in the ring's stream bit for bit, in the node the DMA is
 * writing when the burst is taken (a node or two ahead of the sink: the caller copies that one and the next
 * few). From the run's sink or from any other thread while a wide4 run goes; one burst at a time, and the run's end
 * waits for the one that is inside (some 150 us at the most) and lets none begin after.
 *
 * Layouts with a capture bank take the burst there, with this core's interrupts off and the other
 * core stopped for it.
 *
 * Half duplex layout (CONFIG_ESP_SDR_S31_HDX): there is no capture bank, group 3 is the stacks', and
 * the ring is all of group 2. The burst goes to group 1, the receive mode's data, which the engine
 * owns for the burst (ESP_SDR_DIAG16_BURST_MAX words are 16 us), with interrupts off on this core and
 * the other one stopped: nothing of that group can be read or written meanwhile, by a CPU or the ring's DMA,
 * whose descriptors are in it. The call waits, up to 120 us, for the DMA's descriptor register to change to
 * the next node's and takes the burst just after, a time in which the DMA does not touch its
 * descriptors (measured at 80 MS/s: doc/samples/rings.md). The burst measures how long it owned the
 * group (esp_sdr_diag16_mode.burst_own_us_max): one that ran past 24 us after the change is -ETIME,
 * counted (bursts_late), and may have stopped the ring. The first 5 KB of group 1 are the library's own buffer,
 * idle while a ring runs. Nothing else of the receive mode may run or be in use meanwhile (stacks, staging
 * cells, frames a MAC's DMA reads): a caller whose own stack is in the group is -EINVAL, and one that has
 * a MAC reading frames of the group must keep it quiet for the call (esp_sdr_diag16_ring_verify() has a hook for it).
 *
 * @param dst Receives count raw modem words (esp_sdr_rx_i(), esp_sdr_rx_q()).
 * @param count 1 to ESP_SDR_DIAG16_BURST_MAX.
 * @return 0, or
 *         -EINVAL: no wide4 run going (or it is ending), dst NULL, count out of range, or (half duplex) the caller's
 *         stack is in the receive mode's data;
 *         -EBUSY: another burst is inside, or the capture bank is lent out (esp_sdr_bank2_reserve()), or a
 *         replay or the dump ring has the engine;
 *         -EAGAIN: before the first tuning, nothing to burst with; or, half duplex, no descriptor change of the
 *         DMA within 120 us (try again at the next node);
 *         -EIO: half duplex, the library's buffer is not first in the receive mode's data (a link order the
 *         layout check, tcm_groups.py --hdx, refuses);
 *         -ETIME: the burst owned the group too long for the DMA (half duplex);
 *         -ETIMEDOUT: the engine did not deliver the burst;
 *         -ENOTSUP: without CONFIG_ESP_SDR_DIAG16_RING_BURST or CONFIG_ESP_SDR_DIAG16_WIDE4.
 */
int esp_sdr_diag16_ring_burst(uint32_t *dst, size_t count);

/** Samples of the burst that esp_sdr_diag16_ring_verify() compares, and nodes of the stream it looks in at most. */
#define ESP_SDR_DIAG16_VERIFY_REF   768U
#define ESP_SDR_DIAG16_VERIFY_NODES 8U
/** Tries of esp_sdr_diag16_ring_verify() that compare at the most, and tries in all with the ones the timing (or the hook) spoils. */
#define ESP_SDR_DIAG16_VERIFY_TRIES    3U
#define ESP_SDR_DIAG16_VERIFY_ATTEMPTS 10U
/**
 * Bytes of scratch esp_sdr_diag16_ring_verify() needs: the burst's words, its bytes, and the stream's nodes beside
 * it. 4-byte aligned, anywhere the CPU reads and writes while the ring runs, not interrupt or DMA memory (PSRAM
 * will do): in the half duplex layout the receive mode's data (group 1) is the engine's for the bursts, so scratch there
 * is only touched between them.
 */
#define ESP_SDR_DIAG16_VERIFY_SCRATCH                                                                  \
	(ESP_SDR_DIAG16_VERIFY_REF * 4U + ESP_SDR_DIAG16_VERIFY_REF +                                  \
	 ESP_SDR_DIAG16_VERIFY_NODES * ESP_SDR_DIAG16_PAYLOAD)

/** What esp_sdr_diag16_ring_verify() found. */
struct esp_sdr_diag16_verify {
	/** The burst was found in the stream and every sample of it was right, bit for bit. */
	bool verified;
	/** When the check refused the run (-EIO): the wrong samples of its best match, of ESP_SDR_DIAG16_VERIFY_REF. */
	uint32_t bad;
	/** Tries that compared, and tries that the timing or the hook spoilt (10 tries in all, 3 that compare). */
	uint8_t tried, skipped;
	/** The first error a burst had, 0 if none. */
	int16_t burst_err;
};

/**
 * @brief The check of a running 80 MS/s ring against a burst of the engine, for the layouts whose start does not make it.
 *
 * What the start's check of the run does where there is a capture bank (esp_sdr_diag16_mode.verified), as often
 * and with the same verdict: a burst is taken beside the ring (esp_sdr_diag16_ring_burst()), the stream around it
 * copied from the ring's nodes into @p scratch, and the burst looked for in it, bit for bit. Up to 3 tries compare, a
 * try the timing spoilt (the other core's pause, the DMA lapping the copy, no descriptor change in time, a hook that
 * said no) does not count, 10 tries at the most; found right in one is verified.
 *
 * From a thread whose stack is not in the receive mode's data and that is not the run's sink: the run's thread cannot
 * (its stack, if it is there, is the engine's during the burst), and it is called while the run goes (it
 * returns -EINVAL when it is not or ends). One at a time. Takes the milliseconds a few bursts and copies take.
 *
 * @param scratch ESP_SDR_DIAG16_VERIFY_SCRATCH bytes, 4-byte aligned.
 * @param size Its size.
 * @param hold Called with true before the read of the ring's position that precedes each burst, and with false after the burst:
 *             for an application whose MAC reads frames of the receive mode's data (group 1, half duplex), which
 *             it must keep still in between: 0 for quiet, anything else skips that try (counted in skipped). May be NULL.
 * @param user Handed to @p hold.
 * @param[out] result What was found; set also when the answer is an error.
 * @return 0 (result->verified true: matched; false with tried 0: no verdict, every try spoilt, or the burst is one byte
 *         throughout: the run goes on unverified, as the start's check lets it), -EIO the run is not the engine's
 *         (result->bad wrong samples at best), -EINVAL no scratch, too little of it or unaligned, no wide4 run going, a
 *         caller whose stack is in the receive mode's data; or the error of a burst (esp_sdr_diag16_ring_burst()), which
 *         says nothing of the run. -ENOTSUP without CONFIG_ESP_SDR_DIAG16_RING_BURST.
 */
int esp_sdr_diag16_ring_verify(void *scratch, size_t size, int (*hold)(bool on, void *user), void *user,
			       struct esp_sdr_diag16_verify *result);

/**
 * @brief The synchroniser edge the next 80 MS/s start tries first.
 *
 * A start remembers the edge that was clean (and passed its check); an application that has found the edge wrong by a
 * check of its own (esp_sdr_diag16_ring_verify() on a start that the library could not check) says the other one here
 * before it starts again, so that the windows try that edge first, as they would after the refusal of a check of the
 * library's own. Anything but ESP_SDR_DIAG16_SYNC_NEG or _POS is ignored. cfg.force_edge does not change it.
 */
void esp_sdr_diag16_edge_first(unsigned int edge);

/** @return true while esp_sdr_diag16_run() is in progress. */
bool esp_sdr_diag16_active(void);

/** @return Sample bytes the DMA has finished, counted as the sink's index: compare the two. */
uint64_t esp_sdr_diag16_produced(void);

/**
 * @brief Is the node a sink got at @p index still as it was?
 *
 * For a consumer that keeps or copies nodes: copy first, ask after.
 *
 * @param index The index the sink got.
 * @return false when the DMA may have started on that node again.
 */
bool esp_sdr_diag16_node_valid(uint64_t index);

/** Nodes in a slab: the unit esp_sdr_diag16_slab_detach() hands over. */
#ifdef CONFIG_ESP_SDR_DIAG16_SLAB_NODES
#define ESP_SDR_DIAG16_SLAB_NODES CONFIG_ESP_SDR_DIAG16_SLAB_NODES
#else
#define ESP_SDR_DIAG16_SLAB_NODES 8U
#endif

/**
 * @return The ring position, 0 to the ring's nodes less one, of the node a sink got at @p index.
 * The slab a node is in starts at the position rounded down to ESP_SDR_DIAG16_SLAB_NODES.
 */
unsigned int esp_sdr_diag16_node_nr(uint64_t index);

/**
 * @brief Take the slab a node is in out of the ring, with no copy.
 *
 * Meant for the sink, as the last node of a slab comes (@p index may be any node of the slab, but
 * the slab's last node must be finished). The ring's descriptors for the slab's nodes are re-pointed at a spare slab, and the old
 * memory, as the DMA left it (headers in the holes untouched), is the caller's until
 * esp_sdr_diag16_slab_release(). Its node k is at slab + k * ESP_SDR_DIAG16_NODE; a sink's @p node
 * pointers of that slab are inside it.
 *
 * Every node of the slab must be finished (the sink got the last one, so it is). It looks first at
 * the count: if the DMA is within a few nodes of coming round to the slab again (the lead of the
 * count over the slab's first node), nothing is done (-EAGAIN). Then, with interrupts locked on
 * this core for a few microseconds, it reads the RX channel's current descriptor register (hardware,
 * not the interrupt's count), swaps, and reads it again: the DMA must be clear of the slab and its
 * first descriptor both times. If it was not provably so after the swap, the old memory may still be
 * written: it is held back from the pool (-ESTALE) until two laps of the count or the next start.
 * The data is not to be used on -EAGAIN or -ESTALE. Nothing waits. It is not worth retrying: both
 * mean the consumer is a lap behind, and the next node only makes it worse.
 *
 * @param index The index a sink got, of any node of the slab.
 * @param[out] slab The old slab, on 0.
 * @return 0, -ENOMEM when no spare is free (nothing changed), -EAGAIN as above (nothing changed),
 *         -ESTALE as above (swapped, old memory held back, not given to anyone), -EINVAL with no
 *         run in progress.
 */
int esp_sdr_diag16_slab_detach(uint64_t index, uint8_t **slab);

/**
 * @brief Give back memory esp_sdr_diag16_slab_detach() handed out.
 *
 * From any thread or the USB stack's completion: it is one atomic operation. Any address inside
 * the slab, as the consumer's own sub-ranges are. Once given back the memory may be written by the
 * DMA at any moment.
 *
 * @return 0, -EINVAL for an address that is no slab's, or one in the ring, -EALREADY when the
 *         slab is back already.
 */
int esp_sdr_diag16_slab_release(const uint8_t *data);

/** @return Spare slabs free now. */
unsigned int esp_sdr_diag16_slabs_free(void);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* ESP_SDR_ESP_SDR_DIAG16_H_ */
