// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * vrt_fake: a stand-in for the board, to test vrt_udp on the loopback (127.0.0.1 only).
 *
 *   vrt_fake [-p port] [-r rate] [-n pairs per packet] [-d N] [-l N] [-t seconds]
 *            [-D seconds] [-R seconds] [-k N] [-K N]
 *            [-O] [-x] [-X rate]
 *
 * Speaks the board's subscription protocol (VRTS, VRTC + cookie, VRTK, VRTB, VRTT, VRTX; commands
 * only from the subscriber, acknowledged; a silent subscriber is dropped after 5 s) and sends signal
 * data packets at the rate from the port it listens on. The samples are a byte ramp (byte k of the
 * stream is k modulo 256), so a receiver can check the file.
 *   -d N  drop every Nth packet as the network would (the counter and the time go on)
 *   -l N  the board drops every Nth packet's samples (the next packet has the sample loss flag)
 *   -D s  die after s seconds, without a word (a dead board)
 *   -R s  reboot after s seconds: the cookie secret changes and the subscription is forgotten
 *   -k N  ignore the first N command packets (a lost command)
 *   -K N  lose the first N VRTK answers
 *   -O    8 bit items: the over-range flag and a 0x7f/0x80 byte by a cycle of 4 packets (flag+0x7f, flag, 0x80, neither)
 *   -x    refuse every setting (the acknowledge says: not executed, rate out of range)
 *   -X r  a run at rate r does not start (the board's ring gave up): no data, only its context once a second, with the Valid
 *         Data indicator enabled and clear in the state and event word (0x40000000 | epoch), until the rate is set to another
 *   -t s  end after s seconds
 * At 80 MS/s the items are 4 bit (the board's 4+4 bit mode): the context says so (payload format item sizes 3/3), a packet
 * carries 2 * pairs samples of one byte each (the same bytes as at the other rates), and the byte ramp is the samples'.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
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

#define STREAM_ID 0x5d5d0001U

static void put32(uint8_t *bytes, uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

static double fake_freq = 2412e6, fake_gain = -1;

static uint8_t fake_epoch, run_epoch;
static uint32_t fail_rate; /* -X */

#define RATE_4BIT 80000000U

static void send_ctx(int socket_fd, const struct sockaddr_in *peer, uint32_t rate)
{
	struct vrt_packet packet;
	struct vrt_data_packet_payload_format *format = &packet.if_context.data_packet_payload_format;
	uint32_t word[32];
	int32_t n32;

	vrt_init_packet(&packet);
	packet.header.packet_type = VRT_PT_IF_CONTEXT;
	packet.fields.stream_id = STREAM_ID;
	packet.header.nd0 = true;
	packet.if_context.has.v49_spec_compliance = true;
	packet.if_context.v49_spec_compliance = VRT_V49_2;
	packet.if_context.has.sample_rate = true;
	packet.if_context.sample_rate = rate;
	packet.if_context.has.rf_reference_frequency = true;
	packet.if_context.rf_reference_frequency = fake_freq;
	packet.if_context.has.gain = true;
	packet.if_context.gain.stage1 = (float)fake_gain;
	packet.if_context.has.state_and_event_indicators = true;
	packet.if_context.state_and_event_indicators.user_defined = run_epoch;
	if (fail_rate != 0U && rate == fail_rate) {
		packet.if_context.state_and_event_indicators.has.valid_data = true;
		packet.if_context.state_and_event_indicators.valid_data = false;
	}
	packet.if_context.has.data_packet_payload_format = true;
	format->packing_method = VRT_PM_LINK_EFFICIENT;
	format->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	format->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	format->item_packing_field_size = rate == RATE_4BIT ? 3 : 7;
	format->data_item_size = rate == RATE_4BIT ? 3 : 7;
	packet.header.packet_size = (uint16_t)vrt_words_packet(&packet);
	n32 = vrt_write_packet(&packet, word, 32, true);
	vrt_to_big_endian(word, n32);
	sendto(socket_fd, word, (size_t)n32 * 4U, 0, (const struct sockaddr *)peer, sizeof(*peer));
}

static void cookie_of(uint32_t secret, const struct sockaddr_in *address, uint8_t out[8])
{
	uint64_t hash = 0x9e3779b97f4a7c15ULL ^ secret;

	hash = (hash ^ address->sin_addr.s_addr) * 0xff51afd7ed558ccdULL;
	hash = (hash ^ address->sin_port) * 0xc4ceb9fe1a85ec53ULL;
	memcpy(out, &hash, 8);
}

static double nowd(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec + (double)time.tv_nsec * 1e-9;
}

/* The fake receiver: its options, the subscriber, and the stream it sends. */
struct sim {
	int socket_fd, port, pairs, drop_every, loss_every, skip_cmds, skip_k, refuse, over_cycle;
	uint32_t rate, secret;
	double seconds, die, reboot;
	struct sockaddr_in peer;
	bool subscribed, rebooted, loss_next;
	uint64_t index, bytes;
	uint8_t count;
	unsigned long sent_count;
	double start_time, last_renew, due0, last_failed_ctx;
	/* a settings command is applied 50 ms after its acknowledge */
	bool pend_set, pend_has_freq, pend_has_gain;
	double pend_at, pend_freq, pend_gain;
	uint32_t pend_rate;
};

static int parse_options(struct sim *sim, int argc, char **argv)
{
	int opt;

	while ((opt = getopt(argc, argv, "p:r:n:d:l:t:D:R:k:K:xX:O")) != -1) {
		switch (opt) {
		case 'p': sim->port = atoi(optarg); break;
		case 'r': sim->rate = (uint32_t)atol(optarg); break;
		case 'n': sim->pairs = atoi(optarg); break;
		case 'd': sim->drop_every = atoi(optarg); break;
		case 'l': sim->loss_every = atoi(optarg); break;
		case 't': sim->seconds = atof(optarg); break;
		case 'D': sim->die = atof(optarg); break;
		case 'R': sim->reboot = atof(optarg); break;
		case 'k': sim->skip_cmds = atoi(optarg); break;
		case 'K': sim->skip_k = atoi(optarg); break;
		case 'x': sim->refuse = 1; break;
		case 'O': sim->over_cycle = 1; break;
		case 'X': fail_rate = (uint32_t)atol(optarg); break;
		default: return -1;
		}
	}
	return 0;
}

static int open_socket(const struct sim *sim)
{
	struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	const int socket_fd = socket(AF_INET, SOCK_DGRAM, 0);

	address.sin_port = htons((uint16_t)sim->port);
	if (socket_fd < 0 || bind(socket_fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
		perror("vrt_fake: bind");
		return -1;
	}
	return socket_fd;
}

/* VRTS or VRTT with the cookie: the first host subscribes (and is sent the context), a second one is busy. */
static void handle_subscribe(struct sim *sim, const uint8_t *dgram, const struct sockaddr_in *from, socklen_t from_length)
{
	const bool same = sim->subscribed && from->sin_port == sim->peer.sin_port;

	if (sim->subscribed && !same && memcmp(dgram, "VRTT", 4) != 0) {
		sendto(sim->socket_fd, "VRTB", 4, 0, (const struct sockaddr *)from, from_length);
		return;
	}
	if (!same) {
		sim->peer = *from;
		sim->subscribed = true;
		sim->sent_count = 0;
		sim->due0 = nowd();
		if (sim->skip_k > 0) {
			sim->skip_k--; /* the VRTK is lost */
		} else {
			sendto(sim->socket_fd, "VRTK", 4, 0, (struct sockaddr *)&sim->peer, from_length);
		}
		send_ctx(sim->socket_fd, &sim->peer, sim->rate);
		fprintf(stderr, "vrt_fake: subscriber on port %u\n", ntohs(sim->peer.sin_port));
	}
	sim->last_renew = nowd();
}

/* A settings command changes the stream 50 ms after its acknowledge: the old run goes on for that long, its
 * context and its packets, and then the new one starts (the ring restarts after the acknowledge). */
static void note_pending(struct sim *sim, const struct vrt_if_context *context)
{
	if (!sim->refuse && (context->has.sample_rate || context->has.rf_reference_frequency || context->has.gain)) {
		sim->pend_set = true;
		if ((context->has.sample_rate && (uint32_t)context->sample_rate != sim->rate) ||
		    (context->has.rf_reference_frequency && context->rf_reference_frequency != fake_freq) ||
		    (context->has.gain && context->gain.stage1 != fake_gain)) {
			fake_epoch++;
		}
		sim->pend_at = nowd() + 0.05;
		sim->pend_rate = context->has.sample_rate ? (uint32_t)context->sample_rate : sim->rate;
		sim->pend_has_freq = context->has.rf_reference_frequency;
		sim->pend_freq = context->rf_reference_frequency;
		sim->pend_has_gain = context->has.gain;
		sim->pend_gain = context->gain.stage1;
	}
	if (context->has.sample_rate && !sim->refuse) {
		sim->pend_rate = (uint32_t)context->sample_rate;
		sim->pend_at = nowd() + 0.05;
	}
}

static void send_packet(const struct sim *sim, struct vrt_packet *ack)
{
	uint32_t word[64];
	int32_t words;

	ack->header.packet_size = (uint16_t)vrt_words_packet(ack);
	words = vrt_write_packet(ack, word, 64, true);
	vrt_to_big_endian(word, words);
	sendto(sim->socket_fd, word, (size_t)words * 4U, 0, (const struct sockaddr *)&sim->peer, sizeof(sim->peer));
}

static void send_command_ack(const struct sim *sim, const struct vrt_command *command)
{
	struct vrt_packet ack;
	struct vrt_command ack_command;

	vrt_init_packet(&ack);
	vrt_init_command(&ack_command);
	ack.command = &ack_command;
	ack.header.packet_type = VRT_PT_COMMAND;
	ack.header.acknowledge = true;
	ack.fields.stream_id = STREAM_ID;
	ack_command.message_id = command->message_id;
	ack_command.cam.execution = true;
	ack_command.cam.scheduled_or_executed = !sim->refuse;
	if (sim->refuse && command->cam.errors) {
		ack_command.cam.errors = true;
		ack_command.errors.has.sample_rate = true;
		ack_command.errors.sample_rate = VRT_WEF_PARAMETER_OUT_OF_RANGE;
	}
	send_packet(sim, &ack);
}

/* The second acknowledge: the state, with the epoch after the command. */
static void send_query_ack(const struct sim *sim, const struct vrt_command *command)
{
	struct vrt_packet query_ack;
	struct vrt_command query_command;

	vrt_init_packet(&query_ack);
	vrt_init_command(&query_command);
	query_ack.command = &query_command;
	query_ack.header.packet_type = VRT_PT_COMMAND;
	query_ack.header.acknowledge = true;
	query_ack.fields.stream_id = STREAM_ID;
	query_command.message_id = command->message_id;
	query_command.cam.query_state = true;
	query_ack.if_context.has.state_and_event_indicators = true;
	query_ack.if_context.state_and_event_indicators.user_defined = fake_epoch;
	send_packet(sim, &query_ack);
}

/* A VRT command packet of the subscriber; false when it is dropped on purpose (-k), which also skips the rest
 * of the pass. */
static bool handle_command(struct sim *sim, const uint8_t *dgram, size_t len)
{
	uint32_t word[64];
	struct vrt_packet packet;
	struct vrt_command command;

	if (sim->skip_cmds > 0) {
		sim->skip_cmds--;
		return false;
	}
	memcpy(word, dgram, len);
	vrt_from_big_endian(word, (int32_t)(len / 4));
	vrt_init_packet(&packet);
	vrt_init_command(&command);
	packet.command = &command;
	if (vrt_read_packet(word, (int32_t)(len / 4), &packet, true) < 0) {
		return true;
	}
	note_pending(sim, &packet.if_context);
	send_command_ack(sim, &command);
	if (command.cam.query_state) {
		send_query_ack(sim, &command);
	}
	return true;
}

/* One datagram; false when the pass is to end here. */
static bool handle_datagram(struct sim *sim, const uint8_t *dgram, size_t len, const struct sockaddr_in *from,
			    socklen_t from_length)
{
	uint8_t cookie[8];

	cookie_of(sim->secret, from, cookie);
	if (len == 4 && memcmp(dgram, "VRTS", 4) == 0) {
		uint8_t cookie_message[12];

		memcpy(cookie_message, "VRTC", 4);
		memcpy(cookie_message + 4, cookie, 8);
		sendto(sim->socket_fd, cookie_message, 12, 0, (const struct sockaddr *)from, from_length);
	} else if ((len == 12 || len == 13) && memcmp(dgram + 4, cookie, 8) == 0 &&
		   (memcmp(dgram, "VRTS", 4) == 0 || memcmp(dgram, "VRTT", 4) == 0)) {
		handle_subscribe(sim, dgram, from, from_length);
	} else if (len == 12 && memcmp(dgram + 4, cookie, 8) == 0 && memcmp(dgram, "VRTX", 4) == 0) {
		if (sim->subscribed && from->sin_port == sim->peer.sin_port) {
			sim->subscribed = false;
			fprintf(stderr, "vrt_fake: stopped by the subscriber\n");
		}
	} else if (len % 4 == 0 && sim->subscribed && from->sin_port == sim->peer.sin_port && (dgram[0] >> 4) == 6) {
		return handle_command(sim, dgram, len);
	}
	return true;
}

/* The settings of a command take effect: the new rate (with a lost packet before it) and a new context. */
static void apply_pending(struct sim *sim)
{
	if (!sim->pend_set || nowd() < sim->pend_at) {
		return;
	}
	sim->rate = sim->pend_rate;
	run_epoch = fake_epoch;
	sim->pend_set = false;
	sim->pend_rate = 0;
	if (sim->pend_has_freq) {
		fake_freq = sim->pend_freq;
	}
	if (sim->pend_has_gain) {
		fake_gain = sim->pend_gain;
	}
	sim->index += 3000000ULL;
	sim->loss_next = true;
	sim->sent_count = 0;
	sim->due0 = nowd();
	send_ctx(sim->socket_fd, &sim->peer, sim->rate);
}

/* True when no data packet is due on this pass: nobody subscribed, the ring gave up (-X), the subscriber went
 * silent, or the next packet is not due yet. */
static bool nothing_due(struct sim *sim, uint64_t spp)
{
	if (!sim->subscribed) {
		nanosleep(&(struct timespec){0, 200000}, NULL);
		return true;
	}
	if (fail_rate != 0U && sim->rate == fail_rate) {
		/* the ring gave up: its context (failed) once a second, no data */
		if (nowd() - sim->last_failed_ctx >= 1.0) {
			sim->last_failed_ctx = nowd();
			send_ctx(sim->socket_fd, &sim->peer, sim->rate);
		}
		nanosleep(&(struct timespec){0, 2000000}, NULL);
		return true;
	}
	if (nowd() - sim->last_renew > 5.0) {
		sim->subscribed = false;
		fprintf(stderr, "vrt_fake: subscriber silent, dropped\n");
		return true;
	}
	if (nowd() < sim->due0 + (double)sim->sent_count * (double)spp / (double)sim->rate) {
		nanosleep(&(struct timespec){0, 100000}, NULL);
		return true;
	}
	return false;
}

static void put_header(const struct sim *sim, uint8_t *buf, size_t body)
{
	const uint64_t seconds = sim->index / sim->rate, picoseconds = (sim->index % sim->rate) * (1000000000000ULL / sim->rate);

	put32(buf, (1U << 28) | (1U << 26) | (3U << 22) | (2U << 20) | ((uint32_t)(sim->count & 15U) << 16) |
		   (uint32_t)((20 + body + 4) / 4));
	put32(buf + 4, STREAM_ID);
	put32(buf + 8, (uint32_t)seconds);
	put32(buf + 12, (uint32_t)(picoseconds >> 32));
	put32(buf + 16, (uint32_t)picoseconds);
}

/* One data packet at the position of the stream (or the loss of it, -l: the next packet carries the flag). */
static void send_data(struct sim *sim, uint64_t spp)
{
	const size_t body = (size_t)sim->pairs * 2U;
	const bool drop = sim->drop_every != 0 &&
			  sim->sent_count % (unsigned long)sim->drop_every == (unsigned long)sim->drop_every - 1UL;
	const bool board_drop = sim->loss_every != 0 &&
				sim->sent_count % (unsigned long)sim->loss_every == (unsigned long)sim->loss_every - 1UL;
	uint32_t trailer = (1U << 30) | (1U << 28) | (1U << 25) | (1U << 24) | ((1U << 30) >> 12) |
			   (sim->loss_next ? (1U << 24) >> 12 : 0U);
	uint8_t buf[2048];

	if (board_drop) {
		/* the board drops this packet's samples; the next carries the flag */
		sim->index += spp;
		sim->bytes += body;
		sim->loss_next = true;
		sim->sent_count++;
		return;
	}
	put_header(sim, buf, body);
	for (size_t k = 0; k < body; k++) {
		buf[20 + k] = sim->over_cycle ? (uint8_t)((sim->bytes + k) & 0x3fU) : (uint8_t)(sim->bytes + k);
	}
	if (sim->over_cycle) {
		/* -O: packet n mod 4 is: flag and a 0x7f byte, flag alone, a 0x80 byte alone, neither (8 bit items) */
		switch (sim->sent_count % 4UL) {
		case 0: buf[20] = 0x7f; trailer |= 1U << 13; break;
		case 1: trailer |= 1U << 13; break;
		case 2: buf[20] = 0x80; break;
		default: break;
		}
	}
	put32(buf + 20 + body, trailer);
	if (!drop) {
		sendto(sim->socket_fd, buf, 24 + body, 0, (struct sockaddr *)&sim->peer, sizeof(sim->peer));
	}
	sim->loss_next = false;
	sim->count++;
	sim->index += spp;
	sim->bytes += body;
	sim->sent_count++;
}

/* One pass: the reboot, one datagram, the pending settings, one data packet when it is due. */
static void run_once(struct sim *sim)
{
	struct sockaddr_in from;
	socklen_t from_length = sizeof(from);
	uint8_t dgram[512];
	ssize_t len;

	if (sim->reboot > 0 && nowd() - sim->start_time >= sim->reboot && !sim->rebooted) {
		sim->rebooted = true;
		sim->secret++;
		sim->subscribed = false;
		fprintf(stderr, "vrt_fake: rebooted\n");
	}
	len = recvfrom(sim->socket_fd, dgram, sizeof(dgram), MSG_DONTWAIT, (struct sockaddr *)&from, &from_length);
	if (len >= 4 && !handle_datagram(sim, dgram, (size_t)len, &from, from_length)) {
		return;
	}
	apply_pending(sim);
	/* samples in a packet, at the rate of this iteration (a change of it is above): pairs of 8 bit items, or the
	 * bytes at 4 bit */
	const uint64_t spp = sim->rate == RATE_4BIT ? (uint64_t)sim->pairs * 2U : (uint64_t)sim->pairs;

	if (!nothing_due(sim, spp)) {
		send_data(sim, spp);
	}
}

int main(int argc, char **argv)
{
	static struct sim sim = {.port = 4992, .pairs = 720, .rate = 2000000, .secret = 1, .seconds = 8,
			       .index = 123456789ULL};

	if (parse_options(&sim, argc, argv) != 0) {
		return 2;
	}
	sim.start_time = nowd();
	sim.socket_fd = open_socket(&sim);
	if (sim.socket_fd < 0) {
		return 2;
	}
	for (;;) {
		const double elapsed = nowd() - sim.start_time;

		if (elapsed >= sim.seconds || (sim.die > 0 && elapsed >= sim.die)) {
			break;
		}
		run_once(&sim);
	}
	fprintf(stderr, "vrt_fake: done\n");
	return 0;
}
