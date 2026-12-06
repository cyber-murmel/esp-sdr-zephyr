/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The VITA 49.2 command packets of UDP port 4992, without the board under them (so they run on the host): from
 * the receive-only predecessor of this app (ctl.c). Settings come as command packets to the stream ID (frequency in Hz, gain stage 1 as
 * the PHY's gain index or -1 for automatic, sample rate, payload format: 8 bit items, and at 80 MS/s 4 bit ones),
 * acknowledged by this module, and only from the live subscriber. The S3 build of this app
 * (src/s3/vrt_tx.c) uses it too, with its own ops and struct vrt_cmd_opts (no validation acknowledge, no
 * settings epoch, 8, 12 and 16 bit items, no subscriber). Any other host may ask for the state
 * (query-state, no settings: rate limited by the application), in every mode, and so may the subscriber.
 *
 * Any host may also send a dry run (action mode dry run, a validation acknowledge asked for): the settings are checked as
 * an execute checks them, nothing is applied, the validation acknowledge names the fields refused (the error word
 * VRT_WEF_PARAMETER_OUT_OF_RANGE, alone, for a rate or a format the radio does not have), in every mode. That is how
 * a host learns, before it subscribes, that the radio has 80 MS/s (the 4 bit payload format with the rate 80e6). Another
 * host's dry runs have a rate budget of their own (dry_ok), the query's size, apart from the queries'.
 *
 * What the radio does is the application's (the ops). Where the answer goes out is its choice too: the
 * acknowledges are up to VRT_CMD_ACK_BYTES, they must not use memory the transmit run owns, so net.c sends them
 * from slots in TCM group 3.
 *
 * The settings are changed only while the receive mode runs (exec_begin() says whether it does, and holds it
 * so until exec_end()); a settings command at any other time is answered, if it asks for an answer, with
 * "field not executed" for each of its fields (VRT_WEF_FIELD_NOT_EXECUTED), not executed and not silent.
 */

#ifndef VRT_CMD_H_
#define VRT_CMD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <vrt/vrt_types.h>

#include "peer.h"

/** The largest command packet taken, bytes (vrt_disp.h: VRT_DISP_MSG_MAX). */
#define VRT_CMD_MAX_BYTES 256U
/** The largest acknowledge the module makes, words and bytes. */
#define VRT_CMD_ACK_WORDS 24U
#define VRT_CMD_ACK_BYTES (VRT_CMD_ACK_WORDS * 4U)

/** What the radio says now. */
struct vrt_cmd_radio {
	uint64_t freq_hz;
	/** The LO's real frequency, 0 when the radio is not tuned for freq_hz (a retune may be under way). */
	uint64_t center_hz;
	int gain; /* -1 automatic */
	uint32_t rate_hz;
	/** Settings epoch (vrt_pkt.h). */
	uint8_t epoch;
	/** The payload format's item size field (bits - 1) the data has now; 0: by the rate (vrt_format_size()). */
	uint8_t format_size;
};

/** How a build differs from the receive mode's defaults (zero: not at all). */
struct vrt_cmd_opts {
	/** A validation acknowledge is not made: a dry run is answered by the execution acknowledge only. */
	bool no_validation;
	/** Gain -1 (automatic) is not a setting the radio takes. */
	bool no_auto_gain;
	/** The query-state acknowledge has the gain only when it is 0 or more. */
	bool gain_if_set;
	/** The query-state acknowledge has no settings epoch. */
	bool no_epoch;
	/** A datagram longer than VRT_CMD_MAX_BYTES is taken if the packet in it is not: the rest is padding. */
	bool trailing_ok;
};

struct vrt_cmd_ops {
	void (*get)(void *ctx, struct vrt_cmd_radio *r);
	bool (*freq_ok)(void *ctx, uint64_t hz);
	bool (*rate_ok)(void *ctx, uint32_t hz);
	int (*gain_max)(void *ctx);
	/** Each returns 0 or -EINVAL (not the radio's range). */
	int (*set_freq)(void *ctx, uint64_t hz);
	int (*set_gain)(void *ctx, int gain);
	int (*set_rate)(void *ctx, uint32_t hz);
	/** May this host (not the subscriber) ask for the state now? A budget of its own. */
	bool (*query_ok)(void *ctx, const struct peer *from);
	/** May this host (not the subscriber) have a dry run answered now? A budget of its own, apart from the queries'. */
	bool (*dry_ok)(void *ctx, const struct peer *from);
	/** A datagram to the host that wrote: 0, or -errno (no slot, no descriptor). Up to VRT_CMD_ACK_BYTES. */
	int (*send)(void *ctx, const struct peer *to, const void *payload, size_t len);
	/** The settings may be changed now (the receive mode runs): true, and they stay so until exec_end().
	 * NULL: always.
	 */
	bool (*exec_begin)(void *ctx);
	void (*exec_end)(void *ctx);
	/** Optional: replaces the checks of a sample rate (an integer, 1 Hz to 1 GHz, rate_ok());
	 * set_rate() gets it truncated.
	 */
	bool (*rate_valid)(void *ctx, double hz);
	/** Optional: replaces the check of a payload format (the rate it is checked at: this command's,
	 * else the radio's).
	 */
	bool (*format_ok)(void *ctx, const struct vrt_data_packet_payload_format *f, uint32_t rate);
	/** Optional: applies a payload format that passed, after the rate. Returns 0 or -errno (counted). */
	int (*set_format)(void *ctx, const struct vrt_data_packet_payload_format *f);
	/** Optional: once for each command that was executed, after its settings. */
	void (*applied)(void *ctx);
	struct vrt_cmd_opts opts;
};

struct vrt_cmd_stats {
	uint32_t commands, bad, errors, rejected;
	/** Settings commands not executed because the receive mode was not running. */
	uint32_t refused_mode;
	/** Query-state acknowledges sent, and asked for beyond the budget. */
	uint32_t queries, queries_limited;
	/** Dry runs answered with a validation acknowledge (nothing applied), and another host's beyond its budget. */
	uint32_t dry_runs, dry_runs_limited;
};

struct vrt_cmd {
	uint32_t stream_id;
	uint32_t rx_words[VRT_CMD_MAX_BYTES / 4U];
	uint32_t ack_buf[VRT_CMD_ACK_WORDS];
	struct vrt_packet pkt, ack;
	struct vrt_command cmd, ack_cmd;
	struct vrt_cmd_stats st;
};

void vrt_cmd_init(struct vrt_cmd *cmd, uint32_t stream_id);

/** One command packet of `from` (len bytes, network order); one at a time. */
void vrt_cmd_handle(struct vrt_cmd *cmd, const struct vrt_cmd_ops *ops, void *ctx, const struct peer *from,
		    const uint8_t *data, size_t len, bool is_sub);

/** A VRT IF context packet for the receive stream, big endian, ts_valid for the time fields. Words, or -errno. */
int vrt_cmd_context(uint32_t *buf, size_t words, uint32_t stream_id, uint32_t rate, uint64_t freq_hz, int gain,
		    uint8_t epoch, uint32_t sec, uint64_t picoseconds, bool changed, uint8_t count);

/**
 * The context packet of a run that does not start (the ring gave up, rx_radio.c): the same fields as
 * vrt_cmd_context() of the settings of that run, and the Valid Data indicator enabled and clear in the state and event
 * indicators word (CIF0 bit 16): enable bit 30 set, indicator bit 18 clear, the epoch in the user bits 7..0 as always.
 * No data packets follow; the sender repeats the packet with the periodic context while the run stays failed. The
 * contexts of runs that flow leave the enable bit clear.
 */
int vrt_cmd_context_failed(uint32_t *buf, size_t words, uint32_t stream_id, uint32_t rate, uint64_t freq_hz, int gain,
			   uint8_t epoch, uint32_t sec, uint64_t picoseconds, bool changed, uint8_t count);

#endif /* VRT_CMD_H_ */
