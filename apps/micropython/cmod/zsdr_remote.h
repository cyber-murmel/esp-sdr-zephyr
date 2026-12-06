/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The radio behind a link (zsdr_remote.c): the WHY2025 badge's ESP32-C6 running
 * apps/osmosdr (serial variant), reached by its ESP32-P4 over the osmosdr serial protocol
 * (include/zsdr/zsdr_proto.h) on SDIO, or on a UART as a fallback; the interface hides the
 * transport. On the MCH2022 badge's classic ESP32, zsdr_local.c puts the chip's own radio
 * behind the same interface.
 */

#ifndef ZSDR_REMOTE_H_
#define ZSDR_REMOTE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "zsdr_defs.h"
#include <zsdr/zsdr_proto.h>

/* True once zsdr_remote_init() has opened the link: it owns the UART until reset. */
bool zsdr_remote_is_open(void);

/* Opens the link and reads the radio's struct zsdr_info; 0 or a negative errno. */
int zsdr_remote_init(const struct zsdr_info **info);

/*
 * One request and its reply: @p req (enum zsdr_req) with @p value and @p len bytes of @p data;
 * an IN request (@p reply not NULL) takes at most @p reply_max bytes of reply data. Returns
 * the reply's data length, or the radio's negative errno, -ETIMEDOUT without a reply. A
 * request stops a stream the radio runs (it restarts after the reply).
 */
int zsdr_remote_request(uint8_t req, uint16_t value, const void *data, uint16_t len,
			void *reply, uint16_t reply_max);

struct zsdr_remote_rx_stats {
	/* Samples stored (or counted, without a buffer). */
	uint64_t samples;
	/* Holes in the radio's sample index (lost blocks) and their samples. */
	uint32_t gaps;
	uint64_t gap_samples;
	/* Blocks the radio flagged: it dropped samples, or the link did. */
	uint32_t overflows;
	/* Bytes the link dropped (receive ring full) and frames lost to resynchronization. */
	uint32_t ring_lost, resyncs;
};

/*
 * Receive at @p rate S/s into @p buf (int16 I, Q pairs; NULL: count only), @p cap pairs;
 * @p count pairs then stop (0: endless). @p wrap: @p buf is a ring. The monitor
 * (zsdr_rx_latest(), zsdr_mp_rx.h) sees every sample.
 */
int zsdr_remote_rx_start(uint32_t rate, int16_t *buf, size_t cap, uint64_t count, bool wrap);
/*
 * The S31's radio on the chip with CONFIG_ZSDR_RING_STAGE (zsdr_local.c): a gapless stream at
 * one of its gapless rates (2 MS/s, 250 kS/s and below) into the ring stage
 * (zsdr_ring_stage.h) instead of a buffer, until zsdr_remote_rx_stop(). -EINVAL otherwise.
 */
int zsdr_remote_rx_start_stage(uint32_t rate);
/*
 * As zsdr_remote_rx_start(), in bursts of ZSDR_BURST_MAX samples at the radio's native rate
 * @p mhz (contiguous within a burst only), kept at 1 / @p decim (1, or 2 through a half-band
 * filter), one after another until stopped or @p count. A display's run (no @p buf, no @p count)
 * takes a burst per read of the monitor: it has no use for more.
 */
int zsdr_remote_rx_start_burst(uint16_t mhz, unsigned int decim, int16_t *buf, size_t cap,
			       uint64_t count);
void zsdr_remote_rx_stop(void);
bool zsdr_remote_rx_busy(void);
uint64_t zsdr_remote_rx_count(void);
void zsdr_remote_rx_stats(struct zsdr_remote_rx_stats *st);

/*
 * A consumer of a stream run into a ring (zsdr_remote_rx_start() with wrap) on a thread of its
 * own, as zsdr_ring_stage.h's reader is: it reads the ring in place, on its own stream index
 * (counted from the run's start; a hole in the radio's index moves it on by the samples lost, a
 * flagged block whose index follows by one). The parser never waits: a reader that falls a
 * ring behind is told and resumes half a ring back. One reader per run; it stops (peek returns
 * 0) once the run ends or another starts. Only the zsdr_remote.c of the P4 has it.
 */
struct zsdr_remote_rx_reader {
	/* The run's ring (its words: int16 I, Q pairs) and size in samples, as at init. */
	const uint32_t *w;
	uint32_t cap;
	/* Samples consumed, counted as the parser counts them stored (modulo 2^32), and where the
	 * next is; hole log entries applied; the run read. */
	uint32_t pos, rpos, holes, gen;
	/* The stream index of the sample at pos. */
	uint64_t index;
	/* Times the parser lapped the reader. */
	uint32_t lapped;
};

/* At the run's newest sample (right after zsdr_remote_rx_start(): its start); -ENODEV without
 * a ring run. */
int zsdr_remote_rx_reader_init(struct zsdr_remote_rx_reader *r);
/*
 * The samples after @p r's position that follow each other: up to @p max words, none past the
 * ring's end or a hole (the next call starts after it, on the new index). Returns how many (0:
 * nothing new, or the run ended). A reader the parser lapped resumes half a ring back (r->lapped
 * counts it); the index jumps over what was lost.
 */
uint32_t zsdr_remote_rx_peek(struct zsdr_remote_rx_reader *r, const uint32_t **w, uint64_t *index,
			     uint32_t max);
/* Done with @p n samples of the last peek; false when the parser overwrote them meanwhile. */
bool zsdr_remote_rx_advance(struct zsdr_remote_rx_reader *r, uint32_t n);

/*
 * Transmit at @p rate S/s, by a feeder thread: @p n pairs of @p buf (int16 I, Q), once or
 * @p repeat, or without a buffer the generator @p gen; @p count pairs then stop (0: until the
 * buffer ends, or endless); @p scale on each sample. The radio is in transmit mode meanwhile.
 */
int zsdr_remote_tx_start(uint32_t rate, const int16_t *buf, size_t n, bool repeat,
			 const struct zsdr_gen *gen, uint64_t count, float scale);
/* The generator and the scale change while the signal plays. */
void zsdr_remote_tx_set_gen(const struct zsdr_gen *gen);
void zsdr_remote_tx_set_scale(float scale);
void zsdr_remote_tx_stop(void);
bool zsdr_remote_tx_busy(void);
/* Samples the radio has played: those sent, one short until the radio has played them all. */
uint64_t zsdr_remote_tx_played(void);

#if defined(CONFIG_ZSDR) && defined(CONFIG_SOC_SERIES_ESP32S31) && defined(CONFIG_ZSDR_PACED)
/* The S31 on the chip (zsdr_local.c) plays a buffer once, blocking, inside tx_start. */
#define ZSDR_LOCAL_TX_BURSTS 1
/* The last burst's pacing: writes a whole period late, the worst lateness in CPU cycles, input
 * samples that were missing, blocks the fill did not have ready (the SMP block path; else 0). */
void zsdr_local_tx_pacing(uint32_t *late, uint32_t *late_max, uint32_t *missing,
			  uint32_t *starved);
#endif

struct zsdr_remote_trig_stats {
	/* Snapshots complete, and lost to a missing block. */
	uint32_t snapshots, broken;
};

/*
 * Triggered snapshots (ZSDR_MODE_TRIGGER): the radio sends ZSDR_TRIG_SAMPLES samples at 80 MS/s
 * (int8 I, Q) around each burst whose power passes @p ratio_x16 / 16 times the quiet baseline,
 * @p post of them after it. Stops a receive run.
 */
int zsdr_remote_trig_start(uint16_t ratio_x16, uint32_t post);
void zsdr_remote_trig_stop(void);
/*
 * The newest complete snapshot into @p dst (2 * ZSDR_TRIG_SAMPLES bytes) if its sequence number
 * (from 1) is not @p after: true with @p seq and @p trig (samples before the trigger).
 */
bool zsdr_remote_trig_get(int8_t *dst, uint32_t after, uint32_t *seq, uint32_t *trig);
void zsdr_remote_trig_stats(struct zsdr_remote_trig_stats *st);

/*
 * Gapless receive (a radio with ZSDR_MODE_GAPLESS: the badge's C6, gapless by default): the
 * radio keeps the windows @p cfg selects of the whole 80 MHz and sends them as segment blocks
 * (zsdr_seg.h). With @p monitor their samples go to the monitor (zsdr_rx_latest()) at 32 times
 * their raw units, full scale 16384 as bursts; every block goes to the hook too. -ENOTSUP (or
 * the radio's error) from a radio without the mode.
 */
struct zsdr_remote_gl_stats {
	/* Segment blocks and segments taken, blocks that did not parse, holes on the axis. */
	uint32_t blocks, segments, bad, gaps;
	uint64_t pairs;
};

int zsdr_remote_gl_start(const struct zsdr_proto_gapless_cfg *cfg, bool monitor);
void zsdr_remote_gl_stop(void);
bool zsdr_remote_gl_busy(void);
void zsdr_remote_gl_stats(struct zsdr_remote_gl_stats *st);
/* The radio's own counters (ZSDR_REQ_GET_GAPLESS_STATS): 0 or a negative errno. */
int zsdr_remote_gl_radio_stats(struct zsdr_proto_gapless_stats *st);
/*
 * Every segment block also to @p hook (NULL: none), in the parser's thread: it must copy what
 * it keeps and return soon.
 */
void zsdr_remote_gl_hook(void (*hook)(const uint8_t *blk));

/* Every stream stopped (receive, transmit, snapshots), the radio's settings as it started. */
void zsdr_remote_reset(void);

#endif /* ZSDR_REMOTE_H_ */
