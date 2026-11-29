// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * vrt_sim: a stand-in for the receive-only board (and, with -H, the half duplex one) on the loopback, for testing the SoapySDR
 * module's VRT link (127.0.0.1 or ::1 only). It speaks the board's protocol as ctl.c does:
 *
 *  - the board's subscription protocol (apps/vrt_49_2/doc/receive.rst): "VRTS" is answered "VRTC" + 8 byte
 *    cookie (of the source address, port and a 30 s epoch under a key made at start); "VRTS" +
 *    cookie subscribes ("VRTK") or renews (no answer), "VRTB" if another host has the stream;
 *    "VRTT" + cookie takes it over ("VRTK"); "VRTX" + cookie stops (subscriber only). A stale
 *    cookie is answered with a new "VRTC". -b: another host holds the stream from the start.
 *  - a command packet to stream ID 0x5d5d0001 sets
 *    frequency (2200 to 2900 MHz), gain (0 to 71 or -1) and sample rate (the diag16 list) and is
 *    acknowledged (execution; an unsupported value leaves out "executed", as the board does, and
 *    changes nothing), a command with no settings and the query bit is answered with the state
 *    and does not subscribe. A setting that changes something starts a new run: a context packet
 *    first, then data from a new sample index (seconds since the simulator started, as the board).
 *  - no renewal for 5 s ends the stream.
 *  - data packets: header with stream ID, seconds, picoseconds, count mod 16, trailer, and int8
 *    pairs I = n & 0xff, Q = (n >> 8) & 0xff for the sample index n of the pair, so a receiver
 *    sees any gap or repeat in the samples themselves. Context packets once a second. At 80 MS/s the
 *    items are 4 bit (payload format 3/3 in the contexts and the query acknowledge): one byte a sample,
 *    I = bits 7..4 and Q = bits 3..0 of (n & 0xff) as signed nibbles, twice as many samples in a packet as
 *    pairs in an 8 bit one (the same bytes), so that the receiver sees a gap, a repeat or a swapped nibble.
 *
 * Faults (all counted in the packet count and time as the board's network would): -d N drops
 * every Nth packet; -g S:K skips K packets S seconds into a run (a forced gap); -z S:L is silent
 * (no packets, no acknowledges) for L seconds starting S seconds after the start, and comes back as
 * after a reboot (defaults, no subscriber until the next VRTS);
 * -x F sends F times faster than the sample rate (a throughput test: the sample index still follows
 * the packets; F below 1 sends slower than real time, for tests that must not depend on the host's load);
 * -n is a board image without the 4+4 bit mode: it refuses 80 MS/s as it refuses any rate it does not have (until it
 * reboots, -z: it comes back with the mode); -e CODE is the error word its refusals carry (default 0x10000000, out of range);
 * -L is the board before the probe for 80 MS/s (and without the mode): a dry run is answered of nobody, a command of a host
 * that is not the subscriber is dropped without an answer, only queries are answered (also after a reboot, -z);
 * -B comes back from a reboot (-z) without the mode (it had it before); -V n loses the first n validation acknowledges on the
 * way back; -F ms and -G ms delay the refusal acknowledges, or every answer, by that long (a slow link; one thread: all wait);
 * -X rate: a run at that rate does not start, as when the board's ring gives up (apps/vrt_49_2, vrt_cmd_context_failed()): its
 * context has the Valid Data indicator enabled and clear (state and event word 0x40000000 | epoch), once a second, and no data
 * packets follow; the next change of the settings starts a run again (at another rate it flows). -I: every context of every
 * run is followed by the failed context of an older run (another epoch), which a receiver must ignore; -J s: the failed run
 * starts after all s seconds into it, by itself (a normal context of the same epoch, then data); -Y answers the probe (a dry run with a validation acknowledge, from any
 * host: nothing is applied, rate limited as a query) clean although the mode is refused when executed (a board whose
 * probe is wrong: what the module's fallback is for);
 * -r R starts at R S/s (not 20 M); -U n lets the first n executed acknowledges through before -A loses any; -S F accepts frequency F but streams nothing until the next command; -6 listens on ::1; -C n loses the first n settings commands, -A n the acknowledges of the first n executed
 * ones, -N n those of the first n refused ones; -j sends malformed datagrams in between; -o S: another host takes the stream S seconds in (VRTB for ours); -m F refuses frequencies above F Hz
 * (a board-side refusal naming the field); -Q answers no state query of a host that has not subscribed (the board over its rate limit); -w D adds D Hz to the frequency its contexts show; -t T exits at once T seconds after the start (a board dying); -P pairs per packet (720).
 *
 * -H <data port> makes it the half duplex image (apps/vrt_49_2) instead: the same board that also transmits, one at a
 * time, on one control port with one subscriber. The subscription starts the stream as above. A TXGO of the
 * subscriber (with its cookie) stops it, answers TXAK and runs the transmit stream of the transmit-only image (the board
 * model of tx_board.h: samples on the data port, TXST statuses every 250 us, the credit rule, TXPG answered with a TXPO,
 * the payload checked against the board's own tone as tx_fake -B does); the run ends by TXEN or by the subscriber's
 * VRTX, and the stream starts again by itself while the subscriber is there (as the board does). A TXGO of another
 * host is answered TXAK code 6 and starts nothing, its VRTS gets VRTB (the board is busy both ways). State queries are
 * answered in every mode; settings in a run get an acknowledge that says "not executed". -O: a one core build, a TXGO
 * of the subscriber is answered TXAK code 8 ("this image does not transmit"); -T n: the board model's credit depth in
 * packets (default the real one, TX_DEPTH_PKTS); -W ms: the board's switch of the mode takes this long (the receive mode is
 * stopped at the TXGO, the TXAK comes after it, the TXGO's retries are not answered meanwhile). State queries of a host
 * that is not the subscriber are answered two a second from a source and ten in all, as the board does (-Q: none; -q n:
 * the first n are lost).
 * At the end of a run it prints one line of tx_fake's kind.
 *
 * Build (from the workspace root, libvrt's sources are the codec under test's counterpart; the transmit side is the
 * header of the sender's tools and the board's own wire parser):
 *   gcc -O2 -Wall -o vrt_sim vrt_sim.c -Imodules/lib/libvrt/include -Imodules/lib/libvrt/src \
 *       -IWS/apps/vrt_49_2/src -IWS/apps/vrt_49_2/tools -IWS/apps/vrt_49_2/tools/stub \
 *       -IWS/lib/esp_sdr/src/txs \
 *       modules/lib/libvrt/src/vrt_*.c modules/lib/libvrt/src/timestamp_to_calendar.c \
 *       WS/lib/esp_sdr/src/txs/txs_wire.c -lm
 * (WS is the esp-sdr-zephyr checkout.)
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
#include <math.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <vrt/vrt_init.h>
#include <vrt/vrt_read.h>
#include <vrt/vrt_types.h>
#include <vrt/vrt_util.h>
#include <vrt/vrt_words.h>
#include <vrt/vrt_write.h>

#include "tx_board.h"
#include "tx_check.h"
#include "tx_hold.h"
#include "tx_proto.h"
#include "txs_wire.h"

#define STREAM_ID 0x5d5d0001U
#define SILENT_S  5.0

/* 80 MS/s is the S31's 4+4 bit mode: its data packets carry one byte a sample (I in the high nibble, Q in the low one,
 * signed 4 bit), and its context and query acknowledge say so (payload format item sizes 3/3, else 7/7). */
#define RATE_4BIT 80000000U

static const uint32_t RATES[] = {80000000, 40000000, 20000000, 16000000, 10000000, 8000000, 5000000, 4000000,
				 3200000,  2500000,  2000000,  1600000,  1250000,  1000000, 800000,
				 640000};

static double now_s(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static int s;
static socklen_t ss_len(const struct sockaddr_storage *a);
static struct sockaddr_storage peer;
static socklen_t peer_len;
static bool use6;
static bool subscribed, running, held_by_other;
static double stolen_at = -1, max_freq = 2900e6, ctx_freq_off;
static bool err_f, err_g, err_r, err_p;
static bool legacy, probe_yes; /* -L, -Y */
static bool reboot_no80; /* -B: it reboots (-z) into an image without 80 MS/s */
static uint32_t fail_rate; /* -X rate: the start of a run at that rate fails (no data, the failed run's context) */
static double recover_s; /* -J s: a failed run starts after all, s seconds into it, on its own (no change of the settings) */
static bool stale_failed; /* -I: every context is followed by the failed context of an older run, to be ignored */
static bool run_failed; /* the run that is going does not start: its contexts say so, there is no data */
static int lose_validations; /* -V n: the first n validation acknowledges are lost on the way back */
static unsigned refusal_delay_ms, answer_delay_ms; /* -F, -G: the refusal acknowledges, all answers, leave this long after the request */
static void answer_delay(unsigned ms);
static int lose_cmds, lose_acks, lose_refusals;
static int lose_queries; /* -q n: the first n state queries of a host that is not the subscriber are lost */
static bool no_queries; /* -Q: no state query of a non-subscriber is answered (the board over its rate limit) */
static bool junk;
static uint64_t last_ctx_freq, last_ctx_rate;
static int last_ctx_gain;
static bool ctx_sent;
static uint8_t epoch;
static double restart_at = -1, start_delay_s = 0.030;
static bool quantize;
static int ctx_epoch_off;
static uint64_t silent_freq;
static int pass_acks;
static uint64_t key = 0x9e3779b97f4a7c15ULL;
static double last_renew, t_start, run_start, silent_from = -1, silent_len;
static uint64_t freq_hz = 2412000000ULL, idx0, sent_in_run;
static uint32_t rate = 20000000;
static int gain = -1;
static double speed = 1.0;
static int pairs = 720, drop_every, gap_at = -1, gap_n;
static unsigned long total_packets, dropped, skipped;
static uint8_t count;
static bool gap_started;
static int gap_left;

/* The half duplex image (-H): the transmit side, one run at a time, in place of the stream. */
static int dsock = -1;     /* the data port */
static unsigned dport;
static bool hdx_mode, onecore;
static bool tx_run, tx_ended;
static int depth_pkts = TX_DEPTH_PKTS;
static double go_delay_s;                  /* -W ms: the board's mode switch takes this long before the TXAK */
static bool go_pending;                    /* the receive mode is stopped, the TXAK is not sent yet */
static double go_at;
static struct txp_go go_saved;
static struct sockaddr_storage go_from;
static struct tbm tb;
static struct txck ck;
static struct txs_wire_cfg wcfg;
static uint32_t tx_fmt = TXP_FMT_IQ8, tx_rate = 20, tx_seq;
static uint64_t tx_pkts, tx_words, tx_bad, tx_runs;
static int64_t tx_next_status, tx_end_at;
static uint32_t base_err_code = VRT_WEF_PARAMETER_OUT_OF_RANGE; /* -e */
static uint32_t ack_err_code = VRT_WEF_PARAMETER_OUT_OF_RANGE;

static bool four_bit(void)
{
	return rate == RATE_4BIT;
}

static bool silent(void)
{
	double t = now_s() - t_start;

	return silent_from >= 0 && t >= silent_from && t < silent_from + silent_len;
}

static void send_peer(const void *p, size_t n)
{
	(void)sendto(s, p, n, 0, (struct sockaddr *)&peer, peer_len);
}

/* A context of the run that goes (failed: the Valid Data indicator enabled and clear, as vrt_cmd_context_failed() of the firmware);
 * stale: one of an older run (epoch ep), which changes nothing of what the next context shows. */
static void send_context_as(bool failed, uint8_t ep, bool stale)
{
	struct vrt_packet p;
	uint32_t w[32];
	struct vrt_data_packet_payload_format *f = &p.if_context.data_packet_payload_format;
	int32_t n32;
	double t = now_s() - t_start;

	vrt_init_packet(&p);
	p.header.packet_type = VRT_PT_IF_CONTEXT;
	p.fields.stream_id = STREAM_ID;
	p.header.tsi = VRT_TSI_OTHER;
	p.header.tsf = VRT_TSF_REAL_TIME;
	p.fields.integer_seconds_timestamp = (uint32_t)t;
	p.fields.fractional_seconds_timestamp = (uint64_t)((t - floor(t)) * 1e12);
	p.header.nd0 = true;
	p.if_context.has.v49_spec_compliance = true;
	p.if_context.v49_spec_compliance = VRT_V49_2;
	/* as the board: the indicator is set on the context that follows a change of what it shows */
	p.if_context.context_field_change_indicator =
		!stale && ctx_sent && (freq_hz != last_ctx_freq || rate != last_ctx_rate || gain != last_ctx_gain);
	if (!stale) {
		last_ctx_freq = freq_hz;
		last_ctx_rate = rate;
		last_ctx_gain = gain;
		ctx_sent = true;
	}
	p.if_context.has.state_and_event_indicators = true;
	p.if_context.state_and_event_indicators.user_defined = ep;
	if (failed) {
		p.if_context.state_and_event_indicators.has.valid_data = true;
		p.if_context.state_and_event_indicators.valid_data = false;
	}
	p.if_context.has.rf_reference_frequency = true;
	p.if_context.rf_reference_frequency = (double)freq_hz + ctx_freq_off;
	p.if_context.has.sample_rate = true;
	p.if_context.sample_rate = rate;
	p.if_context.has.bandwidth = true;
	p.if_context.bandwidth = rate;
	p.if_context.has.gain = true;
	p.if_context.gain.stage1 = (float)gain;
	p.if_context.has.data_packet_payload_format = true;
	f->packing_method = VRT_PM_LINK_EFFICIENT;
	f->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	f->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	f->item_packing_field_size = four_bit() ? 3 : 7;
	f->data_item_size = four_bit() ? 3 : 7;
	p.header.packet_size = (uint16_t)vrt_words_packet(&p);
	n32 = vrt_write_packet(&p, w, 32, true);
	vrt_to_big_endian(w, n32);
	send_peer(w, (size_t)n32 * 4U);
}

static void send_context(void)
{
	send_context_as(run_failed, (uint8_t)(epoch + ctx_epoch_off), false);
	if (stale_failed) {
		send_context_as(true, (uint8_t)(epoch + ctx_epoch_off - 1), true);
	}
}

static void start_run(void)
{
	/* the board's index: seconds since boot at the new rate */
	double t = now_s() - t_start;

	idx0 = (uint64_t)(t * rate);
	run_start = now_s();
	run_failed = fail_rate != 0 && rate == fail_rate;
	fprintf(stderr, "vrt_sim: run: freq %llu rate %u gain %d%s\n", (unsigned long long)freq_hz, rate, gain,
		run_failed ? " (the start fails: no data, the failed run's context)" : "");
	sent_in_run = 0;
	gap_started = false;
	gap_left = 0;
	running = true;
	send_context();
}

/* The ring restarts after a start delay: a context, then data (a stopped ring sends nothing). */
static void schedule_restart(void)
{
	running = false;
	restart_at = now_s() + start_delay_s;
}

static void send_ack(const struct vrt_command *cmd, uint32_t sid, bool query, bool executed,
		     const struct sockaddr_storage *to)
{
	struct vrt_packet ack;
	struct vrt_command ac;
	uint32_t w[48];
	int32_t n32;

	vrt_init_packet(&ack);
	vrt_init_command(&ac);
	ack.command = &ac;
	ack.header.packet_type = VRT_PT_COMMAND;
	ack.header.acknowledge = true;
	ack.fields.stream_id = sid;
	ac.message_id = cmd->message_id;
	if (query) {
		struct vrt_data_packet_payload_format *f = &ack.if_context.data_packet_payload_format;

		ac.cam.query_state = true;
		ack.if_context.has.state_and_event_indicators = true;
		ack.if_context.state_and_event_indicators.user_defined = epoch;
		ack.if_context.has.rf_reference_frequency = true;
		ack.if_context.rf_reference_frequency = (double)freq_hz;
		ack.if_context.has.sample_rate = true;
		ack.if_context.sample_rate = rate;
		ack.if_context.has.gain = true;
		ack.if_context.gain.stage1 = (float)gain;
		ack.if_context.has.data_packet_payload_format = true;
		f->packing_method = VRT_PM_LINK_EFFICIENT;
		f->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
		f->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
		f->item_packing_field_size = four_bit() ? 3 : 7;
		f->data_item_size = four_bit() ? 3 : 7;
	} else {
		ac.cam.execution = true;
		ac.cam.scheduled_or_executed = executed;
		if (!executed && cmd->cam.errors) {
			/* as ctl.c: the error fields only for a request that asked (cam.errors) */
			ac.cam.errors = true;
			ac.errors.has.rf_reference_frequency = err_f;
			ac.errors.rf_reference_frequency = ack_err_code;
			ac.errors.has.gain = err_g;
			ac.errors.gain = ack_err_code;
			ac.errors.has.sample_rate = err_r;
			ac.errors.sample_rate = ack_err_code;
		}
	}
	if (!query && lose_acks > 0 && executed) {
		if (pass_acks > 0) {
			pass_acks--; /* -U n: the first n executed acknowledges go through */
		} else {
			lose_acks--;
			fprintf(stderr, "vrt_sim: ack lost\n");
			return;
		}
	}
	if (!query && lose_refusals > 0 && !executed) {
		lose_refusals--;
		fprintf(stderr, "vrt_sim: refusal lost\n");
		return;
	}
	ack.header.packet_size = (uint16_t)vrt_words_packet(&ack);
	n32 = vrt_write_packet(&ack, w, 48, true);
	if (n32 < 0) {
		return;
	}
	vrt_to_big_endian(w, n32);
	if (!query && !executed) {
		answer_delay(refusal_delay_ms);
	}
	answer_delay(answer_delay_ms);
	(void)sendto(s, w, (size_t)n32 * 4U, 0, (const struct sockaddr *)to, ss_len(to));
}

static bool no80; /* -n: an image without 80 MS/s */

/* The same source: the IP address (the firmware's budgets are per source IP, ctlproto.c src_get), not the port. */
static bool same_ip(const struct sockaddr_storage *a, const struct sockaddr_storage *b)
{
	if (a->ss_family != b->ss_family) {
		return false;
	}
	if (a->ss_family == AF_INET6) {
		return memcmp(&((const struct sockaddr_in6 *)a)->sin6_addr, &((const struct sockaddr_in6 *)b)->sin6_addr, 16) == 0;
	}
	return ((const struct sockaddr_in *)a)->sin_addr.s_addr == ((const struct sockaddr_in *)b)->sin_addr.s_addr;
}

/* -F, -G: a slow link, the answers leave later (this simulator is one thread: everything else waits too) */
static void answer_delay(unsigned ms)
{
	if (ms > 0) {
		usleep(ms * 1000U);
	}
}

/* The validation acknowledge of a dry run (nothing applied): the fields it refuses, if the request asked for them. */
static void send_validation_ack(const struct vrt_command *cmd, uint32_t sid, const struct sockaddr_storage *to)
{
	struct vrt_packet ack;
	struct vrt_command ac;
	uint32_t w[48];
	int32_t n32;

	vrt_init_packet(&ack);
	vrt_init_command(&ac);
	ack.command = &ac;
	ack.header.packet_type = VRT_PT_COMMAND;
	ack.header.acknowledge = true;
	ack.fields.stream_id = sid;
	ac.message_id = cmd->message_id;
	ac.cam.validation = true;
	if ((err_f || err_g || err_r || err_p) && cmd->cam.errors) {
		ac.cam.errors = true;
		ac.errors.has.rf_reference_frequency = err_f;
		ac.errors.rf_reference_frequency = ack_err_code;
		ac.errors.has.gain = err_g;
		ac.errors.gain = ack_err_code;
		ac.errors.has.sample_rate = err_r;
		ac.errors.sample_rate = ack_err_code;
		ac.errors.has.data_packet_payload_format = err_p;
		ac.errors.data_packet_payload_format = ack_err_code;
	}
	ack.header.packet_size = (uint16_t)vrt_words_packet(&ack);
	n32 = vrt_write_packet(&ack, w, 48, true);
	if (n32 < 0) {
		return;
	}
	vrt_to_big_endian(w, n32);
	if (lose_validations > 0) {
		lose_validations--;
		fprintf(stderr, "vrt_sim: validation acknowledge lost\n");
		return;
	}
	answer_delay(answer_delay_ms);
	(void)sendto(s, w, (size_t)n32 * 4U, 0, (const struct sockaddr *)to, ss_len(to));
}

static bool rate_ok(uint32_t r)
{
	if (no80 && r == RATE_4BIT) {
		return false;
	}
	for (size_t k = 0; k < sizeof(RATES) / sizeof(RATES[0]); k++) {
		if (RATES[k] == r) {
			return true;
		}
	}
	return false;
}

/* address and port bytes of a peer (IPv4 or IPv6), for comparing and hashing */
static size_t addr_bytes(const struct sockaddr_storage *a, uint8_t *out)
{
	if (a->ss_family == AF_INET6) {
		const struct sockaddr_in6 *x = (const struct sockaddr_in6 *)a;

		memcpy(out, &x->sin6_addr, 16);
		memcpy(out + 16, &x->sin6_port, 2);
		return 18;
	} else {
		const struct sockaddr_in *x = (const struct sockaddr_in *)a;

		memcpy(out, &x->sin_addr, 4);
		memcpy(out + 4, &x->sin_port, 2);
		return 6;
	}
}

static socklen_t ss_len(const struct sockaddr_storage *a)
{
	return a->ss_family == AF_INET6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in);
}

static unsigned port_of(const struct sockaddr_storage *a)
{
	return ntohs(a->ss_family == AF_INET6 ? ((const struct sockaddr_in6 *)a)->sin6_port
					      : ((const struct sockaddr_in *)a)->sin_port);
}

static void tx_finish(const char *why);

/* The subscription ended (VRTX, silence, a takeover, a reboot): nothing runs, a transmit run ends with it. */
static void drop_sub(void)
{
	subscribed = running = false;
	restart_at = -1;
	go_pending = false;
	if (tx_run) {
		tx_finish(tx_ended ? "TXEN" : "the subscriber left");
	}
}

static bool is_sub(const struct sockaddr_storage *from)
{
	uint8_t x[18], y[18];
	size_t n = addr_bytes(from, x);

	return subscribed && from->ss_family == peer.ss_family && n == addr_bytes(&peer, y) &&
	       memcmp(x, y, n) == 0;
}

static uint64_t cookie_for(const struct sockaddr_storage *from, uint64_t epoch)
{
	uint64_t h = key ^ epoch * 0x100000001b3ULL;

	uint8_t x[18];
	size_t n = addr_bytes(from, x);

	for (size_t k = 0; k < n; k++) {
		h = (h ^ x[k]) * 0x100000001b3ULL;
	}
	return h ^ (h >> 29);
}

static uint64_t epoch_now(void)
{
	return (uint64_t)((now_s() - t_start) / 30.0);
}

static bool cookie_ok(const struct sockaddr_storage *from, const uint8_t *c)
{
	uint64_t ck, e = epoch_now();

	memcpy(&ck, c, 8);
	return ck == cookie_for(from, e) || (e > 0 && ck == cookie_for(from, e - 1));
}

static void reply4(const struct sockaddr_storage *to, const char *tag, const uint64_t *ck)
{
	uint8_t b[12];

	memcpy(b, tag, 4);
	if (ck != NULL) {
		memcpy(b + 4, ck, 8);
	}
	(void)sendto(s, b, ck != NULL ? 12 : 4, 0, (const struct sockaddr *)to, ss_len(to));
}

/* "VRTS" or "VRTT" with a cookie (takeover) from a host that has one. */
static void subscribe(const struct sockaddr_storage *from, bool takeover)
{
	if (is_sub(from)) {
		last_renew = now_s();
		if (takeover) {
			return;
		}
		return;
	}
	if ((subscribed || held_by_other) && !takeover) {
		reply4(from, "VRTB", NULL);
		return;
	}
	held_by_other = false;
	peer = *from;
	peer_len = ss_len(from);
	subscribed = true;
	last_renew = now_s();
	fprintf(stderr, "vrt_sim: %s on port %u\n", takeover ? "takeover" : "subscriber", port_of(&peer));
	reply4(from, "VRTK", NULL);
	ctx_sent = false; /* the first context after a subscription is not a change */
	schedule_restart();
}

static void handle_cmd(uint8_t *buf, size_t len, const struct sockaddr_storage *from)
{
	uint32_t w[64];
	struct vrt_packet p;
	struct vrt_command c;
	bool err = false, changed = false, settings;

	err_f = err_g = err_r = err_p = false;
	uint64_t nf = freq_hz;
	uint32_t nr = rate;
	int ng = gain;

	if (len % 4 != 0 || len > sizeof(w)) {
		return;
	}
	memcpy(w, buf, len);
	vrt_from_big_endian(w, (int32_t)(len / 4));
	vrt_init_packet(&p);
	vrt_init_command(&c);
	p.command = &c;
	if (vrt_read_packet(w, (int32_t)(len / 4), &p, true) < 0 || !vrt_is_command(&p.header) ||
	    p.header.acknowledge) {
		fprintf(stderr, "vrt_sim: bad command\n");
		return;
	}
	if (p.header.cancellation) {
		drop_sub();
		return;
	}
	settings = p.if_context.has.rf_reference_frequency || p.if_context.has.gain ||
		   p.if_context.has.sample_rate;
	if (p.if_context.has.rf_reference_frequency) {
		double f = p.if_context.rf_reference_frequency;

		if (f != floor(f) || f < 2200e6 || f > 2900e6 || f > max_freq) {
			err = true;
			err_f = true;
		} else {
			nf = (uint64_t)f;
		}
	}
	if (p.if_context.has.gain) {
		float g = p.if_context.gain.stage1;

		if (g != floorf(g) || (g != -1.0f && (g < 0 || g > 71))) {
			err = true;
			err_g = true;
		} else {
			ng = (int)g;
		}
	}
	if (p.if_context.has.sample_rate) {
		double r = p.if_context.sample_rate;

		if (r != floor(r) || !rate_ok((uint32_t)r)) {
			err = true;
			err_r = true;
		} else {
			nr = (uint32_t)r;
		}
	}
	if (p.if_context.has.data_packet_payload_format) {
		/* the payload format must be the one of the rate: item sizes 7/7, or 3/3 at 80 MS/s */
		const struct vrt_data_packet_payload_format *pf = &p.if_context.data_packet_payload_format;
		const uint8_t sz = nr == RATE_4BIT ? 3 : 7;

		if (pf->packing_method != VRT_PM_LINK_EFFICIENT || pf->real_or_complex != VRT_ROC_COMPLEX_CARTESIAN ||
		    pf->data_item_format != VRT_DIF_SIGNED_FIXED_POINT || pf->item_packing_field_size != sz ||
		    pf->data_item_size != sz) {
			err = true;
			err_p = true;
		}
	}
	if (silent()) {
		return;
	}
	if (!is_sub(from)) {
		/* only the subscriber's commands execute; anyone may ask for the state: two a second from a source (its IP
		 * address, not its port), ten in all (the board's budget, ctl_proto_query_ok: doc of apps/vrt_49_2); a dry run to
		 * validate has a budget of its own, as big and counted the same way (the firmware's, apps/vrt_49_2/src/ctlproto.c) */
		static double qwin;
		static int qn, pqn;
		static struct {
			struct sockaddr_storage a;
			double win;
			int n, pn;
		} src[16];
		static unsigned nsrc;
		double t = now_s();
		unsigned k;

		if (t - qwin >= 1.0) {
			qwin = t;
			qn = pqn = 0;
		}
		for (k = 0; k < nsrc && k < 16U; k++) {
			if (same_ip(&src[k].a, from)) {
				break;
			}
		}
		if (k == nsrc || k >= 16U) {
			k = nsrc < 16U ? nsrc++ : (unsigned)(t * 1000) % 16U;
			memset(&src[k], 0, sizeof(src[k]));
			memcpy(&src[k].a, from, ss_len(from));
		}
		if (t - src[k].win >= 1.0) {
			src[k].win = t;
			src[k].n = src[k].pn = 0;
		}
		if (c.cam.validation && c.cam.action_mode == VRT_AM_DRY_RUN && !c.cam.execution && !c.cam.query_state) {
			/* a dry run asked for a validation acknowledge: answered for any host, as a query is (its budget), nothing is
			 * applied; the board before the probe (-L) drops the settings of a host that is not the subscriber */
			if (!legacy && src[k].pn++ < 2 && pqn++ < 10 && !no_queries) {
				if (probe_yes) {
					err_r = err_p = false; /* -Y: the probe is clean whatever execution does */
				}
				send_validation_ack(&c, p.fields.stream_id, from);
			}
			return;
		}
		if (c.cam.query_state && !settings && !c.cam.execution && lose_queries > 0) {
			lose_queries--;
			fprintf(stderr, "vrt_sim: query lost\n");
			return;
		}
		if (c.cam.query_state && !settings && !c.cam.execution && src[k].n++ < 2 && qn++ < 10 && !no_queries) {
			send_ack(&c, p.fields.stream_id, true, false, from);
		}
		return;
	}
	if (settings && lose_cmds > 0) {
		lose_cmds--;
		fprintf(stderr, "vrt_sim: command lost\n");
		return;
	}
	if (settings && tx_run) {
		/* a transmit run: the radio is not the receive mode's, the acknowledge says "field not executed" for each field */
		err_f = p.if_context.has.rf_reference_frequency;
		err_g = p.if_context.has.gain;
		err_r = p.if_context.has.sample_rate;
		ack_err_code = VRT_WEF_FIELD_NOT_EXECUTED;
		if (c.cam.execution) {
			send_ack(&c, p.fields.stream_id, false, false, from);
		}
		ack_err_code = base_err_code;
		if (c.cam.query_state) {
			send_ack(&c, p.fields.stream_id, true, false, from);
		}
		return;
	}
	if (c.cam.action_mode == VRT_AM_EXECUTE && !err) {
		/* a change that restarts the ring moves the epoch; with -k a retune within the same kHz
		 * plan is accepted but does not restart it */
		changed = nr != rate || ng != gain ||
			  (quantize ? (nf + 500) / 1000 != (freq_hz + 500) / 1000 : nf != freq_hz);
		if (changed) {
			epoch++;
			fprintf(stderr, "vrt_sim: change accepted: epoch %u\n", epoch);
		}
		freq_hz = nf;
		rate = nr;
		gain = ng;
	} else {
		changed = false;
	}
	if (c.cam.execution) {
		send_ack(&c, p.fields.stream_id, false, c.cam.action_mode == VRT_AM_EXECUTE && !err, from);
	}
	if (c.cam.validation && !legacy) { /* the firmware before the probe answers a dry run of nobody */
		send_validation_ack(&c, p.fields.stream_id, from);
	}
	if (c.cam.query_state) {
		send_ack(&c, p.fields.stream_id, true, false, from);
	}
	/* the ring restarts after the acknowledge: the new run and its context come after the delay */
	if (settings && changed) {
		schedule_restart();
		if (silent_freq != 0 && freq_hz == silent_freq) {
			/* -S F: accepted, but the board cannot tune it: it streams nothing and waits for the
			 * next request (esp_sdr_set_freq failing with -ERANGE) */
			running = false;
			restart_at = -1;
			fprintf(stderr, "vrt_sim: %llu accepted, no stream\n", (unsigned long long)freq_hz);
		}
	}
}


/* ---- the transmit side of the half duplex image (-H) ---- */

static int64_t mono_ns(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

static void send_to(const struct sockaddr_storage *to, const void *p, size_t n)
{
	(void)sendto(s, p, n, 0, (const struct sockaddr *)to, ss_len(to));
}

static void send_txak(const struct sockaddr_storage *to, uint32_t nonce, const struct txp_ak *ak0)
{
	struct txp_ak ak = *ak0;
	uint8_t m[TXP_AK_BYTES];

	ak.nonce = nonce;
	txp_ak_put(m, sizeof(m), &ak);
	send_to(to, m, sizeof(m));
}

/* The run is over: its summary (the line of tx_fake's kind), and the stream starts again if the subscriber is there. */
static void tx_finish(const char *why)
{
	if (!tx_run) {
		return;
	}
	tx_run = false;
	fprintf(stderr,
		"vrt_sim: tx run %llu over (%s): %llu packets, %llu words, %llu bad headers, %llu wrong payloads, 0 dropped; "
		"%llu nonzero words, %llu gaps, %llu dups, %llu slips, %llu padded words, %llu zero packets, peak %d; "
		"board: underruns %u, lost %llu, late %llu, far %llu\n",
		(unsigned long long)tx_runs, why, (unsigned long long)tx_pkts, (unsigned long long)tx_words,
		(unsigned long long)tx_bad, (unsigned long long)ck.wrong, (unsigned long long)ck.nonzero,
		(unsigned long long)ck.gaps, (unsigned long long)ck.dups, (unsigned long long)ck.slips,
		(unsigned long long)ck.padded, (unsigned long long)ck.zero_pkts, ck.peak, tb.underruns,
		(unsigned long long)tb.lost, (unsigned long long)tb.late, (unsigned long long)tb.far);
	if (subscribed) {
		schedule_restart(); /* the board goes back to receiving while the subscription is live */
	}
}

static void drain_data(void);

/* The run starts (the mode is switched): the board model, the checks, the counts. */
static void tx_begin(const struct txp_go *go)
{
	tx_run = true;
	tx_ended = false;
	tx_runs++;
	tx_rate = go->rate_msps;
	tx_fmt = go->fmt;
	{
		/* -T in packets of 702 words, as far as the model's wait queue holds it (tx_board.h) */
		uint64_t depth = (uint64_t)depth_pkts * 702U;
		uint32_t pw = tx_fmt == TXP_FMT_IQ8 ? 702U : 351U, rb = 0, fit;
		const char *why;
		int v = 0;
		socklen_t vl = sizeof(v);

		if (getsockopt(dsock, SOL_SOCKET, SO_RCVBUF, &v, &vl) == 0 && v > 0) {
			rb = (uint32_t)v;
		}
		fit = tbm_depth_fit(depth, pw, rb, 32768, TX_DEPTH_PKTS * 702U, &why);
		if (why != NULL) {
			fprintf(stderr, "vrt_sim: -T %d is a depth of %llu words, over the %u %s for packets of %u words: "
				"clamped\n", depth_pkts, (unsigned long long)depth, fit, why, pw);
		}
		tbm_init(&tb, tx_rate, 32768, fit, 3510, 2000000);
	}
	tb.session = 0x5d5d1234U ^ go->nonce;
	wcfg.stream_id = tb.session;
	wcfg.port = (uint16_t)dport;
	wcfg.fmt = tx_fmt == TXP_FMT_IQ8 ? TXS_FMT_IQ8 : TXS_FMT_WORD32;
	wcfg.max_words = tx_fmt == TXP_FMT_IQ8 ? 702 : 351;
	memset(&ck, 0, sizeof(ck)); /* the counts are the run's */
	tx_pkts = tx_words = tx_bad = 0;
	tx_next_status = mono_ns();
	fprintf(stderr, "vrt_sim: tx run %llu: %u MS/s, fmt %u\n", (unsigned long long)tx_runs, tx_rate, tx_fmt);
}

static void handle_tx(const uint8_t *buf, size_t len, const struct sockaddr_storage *from)
{
	const char kind = txp_kind(buf, len);
	const int64_t now = mono_ns();
	struct txp_ak ak = {0};

	if (kind == 'G') {
		struct txp_go go;

		if (txp_go_get(&go, buf, len) != 0 || !cookie_ok(from, go.cookie)) {
			return;
		}
		if (!is_sub(from)) {
			ak.code = TXP_NOT_SUB; /* busy, the same as VRTB for its VRTS; also before it has subscribed */
			send_txak(from, go.nonce, &ak);
			return;
		}
		if (onecore) {
			ak.code = TXP_UNSUPPORTED;
			send_txak(from, go.nonce, &ak);
			return;
		}
		if (go_pending) {
			return; /* the switch of the mode is under way: the board answers when it is done (the retries queue) */
		}
		if (!tx_run) {
			ak.code = txp_go_valid(&go);
			if (ak.code == TXP_OK && (go.flags & TXP_GO_RF) != 0U) {
				ak.code = TXP_RF_REFUSED; /* RF is off, always: nothing is armed */
			}
			if (ak.code == TXP_OK) {
				running = false; /* the receive mode stops */
				restart_at = -1;
				if (go_delay_s > 0) {
					go_pending = true;
					go_at = now_s() + go_delay_s;
					go_saved = go;
					go_from = *from;
					return;
				}
				tx_begin(&go);
			}
		}
		/* a retry of the same TXGO while the run goes on is answered again */
		ak.stream_id = tb.session;
		ak.max_words = tx_fmt == TXP_FMT_IQ8 ? 702 : 351;
		ak.depth = tb.depth;
		ak.group = tb.group;
		send_txak(from, go.nonce, &ak);
	} else if (kind == 'E') {
		struct txp_en en;

		if (txp_en_get(&en, buf, len) != 0 || !cookie_ok(from, en.cookie)) {
			return;
		}
		drain_data(); /* what the host sent before its TXEN is in the data socket's queue: it counts */
		if (!is_sub(from)) {
			ak.code = TXP_NOT_SUB;
		} else if (tx_run && !tx_ended) {
			tx_ended = true;
			tx_end_at = now + 20000000LL; /* a few statuses with the ended flag, then the stream is back */
		}
		send_txak(from, en.nonce, &ak);
	} else if (kind == 'P') {
		struct txp_ping pg;
		uint8_t m[TXP_PO_BYTES];

		if (txp_pg_get(&pg, buf, len) != 0 || !cookie_ok(from, pg.cookie) || !is_sub(from)) {
			return;
		}
		pg.b_ns = (uint64_t)now;
		txp_po_put(m, sizeof(m), &pg);
		send_to(from, m, sizeof(m));
	}
}

static void drain_data(void)
{
	uint8_t buf[2048];
	struct sockaddr_storage from;
	socklen_t fl;
	ssize_t n;

	for (;;) {
		struct txs_wire_pkt pk;
		int64_t now;

		fl = sizeof(from);
		n = recvfrom(dsock, buf, sizeof(buf), MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
		if (n < 0) {
			return;
		}
		if (!tx_run || tx_ended || !is_sub(&from) ||
		    txs_wire_parse(&wcfg, (uint16_t)dport, buf, (size_t)n, &pk) != TXS_WIRE_OK) {
			tx_bad++;
			continue;
		}
		tx_pkts++;
		tx_words += pk.words;
		txck_packet(&ck, tx_fmt, &pk);
		txck_peak(&ck, &pk, tx_fmt);
		now = mono_ns();
		tbm_advance(&tb, now);
		tbm_packet(&tb, now, pk.index, pk.words);
	}
}

static void tx_tick(void)
{
	const int64_t now = mono_ns();
	uint8_t out[TXP_ST_BYTES];
	struct txp_st m;

	if (go_pending && now_s() >= go_at) {
		struct txp_ak ak = {0};

		go_pending = false;
		tx_begin(&go_saved);
		ak.stream_id = tb.session;
		ak.max_words = tx_fmt == TXP_FMT_IQ8 ? 702 : 351;
		ak.depth = tb.depth;
		ak.group = tb.group;
		send_txak(&go_from, go_saved.nonce, &ak);
	}
	if (!tx_run) {
		return;
	}
	if (!tx_ended) {
		tbm_advance(&tb, now);
	}
	if (tx_ended && now >= tx_end_at) {
		tx_finish("TXEN");
		return;
	}
	if (now >= tx_next_status) {
		tbm_status(&tb, now, &m);
		m.seq = tx_seq++;
		if (tx_ended) {
			m.flags |= TXP_ST_ENDED;
			m.flags &= (uint16_t)~TXP_ST_RUNNING;
		}
		txp_st_put(out, sizeof(out), &m);
		send_peer(out, sizeof(out));
		tx_next_status += 250000;
		if (tx_next_status < now) {
			tx_next_status = now + 250000;
		}
	}
}

static void drain_control(void)
{
	uint8_t buf[512];
	struct sockaddr_storage from;
	socklen_t fl;
	ssize_t n;

	for (;;) {
		fl = sizeof(from);
		n = recvfrom(s, buf, sizeof(buf), MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
		if (n < 0) {
			return;
		}
		if (silent()) {
			continue;
		}
		if (n >= 4 && memcmp(buf, "VRT", 3) == 0 && (buf[3] == 'S' || buf[3] == 'T' || buf[3] == 'X')) {
			uint64_t ck = cookie_for(&from, epoch_now());

			if (n == 4 && buf[3] == 'S') {
				reply4(&from, "VRTC", &ck);
			} else if (n != 12 && n != 13) {
				/* malformed: nothing */
			} else if (!cookie_ok(&from, buf + 4)) {
				/* as ctlproto.c: a stale cookie in a VRTS gets a fresh one, VRTT and VRTX nothing */
				if (buf[3] == 'S') {
					reply4(&from, "VRTC", &ck);
				}
			} else if (buf[3] == 'X') {
				if (is_sub(&from)) {
					fprintf(stderr, "vrt_sim: VRTX\n");
					drop_sub();
				}
			} else {
				subscribe(&from, buf[3] == 'T');
			}
		} else if (hdx_mode && txp_kind(buf, (size_t)n) != 0) {
			handle_tx(buf, (size_t)n, &from);
		} else if (n >= 16) {
			handle_cmd(buf, (size_t)n, &from);
		}
	}
}

/* Truncated and malformed datagrams, of several kinds, in between the stream (-j). */
static void send_junk(unsigned kind)
{
	uint8_t b[256];

	memset(b, 0, sizeof(b));
	switch (kind % 8) {
	case 0: /* 3 bytes */
		send_peer("VRT", 3);
		break;
	case 1: /* data header claiming more words than the datagram has */
		put32(b, (1U << 28) | (1U << 26) | (3U << 22) | (2U << 20) | 400U);
		put32(b + 4, STREAM_ID);
		send_peer(b, 40);
		break;
	case 2: /* data of another stream */
		put32(b, (1U << 28) | (1U << 26) | (3U << 22) | (2U << 20) | 14U);
		put32(b + 4, 0x12345678U);
		send_peer(b, 56);
		break;
	case 3: /* a length that is not a whole number of words */
		put32(b, (1U << 28) | (1U << 26) | (3U << 22) | (2U << 20) | 14U);
		send_peer(b, 55);
		break;
	case 4: /* a context of 3 words */
		put32(b, (4U << 28) | 3U);
		put32(b + 4, STREAM_ID);
		put32(b + 8, 0);
		send_peer(b, 12);
		break;
	case 5: /* an acknowledge that says it is longer than it is */
		put32(b, (6U << 28) | (1U << 26) | 60U);
		put32(b + 4, STREAM_ID);
		send_peer(b, 16);
		break;
	case 6: /* "VRTC" with a cookie that is 1 byte */
		send_peer("VRTCx", 5);
		break;
	default: /* noise */
		for (int k = 0; k < 100; k++) {
			b[k] = (uint8_t)(k * 37 + 11);
		}
		b[0] = 0xff;
		send_peer(b, 100);
	}
}

int main(int argc, char **argv)
{
	int port = 4992, opt;
	double die = 0;
	struct sockaddr_in a4 = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	struct sockaddr_in6 a6 = {.sin6_family = AF_INET6, .sin6_addr = IN6ADDR_LOOPBACK_INIT};
	static uint8_t pkts[64][2048];
	struct mmsghdr mm[64];
	struct iovec iov[64];
	double last_ctx = 0;

	while ((opt = getopt(argc, argv, "p:P:d:g:z:t:x:bo:m:w:6C:A:N:jr:D:kE:S:U:QH:OT:W:q:ne:LYBV:F:G:X:IJ:")) != -1) {
		switch (opt) {
		case 'p': port = atoi(optarg); break;
		case 'P': pairs = atoi(optarg); break;
		case 'd': drop_every = atoi(optarg); break;
		case 'g': sscanf(optarg, "%d:%d", &gap_at, &gap_n); break;
		case 'z': sscanf(optarg, "%lf:%lf", &silent_from, &silent_len); break;
		case 't': die = atof(optarg); break;
		case 'x': speed = atof(optarg); break;
		case 'b': held_by_other = true; break;
		case 'o': stolen_at = atof(optarg); break;
		case '6': use6 = true; break;
		case 'C': lose_cmds = atoi(optarg); break;
		case 'Q': no_queries = true; break;
		case 'n': no80 = true; break;
		case 'L': legacy = no80 = true; break;
		case 'Y': probe_yes = true; break;
		case 'B': reboot_no80 = true; break;
		case 'X': fail_rate = (uint32_t)atol(optarg); break;
		case 'I': stale_failed = true; break;
		case 'J': recover_s = atof(optarg); break;
		case 'V': lose_validations = atoi(optarg); break;
		case 'F': refusal_delay_ms = (unsigned)atoi(optarg); break;
		case 'G': answer_delay_ms = (unsigned)atoi(optarg); break;
		case 'e': base_err_code = (uint32_t)strtoul(optarg, NULL, 0); ack_err_code = base_err_code; break;
		case 'H': hdx_mode = true; dport = (unsigned)atoi(optarg); break;
		case 'O': onecore = true; break;
		case 'W': go_delay_s = atof(optarg) / 1000.0; break;
		case 'q': lose_queries = atoi(optarg); break;
		case 'T': depth_pkts = atoi(optarg) > 1 ? atoi(optarg) : 2; break;
		case 'A': lose_acks = atoi(optarg); break;
		case 'N': lose_refusals = atoi(optarg); break;
		case 'j': junk = true; break;
		case 'D': start_delay_s = atof(optarg) / 1000.0; break;
		case 'k': quantize = true; break;
		case 'E': ctx_epoch_off = atoi(optarg); break;
		case 'U': pass_acks = atoi(optarg); break;
		case 'S': silent_freq = (uint64_t)atoll(optarg); break;
		case 'r': rate = (uint32_t)atol(optarg); break;
		case 'm': max_freq = atof(optarg); break;
		case 'w': ctx_freq_off = atof(optarg); break;
		default: return 2;
		}
	}
	a4.sin_port = htons((uint16_t)port);
	a6.sin6_port = htons((uint16_t)port);
	s = socket(use6 ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
	if (s < 0 || (use6 ? bind(s, (struct sockaddr *)&a6, sizeof(a6))
			   : bind(s, (struct sockaddr *)&a4, sizeof(a4))) != 0) {
		perror("vrt_sim: bind");
		return 2;
	}
	{
		int sz = 16 << 20;

		setsockopt(s, SOL_SOCKET, SO_SNDBUF, &sz, sizeof(sz));
	}
	if (hdx_mode) {
		int big = 4 << 20;

		a4.sin_port = htons((uint16_t)dport);
		a6.sin6_port = htons((uint16_t)dport);
		dsock = socket(use6 ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
		setsockopt(dsock, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
		if (dsock < 0 || (use6 ? bind(dsock, (struct sockaddr *)&a6, sizeof(a6))
				       : bind(dsock, (struct sockaddr *)&a4, sizeof(a4))) != 0) {
			perror("vrt_sim: bind (data)");
			return 2;
		}
	}
	t_start = now_s();
	key ^= (uint64_t)getpid() * 0x2545F4914F6CDD1DULL ^ (uint64_t)(t_start * 1e6);
	for (;;) {
		double t = now_s();
		uint64_t due, spp;
		int nb = 0;

		if (die > 0 && t - t_start >= die) {
			fprintf(stderr, "vrt_sim: dying: %lu packets, %lu dropped, %lu skipped\n",
				total_packets, dropped, skipped);
			_exit(0);
		}
		if (silent()) {
			/* a board that went away comes back as after a reboot: defaults, no subscriber */
			drop_sub();
			key = key * 6364136223846793005ULL + 1442695040888963407ULL;
			freq_hz = 2412000000ULL;
			rate = 20000000;
			gain = -1;
			epoch = 0;
			restart_at = -1;
			/* its image after the reboot: the old firmware (-L) is still that; -B comes back without 80 MS/s; else it has
			 * the 4+4 bit mode and the probe */
			no80 = legacy || reboot_no80;
		}
		if (stolen_at >= 0 && t - t_start >= stolen_at) {
			/* another host took the stream (-o S): ours gets VRTB and nothing else */
			stolen_at = -1;
			held_by_other = true;
			drop_sub();
		}
		drain_control();
		if (hdx_mode) {
			drain_data();
			tx_tick();
		}
		if (restart_at >= 0 && now_s() >= restart_at && subscribed && !tx_run && !go_pending) {
			restart_at = -1;
			start_run();
		}
		if (subscribed && t - last_renew > SILENT_S) {
			fprintf(stderr, "vrt_sim: no renewal for 5 s: stopped\n");
			drop_sub();
		}
		if (!running || silent()) {
			if (!tx_run) {
				usleep(2000); /* a transmit run polls, as tx_fake does: its statuses and flips are due every 250 us */
			}
			continue;
		}
		if (t - last_ctx >= 1.0) {
			send_context();
			last_ctx = t;
		}
		if (run_failed) {
			if (recover_s > 0 && now_s() - run_start >= recover_s) {
				/* the run starts after all (the same epoch): its normal context, then data, from a new sample index */
				run_failed = false;
				idx0 = (uint64_t)((now_s() - t_start) * rate);
				run_start = now_s();
				sent_in_run = 0;
				fprintf(stderr, "vrt_sim: the failed run starts after all: freq %llu rate %u\n", (unsigned long long)freq_hz, rate);
				send_context();
				last_ctx = t;
				continue;
			}
			usleep(2000); /* the ring gave up: nothing but the context, once a second, until the settings change */
			continue;
		}
		spp = four_bit() ? 2 * (uint64_t)pairs : (uint64_t)pairs; /* samples in a packet: the same bytes at 4 bit */
		due = (uint64_t)((t - run_start) * rate * speed / (double)spp);
		if (sent_in_run >= due) {
			usleep(50);
			continue;
		}
		while (sent_in_run < due && nb < 64) {
			uint64_t seq = sent_in_run++;
			uint64_t n = idx0 + seq * spp;
			uint64_t sec = n / rate, ps = (n % rate) * (1000000000000ULL / rate);
			uint8_t *b = pkts[nb];
			bool skip = false;

			if (gap_at >= 0 && !gap_started && t - run_start >= gap_at && gap_n > 0) {
				gap_started = true;
				gap_left = gap_n;
			}
			if (gap_left > 0) {
				gap_left--;
				skipped++;
				skip = true;
			} else if (drop_every != 0 && seq % (uint64_t)drop_every == (uint64_t)drop_every - 1U) {
				dropped++;
				skip = true;
			}
			if (!skip) {
				put32(b, (1U << 28) | (1U << 26) | (3U << 22) | (2U << 20) |
						 ((uint32_t)(count & 15U) << 16) |
						 (uint32_t)((20 + 2 * pairs + 4) / 4));
				put32(b + 4, STREAM_ID);
				put32(b + 8, (uint32_t)sec);
				put32(b + 12, (uint32_t)(ps >> 32));
				put32(b + 16, (uint32_t)ps);
				if (four_bit()) {
					for (uint64_t k = 0; k < spp; k++) {
						b[20 + k] = (uint8_t)(n + k);
					}
				} else {
					for (int k = 0; k < pairs; k++) {
						uint64_t m = n + (uint64_t)k;

						b[20 + 2 * k] = (uint8_t)m;
						b[21 + 2 * k] = (uint8_t)(m >> 8);
					}
				}
				put32(b + 20 + 2 * pairs, (1U << 30) | (1U << 28) | (1U << 25) | (1U << 24));
				iov[nb].iov_base = b;
				iov[nb].iov_len = (size_t)(24 + 2 * pairs);
				memset(&mm[nb].msg_hdr, 0, sizeof(mm[nb].msg_hdr));
				mm[nb].msg_hdr.msg_iov = &iov[nb];
				mm[nb].msg_hdr.msg_iovlen = 1;
				mm[nb].msg_hdr.msg_name = &peer;
				mm[nb].msg_hdr.msg_namelen = peer_len;
				nb++;
				total_packets++;
			}
			count++;
		}
		{
			static unsigned jc;

			if (junk && nb > 0 && (++jc % 40U) == 0U) {
				send_junk(jc / 40U);
			}
		}
		for (int off = 0; off < nb;) {
			int r = sendmmsg(s, mm + off, (unsigned)(nb - off), 0);

			if (r < 0) {
				if (errno == EINTR || errno == EAGAIN || errno == ENOBUFS) {
					usleep(20);
					continue;
				}
				break; /* the peer is gone: its renewals stop and so do we */
			}
			off += r;
		}
	}
}
