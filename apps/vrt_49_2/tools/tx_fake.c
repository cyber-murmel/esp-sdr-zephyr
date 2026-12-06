// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * tx_fake: a stand-in for the board's transmit stream, to test vrt_tx on the loopback (127.0.0.1
 * and ::1 only; nothing leaves the machine). It speaks the cookie handshake of vrt_fake, the
 * messages of tx_proto.h, and plays the board model of tx_board.h in real time: a status every
 * 250 us, credits, underruns. It spins while a run goes on (one core at 100 %): sleeping would make
 * its flips and statuses late by the scheduler's slack, which the real board's CPU1 thread is not. Data packets are parsed with the board's own parser
 * (lib/esp_sdr/src/txs/txs_wire.c) and, with -T, compared with the tone the sender should make.
 *
 *   tx_fake [-p ctl port] [-d data port] [-T kHz:amp | -B] [-L N] [-S at_s:ms] [-R N] [-M words] [-H pkts] [-t seconds] [-q]
 *     -T  check the payload against tone:kHz:amp (counts the wrong packets)
 *     -B  check the payload against the board's own tone (tx_tone_gen.h): word k of the data the host sends
 *         (the words that are not padding) is entry k mod 351, wherever a resync puts the stream index (the Soapy
 *         module's test writes it so). That is the words of one packet and their order. A whole packet that is
 *         lost or repeated does not change them (the tone's phase is the same in every packet), so the summary
 *         also counts: the nonzero words received (against what the host wrote), gaps and dups of the packets'
 *         stream index against the words received (a jump, a repeated packet), slips (the tone's phase is not the
 *         one of the index: after a resync or zeros), padded words (zeros after the tone, the end of a burst),
 *         zero packets (the host had no data) and the peak |I| or |Q| in iq8 counts
 *     -L  drop every Nth data packet (loss on the network)
 *     -S  stall the board's CPU for ms milliseconds at_s seconds after the run starts
 *     -R  refuse the first N TXGOs with code 5 (RF not armed), then accept the next, RF included (the
 *         board after `tx arm`); without -R an RF run is always refused
 *     -M  answer every TXGO with max_words = this (a board that allows no whole packet: 0, or 1 for iq8)
 *     -H  the credit depth of the model board in packets of 702 words (default TX_DEPTH_PKTS: what the real board's
 *         hold allows). A deeper one gives a sender more room for the jitter of a shared host (the loopback tests at
 *         40 MS/s, where a window is 0.8 ms and the real depth 0.33 ms); the TXAK says the depth, the sender follows.
 *         The model queues 510 packets beyond the window at most (tx_board.h): more is clamped, with a message
 *     -D  the start of a run takes ms milliseconds, during which the control thread answers nothing
 *     -K  keep running when the subscriber leaves (several sessions in a row; ends at -t)
 *     -t  give up after this many seconds (default 60)
 * Exit 0 when every packet was well formed and right, and the board never underran.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "tx_board.h"
#include "tx_check.h"
#include "tx_hold.h"
#include "tx_proto.h"
#include "tx_src.h"
#include "tx_tone_gen.h"
#include "txs_wire.h"

static int64_t now_ns(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (int64_t)time.tv_sec * 1000000000LL + time.tv_nsec;
}

static uint64_t secret = 0x1234abcd5678ef01ULL;

static void cookie_of(const struct sockaddr_storage *address, uint8_t out[8])
{
	uint64_t hash = secret;
	const uint8_t *bytes = (const uint8_t *)address;

	/* the address and port only (not the padding): fine for a fake */
	if (address->ss_family == AF_INET) {
		const struct sockaddr_in *ipv4 = (const void *)address;

		hash ^= ((uint64_t)ipv4->sin_addr.s_addr << 16) ^ ipv4->sin_port;
	} else {
		const struct sockaddr_in6 *ipv6 = (const void *)address;

		for (int i = 0; i < 16; i++) {
			hash = hash * 1099511628211ULL + ipv6->sin6_addr.s6_addr[i];
		}
		hash ^= ipv6->sin6_port;
	}
	(void)bytes;
	hash *= 0x9e3779b97f4a7c15ULL;
	txp_put64(out, hash);
}

static int bind_udp(int family, int port)
{
	int socket_fd = socket(family, SOCK_DGRAM, 0), enabled = 1, big = 1 << 22;

	if (socket_fd < 0) {
		return -1;
	}
	if (family == AF_INET6) {
		struct sockaddr_in6 address = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)port),
					 .sin6_addr = IN6ADDR_LOOPBACK_INIT};

		setsockopt(socket_fd, IPPROTO_IPV6, IPV6_V6ONLY, &enabled, sizeof(enabled));
		setsockopt(socket_fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
		return bind(socket_fd, (struct sockaddr *)&address, sizeof(address)) == 0 ? socket_fd : -1;
	} else {
		struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
					.sin_addr.s_addr = htonl(INADDR_LOOPBACK)};

		setsockopt(socket_fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
		return bind(socket_fd, (struct sockaddr *)&address, sizeof(address)) == 0 ? socket_fd : -1;
	}
}

static bool same(const struct sockaddr_storage *address, const struct sockaddr_storage *right_address)
{
	if (address->ss_family != right_address->ss_family) {
		return false;
	}
	if (address->ss_family == AF_INET) {
		const struct sockaddr_in *left = (const void *)address, *right = (const void *)right_address;

		return left->sin_addr.s_addr == right->sin_addr.s_addr && left->sin_port == right->sin_port;
	}
	return memcmp(&((const struct sockaddr_in6 *)address)->sin6_addr, &((const struct sockaddr_in6 *)right_address)->sin6_addr, 16) == 0 &&
	       ((const struct sockaddr_in6 *)address)->sin6_port == ((const struct sockaddr_in6 *)right_address)->sin6_port;
}

/* The fake board: its options, the subscriber, the run and the counts the report prints. */
struct fake {
	int control_port, data_port, drop_every, refuse_count, refused, ack_words, depth_pkts;
	double start_ms, tone_khz, seconds, stall_at, stall_ms;
	int tone_amp;
	bool quiet, board_tone, keep;
	int control_socket[2], data_sockets[2], socket_count;
	struct sockaddr_storage sub;
	socklen_t sub_length;
	bool subscribed, have_run, ended, stalled;
	struct txck tck;
	struct tbm board;
	struct txs_wire_cfg wire_config;
	struct txsrc_tone tone;
	uint64_t pkts, words, bad_hdr, dropped, status_count, stalls;
	int64_t t_run, next_status, t_iter, max_gap;
	uint32_t seq, rate_msps, fmt;
	uint8_t want[2048];
};

/* Where a datagram came from, and the socket to answer on. */
struct reply {
	int socket_fd;
	struct sockaddr_storage from;
	socklen_t from_length;
	uint8_t cookie[8];
};

static void reply_send(const struct reply *reply, const void *data, size_t len)
{
	sendto(reply->socket_fd, data, len, 0, (const struct sockaddr *)&reply->from, reply->from_length);
}

static void reply_ack(const struct reply *reply, const struct txp_ak *ack)
{
	uint8_t message[TXP_AK_BYTES];

	txp_ak_put(message, sizeof(message), ack);
	reply_send(reply, message, sizeof(message));
}

static int parse_options(struct fake *fake, int argc, char **argv)
{
	int opt;

	while ((opt = getopt(argc, argv, "p:d:T:L:S:R:M:H:D:t:qBK")) != -1) {
		char *end;

		switch (opt) {
		case 'p': fake->control_port = atoi(optarg); break;
		case 'd': fake->data_port = atoi(optarg); break;
		case 'T':
			fake->tone_khz = strtod(optarg, &end);
			fake->tone_amp = *end == ':' ? atoi(end + 1) : 1;
			break;
		case 'L': fake->drop_every = atoi(optarg); break;
		case 'S':
			fake->stall_at = strtod(optarg, &end);
			fake->stall_ms = *end == ':' ? atof(end + 1) : 5;
			break;
		case 'D': fake->start_ms = atof(optarg); break;
		case 'R': fake->refuse_count = atoi(optarg); break;
		case 'M': fake->ack_words = atoi(optarg); break;
		case 'H': fake->depth_pkts = atoi(optarg) > 1 ? atoi(optarg) : 2; break;
		case 't': fake->seconds = atof(optarg); break;
		case 'q': fake->quiet = true; break;
		case 'B': fake->board_tone = true; break;
		case 'K': fake->keep = true; break;
		default: return -1;
		}
	}
	return 0;
}

/* One control and one data socket per address family that binds; none: the fake cannot run. */
static bool bind_sockets(struct fake *fake)
{
	for (int family_index = 0; family_index < 2; family_index++) {
		const int family = family_index == 0 ? AF_INET : AF_INET6;
		const int control = bind_udp(family, fake->control_port);
		const int data = bind_udp(family, fake->data_port);

		if (control >= 0 && data >= 0) {
			fake->control_socket[fake->socket_count] = control;
			fake->data_sockets[fake->socket_count] = data;
			fake->socket_count++;
		}
	}
	return fake->socket_count != 0;
}

/* The fake's own scheduling: a gap between two passes of the loop while a run goes on is a stall of this
 * process (the board's flips and statuses are late by it, and so are the packets it places). */
static void note_own_stall(struct fake *fake, int64_t now)
{
	if (fake->have_run && fake->subscribed && !fake->ended && fake->t_iter != 0 && now - fake->t_iter > 300000) {
		fake->stalls++;
		fake->max_gap = now - fake->t_iter > fake->max_gap ? now - fake->t_iter : fake->max_gap;
	}
	fake->t_iter = fake->have_run && fake->subscribed ? now : 0;
}

/* Wait for input until the next due event; false when poll() failed. */
static bool wait_for_input(struct fake *fake, int64_t now)
{
	struct pollfd poll_fd[4];
	int64_t deadline_ns = fake->next_status;
	int milliseconds;

	if (fake->have_run && !fake->ended && fake->subscribed && fake->board.run) {
		const int64_t board_deadline = tbm_deadline(&fake->board);

		deadline_ns = board_deadline < deadline_ns ? board_deadline : deadline_ns;
	}
	milliseconds = deadline_ns - now > 0 ? (int)((deadline_ns - now) / 1000000) : 0;
	for (int i = 0; i < fake->socket_count; i++) {
		poll_fd[2 * i] = (struct pollfd){.fd = fake->control_socket[i], .events = POLLIN};
		poll_fd[2 * i + 1] = (struct pollfd){.fd = fake->data_sockets[i], .events = POLLIN};
	}
	if (milliseconds > 0 && !(fake->subscribed && fake->have_run)) {
		milliseconds = milliseconds > 20 ? 20 : milliseconds;
	}
	return poll(poll_fd, (nfds_t)(2 * fake->socket_count),
		    fake->subscribed && fake->have_run ? 0 : milliseconds) >= 0;
}

static void handle_data(struct fake *fake, const struct reply *reply, const uint8_t *buf, size_t len, int64_t now)
{
	struct txs_wire_pkt packet;
	enum txs_wire_err error;

	if (!fake->subscribed || !fake->have_run || !same(&reply->from, &fake->sub)) {
		fake->bad_hdr++;
		return;
	}
	error = txs_wire_parse(&fake->wire_config, (uint16_t)fake->data_port, buf, len, &packet);
	if (error != TXS_WIRE_OK) {
		fake->bad_hdr++;
		if (fake->bad_hdr < 5) {
			fprintf(stderr, "tx_fake: bad packet (error %d)\n", (int)error);
		}
		return;
	}
	fake->pkts++;
	if (fake->drop_every > 0 && fake->pkts % (uint64_t)fake->drop_every == 0) {
		fake->dropped++;
		return;
	}
	if (fake->board_tone) {
		txck_packet(&fake->tck, fake->fmt, &packet);
	} else if (fake->tone_amp > 0) {
		txsrc_tone_fill(&fake->tone, packet.index, packet.words, fake->want, fake->fmt);
		if (memcmp(fake->want, packet.payload, packet.bytes) != 0) {
			fake->tck.wrong++;
		}
	}
	txck_peak(&fake->tck, &packet, fake->fmt);
	fake->words += packet.words;
	tbm_advance(&fake->board, now);
	tbm_packet(&fake->board, now, packet.index, packet.words);
}

/* The depth of the board model for a run: -H in packets of 702 words, the same in words for w32 (the fake
 * tests the transport, a w32 depth of 6669 is thin at 40 MS/s on a loaded host), as far as the model's wait
 * queue and the data socket hold it (tx_board.h). */
static uint32_t run_depth(const struct fake *fake)
{
	const uint64_t depth = (uint64_t)fake->depth_pkts * 702U;
	uint32_t packet_words = fake->fmt == TXP_FMT_IQ8 ? 702U : 351U, row_bytes = 0, fit;
	const char *why;

	for (int i = 0; i < fake->socket_count; i++) {
		int value = 0;
		socklen_t value_length = sizeof(value);

		if (getsockopt(fake->data_sockets[i], SOL_SOCKET, SO_RCVBUF, &value, &value_length) == 0 && value > 0 &&
		    (row_bytes == 0 || (uint32_t)value < row_bytes)) {
			row_bytes = (uint32_t)value;
		}
	}
	if (fake->ack_words > 0 && (uint32_t)fake->ack_words < packet_words) {
		packet_words = (uint32_t)fake->ack_words;
	}
	fit = tbm_depth_fit(depth, packet_words, row_bytes, 32768, TX_DEPTH_PKTS * 702U, &why);
	if (why != NULL) {
		fprintf(stderr, "tx_fake: -H %d is a depth of %llu words, over the %u %s for packets "
			"of %u words: clamped\n", fake->depth_pkts, (unsigned long long)depth, fit, why, packet_words);
	}
	return fit;
}

static void start_run(struct fake *fake, const struct txp_go *go_message, int64_t now)
{
	if (fake->start_ms > 0) {
		/* the start blocks the control thread (RF: chain on) */
		nanosleep(&(struct timespec){0, (long)(fake->start_ms * 1e6)}, NULL);
		now = now_ns();
	}
	fake->rate_msps = go_message->rate_msps;
	fake->fmt = go_message->fmt;
	tbm_init(&fake->board, fake->rate_msps, 32768, run_depth(fake), 3510, 2000000);
	fake->board.session = 0x5d5d1234U ^ go_message->nonce;
	fake->wire_config.stream_id = fake->board.session;
	fake->wire_config.port = (uint16_t)fake->data_port;
	fake->wire_config.fmt = fake->fmt == TXP_FMT_IQ8 ? TXS_FMT_IQ8 : TXS_FMT_WORD32;
	fake->wire_config.max_words = fake->fmt == TXP_FMT_IQ8 ? 702 : 351;
	if (fake->tone_amp > 0) {
		txsrc_tone_init(&fake->tone, fake->rate_msps * 1000000U, (int64_t)(fake->tone_khz * 1000.0),
				fake->tone_amp);
	}
	fake->have_run = true;
	txck_run(&fake->tck);
	fake->ended = false;
	fake->t_run = now;
	fake->next_status = now;
	fprintf(stderr, "tx_fake: run: %u MS/s, fmt %u, flags %x\n", fake->rate_msps, fake->fmt, go_message->flags);
}

/* A TXGO of the subscriber: the board answers it, and the first one of a run starts the run. */
static void handle_go(struct fake *fake, const struct reply *reply, const uint8_t *buf, size_t len, int64_t now)
{
	struct txp_go go_message;
	struct txp_ak ack = {0};

	txp_go_get(&go_message, buf, len);
	if (memcmp(go_message.cookie, reply->cookie, 8) != 0) {
		return;
	}
	ack.nonce = go_message.nonce;
	if (fake->refuse_count > 0 && !fake->have_run && fake->refused < fake->refuse_count) {
		/* the board before `tx arm`: nothing starts, code 5 */
		fake->refused++;
		ack.code = TXP_RF_REFUSED;
		reply_ack(reply, &ack);
		return;
	}
	/* a retry of the same TXGO of a run that goes on is answered again with the same code */
	ack.code = txp_go_valid(&go_message);
	if (ack.code == TXP_OK && !fake->have_run) {
		start_run(fake, &go_message, now);
	}
	if ((go_message.flags & TXP_GO_RF) != 0U && fake->refuse_count == 0) {
		ack.code = TXP_RF_REFUSED;
	}
	ack.flags = (go_message.flags & TXP_GO_RF) != 0U && ack.code == TXP_OK ? TXP_AK_RF : 0;
	ack.stream_id = fake->board.session;
	ack.max_words = fake->ack_words >= 0 ? (uint32_t)fake->ack_words : fake->wire_config.max_words;
	ack.depth = fake->board.depth;
	ack.group = fake->board.group;
	reply_ack(reply, &ack);
}

static void handle_ping(const struct reply *reply, const uint8_t *buf, size_t len)
{
	struct txp_ping ping;
	uint8_t message[TXP_PO_BYTES];

	txp_pg_get(&ping, buf, len);
	if (memcmp(ping.cookie, reply->cookie, 8) == 0) {
		ping.b_ns = (uint64_t)now_ns();
		txp_po_put(message, sizeof(message), &ping);
		reply_send(reply, message, sizeof(message));
	}
}

static void handle_end(struct fake *fake, const struct reply *reply, const uint8_t *buf, size_t len)
{
	struct txp_en enable;
	struct txp_ak ack = {0};

	txp_en_get(&enable, buf, len);
	if (memcmp(enable.cookie, reply->cookie, 8) == 0) {
		fake->ended = true;
		ack.nonce = enable.nonce;
		reply_ack(reply, &ack);
	}
}

/* A TXGO of a host that is not the subscriber (the cookie is valid for its address): the boards answer "not
 * the subscriber" and start nothing, whether they are idle or not. The Soapy module's probe of the transmit
 * side is that. */
static void handle_guest_go(const struct reply *reply, const uint8_t *buf, size_t len)
{
	struct txp_go go_message;
	struct txp_ak ack = {0};

	if (txp_go_get(&go_message, buf, len) == 0 && memcmp(go_message.cookie, reply->cookie, 8) == 0) {
		ack.nonce = go_message.nonce;
		ack.code = TXP_NOT_SUB;
		reply_ack(reply, &ack);
	}
}

/* VRTS with the cookie: the first host subscribes, a second one is told the board is busy. */
static void handle_subscribe(struct fake *fake, const struct reply *reply)
{
	if (fake->subscribed && !same(&reply->from, &fake->sub)) {
		reply_send(reply, "VRTB", 4);
	} else if (!fake->subscribed) {
		fake->sub = reply->from;
		fake->sub_length = reply->from_length;
		fake->subscribed = true;
		fake->have_run = false;
		fprintf(stderr, "tx_fake: subscriber\n");
		reply_send(reply, "VRTK", 4);
	}
}

static void handle_control(struct fake *fake, const struct reply *reply, const uint8_t *buf, size_t len,
			   int64_t now)
{
	const bool from_subscriber = fake->subscribed && same(&reply->from, &fake->sub);
	const char kind = txp_kind(buf, len);

	if (len == 4 && memcmp(buf, "VRTS", 4) == 0) {
		uint8_t cookie_message[12];

		memcpy(cookie_message, "VRTC", 4);
		memcpy(cookie_message + 4, reply->cookie, 8);
		reply_send(reply, cookie_message, sizeof(cookie_message));
	} else if (len == 12 && memcmp(buf, "VRTS", 4) == 0 && memcmp(buf + 4, reply->cookie, 8) == 0) {
		handle_subscribe(fake, reply);
	} else if (len == 12 && memcmp(buf, "VRTX", 4) == 0 && from_subscriber) {
		fake->subscribed = false;
		fake->have_run = false;
		fprintf(stderr, "tx_fake: stopped by the subscriber\n");
	} else if (from_subscriber) {
		if (kind == 'G') {
			handle_go(fake, reply, buf, len, now);
		} else if (kind == 'P') {
			handle_ping(reply, buf, len);
		} else if (kind == 'E') {
			handle_end(fake, reply, buf, len);
		}
	} else if (kind == 'G') {
		handle_guest_go(reply, buf, len);
	}
}

/* Everything waiting on one socket (at most 256 datagrams): the data socket is read even when poll() with
 * timeout 0 did not report it. */
static void drain_socket(struct fake *fake, int socket_fd, bool is_data)
{
	for (int count = 0; count < 256; count++) {
		struct reply reply = {.socket_fd = socket_fd, .from_length = sizeof(reply.from)};
		uint8_t buf[2048];
		const ssize_t len = recvfrom(socket_fd, buf, sizeof(buf), MSG_DONTWAIT,
					     (struct sockaddr *)&reply.from, &reply.from_length);
		int64_t now;

		if (len < 0) {
			break;
		}
		now = now_ns();
		cookie_of(&reply.from, reply.cookie);
		if (is_data) {
			handle_data(fake, &reply, buf, (size_t)len, now);
		} else {
			handle_control(fake, &reply, buf, (size_t)len, now);
		}
	}
}

static void send_status(struct fake *fake, int64_t now)
{
	struct txp_st status;
	uint8_t out[TXP_ST_BYTES];

	if (!fake->ended) {
		tbm_advance(&fake->board, now);
	}
	tbm_status(&fake->board, now, &status);
	status.seq = fake->seq++;
	if (fake->ended) {
		status.flags |= TXP_ST_ENDED;
		status.flags &= ~TXP_ST_RUNNING;
	}
	txp_st_put(out, sizeof(out), &status);
	for (int i = 0; i < fake->socket_count; i++) {
		if (fake->sub_length != 0 && fake->sub.ss_family == (i == 0 ? AF_INET : AF_INET6)) {
			sendto(fake->control_socket[i], out, sizeof(out), 0, (struct sockaddr *)&fake->sub,
			       fake->sub_length);
		}
	}
	fake->status_count++;
	fake->next_status += 250000;
	if (fake->next_status < now) {
		fake->next_status = now + 250000;
	}
}

/* One pass of the loop: wait, let the board model run, read what came, send the due status. */
static void run_once(struct fake *fake)
{
	int64_t now = now_ns();

	note_own_stall(fake, now);
	if (!wait_for_input(fake, now)) {
		return;
	}
	now = now_ns();
	if (fake->stall_at >= 0 && fake->have_run && !fake->stalled &&
	    now - fake->t_run > (int64_t)(fake->stall_at * 1e9)) {
		fake->stalled = true;
		fprintf(stderr, "tx_fake: board CPU stalls for %.1f ms\n", fake->stall_ms);
		nanosleep(&(struct timespec){0, (long)(fake->stall_ms * 1e6)}, NULL);
		now = now_ns();
	}
	if (fake->have_run && !fake->ended) {
		tbm_advance(&fake->board, now);
	}
	for (int i = 0; i < fake->socket_count; i++) {
		drain_socket(fake, fake->control_socket[i], false);
		drain_socket(fake, fake->data_sockets[i], true);
	}
	now = now_ns();
	if (fake->subscribed && fake->have_run && now >= fake->next_status) {
		send_status(fake, now);
	} else if (!fake->subscribed || !fake->have_run) {
		fake->next_status = now + 1000000;
	}
}

static void print_report(const struct fake *fake)
{
	const struct txck *tck = &fake->tck;
	const struct tbm *board = &fake->board;

	fprintf(stderr, "tx_fake: %llu packets, %llu words, %llu bad headers, %llu wrong payloads, %llu dropped; "
		"%llu nonzero words, %llu gaps, %llu dups, %llu slips, %llu padded words, %llu zero packets, peak %d; "
		"board: underruns %u, lost %llu, late %llu, far %llu, %llu statuses; own stalls over 300 us: %llu, longest %lld us\n",
		(unsigned long long)fake->pkts, (unsigned long long)fake->words, (unsigned long long)fake->bad_hdr,
		(unsigned long long)tck->wrong, (unsigned long long)fake->dropped, (unsigned long long)tck->nonzero,
		(unsigned long long)tck->gaps, (unsigned long long)tck->dups, (unsigned long long)tck->slips,
		(unsigned long long)tck->padded, (unsigned long long)tck->zero_pkts, tck->peak, board->underruns,
		(unsigned long long)board->lost, (unsigned long long)board->late, (unsigned long long)board->far,
		(unsigned long long)fake->status_count, (unsigned long long)fake->stalls,
		(long long)(fake->max_gap / 1000));
}

int main(int argc, char **argv)
{
	static struct fake fake = {
		.control_port = 4992, .data_port = 4994, .ack_words = -1, .depth_pkts = TX_DEPTH_PKTS,
		.seconds = 60, .stall_at = -1, .rate_msps = 20, .fmt = TXP_FMT_IQ8,
	};
	int64_t t_end;

	if (parse_options(&fake, argc, argv) != 0) {
		return 2;
	}
	if (!bind_sockets(&fake)) {
		fprintf(stderr, "tx_fake: cannot bind %d/%d\n", fake.control_port, fake.data_port);
		return 2;
	}
	t_end = now_ns() + (int64_t)(fake.seconds * 1e9);
	fprintf(stderr, "tx_fake: listening on %d (control) and %d (data)\n", fake.control_port, fake.data_port);
	tbm_init(&fake.board, fake.rate_msps, 32768, (uint32_t)fake.depth_pkts * 702U, 3510, 2000000);
	while (now_ns() < t_end) {
		run_once(&fake);
		if (!fake.keep && !fake.subscribed && !fake.have_run && (fake.ended || fake.status_count > 0)) {
			break;
		}
	}
	if (!fake.quiet) {
		print_report(&fake);
	}
	return (fake.bad_hdr == 0 && fake.tck.wrong == 0 && fake.board.underruns == 0 && fake.pkts > 0) ? 0 : 1;
}
