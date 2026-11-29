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

int main(int argc, char **argv)
{
	double rate = 20e6, rx_s = 1.0, tx_s = 1.0;
	int opt, round2 = 0, rc = 0;
	pthread_t th;
	uint8_t *tbl;
	const size_t item = 2;

	if (argc < 2) {
		fprintf(stderr, "usage: soapy_hdx <device args> [-r rate] [-s seconds] [-t seconds] [-Q]\n");
		return 2;
	}
	optind = 2;
	while ((opt = getopt(argc, argv, "r:s:t:Q")) != -1) {
		switch (opt) {
		case 'r': rate = atof(optarg); break;
		case 's': rx_s = atof(optarg); break;
		case 't': tx_s = atof(optarg); break;
		case 'Q': round2 = 1; break;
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
