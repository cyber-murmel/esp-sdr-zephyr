// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * soapy_tx: a SoapySDR C API client to test the esdr module's transmit stream over the VRT link
 * (driver=esdr,vrt=<address>) against apps/vrt_49_2/tools/tx_fake.
 *
 *   soapy_tx <device args> [-r rate] [-t seconds] [-F CS8|CS16|CF32] [-A scale] [-b bursts] [-E]
 *                       [-P ms] [-W] [-n samples] [-Q] [-D] [-X ms]
 *
 * Opens the device, sets the TX rate (default 20e6) and frequency, activates a TX stream and writes the
 * board's own test tone (the tables of apps/vrt_49_2/src/tx_tone_gen.h: sample k is entry k mod 351,
 * amplitude 1) for t seconds, rounded to whole packets (a multiple of 702 samples, so that the last packet
 * has no zero padding and tx_fake -B can check every payload word), then writes END_BURST with the last
 * chunk. With -b N it sends N bursts (END_BURST each; the module starts a new session for each).
 * -A scales the tone (CS8: counts; CF32: counts / 127), to test the amplitude limit. -E leaves out
 * END_BURST (the stream is then drained by deactivateStream). -P stalls the application once for ms
 * milliseconds, half a second into the first burst (the ring runs dry: the module plays zeros and says UNDERFLOW).
 * -n sets the samples of a burst exactly (default: the time, rounded to whole packets), so that the last packet
 * of a burst is partial and the module pads it with zeros. -Q does not wait for the end-of-burst event after a
 * burst; at the end it waits for the events of all the bursts, so none may have been lost on the way. -D (with
 * -Q) deactivates at once after the last write instead (the module is then still in the session of the last
 * burst, or still setting it up, and must play what was queued).
 * -X ms deactivates the stream from another thread ms milliseconds after activateStream() was called (which
 * is still waiting, e.g. for `tx arm`): the activation must end at once, not after tx_arm_wait.
 * -W (with -F CS16) writes the board's DAC word tone (txtg_w: 10 bit I and Q, finer than 4 x the iq8 tone) as CS16
 * (value << 6), for a run with tx_fmt=w32 against tx_fake -B.
 *
 * It polls readStreamStatus() between writes and counts UNDERFLOW, TIME_ERROR and END_BURST events; after a
 * burst it waits up to 4 s for the END_BURST event. Prints a summary line and the sensors, exits 1 on a
 * failure to open, activate or write.
 *
 * Build: gcc -O2 -Wall -o soapy_tx soapy_tx.c -I../../../vrt_49_2/src -lSoapySDR -lm -pthread
 */
#define _GNU_SOURCE
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <SoapySDR/Device.h>
#include <SoapySDR/Errors.h>
#include <SoapySDR/Formats.h>
#include <SoapySDR/Logger.h>

#include "tx_tone_gen.h"

#define CHUNK 4096U
#define PKT   702U /* samples of a packet (iq8) */

static double now_s(void)
{
	struct timespec time_spec;

	clock_gettime(CLOCK_MONOTONIC, &time_spec);
	return (double)time_spec.tv_sec + (double)time_spec.tv_nsec * 1e-9;
}

struct deact {
	SoapySDRDevice *dev;
	SoapySDRStream *st;
	unsigned ms;
};

/* -X: deactivate while the activation waits */
static void *deact_thread(void *arg)
{
	struct deact *args = arg;

	usleep(args->ms * 1000U);
	SoapySDRDevice_deactivateStream(args->dev, args->st, 0, 0);
	return NULL;
}

struct options {
	const char *dev_args;
	const char *fmt;
	double rate, seconds, scale;
	int bursts, end_burst, pause_ms, w32tone, quick, nodeact;
	unsigned deact_ms;
	unsigned long long exact;
};

/* What a run works on: the device and stream, the tone table, the counters of the events. */
struct tx_session {
	SoapySDRDevice *dev;
	SoapySDRStream *stream;
	const struct options *opts;
	uint8_t *buf, *table;
	size_t item;
	unsigned long long underflows, time_errs, acks, timeouts, total;
	int failed, paused;
	double t0;
};

static void options_defaults(struct options *opts)
{
	*opts = (struct options){.fmt = SOAPY_SDR_CS8, .rate = 20e6, .seconds = 3.0, .scale = 1.0,
				 .bursts = 1, .end_burst = 1};
}

/* 0, or 2 for the exit status when an option is unknown. */
static int parse_options(int argc, char **argv, struct options *opts)
{
	int opt;

	optind = 2;
	while ((opt = getopt(argc, argv, "r:t:F:A:b:EP:Wn:QDX:")) != -1) {
		switch (opt) {
		case 'r': opts->rate = atof(optarg); break;
		case 't': opts->seconds = atof(optarg); break;
		case 'F': opts->fmt = strcmp(optarg, "CF32") == 0 ? SOAPY_SDR_CF32
			      : strcmp(optarg, "CS16") == 0 ? SOAPY_SDR_CS16 : SOAPY_SDR_CS8; break;
		case 'A': opts->scale = atof(optarg); break;
		case 'b': opts->bursts = atoi(optarg); break;
		case 'E': opts->end_burst = 0; break;
		case 'P': opts->pause_ms = atoi(optarg); break;
		case 'W': opts->w32tone = 1; break;
		case 'n': opts->exact = strtoull(optarg, NULL, 10); break;
		case 'Q': opts->quick = 1; break;
		case 'D': opts->nodeact = 1; break;
		case 'X': opts->deact_ms = (unsigned)atoi(optarg); break;
		default: return 2;
		}
	}
	return 0;
}

/* One period of the tone in the stream format (a table: the generator must be faster than 40 MS/s). */
static void tone_table_fill(uint8_t *table, size_t item, double scale, int w32tone)
{
	for (uint32_t j = 0; j < TXTG_PERIOD; j++) {
		int8_t tone_i = txtg_i8[j], tone_q = txtg_q8[j];

		if (item == 2) {
			int level_i = (int)lround(tone_i * scale), level_q = (int)lround(tone_q * scale);

			table[2 * j] = (uint8_t)(int8_t)(level_i > 127 ? 127 : level_i < -127 ? -127 : level_i);
			table[2 * j + 1] = (uint8_t)(int8_t)(level_q > 127 ? 127 : level_q < -127 ? -127 : level_q);
		} else if (item == 4) {
			int16_t pair[2] = {(int16_t)lround(tone_i * scale * 256.0), (int16_t)lround(tone_q * scale * 256.0)};

			if (w32tone) {
				int word_i = (int)(txtg_w[j] & 0x3ffU), word_q = (int)((txtg_w[j] >> 10) & 0x3ffU);

				pair[0] = (int16_t)((word_i >= 512 ? word_i - 1024 : word_i) * 64);
				pair[1] = (int16_t)((word_q >= 512 ? word_q - 1024 : word_q) * 64);
			}

			memcpy(table + 4 * j, pair, 4);
		} else {
			float pair[2] = {(float)(tone_i * scale / 127.0), (float)(tone_q * scale / 127.0)};

			memcpy(table + 8 * j, pair, 8);
		}
	}
}

/* One stream status event, counted; the code is returned, @p ack tells an END_BURST event. */
static int status_poll(struct tx_session *session, long timeout_us, int *ack)
{
	size_t mask;
	int status_flags = 0;
	long long time_ns;
	int code = SoapySDRDevice_readStreamStatus(session->dev, session->stream, &mask, &status_flags, &time_ns,
						   timeout_us);

	*ack = 0;
	if (code == SOAPY_SDR_UNDERFLOW) {
		session->underflows++;
	} else if (code == SOAPY_SDR_TIME_ERROR) {
		session->time_errs++;
	} else if (code == 0 && (status_flags & SOAPY_SDR_END_BURST)) {
		session->acks++;
		*ack = 1;
	}
	return code;
}

/* The events there are, without waiting for more. */
static void status_drain(struct tx_session *session)
{
	int ack;

	for (;;) {
		int code = status_poll(session, 0, &ack);

		if (code == SOAPY_SDR_TIMEOUT || code == SOAPY_SDR_NOT_SUPPORTED) {
			break;
		}
	}
}

/* Whole runs of the table: a sample at a time would cost more than the module's conversion. */
static void chunk_fill(struct tx_session *session, uint64_t first, size_t count)
{
	uint32_t table_pos = (uint32_t)(first % TXTG_PERIOD);

	for (size_t j = 0; j < count;) {
		size_t run = count - j < TXTG_PERIOD - table_pos ? count - j : TXTG_PERIOD - table_pos;

		memcpy(session->buf + j * session->item, session->table + (size_t)table_pos * session->item, run * session->item);
		j += run;
		table_pos = table_pos + run == TXTG_PERIOD ? 0 : table_pos + (uint32_t)run;
	}
}

/* Writes @p count samples of the chunk; a failure sets session->failed. */
static void chunk_write(struct tx_session *session, size_t count, int flags)
{
	const void *bufs[1] = {session->buf};
	size_t done = 0;

	while (done < count && !session->failed) {
		int write_flags = flags; /* the tail of a partial write still ends the burst */
		int written = SoapySDRDevice_writeStream(session->dev, session->stream, bufs, count - done, &write_flags, 0,
							 100000);

		if (written == SOAPY_SDR_TIMEOUT) {
			session->timeouts++;
			if (now_s() - session->t0 > session->opts->seconds * session->opts->bursts * 3 + 30) {
				printf("WRITE ERROR: stuck\n");
				session->failed = 1;
			}
			continue;
		}
		if (written < 0) {
			printf("WRITE ERROR: %d (%s)\n", written, SoapySDR_errToStr(written));
			session->failed = 1;
			break;
		}
		done += (size_t)written;
		session->total += (unsigned long long)written;
		bufs[0] = session->buf + done * session->item;
	}
}

/* After a burst: up to 4 s for its END_BURST event. */
static void ack_wait(struct tx_session *session)
{
	double wait_start = now_s();
	int ack;

	while (now_s() - wait_start < 4.0) {
		status_poll(session, 100000, &ack);
		if (ack) {
			break;
		}
	}
}

static void burst_send(struct tx_session *session, int burst_nr)
{
	const struct options *opts = session->opts;
	uint64_t n_total = opts->exact ? opts->exact : (uint64_t)(opts->rate * opts->seconds / PKT + 0.5) * PKT;
	uint64_t sent = 0;
	double burst_start = now_s();

	while (sent < n_total && !session->failed) {
		size_t count;
		int flags;

		if (opts->pause_ms > 0 && !session->paused && now_s() - burst_start > 0.5) {
			session->paused = 1;
			usleep((useconds_t)opts->pause_ms * 1000U);
		}
		count = n_total - sent < CHUNK ? (size_t)(n_total - sent) : CHUNK;
		flags = (sent + count == n_total && opts->end_burst) ? SOAPY_SDR_END_BURST : 0;
		chunk_fill(session, sent, count);
		chunk_write(session, count, flags);
		sent += count;
		status_drain(session);
	}
	if (opts->end_burst && !session->failed && !opts->quick) {
		ack_wait(session);
		printf("burst %d: %llu samples, written in %.2f s, burst acks so far %llu\n", burst_nr,
		       (unsigned long long)n_total, now_s() - burst_start, session->acks);
	}
}

/* -Q: the events of all the bursts, none may have been lost on the way. */
static void acks_wait_all(struct tx_session *session)
{
	double wait_start = now_s();
	int ack;

	while (session->acks < (unsigned long long)session->opts->bursts && now_s() - wait_start < 10.0) {
		status_poll(session, 100000, &ack);
	}
}

/* The activation, with -X a thread that deactivates while it waits; the return value is the activation's. */
static int stream_activate(struct tx_session *session)
{
	unsigned deact_ms = session->opts->deact_ms;
	struct deact args = {session->dev, session->stream, deact_ms};
	pthread_t thread;
	int result;

	if (deact_ms != 0 && pthread_create(&thread, NULL, deact_thread, &args) != 0) {
		deact_ms = 0;
	}
	result = SoapySDRDevice_activateStream(session->dev, session->stream, 0, 0, 0);
	if (deact_ms != 0) {
		pthread_join(thread, NULL);
	}
	return result;
}

static void device_report(SoapySDRDevice *dev)
{
	char *hardware = SoapySDRDevice_getHardwareKey(dev);

	printf("TX channels %zu, RX channels %zu\n", SoapySDRDevice_getNumChannels(dev, SOAPY_SDR_TX),
	       SoapySDRDevice_getNumChannels(dev, SOAPY_SDR_RX));
	printf("hardware %s, full duplex %d\n", hardware, (int)SoapySDRDevice_getFullDuplex(dev, SOAPY_SDR_TX, 0));
	free(hardware);
}

/* The end of the run: the sensors read, the stream closed, the counters told. */
static void run_finish(struct tx_session *session)
{
	size_t sensor_count;
	char **keys = SoapySDRDevice_listSensors(session->dev, &sensor_count);

	SoapySDRDevice_deactivateStream(session->dev, session->stream, 0, 0);
	SoapySDRDevice_closeStream(session->dev, session->stream);
	printf("tx: %llu samples in %.2f s, timeouts %llu, UNDERFLOW %llu, TIME_ERROR %llu, END_BURST acks %llu%s\n",
	       session->total, now_s() - session->t0, session->timeouts, session->underflows, session->time_errs, session->acks,
	       session->failed ? ", WRITE ERROR" : "");
	for (size_t k = 0; k < sensor_count; k++) {
		char *value = SoapySDRDevice_readSensor(session->dev, keys[k]);

		printf("sensor %s = %s\n", keys[k], value ? value : "?");
		free(value);
	}
	SoapySDRStrings_clear(&keys, sensor_count);
}

int main(int argc, char **argv)
{
	struct options opts;
	struct tx_session session = {0};
	int result;

	if (argc < 2) {
		fprintf(stderr, "usage: soapy_tx <device args> [-r rate] [-t seconds] [-F CS8|CS16|CF32] [-A scale] "
				"[-b bursts] [-E] [-P ms] [-W] [-n samples] [-Q] [-D] [-X ms]\n");
		return 2;
	}
	options_defaults(&opts);
	opts.dev_args = argv[1];
	if (parse_options(argc, argv, &opts) != 0) {
		return 2;
	}
	session.opts = &opts;
	session.item = strcmp(opts.fmt, SOAPY_SDR_CF32) == 0 ? 8 : strcmp(opts.fmt, SOAPY_SDR_CS16) == 0 ? 4 : 2;
	session.buf = malloc(CHUNK * session.item);
	session.dev = SoapySDRDevice_makeStrArgs(opts.dev_args);
	if (session.dev == NULL || session.buf == NULL) {
		printf("open failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	device_report(session.dev);
	if (SoapySDRDevice_setSampleRate(session.dev, SOAPY_SDR_TX, 0, opts.rate) != 0 ||
	    SoapySDRDevice_setFrequency(session.dev, SOAPY_SDR_TX, 0, 2437e6, NULL) != 0) {
		printf("setup failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	SoapySDRDevice_setGain(session.dev, SOAPY_SDR_TX, 0, 10.0);
	session.stream = SoapySDRDevice_setupStream(session.dev, SOAPY_SDR_TX, opts.fmt, NULL, 0, NULL);
	if (session.stream == NULL) {
		printf("setupStream failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	session.table = malloc(TXTG_PERIOD * session.item);
	tone_table_fill(session.table, session.item, opts.scale, opts.w32tone);
	session.t0 = now_s();
	result = stream_activate(&session);
	if (result != 0) {
		printf("activateStream failed after %.2f s: %d (%s)\n", now_s() - session.t0, result,
		       SoapySDR_errToStr(result));
		SoapySDRDevice_closeStream(session.dev, session.stream);
		SoapySDRDevice_unmake(session.dev);
		return 1;
	}
	printf("activated after %.2f s\n", now_s() - session.t0);
	for (int burst_nr = 0; burst_nr < opts.bursts && !session.failed; burst_nr++) {
		burst_send(&session, burst_nr);
	}
	if (opts.quick && !opts.nodeact && opts.end_burst && !session.failed) {
		acks_wait_all(&session);
	}
	run_finish(&session);
	SoapySDRDevice_unmake(session.dev);
	free(session.buf);
	return session.failed;
}
