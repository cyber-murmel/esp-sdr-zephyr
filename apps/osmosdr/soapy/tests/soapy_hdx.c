// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * soapy_hdx: ONE SoapySDR device with a receive and a transmit stream, as a GNU Radio flowgraph with a source and
 * a sink on the half duplex board (apps/vrt_49_2, tests/vrt_sim.c -H): the transmit stream pauses the receive
 * stream and it resumes when the transmit stream is deactivated.
 *
 *   soapy_hdx <device args> [-r rate] [-s seconds] [-t seconds] [-Q]
 *
 * A reader thread reads the receive stream (100 ms timeouts) for the whole run and counts samples, timeouts and
 * END_BURST flags; the main thread runs the phases and prints one line each:
 *
 *   1. RX alone for s seconds (default 1).
 *   2. TX on the same device for t seconds (default 1), the board's own tone (apps/vrt_49_2/src/tx_tone_gen.h,
 *      a whole number of packets) with END_BURST on the last chunk: the reader gets no samples meanwhile (timeouts);
 *      then the transmit stream is deactivated.
 *   3. The receive stream resumes by itself: samples again, the first ones flagged END_BURST (the gap).
 *   4. RX for s seconds more.
 *
 * With -Q a second round follows with the order reversed: TX is activated first, the receive stream is activated
 * while it is active (it starts when the transmit stream is deactivated: no samples meanwhile), then TX
 * is deactivated and the receive stream is read for s seconds.
 *
 * Other flows, in place of the above (one each):
 *
 *   -X n   n times: the receive stream and the transmit stream are activated by two threads at once (the order and
 *          a stagger of up to 60 ms change from round to round: a flowgraph starts its source and its sink in their own
 *          threads), a short burst is sent, the receive stream must deliver again after it, both are deactivated. Every
 *          round must end with both activations returning 0, the burst through and the receive stream resumed.
 *   -G n   a flowgraph with a burst sink: the receive stream is active all the time and the transmit stream stays
 *          activated while n short bursts, each ended by END_BURST, are sent with a pause between; the receive stream
 *          must deliver in each pause and be told END_BURST after each burst.
 *   -O m   the subscription is let go of in the end: m = 1 deactivates the receive stream between two bursts (the
 *          transmit stream still active), then the transmit stream; m = 2 the transmit stream first. The program exits
 *          with both streams closed, and the board must have no subscriber (the test starts another client at once).
 *   -H     the board is held by another application: both activations (two threads at once, -X's rounds) must end
 *          busy: -EBUSY, or the receive stream armed and then failing with SOAPY_SDR_STREAM_ERROR.
 *
 * Build: gcc -O2 -Wall -o soapy_hdx soapy_hdx.c -I../../../vrt_49_2/src -lSoapySDR -lm -pthread
 * Exits 1 on a failure to open, activate or write, or when a stream does not do what it should.
 */
#define _GNU_SOURCE
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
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
#define PKT   702U

static double now_s(void)
{
	struct timespec time_spec;

	clock_gettime(CLOCK_MONOTONIC, &time_spec);
	return (double)time_spec.tv_sec + (double)time_spec.tv_nsec * 1e-9;
}

static SoapySDRDevice *dev;
static SoapySDRStream *rx, *tx;
static atomic_ullong rx_samples, rx_timeouts, rx_errors, rx_burst, rx_resumes, rx_resumes_flagged;
static atomic_bool reading, quit;
static atomic_int rx_active; /* the reader reads only while the receive stream is active */

/* Samples arrived: counted, and the resume after a pause noted. */
static void rx_data(int count, int flags, double *last_data)
{
	double now = now_s();

	atomic_fetch_add(&rx_samples, (unsigned long long)count);
	if ((flags & SOAPY_SDR_END_BURST) != 0) {
		atomic_fetch_add(&rx_burst, 1);
	}
	if (*last_data != 0 && now - *last_data > 0.3) {
		/* data again after a pause */
		atomic_fetch_add(&rx_resumes, 1);
		if ((flags & SOAPY_SDR_END_BURST) != 0) {
			atomic_fetch_add(&rx_resumes_flagged, 1);
		}
	}
	*last_data = now;
}

static void *reader(void *arg)
{
	static int8_t buf[2 * 8192];
	double last_data = 0;

	(void)arg;
	while (!atomic_load(&quit)) {
		void *bufs[1] = {buf};
		int flags = 0;
		long long time_ns;
		int count;

		if (!atomic_load(&rx_active)) {
			usleep(10000);
			continue;
		}
		atomic_store(&reading, true);
		count = SoapySDRDevice_readStream(dev, rx, bufs, 8192, &flags, &time_ns, 100000);
		if (count > 0) {
			rx_data(count, flags, &last_data);
		} else if (count == SOAPY_SDR_TIMEOUT) {
			atomic_fetch_add(&rx_timeouts, 1);
		} else {
			atomic_fetch_add(&rx_errors, 1);
			usleep(10000);
		}
	}
	return NULL;
}

static unsigned long long snap_samples, snap_timeouts, snap_burst;

static void snap(void)
{
	snap_samples = atomic_load(&rx_samples);
	snap_timeouts = atomic_load(&rx_timeouts);
	snap_burst = atomic_load(&rx_burst);
}

/* The transmit stream: the board's tone, n samples, END_BURST on the last chunk. 0, or -1 on a write error. */
static int write_tone(double rate, double seconds, size_t item, const uint8_t *tbl, unsigned long long *written)
{
	uint64_t total = (uint64_t)(rate * seconds / PKT + 0.5) * PKT, k = 0;
	uint8_t *buf = malloc(CHUNK * item);

	*written = 0;
	while (k < total) {
		size_t count = total - k < CHUNK ? (size_t)(total - k) : CHUNK, done = 0;
		uint32_t table_pos = (uint32_t)(k % TXTG_PERIOD);
		int flags = k + count == total ? SOAPY_SDR_END_BURST : 0;

		for (size_t j = 0; j < count;) {
			size_t run_len = count - j < TXTG_PERIOD - table_pos ? count - j : TXTG_PERIOD - table_pos;

			memcpy(buf + j * item, tbl + (size_t)table_pos * item, run_len * item);
			j += run_len;
			table_pos = table_pos + run_len == TXTG_PERIOD ? 0 : table_pos + (uint32_t)run_len;
		}
		while (done < count) {
			const void *bufs[1] = {buf + done * item};
			int write_flags = flags;
			int written_now = SoapySDRDevice_writeStream(dev, tx, bufs, count - done, &write_flags, 0, 200000);

			if (written_now == SOAPY_SDR_TIMEOUT) {
				continue;
			}
			if (written_now < 0) {
				printf("hdx: WRITE ERROR %d (%s)\n", written_now, SoapySDR_errToStr(written_now));
				free(buf);
				return -1;
			}
			done += (size_t)written_now;
			*written += (unsigned long long)written_now;
		}
		k += count;
	}
	free(buf);
	return 0;
}

/* The END_BURST event of the burst (readStreamStatus), up to 4 s. */
static int wait_burst_end(void)
{
	double start_s = now_s();

	while (now_s() - start_s < 4.0) {
		size_t mask;
		int status_flags = 0;
		long long tns;
		int code = SoapySDRDevice_readStreamStatus(dev, tx, &mask, &status_flags, &tns, 100000);

		if (code == 0 && (status_flags & SOAPY_SDR_END_BURST)) {
			return 1;
		}
	}
	return 0;
}

/* Waits for the receive stream to deliver samples again: seconds, or -1 after limit. */
static double wait_resume(double limit)
{
	double start_s = now_s();
	unsigned long long samples_before = atomic_load(&rx_samples);

	while (now_s() - start_s < limit) {
		if (atomic_load(&rx_samples) > samples_before + 1000) {
			return now_s() - start_s;
		}
		usleep(5000);
	}
	return -1.0;
}


/* ---- the flows of -X, -G, -O, -H ---- */

struct act {
	int stream_tx;     /* which stream this thread activates */
	unsigned delay_us; /* its stagger */
	int ret;
	double took;
};

static void *act_thread(void *arg)
{
	struct act *activation = arg;
	double start_s = now_s();

	usleep(activation->delay_us);
	activation->ret = SoapySDRDevice_activateStream(dev, activation->stream_tx ? tx : rx, 0, 0, 0);
	activation->took = now_s() - start_s;
	return NULL;
}

/* Both streams are activated at once, the order and the stagger from the round number. */
static void activate_both(int round, struct act *rx_act, struct act *tx_act)
{
	pthread_t threads[2];

	*rx_act = (struct act){.stream_tx = 0};
	*tx_act = (struct act){.stream_tx = 1};
	if (round % 2 == 0) {
		rx_act->delay_us = (unsigned)((round * 53) % 400); /* TX first, RX a few hundred us behind it */
	} else {
		/* RX first, TX 0.5 to 60 ms behind it: inside the receive stream's subscription and its settings (50 ms and more) */
		tx_act->delay_us = 500U + (unsigned)((round * 7919) % 60000);
	}
	pthread_create(&threads[0], NULL, act_thread, rx_act);
	pthread_create(&threads[1], NULL, act_thread, tx_act);
	pthread_join(threads[0], NULL);
	pthread_join(threads[1], NULL);
}

static int deactivate_both(void)
{
	atomic_store(&rx_active, 0);
	usleep(250000); /* the reader leaves its read */
	SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
	SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
	return 0;
}

static int flow_conc(int rounds, double rate, const uint8_t *tbl)
{
	int bad = 0;

	for (int i = 0; i < rounds; i++) {
		struct act rx_act, tx_act;
		unsigned long long written = 0, rs0;
		int write_ok = 1, acks = 0;
		double res;

		atomic_store(&rx_active, 0);
		activate_both(i, &rx_act, &tx_act);
		if (rx_act.ret != 0 || tx_act.ret != 0) {
			printf("hdx: conc %d: activation RX %d TX %d (%s first)\n", i, rx_act.ret, tx_act.ret, i % 2 == 0 ? "TX" : "RX");
			bad++;
			deactivate_both();
			continue;
		}
		atomic_store(&rx_active, 1);
		rs0 = atomic_load(&rx_samples);
		if (write_tone(rate, 0.1, 2, tbl, &written) != 0) {
			write_ok = 0;
		}
		acks = wait_burst_end();
		res = wait_resume(3.0);
		if (!write_ok || acks != 1 || res < 0 || written == 0) {
			bad++;
		}
		printf("hdx: conc %d: %s first, RX %d TX %d (%.2f s, %.2f s), wrote %llu, burst ack %d, RX resumed after %.2f s, RX samples %llu\n",
		       i, i % 2 == 0 ? "TX" : "RX", rx_act.ret, tx_act.ret, rx_act.took, tx_act.took, written, acks, res,
		       (unsigned long long)(atomic_load(&rx_samples) - rs0));
		deactivate_both();
	}
	printf("hdx: concurrency: %d rounds, %d bad\n", rounds, bad);
	return bad != 0;
}

static int flow_gaps(int bursts, double rate, const uint8_t *tbl)
{
	unsigned long long resumes0 = atomic_load(&rx_resumes), flagged0 = atomic_load(&rx_resumes_flagged);
	int bad = 0;

	if (SoapySDRDevice_activateStream(dev, rx, 0, 0, 0) != 0) {
		printf("hdx: RX activateStream failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	atomic_store(&rx_active, 1);
	usleep(500000);
	if (SoapySDRDevice_activateStream(dev, tx, 0, 0, 0) != 0) {
		printf("hdx: TX activateStream failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	for (int i = 0; i < bursts; i++) {
		unsigned long long written, samples0;
		int acks;

		if (write_tone(rate, 0.05, 2, tbl, &written) != 0) {
			bad++;
		}
		acks = wait_burst_end();
		samples0 = atomic_load(&rx_samples);
		usleep(900000); /* the pause between bursts: the receive stream is the board's again */
		printf("hdx: burst %d: wrote %llu, ack %d, RX samples in the pause %llu, resumes so far %llu, flagged %llu\n", i, written,
		       acks, atomic_load(&rx_samples) - samples0, atomic_load(&rx_resumes) - resumes0, atomic_load(&rx_resumes_flagged) - flagged0);
		if (acks != 1 || atomic_load(&rx_samples) - samples0 < 1000000ULL) {
			bad++;
		}
	}
	atomic_store(&rx_active, 0);
	usleep(250000);
	SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
	SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
	if (atomic_load(&rx_resumes) - resumes0 != (unsigned long long)bursts || atomic_load(&rx_resumes_flagged) - flagged0 != (unsigned long long)bursts) {
		bad++;
	}
	printf("hdx: bursts: %d, resumes %llu, flagged END_BURST %llu, bad %d\n", bursts, atomic_load(&rx_resumes) - resumes0,
	       atomic_load(&rx_resumes_flagged) - flagged0, bad);
	return bad != 0;
}

static int flow_owed(int mode, double rate, const uint8_t *tbl)
{
	unsigned long long written;
	int bad = 0;

	if (SoapySDRDevice_activateStream(dev, rx, 0, 0, 0) != 0 || SoapySDRDevice_activateStream(dev, tx, 0, 0, 0) != 0) {
		printf("hdx: activateStream failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	atomic_store(&rx_active, 1);
	if (write_tone(rate, 0.05, 2, tbl, &written) != 0 || !wait_burst_end()) {
		bad++;
	}
	usleep(300000); /* between bursts: the session is over, the receive stream has the board */
	atomic_store(&rx_active, 0);
	usleep(250000);
	if (mode == 1) {
		SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
		usleep(100000);
		SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
	} else {
		SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
		usleep(100000);
		SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
	}
	printf("hdx: owed %d: both streams deactivated, burst wrote %llu\n", mode, written);
	return bad != 0;
}

/* The receive stream armed behind the transmit activation: a read must say busy. 2 when it does, 3 when not. */
static int held_read_probe(void)
{
	double start_s = now_s();
	static int8_t buf[2 * 4096];

	for (;;) {
		void *bufs[1] = {buf};
		int flags = 0;
		long long time_ns;
		int got = SoapySDRDevice_readStream(dev, rx, bufs, 4096, &flags, &time_ns, 100000);

		if (got == SOAPY_SDR_STREAM_ERROR) {
			return 2;
		}
		if (got > 0 || now_s() - start_s > 4.0) {
			return 3;
		}
	}
}

static int flow_held(int rounds)
{
	int bad = 0;

	for (int i = 0; i < rounds; i++) {
		struct act rx_act, tx_act;
		int how = 0;

		atomic_store(&rx_active, 0);
		activate_both(i, &rx_act, &tx_act);
		if (tx_act.ret != -16) {
			bad++;
		}
		if (rx_act.ret == -16) {
			how = 1; /* refused at once */
		} else if (rx_act.ret == 0) {
			how = held_read_probe();
		} else {
			bad++;
		}
		if (how == 3 || how == 0) {
			bad++;
		}
		printf("hdx: held %d: TX %d, RX %d, %s\n", i, tx_act.ret, rx_act.ret,
		       how == 1 ? "RX busy at activation" : how == 2 ? "RX armed, then STREAM_ERROR" : "RX did not report busy");
		SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
		SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
	}
	printf("hdx: held: %d rounds, %d bad\n", rounds, bad);
	return bad != 0;
}

struct options {
	double rate, rx_s, tx_s;
	int round2, conc, gaps, owed, held;
};

static pthread_t reader_thread;

/* 0, or 2 for the exit status when an option is unknown. */
static int parse_options(int argc, char **argv, struct options *opts)
{
	int opt;

	optind = 2;
	while ((opt = getopt(argc, argv, "r:s:t:QX:G:O:H")) != -1) {
		switch (opt) {
		case 'r': opts->rate = atof(optarg); break;
		case 's': opts->rx_s = atof(optarg); break;
		case 't': opts->tx_s = atof(optarg); break;
		case 'Q': opts->round2 = 1; break;
		case 'X': opts->conc = atoi(optarg); break;
		case 'G': opts->gaps = atoi(optarg); break;
		case 'O': opts->owed = atoi(optarg); break;
		case 'H': opts->held = 1; break;
		default: return 2;
		}
	}
	return 0;
}

/* Opens the device and sets up both streams: 0, or 1 when it cannot do what the test needs. */
static int device_open(const char *args, double rate)
{
	char *hardware;

	dev = SoapySDRDevice_makeStrArgs(args);
	if (dev == NULL) {
		printf("hdx: open failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	hardware = SoapySDRDevice_getHardwareKey(dev);
	printf("hdx: TX channels %zu, RX channels %zu, hardware %s, full duplex %d\n",
	       SoapySDRDevice_getNumChannels(dev, SOAPY_SDR_TX), SoapySDRDevice_getNumChannels(dev, SOAPY_SDR_RX),
	       hardware, (int)SoapySDRDevice_getFullDuplex(dev, SOAPY_SDR_RX, 0));
	free(hardware);
	if (SoapySDRDevice_getNumChannels(dev, SOAPY_SDR_TX) != 1 || SoapySDRDevice_getNumChannels(dev, SOAPY_SDR_RX) != 1) {
		printf("hdx: the device has no receive and transmit channel\n");
		return 1;
	}
	SoapySDRDevice_setSampleRate(dev, SOAPY_SDR_RX, 0, rate);
	SoapySDRDevice_setSampleRate(dev, SOAPY_SDR_TX, 0, rate);
	SoapySDRDevice_setFrequency(dev, SOAPY_SDR_RX, 0, 2437e6, NULL);
	SoapySDRDevice_setFrequency(dev, SOAPY_SDR_TX, 0, 2437e6, NULL);
	rx = SoapySDRDevice_setupStream(dev, SOAPY_SDR_RX, SOAPY_SDR_CS8, NULL, 0, NULL);
	tx = SoapySDRDevice_setupStream(dev, SOAPY_SDR_TX, SOAPY_SDR_CS8, NULL, 0, NULL);
	if (rx == NULL || tx == NULL) {
		printf("hdx: setupStream failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	return 0;
}

/* The tone table of the board in CS8, one period. */
static uint8_t *tone_table_new(void)
{
	uint8_t *table = malloc(TXTG_PERIOD * 2);

	for (uint32_t j = 0; j < TXTG_PERIOD; j++) {
		table[2 * j] = (uint8_t)txtg_i8[j];
		table[2 * j + 1] = (uint8_t)txtg_q8[j];
	}
	return table;
}

/* Ends a run of one of the flows (-X, -G, -O, -H). */
static int flows_finish(int result)
{
	atomic_store(&rx_active, 0);
	atomic_store(&quit, true);
	pthread_join(reader_thread, NULL);
	SoapySDRDevice_closeStream(dev, rx);
	SoapySDRDevice_closeStream(dev, tx);
	SoapySDRDevice_unmake(dev);
	printf("hdx: %s (RX errors %llu)\n", result ? "FAILED" : "done", atomic_load(&rx_errors));
	return result;
}

/* The phases return PHASE_ABORT when the run cannot go on, else 0 (passed) or 1 (failed). */
#define PHASE_ABORT (-1)

/* 1. receive alone */
static int phase_rx_alone(const struct options *opts)
{
	if (SoapySDRDevice_activateStream(dev, rx, 0, 0, 0) != 0) {
		printf("hdx: RX activateStream failed: %s\n", SoapySDRDevice_lastError());
		return PHASE_ABORT;
	}
	atomic_store(&rx_active, 1);
	snap();
	usleep((useconds_t)(opts->rx_s * 1e6));
	printf("hdx: phase 1: RX alone: %llu samples, timeouts %llu, END_BURST %llu\n", atomic_load(&rx_samples) - snap_samples,
	       atomic_load(&rx_timeouts) - snap_timeouts, atomic_load(&rx_burst) - snap_burst);
	return atomic_load(&rx_samples) - snap_samples == 0;
}

/* 2. transmit on the same device: the receive stream pauses */
static int phase_tx_pause(const struct options *opts, const uint8_t *table)
{
	unsigned long long written;
	double start_s = now_s();
	int result = 0;
	int activation = SoapySDRDevice_activateStream(dev, tx, 0, 0, 0);

	if (activation != 0) {
		printf("hdx: TX activateStream failed: %d (%s): %s\n", activation, SoapySDR_errToStr(activation),
		       SoapySDRDevice_lastError());
		return PHASE_ABORT;
	}
	printf("hdx: phase 2: TX activated after %.2f s\n", now_s() - start_s);
	/* a setting of the receive stream meanwhile is only kept: the board does not take it in a run; the worker
	 * sends it when the board receives again (the board's log says "run: freq 2442000000") */
	start_s = now_s();
	SoapySDRDevice_setFrequency(dev, SOAPY_SDR_RX, 0, 2442e6, NULL);
	printf("hdx: phase 2: RX frequency set during TX: took %.2f s\n", now_s() - start_s);
	snap();
	if (write_tone(opts->rate, opts->tx_s, 2, table, &written) != 0) {
		result = 1;
	}
	printf("hdx: phase 2: TX wrote %llu samples; RX meanwhile: %llu samples, timeouts %llu (END_BURST acks: %d)\n", written,
	       atomic_load(&rx_samples) - snap_samples, atomic_load(&rx_timeouts) - snap_timeouts, wait_burst_end());
	SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
	return result;
}

/* 3. the receive stream resumes by itself */
static int phase_rx_resume(void)
{
	unsigned long long resumes0 = atomic_load(&rx_resumes), flagged0 = atomic_load(&rx_resumes_flagged);
	double resumed_s = wait_resume(8.0);

	usleep(200000);
	printf("hdx: phase 3: RX resumed after %.2f s: resumes %llu, flagged END_BURST %llu\n", resumed_s,
	       atomic_load(&rx_resumes) - resumes0, atomic_load(&rx_resumes_flagged) - flagged0);
	return resumed_s < 0 || atomic_load(&rx_resumes) - resumes0 != 1 ||
	       atomic_load(&rx_resumes_flagged) - flagged0 != 1;
}

/* 4. receive again */
static int phase_rx_again(const struct options *opts)
{
	snap();
	usleep((useconds_t)(opts->rx_s * 1e6));
	printf("hdx: phase 4: RX again: %llu samples, timeouts %llu\n", atomic_load(&rx_samples) - snap_samples,
	       atomic_load(&rx_timeouts) - snap_timeouts);
	return atomic_load(&rx_samples) - snap_samples == 0;
}

/* 5. and 6. (-Q) the other order: TX first, the receive stream is activated while it is active */
static int phase_reverse(const struct options *opts, const uint8_t *table)
{
	unsigned long long written;
	int result = 0, activation;
	double resumed_s;

	atomic_store(&rx_active, 0);
	usleep(300000); /* the reader leaves its read */
	SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
	usleep(500000);
	activation = SoapySDRDevice_activateStream(dev, tx, 0, 0, 0);
	if (activation != 0) {
		printf("hdx: TX activateStream failed: %d\n", activation);
		return PHASE_ABORT;
	}
	activation = SoapySDRDevice_activateStream(dev, rx, 0, 0, 0);
	printf("hdx: phase 5: RX activated while TX is active: returned %d\n", activation);
	if (activation != 0) {
		result = 1;
	}
	atomic_store(&rx_active, 1);
	snap();
	if (write_tone(opts->rate, opts->tx_s, 2, table, &written) != 0) {
		result = 1;
	}
	printf("hdx: phase 5: TX wrote %llu samples; RX meanwhile: %llu samples (END_BURST acks: %d)\n", written,
	       atomic_load(&rx_samples) - snap_samples, wait_burst_end());
	if (atomic_load(&rx_samples) - snap_samples != 0) {
		result = 1;
	}
	SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
	resumed_s = wait_resume(8.0);
	snap();
	usleep((useconds_t)(opts->rx_s * 1e6));
	printf("hdx: phase 6: RX started after the transmit stream: after %.2f s, %llu samples, timeouts %llu\n", resumed_s,
	       atomic_load(&rx_samples) - snap_samples, atomic_load(&rx_timeouts) - snap_timeouts);
	if (resumed_s < 0) {
		result = 1;
	}
	return result;
}

static void sensors_print(void)
{
	size_t sensor_count;
	char **keys = SoapySDRDevice_listSensors(dev, &sensor_count);

	for (size_t k = 0; k < sensor_count; k++) {
		char *value = SoapySDRDevice_readSensor(dev, keys[k]);

		printf("sensor %s = %s\n", keys[k], value ? value : "?");
		free(value);
	}
	SoapySDRStrings_clear(&keys, sensor_count);
}

/* The phases in their order; 0, or 1 when one failed. PHASE_ABORT ends the run without cleanup, as before. */
static int phases_run(const struct options *opts, const uint8_t *table)
{
	int result = 0, status = phase_rx_alone(opts);

	if (status == PHASE_ABORT) {
		return PHASE_ABORT;
	}
	result |= status;
	status = phase_tx_pause(opts, table);
	if (status == PHASE_ABORT) {
		return PHASE_ABORT;
	}
	result |= status;
	result |= phase_rx_resume();
	result |= phase_rx_again(opts);
	if (opts->round2) {
		status = phase_reverse(opts, table);
		if (status == PHASE_ABORT) {
			return PHASE_ABORT;
		}
		result |= status;
	}
	return result;
}

int main(int argc, char **argv)
{
	struct options opts = {.rate = 20e6, .rx_s = 1.0, .tx_s = 1.0};
	uint8_t *table;
	int result;

	if (argc < 2) {
		fprintf(stderr, "usage: soapy_hdx <device args> [-r rate] [-s seconds] [-t seconds] [-Q] [-X n | -G n | -O 1|2 | -H]\n");
		return 2;
	}
	if (parse_options(argc, argv, &opts) != 0) {
		return 2;
	}
	if (device_open(argv[1], opts.rate) != 0) {
		return 1;
	}
	table = tone_table_new();
	pthread_create(&reader_thread, NULL, reader, NULL);
	if (opts.conc > 0 || opts.gaps > 0 || opts.owed > 0 || opts.held) {
		result = opts.conc > 0 ? flow_conc(opts.conc, opts.rate, table)
			 : opts.gaps > 0 ? flow_gaps(opts.gaps, opts.rate, table)
			 : opts.owed > 0 ? flow_owed(opts.owed, opts.rate, table) : flow_held(6);
		return flows_finish(result);
	}
	result = phases_run(&opts, table);
	if (result == PHASE_ABORT) {
		return 1;
	}
	atomic_store(&rx_active, 0);
	atomic_store(&quit, true);
	pthread_join(reader_thread, NULL);
	SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
	SoapySDRDevice_closeStream(dev, rx);
	SoapySDRDevice_closeStream(dev, tx);
	sensors_print();
	SoapySDRDevice_unmake(dev);
	printf("hdx: %s (RX errors %llu)\n", result ? "FAILED" : "done", atomic_load(&rx_errors));
	return result;
}
