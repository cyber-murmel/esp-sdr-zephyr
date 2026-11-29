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
 *   2. TX on the same device for t seconds (default 1), the board's own tone (apps/txstream_eth/src/tx_tone_gen.h,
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
 * Build: gcc -O2 -Wall -o soapy_hdx soapy_hdx.c -I../../../txstream_eth/src -lSoapySDR -lm -pthread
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
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static SoapySDRDevice *dev;
static SoapySDRStream *rx, *tx;
static atomic_ullong rx_samples, rx_timeouts, rx_errors, rx_burst, rx_resumes, rx_resumes_flagged;
static atomic_bool reading, quit;
static atomic_int rx_active; /* the reader reads only while the receive stream is active */

static void *reader(void *arg)
{
	static int8_t buf[2 * 8192];
	double last_data = 0;

	(void)arg;
	while (!atomic_load(&quit)) {
		void *bufs[1] = {buf};
		int flags = 0;
		long long ts;
		int n;

		if (!atomic_load(&rx_active)) {
			usleep(10000);
			continue;
		}
		atomic_store(&reading, true);
		n = SoapySDRDevice_readStream(dev, rx, bufs, 8192, &flags, &ts, 100000);
		if (n > 0) {
			double t = now_s();

			atomic_fetch_add(&rx_samples, (unsigned long long)n);
			if ((flags & SOAPY_SDR_END_BURST) != 0) {
				atomic_fetch_add(&rx_burst, 1);
			}
			if (last_data != 0 && t - last_data > 0.3) {
				/* data again after a pause */
				atomic_fetch_add(&rx_resumes, 1);
				if ((flags & SOAPY_SDR_END_BURST) != 0) {
					atomic_fetch_add(&rx_resumes_flagged, 1);
				}
			}
			last_data = t;
		} else if (n == SOAPY_SDR_TIMEOUT) {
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
		size_t n = total - k < CHUNK ? (size_t)(total - k) : CHUNK, done = 0;
		uint32_t at = (uint32_t)(k % TXTG_PERIOD);
		int flags = k + n == total ? SOAPY_SDR_END_BURST : 0;

		for (size_t j = 0; j < n;) {
			size_t m = n - j < TXTG_PERIOD - at ? n - j : TXTG_PERIOD - at;

			memcpy(buf + j * item, tbl + (size_t)at * item, m * item);
			j += m;
			at = at + m == TXTG_PERIOD ? 0 : at + (uint32_t)m;
		}
		while (done < n) {
			const void *bufs[1] = {buf + done * item};
			int fl = flags;
			int w = SoapySDRDevice_writeStream(dev, tx, bufs, n - done, &fl, 0, 200000);

			if (w == SOAPY_SDR_TIMEOUT) {
				continue;
			}
			if (w < 0) {
				printf("hdx: WRITE ERROR %d (%s)\n", w, SoapySDR_errToStr(w));
				free(buf);
				return -1;
			}
			done += (size_t)w;
			*written += (unsigned long long)w;
		}
		k += n;
	}
	free(buf);
	return 0;
}

/* The END_BURST event of the burst (readStreamStatus), up to 4 s. */
static int wait_burst_end(void)
{
	double t0 = now_s();

	while (now_s() - t0 < 4.0) {
		size_t mask;
		int sf = 0;
		long long tns;
		int s = SoapySDRDevice_readStreamStatus(dev, tx, &mask, &sf, &tns, 100000);

		if (s == 0 && (sf & SOAPY_SDR_END_BURST)) {
			return 1;
		}
	}
	return 0;
}

/* Waits for the receive stream to deliver samples again: seconds, or -1 after limit. */
static double wait_resume(double limit)
{
	double t0 = now_s();
	unsigned long long s0 = atomic_load(&rx_samples);

	while (now_s() - t0 < limit) {
		if (atomic_load(&rx_samples) > s0 + 1000) {
			return now_s() - t0;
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
	struct act *a = arg;
	double t0 = now_s();

	usleep(a->delay_us);
	a->ret = SoapySDRDevice_activateStream(dev, a->stream_tx ? tx : rx, 0, 0, 0);
	a->took = now_s() - t0;
	return NULL;
}

/* Both streams are activated at once, the order and the stagger from the round number. */
static void activate_both(int round, struct act *r, struct act *t)
{
	pthread_t th[2];

	*r = (struct act){.stream_tx = 0};
	*t = (struct act){.stream_tx = 1};
	if (round % 2 == 0) {
		r->delay_us = (unsigned)((round * 53) % 400); /* TX first, RX a few hundred us behind it */
	} else {
		/* RX first, TX 0.5 to 60 ms behind it: inside the receive stream's subscription and its settings (50 ms and more) */
		t->delay_us = 500U + (unsigned)((round * 7919) % 60000);
	}
	pthread_create(&th[0], NULL, act_thread, r);
	pthread_create(&th[1], NULL, act_thread, t);
	pthread_join(th[0], NULL);
	pthread_join(th[1], NULL);
}

static int deactivate_both(void)
{
	atomic_store(&rx_active, 0);
	usleep(250000); /* the reader leaves its read */
	SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
	SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
	return 0;
}

static int flow_conc(int n, double rate, const uint8_t *tbl)
{
	int bad = 0;

	for (int i = 0; i < n; i++) {
		struct act r, t;
		unsigned long long w = 0, rs0;
		int ok = 1, acks = 0;
		double res;

		atomic_store(&rx_active, 0);
		activate_both(i, &r, &t);
		if (r.ret != 0 || t.ret != 0) {
			printf("hdx: conc %d: activation RX %d TX %d (%s first)\n", i, r.ret, t.ret, i % 2 == 0 ? "TX" : "RX");
			bad++;
			deactivate_both();
			continue;
		}
		atomic_store(&rx_active, 1);
		rs0 = atomic_load(&rx_samples);
		if (write_tone(rate, 0.1, 2, tbl, &w) != 0) {
			ok = 0;
		}
		acks = wait_burst_end();
		res = wait_resume(3.0);
		if (!ok || acks != 1 || res < 0 || w == 0) {
			bad++;
		}
		printf("hdx: conc %d: %s first, RX %d TX %d (%.2f s, %.2f s), wrote %llu, burst ack %d, RX resumed after %.2f s, RX samples %llu\n",
		       i, i % 2 == 0 ? "TX" : "RX", r.ret, t.ret, r.took, t.took, w, acks, res,
		       (unsigned long long)(atomic_load(&rx_samples) - rs0));
		deactivate_both();
	}
	printf("hdx: concurrency: %d rounds, %d bad\n", n, bad);
	return bad != 0;
}

static int flow_gaps(int n, double rate, const uint8_t *tbl)
{
	unsigned long long b0 = atomic_load(&rx_resumes), f0 = atomic_load(&rx_resumes_flagged);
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
	for (int i = 0; i < n; i++) {
		unsigned long long w, s0;
		int acks;

		if (write_tone(rate, 0.05, 2, tbl, &w) != 0) {
			bad++;
		}
		acks = wait_burst_end();
		s0 = atomic_load(&rx_samples);
		usleep(900000); /* the pause between bursts: the receive stream is the board's again */
		printf("hdx: burst %d: wrote %llu, ack %d, RX samples in the pause %llu, resumes so far %llu, flagged %llu\n", i, w,
		       acks, atomic_load(&rx_samples) - s0, atomic_load(&rx_resumes) - b0, atomic_load(&rx_resumes_flagged) - f0);
		if (acks != 1 || atomic_load(&rx_samples) - s0 < 1000000ULL) {
			bad++;
		}
	}
	atomic_store(&rx_active, 0);
	usleep(250000);
	SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
	SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
	if (atomic_load(&rx_resumes) - b0 != (unsigned long long)n || atomic_load(&rx_resumes_flagged) - f0 != (unsigned long long)n) {
		bad++;
	}
	printf("hdx: bursts: %d, resumes %llu, flagged END_BURST %llu, bad %d\n", n, atomic_load(&rx_resumes) - b0,
	       atomic_load(&rx_resumes_flagged) - f0, bad);
	return bad != 0;
}

static int flow_owed(int mode, double rate, const uint8_t *tbl)
{
	unsigned long long w;
	int bad = 0;

	if (SoapySDRDevice_activateStream(dev, rx, 0, 0, 0) != 0 || SoapySDRDevice_activateStream(dev, tx, 0, 0, 0) != 0) {
		printf("hdx: activateStream failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	atomic_store(&rx_active, 1);
	if (write_tone(rate, 0.05, 2, tbl, &w) != 0 || !wait_burst_end()) {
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
	printf("hdx: owed %d: both streams deactivated, burst wrote %llu\n", mode, w);
	return bad != 0;
}

static int flow_held(int n)
{
	int bad = 0;

	for (int i = 0; i < n; i++) {
		struct act r, t;
		int how = 0;

		atomic_store(&rx_active, 0);
		activate_both(i, &r, &t);
		if (t.ret != -16) {
			bad++;
		}
		if (r.ret == -16) {
			how = 1; /* refused at once */
		} else if (r.ret == 0) {
			/* armed behind the transmit activation: a read must say busy */
			double t0 = now_s();
			static int8_t buf[2 * 4096];

			how = 2;
			for (;;) {
				void *bufs[1] = {buf};
				int flags = 0;
				long long ts;
				int k = SoapySDRDevice_readStream(dev, rx, bufs, 4096, &flags, &ts, 100000);

				if (k == SOAPY_SDR_STREAM_ERROR) {
					break;
				}
				if (k > 0 || now_s() - t0 > 4.0) {
					how = 3;
					break;
				}
			}
		} else {
			bad++;
		}
		if (how == 3 || how == 0) {
			bad++;
		}
		printf("hdx: held %d: TX %d, RX %d, %s\n", i, t.ret, r.ret,
		       how == 1 ? "RX busy at activation" : how == 2 ? "RX armed, then STREAM_ERROR" : "RX did not report busy");
		SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
		SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
	}
	printf("hdx: held: %d rounds, %d bad\n", n, bad);
	return bad != 0;
}

int main(int argc, char **argv)
{
	double rate = 20e6, rx_s = 1.0, tx_s = 1.0;
	int opt, round2 = 0, rc = 0, conc = 0, gaps = 0, owed = 0, held = 0;
	pthread_t th;
	uint8_t *tbl;
	const size_t item = 2;

	if (argc < 2) {
		fprintf(stderr, "usage: soapy_hdx <device args> [-r rate] [-s seconds] [-t seconds] [-Q] [-X n | -G n | -O 1|2 | -H]\n");
		return 2;
	}
	optind = 2;
	while ((opt = getopt(argc, argv, "r:s:t:QX:G:O:H")) != -1) {
		switch (opt) {
		case 'r': rate = atof(optarg); break;
		case 's': rx_s = atof(optarg); break;
		case 't': tx_s = atof(optarg); break;
		case 'Q': round2 = 1; break;
		case 'X': conc = atoi(optarg); break;
		case 'G': gaps = atoi(optarg); break;
		case 'O': owed = atoi(optarg); break;
		case 'H': held = 1; break;
		default: return 2;
		}
	}
	dev = SoapySDRDevice_makeStrArgs(argv[1]);
	if (dev == NULL) {
		printf("hdx: open failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	{
		char *hw = SoapySDRDevice_getHardwareKey(dev);

		printf("hdx: TX channels %zu, RX channels %zu, hardware %s, full duplex %d\n",
		       SoapySDRDevice_getNumChannels(dev, SOAPY_SDR_TX), SoapySDRDevice_getNumChannels(dev, SOAPY_SDR_RX), hw,
		       (int)SoapySDRDevice_getFullDuplex(dev, SOAPY_SDR_RX, 0));
		free(hw);
	}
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
	tbl = malloc(TXTG_PERIOD * item);
	for (uint32_t j = 0; j < TXTG_PERIOD; j++) {
		tbl[2 * j] = (uint8_t)txtg_i8[j];
		tbl[2 * j + 1] = (uint8_t)txtg_q8[j];
	}
	pthread_create(&th, NULL, reader, NULL);
	if (conc > 0 || gaps > 0 || owed > 0 || held) {
		rc = conc > 0 ? flow_conc(conc, rate, tbl) : gaps > 0 ? flow_gaps(gaps, rate, tbl)
		     : owed > 0 ? flow_owed(owed, rate, tbl) : flow_held(6);
		atomic_store(&rx_active, 0);
		atomic_store(&quit, true);
		pthread_join(th, NULL);
		SoapySDRDevice_closeStream(dev, rx);
		SoapySDRDevice_closeStream(dev, tx);
		SoapySDRDevice_unmake(dev);
		printf("hdx: %s (RX errors %llu)\n", rc ? "FAILED" : "done", atomic_load(&rx_errors));
		return rc;
	}

	/* 1. receive alone */
	if (SoapySDRDevice_activateStream(dev, rx, 0, 0, 0) != 0) {
		printf("hdx: RX activateStream failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	atomic_store(&rx_active, 1);
	snap();
	usleep((useconds_t)(rx_s * 1e6));
	printf("hdx: phase 1: RX alone: %llu samples, timeouts %llu, END_BURST %llu\n", atomic_load(&rx_samples) - snap_samples,
	       atomic_load(&rx_timeouts) - snap_timeouts, atomic_load(&rx_burst) - snap_burst);
	if (atomic_load(&rx_samples) - snap_samples == 0) {
		rc = 1;
	}

	/* 2. transmit on the same device: the receive stream pauses */
	{
		unsigned long long w;
		double t0 = now_s();
		int r = SoapySDRDevice_activateStream(dev, tx, 0, 0, 0);

		if (r != 0) {
			printf("hdx: TX activateStream failed: %d (%s): %s\n", r, SoapySDR_errToStr(r), SoapySDRDevice_lastError());
			return 1;
		}
		printf("hdx: phase 2: TX activated after %.2f s\n", now_s() - t0);
		/* a setting of the receive stream meanwhile is only kept: the board does not take it in a run; the worker
		 * sends it when the board receives again (the board's log says "run: freq 2442000000") */
		t0 = now_s();
		SoapySDRDevice_setFrequency(dev, SOAPY_SDR_RX, 0, 2442e6, NULL);
		printf("hdx: phase 2: RX frequency set during TX: took %.2f s\n", now_s() - t0);
		snap();
		if (write_tone(rate, tx_s, item, tbl, &w) != 0) {
			rc = 1;
		}
		printf("hdx: phase 2: TX wrote %llu samples; RX meanwhile: %llu samples, timeouts %llu (END_BURST acks: %d)\n", w,
		       atomic_load(&rx_samples) - snap_samples, atomic_load(&rx_timeouts) - snap_timeouts, wait_burst_end());
		SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
	}

	/* 3. the receive stream resumes by itself */
	{
		unsigned long long b0 = atomic_load(&rx_resumes), f0 = atomic_load(&rx_resumes_flagged);
		double t = wait_resume(8.0);

		usleep(200000);
		printf("hdx: phase 3: RX resumed after %.2f s: resumes %llu, flagged END_BURST %llu\n", t,
		       atomic_load(&rx_resumes) - b0, atomic_load(&rx_resumes_flagged) - f0);
		if (t < 0 || atomic_load(&rx_resumes) - b0 != 1 || atomic_load(&rx_resumes_flagged) - f0 != 1) {
			rc = 1;
		}
	}

	/* 4. receive again */
	snap();
	usleep((useconds_t)(rx_s * 1e6));
	printf("hdx: phase 4: RX again: %llu samples, timeouts %llu\n", atomic_load(&rx_samples) - snap_samples,
	       atomic_load(&rx_timeouts) - snap_timeouts);
	if (atomic_load(&rx_samples) - snap_samples == 0) {
		rc = 1;
	}

	if (round2) {
		unsigned long long w;
		int r;
		double t;

		/* the other order: TX first, the receive stream is activated while it is active */
		atomic_store(&rx_active, 0);
		usleep(300000); /* the reader leaves its read */
		SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
		usleep(500000);
		r = SoapySDRDevice_activateStream(dev, tx, 0, 0, 0);
		if (r != 0) {
			printf("hdx: TX activateStream failed: %d\n", r);
			return 1;
		}
		r = SoapySDRDevice_activateStream(dev, rx, 0, 0, 0);
		printf("hdx: phase 5: RX activated while TX is active: returned %d\n", r);
		if (r != 0) {
			rc = 1;
		}
		atomic_store(&rx_active, 1);
		snap();
		if (write_tone(rate, tx_s, item, tbl, &w) != 0) {
			rc = 1;
		}
		printf("hdx: phase 5: TX wrote %llu samples; RX meanwhile: %llu samples (END_BURST acks: %d)\n", w,
		       atomic_load(&rx_samples) - snap_samples, wait_burst_end());
		if (atomic_load(&rx_samples) - snap_samples != 0) {
			rc = 1;
		}
		SoapySDRDevice_deactivateStream(dev, tx, 0, 0);
		t = wait_resume(8.0);
		snap();
		usleep((useconds_t)(rx_s * 1e6));
		printf("hdx: phase 6: RX started after the transmit stream: after %.2f s, %llu samples, timeouts %llu\n", t,
		       atomic_load(&rx_samples) - snap_samples, atomic_load(&rx_timeouts) - snap_timeouts);
		if (t < 0) {
			rc = 1;
		}
	}
	atomic_store(&rx_active, 0);
	atomic_store(&quit, true);
	pthread_join(th, NULL);
	SoapySDRDevice_deactivateStream(dev, rx, 0, 0);
	SoapySDRDevice_closeStream(dev, rx);
	SoapySDRDevice_closeStream(dev, tx);
	{
		size_t ns;
		char **keys = SoapySDRDevice_listSensors(dev, &ns);

		for (size_t k = 0; k < ns; k++) {
			char *v = SoapySDRDevice_readSensor(dev, keys[k]);

			printf("sensor %s = %s\n", keys[k], v ? v : "?");
			free(v);
		}
		SoapySDRStrings_clear(&keys, ns);
	}
	SoapySDRDevice_unmake(dev);
	printf("hdx: %s (RX errors %llu)\n", rc ? "FAILED" : "done", atomic_load(&rx_errors));
	return rc;
}
