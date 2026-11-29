// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * soapy_tx: a SoapySDR C API client to test the esdr module's transmit stream over the VRT link
 * (driver=esdr,vrt=<address>) against apps/txstream_eth/tools/tx_fake.
 *
 *   soapy_tx <device args> [-r rate] [-t seconds] [-F CS8|CS16|CF32] [-A scale] [-b bursts] [-E]
 *                       [-P ms] [-W] [-n samples] [-Q] [-D] [-X ms]
 *
 * Opens the device, sets the TX rate (default 20e6) and frequency, activates a TX stream and writes the
 * board's own test tone (the tables of apps/txstream_eth/src/tx_tone_gen.h: sample k is entry k mod 351,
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
 * Build: gcc -O2 -Wall -o soapy_tx soapy_tx.c -I../../../txstream_eth/src -lSoapySDR -lm -pthread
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
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

struct deact {
	SoapySDRDevice *dev;
	SoapySDRStream *st;
	unsigned ms;
};

/* -X: deactivate while the activation waits */
static void *deact_thread(void *arg)
{
	struct deact *d = arg;

	usleep(d->ms * 1000U);
	SoapySDRDevice_deactivateStream(d->dev, d->st, 0, 0);
	return NULL;
}

int main(int argc, char **argv)
{
	const char *dev_args = NULL, *fmt = SOAPY_SDR_CS8;
	double rate = 20e6, seconds = 3.0, scale = 1.0;
	int bursts = 1, opt, rc = 0, end_burst = 1, pause_ms = 0, paused = 0, w32tone = 0, quick = 0, nodeact = 0;
	unsigned deact_ms = 0;
	unsigned long long exact = 0;
	unsigned long long underflows = 0, time_errs = 0, acks = 0, timeouts = 0, total = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: soapy_tx <device args> [-r rate] [-t seconds] [-F CS8|CS16|CF32] [-A scale] "
				"[-b bursts] [-E] [-P ms] [-W] [-n samples] [-Q] [-D] [-X ms]\n");
		return 2;
	}
	dev_args = argv[1];
	optind = 2;
	while ((opt = getopt(argc, argv, "r:t:F:A:b:EP:Wn:QDX:")) != -1) {
		switch (opt) {
		case 'r': rate = atof(optarg); break;
		case 't': seconds = atof(optarg); break;
		case 'F': fmt = strcmp(optarg, "CF32") == 0 ? SOAPY_SDR_CF32
			      : strcmp(optarg, "CS16") == 0 ? SOAPY_SDR_CS16 : SOAPY_SDR_CS8; break;
		case 'A': scale = atof(optarg); break;
		case 'b': bursts = atoi(optarg); break;
		case 'E': end_burst = 0; break;
		case 'P': pause_ms = atoi(optarg); break;
		case 'W': w32tone = 1; break;
		case 'n': exact = strtoull(optarg, NULL, 10); break;
		case 'Q': quick = 1; break;
		case 'D': nodeact = 1; break;
		case 'X': deact_ms = (unsigned)atoi(optarg); break;
		default: return 2;
		}
	}
	const size_t item = strcmp(fmt, SOAPY_SDR_CF32) == 0 ? 8 : strcmp(fmt, SOAPY_SDR_CS16) == 0 ? 4 : 2;
	uint8_t *buf = malloc(CHUNK * item);
	SoapySDRDevice *dev = SoapySDRDevice_makeStrArgs(dev_args);

	if (dev == NULL || buf == NULL) {
		printf("open failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	printf("TX channels %zu, RX channels %zu\n", SoapySDRDevice_getNumChannels(dev, SOAPY_SDR_TX),
	       SoapySDRDevice_getNumChannels(dev, SOAPY_SDR_RX));
	{
		char *hw = SoapySDRDevice_getHardwareKey(dev);

		printf("hardware %s, full duplex %d\n", hw, (int)SoapySDRDevice_getFullDuplex(dev, SOAPY_SDR_TX, 0));
		free(hw);
	}
	if (SoapySDRDevice_setSampleRate(dev, SOAPY_SDR_TX, 0, rate) != 0 ||
	    SoapySDRDevice_setFrequency(dev, SOAPY_SDR_TX, 0, 2437e6, NULL) != 0) {
		printf("setup failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	SoapySDRDevice_setGain(dev, SOAPY_SDR_TX, 0, 10.0);
	SoapySDRStream *st = SoapySDRDevice_setupStream(dev, SOAPY_SDR_TX, fmt, NULL, 0, NULL);

	if (st == NULL) {
		printf("setupStream failed: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	/* one period of the tone in the stream format (a table: the generator must be faster than 40 MS/s) */
	uint8_t *tbl = malloc(TXTG_PERIOD * item);

	for (uint32_t j = 0; j < TXTG_PERIOD; j++) {
		int8_t i8 = txtg_i8[j], q8 = txtg_q8[j];

		if (item == 2) {
			int iv = (int)lround(i8 * scale), qv = (int)lround(q8 * scale);

			tbl[2 * j] = (uint8_t)(int8_t)(iv > 127 ? 127 : iv < -127 ? -127 : iv);
			tbl[2 * j + 1] = (uint8_t)(int8_t)(qv > 127 ? 127 : qv < -127 ? -127 : qv);
		} else if (item == 4) {
			int16_t v[2] = {(int16_t)lround(i8 * scale * 256.0), (int16_t)lround(q8 * scale * 256.0)};

			if (w32tone) {
				int iw = (int)(txtg_w[j] & 0x3ffU), qw = (int)((txtg_w[j] >> 10) & 0x3ffU);

				v[0] = (int16_t)((iw >= 512 ? iw - 1024 : iw) * 64);
				v[1] = (int16_t)((qw >= 512 ? qw - 1024 : qw) * 64);
			}

			memcpy(tbl + 4 * j, v, 4);
		} else {
			float v[2] = {(float)(i8 * scale / 127.0), (float)(q8 * scale / 127.0)};

			memcpy(tbl + 8 * j, v, 8);
		}
	}
	double t0 = now_s();
	struct deact dx = {dev, st, deact_ms};
	pthread_t dth;

	if (deact_ms != 0 && pthread_create(&dth, NULL, deact_thread, &dx) != 0) {
		deact_ms = 0;
	}
	int r = SoapySDRDevice_activateStream(dev, st, 0, 0, 0);

	if (deact_ms != 0) {
		pthread_join(dth, NULL);
	}

	if (r != 0) {
		printf("activateStream failed after %.2f s: %d (%s)\n", now_s() - t0, r, SoapySDR_errToStr(r));
		SoapySDRDevice_closeStream(dev, st);
		SoapySDRDevice_unmake(dev);
		return 1;
	}
	printf("activated after %.2f s\n", now_s() - t0);

	for (int b = 0; b < bursts && rc == 0; b++) {
		uint64_t n_total = exact ? exact : (uint64_t)(rate * seconds / PKT + 0.5) * PKT, k = 0;
		double tb = now_s();

		while (k < n_total && rc == 0) {
			if (pause_ms > 0 && !paused && now_s() - tb > 0.5) {
				paused = 1;
				usleep((useconds_t)pause_ms * 1000U);
			}
			size_t n = n_total - k < CHUNK ? (size_t)(n_total - k) : CHUNK;
			int flags = (k + n == n_total && end_burst) ? SOAPY_SDR_END_BURST : 0;
			const void *bufs[1] = {buf};

			{
				/* whole runs of the table: a sample at a time would cost more than the module's conversion */
				uint32_t at = (uint32_t)(k % TXTG_PERIOD);

				for (size_t j = 0; j < n;) {
					size_t m = n - j < TXTG_PERIOD - at ? n - j : TXTG_PERIOD - at;

					memcpy(buf + j * item, tbl + (size_t)at * item, m * item);
					j += m;
					at = at + m == TXTG_PERIOD ? 0 : at + (uint32_t)m;
				}
			}
			size_t done = 0;

			while (done < n && rc == 0) {
				int fl = flags; /* the tail of a partial write still ends the burst */
				int w = SoapySDRDevice_writeStream(dev, st, bufs, n - done, &fl, 0, 100000);

				if (w == SOAPY_SDR_TIMEOUT) {
					timeouts++;
					if (now_s() - t0 > seconds * bursts * 3 + 30) {
						printf("WRITE ERROR: stuck\n");
						rc = 1;
					}
					continue;
				}
				if (w < 0) {
					printf("WRITE ERROR: %d (%s)\n", w, SoapySDR_errToStr(w));
					rc = 1;
					break;
				}
				done += (size_t)w;
				total += (unsigned long long)w;
				bufs[0] = buf + done * item;
			}
			k += n;
			for (;;) {
				size_t mask;
				int sf = 0;
				long long tns;
				int s = SoapySDRDevice_readStreamStatus(dev, st, &mask, &sf, &tns, 0);

				if (s == SOAPY_SDR_TIMEOUT || s == SOAPY_SDR_NOT_SUPPORTED) {
					break;
				}
				if (s == SOAPY_SDR_UNDERFLOW) {
					underflows++;
				} else if (s == SOAPY_SDR_TIME_ERROR) {
					time_errs++;
				} else if (s == 0 && (sf & SOAPY_SDR_END_BURST)) {
					acks++;
				}
			}
		}
		if (end_burst && rc == 0 && !quick) {
			double tw = now_s();

			while (now_s() - tw < 4.0) {
				size_t mask;
				int sf = 0;
				long long tns;
				int s = SoapySDRDevice_readStreamStatus(dev, st, &mask, &sf, &tns, 100000);

				if (s == SOAPY_SDR_UNDERFLOW) {
					underflows++;
				} else if (s == SOAPY_SDR_TIME_ERROR) {
					time_errs++;
				} else if (s == 0 && (sf & SOAPY_SDR_END_BURST)) {
					acks++;
					break;
				}
			}
			printf("burst %d: %llu samples, written in %.2f s, burst acks so far %llu\n", b,
			       (unsigned long long)n_total, now_s() - tb, acks);
		}
	}
	if (quick && !nodeact && end_burst && rc == 0) {
		double tw = now_s();

		while (acks < (unsigned long long)bursts && now_s() - tw < 10.0) {
			size_t mask;
			int sf = 0;
			long long tns;
			int s = SoapySDRDevice_readStreamStatus(dev, st, &mask, &sf, &tns, 100000);

			if (s == SOAPY_SDR_UNDERFLOW) {
				underflows++;
			} else if (s == SOAPY_SDR_TIME_ERROR) {
				time_errs++;
			} else if (s == 0 && (sf & SOAPY_SDR_END_BURST)) {
				acks++;
			}
		}
	}
	size_t ns;
	char **keys = SoapySDRDevice_listSensors(dev, &ns);

	SoapySDRDevice_deactivateStream(dev, st, 0, 0);
	SoapySDRDevice_closeStream(dev, st);
	printf("tx: %llu samples in %.2f s, timeouts %llu, UNDERFLOW %llu, TIME_ERROR %llu, END_BURST acks %llu%s\n",
	       total, now_s() - t0, timeouts, underflows, time_errs, acks, rc ? ", WRITE ERROR" : "");
	for (size_t k = 0; k < ns; k++) {
		char *v = SoapySDRDevice_readSensor(dev, keys[k]);

		printf("sensor %s = %s\n", keys[k], v ? v : "?");
		free(v);
	}
	SoapySDRStrings_clear(&keys, ns);
	SoapySDRDevice_unmake(dev);
	free(buf);
	return rc;
}
