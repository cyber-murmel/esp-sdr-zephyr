// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * vrt_udp: receive the ESP32-S31's VITA 49.2 stream over UDP and write it as raw cs8.
 *
 *   vrt_udp <board address or name> [-p port] [-r samples/s] [-f Hz] [-g gain|auto] [-t seconds]
 *                                   [-o file|-] [-b MiB] [-T] [-z] [-q] [--raw]
 *
 * The items of the data packets are what the context packets' payload format says (CIF0 bit 15): 8 bit (int8 I,Q
 * pairs, 2 bytes a sample) at every rate but 80 MS/s, where the board sends 4 bit items (one byte a sample, I in the
 * high nibble and Q in the low one, each signed 4 bit). The output is int8 I,Q pairs in both cases (a 4 bit item
 * sign extended and times 16: the full scale of cs8 as the 8 bit items have it); --raw writes the packets' sample
 * bytes as they are (4 bit items: one byte a sample), for a reader that wants the board's own format. Counting and
 * the loss accounting are in samples, whatever their size.
 *
 * A run that does not start (the board's ring gave up: a context of the run with the Valid Data indicator of its state and event
 * word enabled and clear, once a second, and no data) is warned of once per epoch; it is no stream, nothing is counted from it.
 * The trailer's over-range indicator is never set at 80 MS/s (a value beyond the 4 bit window wraps): "overrange packets"
 * of the summary says nothing about clipping there.
 * At 8 bit items the flag is checked against the samples ("overrange N (false A, missed B)"): "false" counts packets
 * flagged with no 0x7f or 0x80 byte (always a board bug), "missed" those with such a byte and no flag (a bug with the
 * board's PIE scan, expected with its strided fallback).
 *
 * -z asks for IPv6 packets with a zero UDP checksum (UDP_NO_CHECK6_RX), if the board is built for it.
 *
 * IPv6 first: names and literals are tried AAAA (link-local first) before A, and the family used
 * is printed. A link-local address needs its scope: fe80::1234%eth0.
 *
 * The subscription (the board streams only to a host that has shown it can receive): "VRTS", the
 * board's "VRTC" + cookie, "VRTS" + cookie every 0.25 s, "VRTK" when it subscribes, "VRTB" when
 * another host has the stream (exit 3; -T takes it over with "VRTT"), "VRTX" + cookie at the end.
 * Settings (-r -f -g) go as a VITA 49.2 command packet once subscribed, repeated until the board
 * acknowledges (five tries, then exit 4). Counting starts when they are in force.
 *
 * Every packet is checked (counter, stream ID, time against the sample index, trailer). Interleaved
 * int8 I,Q go to the file, or to stdout with "-o -". A gap is filled with zeros so that time stays
 * continuous. Status goes to stderr. Exit status 0 only when nothing was lost: nothing missing on
 * the network (counter), nothing the board dropped (sample loss flag) or restarted, no kernel
 * drop (SO_RXQ_OVFL), no write error, no overflow of the writer's ring, the capture as long as -t
 * asked for, the board never silent for 5 s.
 *
 * Build, from the workspace root (gcc and libvrt's sources, no root, no other library):
 *   gcc -O2 -Wall -pthread -o vrt_udp esp-sdr-zephyr/apps/vrt_49_2/tools/vrt_udp.c \
 *       -Imodules/lib/libvrt/include -Imodules/lib/libvrt/src modules/lib/libvrt/src/vrt_*.c \
 *       modules/lib/libvrt/src/timestamp_to_calendar.c
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <getopt.h>
#include <netdb.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>

#include <vrt/vrt_init.h>
#include <vrt/vrt_read.h>
#include <vrt/vrt_types.h>
#include <vrt/vrt_util.h>
#include <vrt/vrt_words.h>
#include <vrt/vrt_write.h>

#include "vrt_unpack.h"

#ifndef SO_RXQ_OVFL
#define SO_RXQ_OVFL 40
#endif

#define STREAM_ID 0x5d5d0001U
#define BATCH     64
#define PKT_MAX   2048
#define SLOT_DATA 1536
#define MAX_FILL_S 5

struct slot {
	uint32_t len;   /* sample bytes, 0 for a gap */
	uint32_t bits;  /* bits per item of the sample bytes (8, or 4 for one byte a sample) */
	uint64_t zeros; /* bytes of zeros, for a gap */
	uint8_t data[SLOT_DATA];
};

static struct slot *ring;
static size_t ring_n;
static _Atomic size_t head, tail;

static struct {
	_Atomic uint64_t packets, bytes, context, other, bad, pkts_lost, board_loss_pkts;
	_Atomic uint64_t board_loss_samples, net_loss_samples, overrange, kernel_drops, over_false, over_missed;
	_Atomic uint64_t late, writer_drops, filled, samples, wr_bytes, resyncs, write_err;
} st;

static _Atomic bool stop, counting, subscribed, busy, acked, silent;
static _Atomic uint64_t cookie_a;
static _Atomic bool have_cookie;
static _Atomic int64_t last_pkt_us;
static double want_rate;
static int sock = -1;
static _Atomic double rate_a;
static bool quiet;
static bool raw_out; /* --raw: the packets' sample bytes as they are */
static _Atomic unsigned item_bits = 8; /* bits per item of the data in force: 8, 4, or 0 (a layout not decoded) */
static int out_fd = -1;
static bool out_stdout;

static void on_sig(int socket_fd)
{
	(void)socket_fd;
	atomic_store(&stop, true);
}

static double now_s(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec + (double)time.tv_nsec * 1e-9;
}

static void eprint(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void eprint(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

/* ---- writer thread ---- */

static uint8_t writer_zeros[65536];
static uint8_t writer_acc[262144];

/* A reader that does not read: wait, but not forever once stopped. True: give up. */
static bool wait_writable(int64_t *give_up)
{
	struct pollfd poll_fd = {.fd = out_fd, .events = POLLOUT};

	if (atomic_load(&stop)) {
		if (*give_up == 0) {
			*give_up = (int64_t)(now_s() * 1000) + 2000;
		} else if ((int64_t)(now_s() * 1000) > *give_up) {
			return true;
		}
	}
	poll(&poll_fd, 1, 100);
	return false;
}

static int write_all(const uint8_t *bytes, size_t count)
{
	int64_t give_up = 0;

	while (count > 0) {
		ssize_t words = write(out_fd, bytes, count);

		if (words < 0) {
			if (errno == EINTR) {
				continue;
			}
			if (errno == EAGAIN && !wait_writable(&give_up)) {
				continue;
			}
			atomic_fetch_add(&st.write_err, 1);
			return -1;
		}
		bytes += words;
		count -= (size_t)words;
		atomic_fetch_add(&st.wr_bytes, (uint64_t)words);
	}
	return 0;
}

/* Write out what the accumulator holds; a failed write stops the capture. */
static void flush_acc(size_t *fill)
{
	if (*fill != 0 && write_all(writer_acc, *fill) != 0) {
		atomic_store(&stop, true);
	}
	*fill = 0;
}

static void write_zero_gap(uint64_t bytes)
{
	while (bytes > 0) {
		size_t count = bytes < sizeof(writer_zeros) ? (size_t)bytes : sizeof(writer_zeros);

		if (write_all(writer_zeros, count) != 0) {
			atomic_store(&stop, true);
			break;
		}
		bytes -= count;
	}
}

static void accumulate(const struct slot *slot, size_t *fill)
{
	/* 4 bit items become int8 pairs (twice the bytes), unless --raw */
	bool unpack = slot->bits == 4U && !raw_out;
	size_t out_len = unpack ? 2U * slot->len : slot->len;

	if (*fill + out_len > sizeof(writer_acc)) {
		flush_acc(fill);
	}
	if (unpack) {
		vrt_unpack4(slot->data, slot->len, writer_acc + *fill);
	} else {
		memcpy(writer_acc + *fill, slot->data, slot->len);
	}
	*fill += out_len;
}

static void write_slot(const struct slot *slot, size_t *fill)
{
	if (slot->len != 0) {
		accumulate(slot, fill);
		return;
	}
	flush_acc(fill);
	write_zero_gap(slot->zeros);
}

static void *writer(void *arg)
{
	size_t fill = 0;

	(void)arg;
	for (;;) {
		size_t tail_bytes = atomic_load_explicit(&tail, memory_order_relaxed);
		size_t head_bytes = atomic_load_explicit(&head, memory_order_acquire);

		if (tail_bytes == head_bytes) {
			if (out_fd >= 0) {
				flush_acc(&fill);
			}
			if (atomic_load(&stop) && atomic_load_explicit(&head, memory_order_acquire) == tail_bytes) {
				break;
			}
			nanosleep(&(struct timespec){0, 200000}, NULL);
			continue;
		}
		if (out_fd >= 0) {
			write_slot(&ring[tail_bytes % ring_n], &fill);
		}
		atomic_store_explicit(&tail, tail_bytes + 1, memory_order_release);
	}
	return NULL;
}

/* A slot for the receiver to fill, or NULL when the writer is behind. */
static struct slot *slot_get(void)
{
	size_t head_bytes = atomic_load_explicit(&head, memory_order_relaxed);

	if (head_bytes - atomic_load_explicit(&tail, memory_order_acquire) >= ring_n) {
		return NULL;
	}
	return &ring[head_bytes % ring_n];
}

static void slot_put(void)
{
	atomic_store_explicit(&head, atomic_load_explicit(&head, memory_order_relaxed) + 1,
			      memory_order_release);
}

static void put_gap(uint64_t samples, unsigned bits)
{
	/* a gap is however many slots of one: the count is a 64 bit number; zero bytes as the output has per sample */
	struct slot *slot = slot_get();

	if (slot == NULL) {
		atomic_fetch_add(&st.writer_drops, 1);
		return;
	}
	slot->len = 0;
	slot->zeros = samples * (raw_out ? vrt_sample_bytes(bits) : 2U);
	slot_put();
}

/* ---- receive ---- */

static inline uint32_t be32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

struct rxstate {
	bool have_count, have_index;
	uint8_t last_count;
	uint64_t next_index;
	uint64_t last_kernel;
	bool kernel_seen;
	double rate;
	unsigned bits;
};

#define RENEW_S 0.25

static bool settings_wanted, want_freq_set, want_gain_set;
static double want_freq, want_gain;
static _Atomic bool ctx_ok, have_ack_epoch, ctx_has_epoch;
static _Atomic int ack_epoch;
static _Atomic int64_t counting_ms;

static void update_counting(void)
{
	double reference = atomic_load(&rate_a);

	if (atomic_load(&counting) || reference <= 0) {
		return;
	}
	if (!settings_wanted || atomic_load(&ctx_ok)) {
		atomic_store(&counting_ms, (int64_t)(now_s() * 1000));
		atomic_store(&last_pkt_us, (int64_t)(now_s() * 1000));
		atomic_store(&counting, true);
	}
}

static void handle_context(const uint8_t *buf, size_t len)
{
	uint32_t words[128];
	struct vrt_packet packet;

	if (len % 4 != 0 || len / 4 > 128) {
		atomic_fetch_add(&st.bad, 1);
		return;
	}
	memcpy(words, buf, len);
	vrt_from_big_endian(words, (int32_t)(len / 4));
	vrt_init_packet(&packet);
	if (vrt_read_packet(words, (int32_t)(len / 4), &packet, true) < 0) {
		atomic_fetch_add(&st.bad, 1);
		return;
	}
	atomic_store(&subscribed, true);
	{
		const struct vrt_state_and_event *sev = &packet.if_context.state_and_event_indicators;
		static int failed_epoch = -1; /* the receive thread's own: the epoch of the failed run that was warned of */

		if (packet.if_context.has.state_and_event_indicators && sev->has.valid_data && !sev->valid_data) {
			/* the board's ring gave up starting this run: its context says so (Valid Data enabled and clear, a state word
			 * of 0x40000000 | epoch) and no data follows, until other settings, another subscriber or the mode change */
			if (failed_epoch != (int)sev->user_defined) {
				failed_epoch = sev->user_defined;
				eprint("vrt_udp: WARNING: the board says that its run of epoch %u (rate %.0f S/s, rf %.0f Hz) does not start: "
				       "its context has the Valid Data indicator enabled and clear, no data follows; set other settings\n",
				       (unsigned)sev->user_defined, packet.if_context.sample_rate, packet.if_context.rf_reference_frequency);
			}
			return; /* not the context of a stream (not counted in st.context): its rate and epoch are not in force */
		}
		failed_epoch = -1; /* any other context ends the failed run: the next one is warned of again */
	}
	atomic_fetch_add(&st.context, 1);
	if (packet.if_context.has.state_and_event_indicators) {
		atomic_store(&ctx_has_epoch, true);
	}
	if (packet.if_context.has.sample_rate && packet.if_context.sample_rate > 0) {
		double reference = packet.if_context.sample_rate;
		unsigned bits = 8; /* a context without the payload format: 8 bit items, as the board's before 80 MS/s */

		if (packet.if_context.has.data_packet_payload_format) {
			const struct vrt_data_packet_payload_format *format = &packet.if_context.data_packet_payload_format;

			bits = vrt_item_bits((unsigned)format->packing_method, (unsigned)format->real_or_complex,
					     (unsigned)format->data_item_format, format->item_packing_field_size, format->data_item_size,
					     (unsigned)(format->sample_component_repeat || format->event_tag_size != 0U ||
							format->channel_tag_size != 0U),
					     0U /* the fraction size: libvrt's reader refuses a word that has one */);
			if (bits == 0U && bits != atomic_load(&item_bits)) {
				eprint("vrt_udp: the payload format (item sizes %u/%u) is not 8 or 4 bit complex items: "
				       "its data is not decoded\n", format->item_packing_field_size, format->data_item_size);
			}
		}
		if (reference != atomic_load(&rate_a) || bits != atomic_load(&item_bits)) {
			eprint("vrt_udp: context: rf %.0f Hz, rate %.0f S/s, bandwidth %.0f Hz, %u bit items\n",
			       packet.if_context.rf_reference_frequency, reference, packet.if_context.bandwidth, bits);
		}
		atomic_store(&item_bits, bits);
		atomic_store(&rate_a, reference);
		if (atomic_load(&acked)) {
			/* a context after the acknowledge: the new run's (or the same one, if nothing changed),
			 * and it must show all of what was asked for
			 */
			bool has_ep = packet.if_context.has.state_and_event_indicators;
			bool accepted = (want_rate == 0 || reference == want_rate) &&
				  (!want_freq_set || (packet.if_context.has.rf_reference_frequency &&
						      fabs(packet.if_context.rf_reference_frequency - want_freq) < 100000.0)) &&
				  (!want_gain_set || (packet.if_context.has.gain && packet.if_context.gain.stage1 == (float)want_gain));

			if (has_ep) {
				/* the board numbers its settings: this run is the one that was asked for when its
				 * epoch is the acknowledged one (the tolerance above is for a board without)
				 */
				accepted = atomic_load(&have_ack_epoch) &&
				     packet.if_context.state_and_event_indicators.user_defined == atomic_load(&ack_epoch);
			}
			atomic_store(&ctx_ok, accepted);
		}
		update_counting();
	}
}

static _Atomic bool refused;

static void handle_ack(const uint8_t *buf, size_t len)
{
	uint32_t words[128];
	struct vrt_packet packet;
	struct vrt_command command;

	if (len % 4 != 0 || len / 4 > 128) {
		return;
	}
	memcpy(words, buf, len);
	vrt_from_big_endian(words, (int32_t)(len / 4));
	vrt_init_packet(&packet);
	vrt_init_command(&command);
	packet.command = &command;
	if (vrt_read_packet(words, (int32_t)(len / 4), &packet, true) < 0) {
		return;
	}
	if (command.cam.query_state) {
		/* the state after the command, with the epoch of the settings */
		if (packet.if_context.has.state_and_event_indicators) {
			atomic_store(&ack_epoch, packet.if_context.state_and_event_indicators.user_defined);
			atomic_store(&have_ack_epoch, true);
			atomic_store(&ctx_ok, false);
		}
		return;
	}
	if (!command.cam.execution) {
		return;
	}
	if (command.cam.errors || !command.cam.scheduled_or_executed) {
		eprint("vrt_udp: the board did not execute the command (executed %d, errors %d: frequency %d, gain %d, "
		       "rate %d, format %d)\n",
		       command.cam.scheduled_or_executed, command.cam.errors, command.errors.has.rf_reference_frequency,
		       command.errors.has.gain, command.errors.has.sample_rate, command.errors.has.data_packet_payload_format);
		atomic_store(&refused, true);
	} else {
		eprint("vrt_udp: the board executed the command\n");
		atomic_store(&acked, true);
		atomic_store(&ctx_ok, false);
	}
}

/* The fields of a data packet that the capture needs. */
struct data_pkt {
	uint32_t sec;
	uint64_t picoseconds;
	unsigned int count; /* the 4 bit packet counter */
	bool loss, over;    /* the trailer's board-loss and over-range flags, both enabled and set */
	const uint8_t *body;
	size_t body_len;
};

/* False: not a packet of the stream (counted as bad). */
static bool parse_data(const uint8_t *bytes, size_t len, struct data_pkt *pkt)
{
	uint32_t first_word = be32(bytes);
	size_t i = 4;
	bool trailer = (first_word >> 26) & 1U;
	unsigned int tsi = (first_word >> 22) & 3U, tsf = (first_word >> 20) & 3U;
	uint32_t sid, time_cycles;

	pkt->sec = 0;
	pkt->picoseconds = 0;
	pkt->count = (first_word >> 16) & 15U;
	if ((first_word & 0xffffU) * 4U != len || len < 28) {
		atomic_fetch_add(&st.bad, 1);
		return false;
	}
	sid = be32(bytes + i);
	i += 4;
	if ((first_word >> 27) & 1U) {
		i += 8;
	}
	if (tsi != 0) {
		pkt->sec = be32(bytes + i);
		i += 4;
	}
	if (tsf != 0) {
		pkt->picoseconds = (uint64_t)be32(bytes + i) << 32 | be32(bytes + i + 4);
		i += 8;
	}
	if (sid != STREAM_ID || tsi == 0 || tsf != 2 || !trailer || i + 4 > len) {
		atomic_fetch_add(&st.bad, 1);
		return false;
	}
	pkt->body = bytes + i;
	pkt->body_len = len - i - 4;
	time_cycles = be32(bytes + len - 4);
	pkt->loss = (time_cycles >> 12) & 1U && (time_cycles >> 24) & 1U;
	pkt->over = (time_cycles >> 13) & 1U && (time_cycles >> 25) & 1U;
	return true;
}

/* The over-range flag against the samples: 0x7f or 0x80 is a clipped 8 bit item. */
static void count_overrange(const struct data_pkt *pkt, unsigned bits)
{
	if (pkt->over) {
		atomic_fetch_add(&st.overrange, 1);
	}
	if (bits == 8U) {
		bool clip = memchr(pkt->body, 0x7f, pkt->body_len) != NULL ||
			    memchr(pkt->body, 0x80, pkt->body_len) != NULL;

		if (pkt->over && !clip) {
			atomic_fetch_add(&st.over_false, 1);
		} else if (!pkt->over && clip) {
			atomic_fetch_add(&st.over_missed, 1);
		}
	}
}

static uint64_t sample_index(const struct data_pkt *pkt, double reference)
{
	return (uint64_t)pkt->sec * (uint64_t)reference +
	       (uint64_t)(((unsigned __int128)pkt->picoseconds * (uint64_t)reference + 500000000000ULL) /
			  1000000000000ULL);
}

static void track_count(struct rxstate *rx_state, unsigned int count)
{
	if (rx_state->have_count && ((count - rx_state->last_count) & 15U) != 1U) {
		/* the counter is the network's: missing packets (up to 15 told apart) */
		atomic_fetch_add(&st.pkts_lost, ((count - rx_state->last_count - 1U) & 15U) ? (count - rx_state->last_count - 1U) & 15U : 16U);
	}
	rx_state->last_count = (uint8_t)count;
	rx_state->have_count = true;
}

static void note_gap(uint64_t gap, bool loss, double reference, unsigned bits)
{
	if (loss) {
		atomic_fetch_add(&st.board_loss_samples, gap);
	} else {
		atomic_fetch_add(&st.net_loss_samples, gap);
	}
	if (gap <= (uint64_t)reference * MAX_FILL_S) {
		put_gap(gap, bits);
		atomic_fetch_add(&st.filled, gap);
	}
}

/* Compare the packet's place on the time axis with the expected one. False: a late packet, drop it. */
static bool track_index(struct rxstate *rx_state, uint64_t idx, size_t samples, bool loss, double reference,
			unsigned bits)
{
	if (!rx_state->have_index || idx == rx_state->next_index) {
		return true;
	}
	if (idx > rx_state->next_index) {
		note_gap(idx - rx_state->next_index, loss, reference, bits);
		return true;
	}
	if (rx_state->next_index - idx > samples * 4U) {
		/* the time went back by more than a few packets: the board restarted or
		 * the stream was retuned; the time axis starts again, and that is a loss
		 */
		atomic_fetch_add(&st.resyncs, 1);
		return true;
	}
	/* behind: a repeat or reordered packet, its samples are in already */
	atomic_fetch_add(&st.late, 1);
	return false;
}

static void handle_data(struct rxstate *rx_state, const uint8_t *bytes, size_t len)
{
	struct data_pkt pkt;
	double reference = atomic_load(&rate_a);
	unsigned bits = atomic_load(&item_bits);
	uint64_t idx;
	size_t samples;
	struct slot *slot;

	if (!atomic_load(&counting)) {
		/* before the settings are in force: not the capture */
		rx_state->have_index = rx_state->have_count = false;
		return;
	}
	if (!parse_data(bytes, len, &pkt)) {
		return;
	}
	if (reference <= 0 || bits == 0U || pkt.body_len == 0 || pkt.body_len % 4 != 0 || pkt.body_len > SLOT_DATA) {
		/* before the first context packet: not counted */
		if (reference > 0) {
			atomic_fetch_add(&st.bad, 1);
		}
		return;
	}
	atomic_store(&last_pkt_us, (int64_t)(now_s() * 1000));
	samples = vrt_body_samples(pkt.body_len, bits);
	if (rx_state->have_index && (reference != rx_state->rate || bits != rx_state->bits)) {
		/* a new rate inside the capture (another host or the board's shell changed it): a new time
		 * axis, and a restart of the capture
		 */
		atomic_fetch_add(&st.resyncs, 1);
		rx_state->have_index = rx_state->have_count = false;
	}
	rx_state->rate = reference;
	rx_state->bits = bits;
	atomic_fetch_add(&st.packets, 1);
	atomic_fetch_add(&st.bytes, len);
	count_overrange(&pkt, bits);
	idx = sample_index(&pkt, reference);
	track_count(rx_state, pkt.count);
	if (pkt.loss && rx_state->have_index) {
		/* a flag on the first packet of the capture or of a new time axis (a new rate, or a run the
		 * settings restarted) is about samples before it, not a loss of this capture
		 */
		atomic_fetch_add(&st.board_loss_pkts, 1);
	}
	if (!track_index(rx_state, idx, samples, pkt.loss, reference, bits)) {
		return;
	}
	rx_state->next_index = idx + samples;
	rx_state->have_index = true;
	atomic_fetch_add(&st.samples, samples);
	slot = slot_get();
	if (slot == NULL) {
		atomic_fetch_add(&st.writer_drops, 1);
		/* the writer is behind: these samples are not in the file; the time does not move on, so
		 * that the next packet that fits is filled up to with zeros
		 */
		rx_state->next_index = idx;
		return;
	}
	slot->len = (uint32_t)pkt.body_len;
	slot->bits = bits;
	memcpy(slot->data, pkt.body, pkt.body_len);
	slot_put();
}

static uint8_t rx_bufs[BATCH][PKT_MAX];
static char rx_ctrl[BATCH][64];

/* The rise of the kernel's receive queue drop counter (SO_RXQ_OVFL) is what was lost. */
static void note_kernel_drops(struct rxstate *rx_state, struct msghdr *hdr)
{
	for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(hdr); cmsg != NULL; cmsg = CMSG_NXTHDR(hdr, cmsg)) {
		uint32_t total;

		if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SO_RXQ_OVFL) {
			continue;
		}
		memcpy(&total, CMSG_DATA(cmsg), 4);
		/* a count since the socket opened: the rise is what was lost */
		if (rx_state->kernel_seen) {
			atomic_fetch_add(&st.kernel_drops, (uint32_t)(total - rx_state->last_kernel));
		}
		rx_state->last_kernel = total;
		rx_state->kernel_seen = true;
	}
}

/* The board's subscription messages (a data packet never starts 'V'). True: it was one. */
static bool handle_sub_message(const uint8_t *bytes, size_t len)
{
	if (len < 4 || memcmp(bytes, "VRT", 3) != 0) {
		return false;
	}
	if (bytes[3] == 'C' && len == 12) {
		uint64_t cookie;

		memcpy(&cookie, bytes + 4, 8);
		atomic_store(&cookie_a, cookie);
		atomic_store(&have_cookie, true);
	} else if (bytes[3] == 'K') {
		atomic_store(&subscribed, true);
	} else if (bytes[3] == 'B') {
		atomic_store(&busy, true);
	}
	return true;
}

static void receive_one(struct rxstate *rx_state, struct mmsghdr *message, const uint8_t *bytes)
{
	size_t len = message->msg_len;

	note_kernel_drops(rx_state, &message->msg_hdr);
	if (handle_sub_message(bytes, len)) {
		return;
	}
	if (len < 4 || (message->msg_hdr.msg_flags & MSG_TRUNC)) {
		atomic_fetch_add(&st.bad, 1);
		return;
	}
	switch (bytes[0] >> 4) {
	case 1:
	case 0:
		handle_data(rx_state, bytes, len);
		break;
	case 4:
	case 5:
		handle_context(bytes, len);
		break;
	case 6:
		handle_ack(bytes, len);
		break;
	default:
		atomic_fetch_add(&st.other, 1);
	}
}

static void *receiver(void *arg)
{
	struct mmsghdr message[BATCH];
	struct iovec iov[BATCH];
	struct rxstate rx_state = {0};

	(void)arg;
	/* SO_RXQ_OVFL counts from the socket's first datagram: its baseline is 0 */
	rx_state.kernel_seen = true;
	rx_state.last_kernel = 0;
	for (int k = 0; k < BATCH; k++) {
		iov[k].iov_base = rx_bufs[k];
		iov[k].iov_len = PKT_MAX;
	}
	while (!atomic_load(&stop)) {
		int count;

		for (int k = 0; k < BATCH; k++) {
			memset(&message[k].msg_hdr, 0, sizeof(message[k].msg_hdr));
			message[k].msg_hdr.msg_iov = &iov[k];
			message[k].msg_hdr.msg_iovlen = 1;
			message[k].msg_hdr.msg_control = rx_ctrl[k];
			message[k].msg_hdr.msg_controllen = sizeof(rx_ctrl[k]);
		}
		count = recvmmsg(sock, message, BATCH, MSG_WAITFORONE, NULL);
		if (count < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == ECONNREFUSED) {
				continue;
			}
			eprint("vrt_udp: recvmmsg: %s\n", strerror(errno));
			atomic_store(&stop, true);
			break;
		}
		for (int k = 0; k < count; k++) {
			receive_one(&rx_state, &message[k], rx_bufs[k]);
		}
	}
	return NULL;
}

/* ---- control ---- */

static void send_cmd(double freq, bool has_freq, double gain, bool has_gain, double rate_req,
		     bool has_rate)
{
	static uint32_t msg_id = 1;
	uint32_t buf[64];
	struct vrt_packet packet;
	struct vrt_command command;
	int32_t width;

	vrt_init_packet(&packet);
	vrt_init_command(&command);
	packet.command = &command;
	packet.header.packet_type = VRT_PT_COMMAND;
	packet.fields.stream_id = STREAM_ID;
	command.message_id = msg_id++;
	command.cam.action_mode = VRT_AM_EXECUTE;
	command.cam.execution = true;
	/* ask for the error words: a refusal says which setting, and cannot pass for an execution */
	command.cam.errors = true;
	/* and the state after it, in a second acknowledge: the epoch of the settings now */
	command.cam.query_state = true;
	if (has_freq) {
		packet.if_context.has.rf_reference_frequency = true;
		packet.if_context.rf_reference_frequency = freq;
	}
	if (has_gain) {
		packet.if_context.has.gain = true;
		packet.if_context.gain.stage1 = (float)gain;
	}
	if (has_rate) {
		packet.if_context.has.sample_rate = true;
		packet.if_context.sample_rate = rate_req;
	}
	packet.header.packet_size = (uint16_t)vrt_words_packet(&packet);
	width = vrt_write_packet(&packet, buf, 64, true);
	if (width < 0) {
		eprint("vrt_udp: cannot encode the command (%d)\n", width);
		return;
	}
	vrt_to_big_endian(buf, width);
	if (send(sock, buf, (size_t)width * 4U, 0) < 0 && errno != ECONNREFUSED) {
		eprint("vrt_udp: send: %s\n", strerror(errno));
	}
}

static bool zero_csum;

static void send_sub(bool takeover)
{
	uint8_t byte[13];

	memcpy(byte, takeover && atomic_load(&have_cookie) ? "VRTT" : "VRTS", 4);
	if (!atomic_load(&have_cookie)) {
		(void)send(sock, byte, 4, 0);
		return;
	}
	{
		uint64_t cookie = atomic_load(&cookie_a);

		memcpy(byte + 4, &cookie, 8);
	}
	byte[12] = zero_csum ? 1 : 0;
	(void)send(sock, byte, zero_csum ? 13 : 12, 0);
}

static void usage(void)
{
	eprint("usage: vrt_udp <board address> [-p port] [-r samples/s] [-f Hz] [-g gain|auto]\n"
	       "                [-t seconds] [-o file|-] [-b MiB] [-T] [-z] [-q] [--raw]\n"
	       "  output: int8 I,Q pairs; --raw: the sample bytes of the packets (80 MS/s: one byte a sample, I high nibble)\n");
}

/* IPv6 first, link-local before the rest, then IPv4. */
static int connect_first(const char *host, const char *port)
{
	struct addrinfo hints = {.ai_socktype = SOCK_DGRAM}, *ai, *a;
	int ret = getaddrinfo(host, port, &hints, &ai), socket_fd = -1;

	if (ret != 0) {
		eprint("vrt_udp: %s: %s\n", host, gai_strerror(ret));
		return -1;
	}
	for (int pass = 0; pass < 3 && socket_fd < 0; pass++) {
		for (a = ai; a != NULL && socket_fd < 0; a = a->ai_next) {
			bool ipv6 = a->ai_family == AF_INET6;
			bool linked = ipv6 && ((struct sockaddr_in6 *)a->ai_addr)->sin6_addr.s6_addr[0] == 0xfe &&
				  (((struct sockaddr_in6 *)a->ai_addr)->sin6_addr.s6_addr[1] & 0xc0) == 0x80;

			if ((pass == 0 && !linked) || (pass == 1 && (!ipv6 || linked)) || (pass == 2 && ipv6)) {
				continue;
			}
			socket_fd = socket(a->ai_family, SOCK_DGRAM, 0);
			if (socket_fd >= 0 && connect(socket_fd, a->ai_addr, a->ai_addrlen) != 0) {
				close(socket_fd);
				socket_fd = -1;
			}
			if (socket_fd >= 0) {
				char text[INET6_ADDRSTRLEN];
				void *addr = ipv6 ? (void *)&((struct sockaddr_in6 *)a->ai_addr)->sin6_addr
						: (void *)&((struct sockaddr_in *)a->ai_addr)->sin_addr;

				inet_ntop(a->ai_family, addr, text, sizeof(text));
				eprint("vrt_udp: using IPv%d, %s\n", ipv6 ? 6 : 4, text);
			}
		}
	}
	freeaddrinfo(ai);
	if (socket_fd < 0) {
		eprint("vrt_udp: %s: no address to connect to\n", host);
	}
	return socket_fd;
}

struct args {
	const char *host, *outname, *port;
	double freq, gain, rate_req, secs;
	bool has_freq, has_gain, has_rate, takeover;
	size_t ring_mib;
};

/* 0, or the exit status of a bad command line. */
static int parse_args(int argc, char **argv, struct args *args)
{
	static const struct option longopts[] = {{"raw", no_argument, NULL, 'W'}, {0, 0, 0, 0}};
	int opt;

	*args = (struct args){.port = "4992", .ring_mib = 64};
	while ((opt = getopt_long(argc, argv, "p:r:f:g:t:o:b:Tzqh", longopts, NULL)) != -1) {
		switch (opt) {
		case 'W': raw_out = true; break;
		case 'p': args->port = optarg; break;
		case 'r': args->rate_req = atof(optarg); args->has_rate = true; break;
		case 'f': args->freq = atof(optarg); args->has_freq = true; break;
		case 'g': args->gain = strcmp(optarg, "auto") == 0 ? -1.0 : atof(optarg); args->has_gain = true; break;
		case 't': args->secs = atof(optarg); break;
		case 'o': args->outname = optarg; break;
		case 'b': args->ring_mib = (size_t)atol(optarg); break;
		case 'T': args->takeover = true; break;
		case 'z': zero_csum = true; break;
		case 'q': quiet = true; break;
		default: usage(); return 2;
		}
	}
	if (optind >= argc) {
		usage();
		return 2;
	}
	args->host = argv[optind];
	return 0;
}

static void tune_socket(void)
{
	int one = 1, rcv = 0;
	socklen_t optlen = sizeof(rcv);

	/* as much receive buffer as the system grants: 128 MiB down to the default's limit */
	for (int megabytes = 128; megabytes >= 1; megabytes /= 2) {
		int size_bytes = megabytes << 20;

		if (setsockopt(sock, SOL_SOCKET, SO_RCVBUFFORCE, &size_bytes, sizeof(size_bytes)) == 0 ||
		    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &size_bytes, sizeof(size_bytes)) == 0) {
			break;
		}
	}
	getsockopt(sock, SOL_SOCKET, SO_RCVBUF, &rcv, &optlen);
	setsockopt(sock, SOL_SOCKET, SO_RXQ_OVFL, &one, sizeof(one));
	if (zero_csum && setsockopt(sock, 17, 102, &one, sizeof(one)) != 0) {
		/* IPv6: accept a zero UDP checksum from the board (SOL_UDP 17, UDP_NO_CHECK6_RX 102) */
		eprint("vrt_udp: UDP_NO_CHECK6_RX: %s: not asking for zero checksums\n", strerror(errno));
		zero_csum = false;
	}
	/* the receive thread looks at the stop flag every 100 ms */
	setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &(struct timeval){0, 100000}, sizeof(struct timeval));
	eprint("vrt_udp: receive buffer %d KiB (net.core.rmem_max limits it without root)\n", rcv / 1024);
}

/* 0, or -1 when the output cannot be opened. */
static int open_output(const char *outname)
{
	if (outname == NULL) {
		return 0;
	}
	if (strcmp(outname, "-") == 0) {
		out_fd = STDOUT_FILENO;
		out_stdout = true;
		fcntl(out_fd, F_SETFL, fcntl(out_fd, F_GETFL) | O_NONBLOCK);
		return 0;
	}
	out_fd = open(outname, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out_fd < 0) {
		eprint("vrt_udp: %s: %s\n", outname, strerror(errno));
		return -1;
	}
	return 0;
}

/* The state of the monitoring loop in main. */
struct run {
	const struct args *args;
	double start_time, tprev, tsub, tlast_cmd;
	uint64_t prev_packets, prev_samples, prev_bytes;
	int tries, ret;
	const char *why;
};

static void end_run(struct run *run, int ret, const char *why)
{
	run->ret = ret;
	run->why = why;
}

static void print_rate_line(const struct run *run, double elapsed_s, uint64_t packets, uint64_t samples,
			    uint64_t bytes)
{
	eprint("vrt_udp: %.2f MS/s, %.0f packets/s, %.1f Mb/s, lost %llu packets (%llu samples), "
	       "board dropped %llu samples, kernel dropped %llu, overrange %llu (false %llu, missed %llu), late %llu%s\n",
	       (double)(samples - run->prev_samples) / elapsed_s / 1e6, (double)(packets - run->prev_packets) / elapsed_s,
	       (double)(bytes - run->prev_bytes) * 8.0 / elapsed_s / 1e6,
	       (unsigned long long)atomic_load(&st.pkts_lost),
	       (unsigned long long)atomic_load(&st.net_loss_samples),
	       (unsigned long long)atomic_load(&st.board_loss_samples),
	       (unsigned long long)atomic_load(&st.kernel_drops),
	       (unsigned long long)atomic_load(&st.overrange),
	       (unsigned long long)atomic_load(&st.over_false),
	       (unsigned long long)atomic_load(&st.over_missed),
	       (unsigned long long)atomic_load(&st.late),
	       atomic_load(&st.writer_drops) ? ", WRITER BEHIND" : "");
}

/* The settings have to be sent (again): both acknowledges are wanted, the second one, with the epoch, can be lost on its own. */
static bool command_due(double since_last_s)
{
	return settings_wanted && atomic_load(&subscribed) &&
	       (!atomic_load(&acked) || (atomic_load(&ctx_has_epoch) && !atomic_load(&have_ack_epoch))) &&
	       since_last_s >= 1.0;
}

/* Once a second: the command again if unanswered, the rate line. True: the run ends. */
static bool second_tick(struct run *run, double time_s, bool counted)
{
	uint64_t packets = atomic_load(&st.packets), samples = atomic_load(&st.samples),
		 bytes = atomic_load(&st.bytes);
	double elapsed_s = time_s - run->tprev;

	if (command_due(time_s - run->tlast_cmd)) {
		if (++run->tries > 5) {
			end_run(run, 4, "no acknowledge of the settings");
			return true;
		}
		send_cmd(run->args->freq, run->args->has_freq, run->args->gain, run->args->has_gain,
			 run->args->rate_req, run->args->has_rate);
		run->tlast_cmd = time_s;
	}
	if (!quiet && counted) {
		print_rate_line(run, elapsed_s, packets, samples, bytes);
	}
	run->prev_packets = packets;
	run->prev_samples = samples;
	run->prev_bytes = bytes;
	run->tprev = time_s;
	return false;
}

/* The ways the capture is over: its time, a silent board, no stream. True: the run ends. */
static bool capture_over(struct run *run, double time_s, bool counted)
{
	double secs = run->args->secs;

	if (counted && (int64_t)(time_s * 1000) - atomic_load(&last_pkt_us) > 5000) {
		atomic_store(&silent, true);
		end_run(run, run->ret, "the board has been silent for 5 s");
		return true;
	}
	if (counted && secs > 0 && (int64_t)(time_s * 1000) >= atomic_load(&counting_ms) + (int64_t)(secs * 1000)) {
		return true;
	}
	if (!counted && time_s - run->start_time > (secs > 0 ? secs : 0) + 15.0) {
		static char msg[160];

		snprintf(msg, sizeof(msg), "no stream within 15 s: cookie %d, subscribed %d, acked %d, rate %.0f, context ok %d",
			 (int)atomic_load(&have_cookie), (int)atomic_load(&subscribed), (int)atomic_load(&acked),
			 atomic_load(&rate_a), (int)atomic_load(&ctx_ok));
		end_run(run, 5, msg);
		return true;
	}
	return false;
}

/* One round of the monitoring loop. True: the run ends. */
static bool tick(struct run *run)
{
	double time_s;
	bool counted = atomic_load(&counting);

	nanosleep(&(struct timespec){0, 100000000}, NULL);
	time_s = now_s();
	if (atomic_load(&busy)) {
		end_run(run, 3, "another host has the stream (VRTB); -T takes it over");
		return true;
	}
	if (atomic_load(&refused)) {
		end_run(run, 4, "the board refused a setting");
		return true;
	}
	/*
	 * The cookie, renewed with it; a board that forgot us answers with a new one. Often, as a
	 * board under a flood loses most of what it receives and stops the stream after 5 s.
	 */
	if (time_s - run->tsub >= RENEW_S) {
		run->tsub = time_s;
		send_sub(run->args->takeover && !atomic_load(&subscribed));
	}
	if (time_s - run->tprev >= 1.0 && second_tick(run, time_s, counted)) {
		return true;
	}
	return capture_over(run, time_s, counted);
}

/* Stop: the board is told, the threads finish what they hold; whatever happens, 5 s. */
static void stop_threads(pthread_t receiver_thread, pthread_t writer_thread)
{
	alarm(5);
	if (atomic_load(&have_cookie)) {
		uint8_t byte[12];
		uint64_t cookie = atomic_load(&cookie_a);

		memcpy(byte, "VRTX", 4);
		memcpy(byte + 4, &cookie, 8);
		(void)send(sock, byte, 12, 0);
	}
	atomic_store(&stop, true);
	pthread_join(receiver_thread, NULL);
	pthread_join(writer_thread, NULL);
	if (out_fd >= 0 && out_fd != STDOUT_FILENO && close(out_fd) != 0) {
		atomic_fetch_add(&st.write_err, 1);
	}
}

static void print_summary(void)
{
	eprint("vrt_udp: %llu packets, %llu samples; lost on the network: %llu packets / %llu samples; "
	       "dropped by the board: %llu packets / %llu samples; restarts: %llu; kernel drops: %llu; "
	       "writer: %llu, write errors %llu; bad: %llu; zeros written: %llu; overrange packets: %llu (false %llu, missed %llu); "
	       "format: %u bit items%s\n",
	       (unsigned long long)atomic_load(&st.packets), (unsigned long long)atomic_load(&st.samples),
	       (unsigned long long)atomic_load(&st.pkts_lost),
	       (unsigned long long)atomic_load(&st.net_loss_samples),
	       (unsigned long long)atomic_load(&st.board_loss_pkts),
	       (unsigned long long)atomic_load(&st.board_loss_samples),
	       (unsigned long long)atomic_load(&st.resyncs),
	       (unsigned long long)atomic_load(&st.kernel_drops),
	       (unsigned long long)atomic_load(&st.writer_drops),
	       (unsigned long long)atomic_load(&st.write_err),
	       (unsigned long long)atomic_load(&st.bad),
	       (unsigned long long)atomic_load(&st.filled),
	       (unsigned long long)atomic_load(&st.overrange),
	       (unsigned long long)atomic_load(&st.over_false), (unsigned long long)atomic_load(&st.over_missed),
	       atomic_load(&item_bits),
	       raw_out ? " (written as they are)" : atomic_load(&item_bits) == 4U ? " (written as int8 pairs)" : "");
}

static bool capture_flawed(void)
{
	return atomic_load(&st.packets) == 0 || atomic_load(&st.pkts_lost) || atomic_load(&st.net_loss_samples) ||
	       atomic_load(&st.board_loss_pkts) || atomic_load(&st.board_loss_samples) || atomic_load(&st.resyncs) ||
	       atomic_load(&st.kernel_drops) || atomic_load(&st.writer_drops) || atomic_load(&st.write_err) ||
	       atomic_load(&st.bad) || atomic_load(&silent);
}

/* The exit status: the run's own, else 1 for a flawed or short capture. */
static int judge(int ret, double secs)
{
	if (ret == 0 && capture_flawed()) {
		ret = 1;
	}
	if (ret == 0 && secs > 0 && (double)atomic_load(&st.samples) < 0.9 * atomic_load(&rate_a) * secs) {
		eprint("vrt_udp: short capture: %llu samples for %.1f s\n",
		       (unsigned long long)atomic_load(&st.samples), secs);
		ret = 1;
	}
	return ret;
}

int main(int argc, char **argv)
{
	struct args args;
	struct run run = {.args = &args};
	pthread_t receiver_thread, writer_thread;
	int status = parse_args(argc, argv, &args);

	if (status != 0) {
		return status;
	}
	settings_wanted = args.has_freq || args.has_gain || args.has_rate;
	want_rate = args.has_rate ? args.rate_req : 0;
	want_freq = args.freq;
	want_freq_set = args.has_freq;
	want_gain = args.gain;
	want_gain_set = args.has_gain;
	sock = connect_first(args.host, args.port);
	if (sock < 0) {
		return 2;
	}
	tune_socket();
	if (open_output(args.outname) != 0) {
		return 2;
	}
	ring_n = args.ring_mib * 1024 * 1024 / sizeof(struct slot);
	ring = calloc(ring_n, sizeof(struct slot));
	if (ring == NULL) {
		eprint("vrt_udp: no memory for the ring\n");
		return 2;
	}
	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);
	signal(SIGPIPE, SIG_IGN);
	pthread_create(&writer_thread, NULL, writer, NULL);
	pthread_create(&receiver_thread, NULL, receiver, NULL);

	run.start_time = run.tprev = run.tsub = now_s();
	atomic_store(&last_pkt_us, (int64_t)(run.start_time * 1000));
	send_sub(args.takeover);
	while (!atomic_load(&stop)) {
		if (tick(&run)) {
			break;
		}
	}
	stop_threads(receiver_thread, writer_thread);
	print_summary();
	if (run.why != NULL) {
		eprint("vrt_udp: %s\n", run.why);
	}
	(void)out_stdout;
	return judge(run.ret, args.secs);
}
