// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * soapy_capture: a SoapySDR C API client to test the zsdr module against tests/vrt_sim.c.
 *
 *   soapy_capture <device args> [-r rate] [-f Hz] [-g gain|auto] [-t seconds] [-F format CS8|CS16|CF32]
 *                 [-c cycles] [-U] [-R rate2] [-E rate3] [-T Hz2] [-X Hz -Y ms] [-J rate -Y ms] [-s] [-P] [-N]
 *
 * Opens the device, sets rate, frequency and gain, then c times (default 1): activates a stream,
 * reads for t seconds, deactivates. With -R / -T the rate / frequency is changed half way while
 * streaming. It counts samples, read timeouts, END_BURST (overflow) returns, and checks the
 * samples against vrt_sim's ramp (a 16 bit counter, I low byte, Q high byte; CS8 and CS16 and
 * CF32 are converted back to it): runs of zero samples are what the module zero filled, breaks
 * are jumps in the counter. At 80 MS/s the simulator's ramp is the 4 bit one (an 8 bit counter, I its
 * high nibble and Q its low one, each read back as the 4 bit item times 16: a wrong nibble order or a low
 * nibble that is not zero is a break too); which one is checked follows the sample rate of the device (at the
 * start of a cycle and after an END_BURST return, where a run at another rate begins; -P: no getter is called while the stream
 * runs, the mode of the first run stays, for a test that sets a rate right after a change the device made by itself; -N: a read
 * error does not end the capture: it is counted (the first one said), the reading goes on, and the end tells the errors, those
 * after the last switch (-R, -E: the call has returned, so the board has acknowledged it) and the samples after the last
 * error: a stream in error that is set to a working rate must read again). -E sets rate3, one
 * second after the switch to rate2 and the other switches. -U sets the rate again at the start of every cycle after the
 * first (the module then rounds it with the rates it offers by then). With -s the sensors are printed at the end. Prints the sample rate
 * measured over the capture. Exits 1 on a failure to open or stream.
 */
#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>

#include <SoapySDR/Device.h>
#include <SoapySDR/Formats.h>
#include <SoapySDR/Errors.h>
#include <SoapySDR/Logger.h>

static double now_s(void)
{
	struct timespec time_spec;

	clock_gettime(CLOCK_MONOTONIC, &time_spec);
	return (double)time_spec.tv_sec + (double)time_spec.tv_nsec * 1e-9;
}

struct x_args {
	SoapySDRDevice *dev;
	double freq, delay_ms, base;
	int storm;
	int sets;
	double max_ms;
	double rate;
};

/* A set made during the activation (-X the frequency, -J the sample rate, after -Y ms), or a storm of sets for a second (-Z). */
static void *xthread(void *arg)
{
	struct x_args *args = arg;

	if (!args->storm) {
		usleep((useconds_t)(args->delay_ms * 1000.0));
		if (args->freq > 0) {
			SoapySDRDevice_setFrequency(args->dev, SOAPY_SDR_RX, 0, args->freq, NULL);
		}
		if (args->rate > 0) {
			SoapySDRDevice_setSampleRate(args->dev, SOAPY_SDR_RX, 0, args->rate);
		}
		return NULL;
	}
	double t_end = now_s() + 1.0;

	while (now_s() < t_end) {
		double started_s = now_s();

		SoapySDRDevice_setFrequency(args->dev, SOAPY_SDR_RX, 0, args->base + (args->sets & 1 ? 1000.0 : 0.0), NULL);
		double elapsed_ms = (now_s() - started_s) * 1000.0;

		if (elapsed_ms > args->max_ms) {
			args->max_ms = elapsed_ms;
		}
		args->sets++;
		usleep(5000);
	}
	return NULL;
}

/* when the last switch of the switcher thread returned (now_s()), 0 before: the errors after it are counted with -N */
static volatile double set_done_s;

struct sw_args {
	SoapySDRDevice *dev;
	double rate2, rate3, freq2, freq3, gain2, t0, wait3;
	int unauto;
};

static void *switcher(void *arg)
{
	struct sw_args *args = arg;

	if (args->rate2 > 0) {
		SoapySDRDevice_setSampleRate(args->dev, SOAPY_SDR_RX, 0, args->rate2);
	}
	if (args->freq2 > 0) {
		SoapySDRDevice_setFrequency(args->dev, SOAPY_SDR_RX, 0, args->freq2, NULL);
	}
	if (args->wait3 > 0) {
		usleep((useconds_t)(args->wait3 * 1e6));
	}
	if (args->unauto) { /* manual gain again: the value set before the automatic mode must go out */
		SoapySDRDevice_setGainMode(args->dev, SOAPY_SDR_RX, 0, 0);
	}
	if (args->freq3 > 0) { /* straight back: A to B to A */
		SoapySDRDevice_setFrequency(args->dev, SOAPY_SDR_RX, 0, args->freq3, NULL);
		if (args->wait3 > 0) {
			sleep(1); /* the worker sends it while the link is gone: let it */
		}
	}
	if (args->gain2 > -2) {
		SoapySDRDevice_setGain(args->dev, SOAPY_SDR_RX, 0, args->gain2);
	}
	if (args->rate3 > 0) { /* and on to a third rate a second later (a run at rate2 in between) */
		sleep(1);
		SoapySDRDevice_setSampleRate(args->dev, SOAPY_SDR_RX, 0, args->rate3);
	}
	set_done_s = now_s();
	printf("switched at %.2f s: rate %.0f, freq %.0f\n", args->t0,
	       SoapySDRDevice_getSampleRate(args->dev, SOAPY_SDR_RX, 0),
	       SoapySDRDevice_getFrequency(args->dev, SOAPY_SDR_RX, 0));
	return NULL;
}

struct options {
	double rate, freq, gain, secs, rate2, rate3, freq2, freq3, gain2, wait3;
	double xfreq, xdelay, xrate;
	const char *fmt;
	const char *dev_args;
	int cycles, sensors, keepgoing, storm, automode, reset_rate, no_getters, keep_on_error;
};

/* The counters and the ramp state of one cycle. */
struct cycle {
	uint64_t total, timeouts, startup_timeouts, bursts, zeros, breaks, errs;
	uint64_t errs_after_set, total_at_last_err;
	uint32_t prev;
	int have, switched;
	/* the ramp of 4 bit items (80 MS/s) has an 8 bit counter; the rate is the device's after the activation (a board
	 * image without 80 MS/s runs the next rate down) */
	int four;
	uint32_t mask;
	double t0, tend, tfirst;
};

/* Everything a cycle works on: the device and its stream, the buffer, the helper threads. */
struct capture {
	SoapySDRDevice *dev;
	SoapySDRStream *stream;
	const struct options *opts;
	uint8_t *buf;
	size_t item, nbuf, channel;
	struct sw_args sw;
	pthread_t sw_thread;
	int have_sw_thread;
	struct x_args xa;
	pthread_t x_thread;
	int have_x_thread;
	struct cycle cyc;
};

static void options_defaults(struct options *opts)
{
	*opts = (struct options){.rate = 20e6, .freq = 2412e6, .gain = -1, .secs = 2,
				 .gain2 = -2, .fmt = SOAPY_SDR_CS8, .cycles = 1};
}

/* 0, or 2 for the exit status when an option is unknown. */
static int parse_options(int argc, char **argv, struct options *opts)
{
	int opt;

	optind = 2;
	while ((opt = getopt(argc, argv, "r:f:g:t:F:c:R:E:T:B:G:sKX:Y:ZW:MUJ:PN")) != -1) {
		switch (opt) {
		case 'r': opts->rate = atof(optarg); break;
		case 'f': opts->freq = atof(optarg); break;
		case 'g': opts->gain = strcmp(optarg, "auto") == 0 ? -1 : atof(optarg); break;
		case 't': opts->secs = atof(optarg); break;
		case 'F': opts->fmt = optarg; break;
		case 'c': opts->cycles = atoi(optarg); break;
		case 'R': opts->rate2 = atof(optarg); break;
		case 'E': opts->rate3 = atof(optarg); break;
		case 'U': opts->reset_rate = 1; break;
		case 'J': opts->xrate = atof(optarg); break;
		case 'P': opts->no_getters = 1; break;
		case 'N': opts->keep_on_error = 1; break;
		case 'T': opts->freq2 = atof(optarg); break;
		case 'B': opts->freq3 = atof(optarg); break;
		case 'G': opts->gain2 = atof(optarg); break;
		case 's': opts->sensors = 1; break;
		case 'K': opts->keepgoing = 1; break;
		case 'X': opts->xfreq = atof(optarg); break;
		case 'Y': opts->xdelay = atof(optarg); break;
		case 'Z': opts->storm = 1; break;
		case 'W': opts->wait3 = atof(optarg); break;
		case 'M': opts->automode = 1; break;
		default: return 2;
		}
	}
	return 0;
}

static void device_configure(SoapySDRDevice *dev, const struct options *opts)
{
	if (SoapySDRDevice_setSampleRate(dev, SOAPY_SDR_RX, 0, opts->rate) != 0) {
		fprintf(stderr, "setSampleRate: %s\n", SoapySDRDevice_lastError());
	}
	if (SoapySDRDevice_setFrequency(dev, SOAPY_SDR_RX, 0, opts->freq, NULL) != 0) {
		fprintf(stderr, "setFrequency: %s\n", SoapySDRDevice_lastError());
	}
	if (opts->gain < 0) {
		SoapySDRDevice_setGainMode(dev, SOAPY_SDR_RX, 0, 1);
	} else {
		SoapySDRDevice_setGainMode(dev, SOAPY_SDR_RX, 0, 0);
		SoapySDRDevice_setGain(dev, SOAPY_SDR_RX, 0, opts->gain);
	}
	if (opts->automode) {
		SoapySDRDevice_setGainMode(dev, SOAPY_SDR_RX, 0, 0);
		SoapySDRDevice_setGain(dev, SOAPY_SDR_RX, 0, 40);
		SoapySDRDevice_setGainMode(dev, SOAPY_SDR_RX, 0, 1);
	}
}

/* What the device lists, as an application sees it: the rates, and their ranges (80e6 only where the board has it). */
static void device_print(SoapySDRDevice *dev, double open_s)
{
	size_t rate_count = 0, range_count = 0;
	double *rates = SoapySDRDevice_listSampleRates(dev, SOAPY_SDR_RX, 0, &rate_count);
	SoapySDRRange *ranges = SoapySDRDevice_getSampleRateRange(dev, SOAPY_SDR_RX, 0, &range_count);

	printf("open: %.0f ms\n", open_s * 1000.0);
	printf("rates:");
	for (size_t k = 0; k < rate_count; k++) {
		printf(" %.0f", rates[k]);
	}
	printf("\nranges:");
	for (size_t k = 0; k < range_count; k++) {
		printf(" %.0f-%.0f", ranges[k].minimum, ranges[k].maximum);
	}
	printf("\n");
	free(rates);
	free(ranges);
	printf("device: rate %.0f, freq %.0f, gain %.0f%s\n", SoapySDRDevice_getSampleRate(dev, SOAPY_SDR_RX, 0),
	       SoapySDRDevice_getFrequency(dev, SOAPY_SDR_RX, 0), SoapySDRDevice_getGain(dev, SOAPY_SDR_RX, 0),
	       SoapySDRDevice_getGainMode(dev, SOAPY_SDR_RX, 0) ? " (auto)" : "");
}

/* The 16 bit ramp value of sample @p index, whatever the format. */
static uint32_t ramp_sample(const uint8_t *buf, size_t item, int index)
{
	if (item == 2) {
		return (uint32_t)buf[2 * index] | (uint32_t)buf[2 * index + 1] << 8;
	}
	if (item == 4) {
		const int16_t *shorts = (const int16_t *)buf;

		return (uint32_t)(uint8_t)(shorts[2 * index] >> 8) |
		       (uint32_t)(uint8_t)(shorts[2 * index + 1] >> 8) << 8;
	}
	const float *floats = (const float *)buf;

	return (uint32_t)(uint8_t)(int8_t)lrintf(floats[2 * index] * 128.0f) |
	       (uint32_t)(uint8_t)(int8_t)lrintf(floats[2 * index + 1] * 128.0f) << 8;
}

/* The samples against the ramp: zeros are the module's fill, jumps are breaks. */
static void ramp_check(struct cycle *cyc, const uint8_t *buf, size_t item, int count)
{
	for (int k = 0; k < count; k++) {
		uint32_t value = ramp_sample(buf, item, k);

		if (cyc->four) {
			/* the items are the nibbles times 16 (low nibble 0): the 8 bit counter is I's over Q's */
			if ((value & 0x0fU) != 0U || (value & 0x0f00U) != 0U) {
				cyc->breaks++;
			}
			value = (value & 0xf0U) | ((value >> 12) & 0x0fU);
		}
		if (!cyc->have) {
			/* the first sample of a stream (or of a run at another item width) is what it is: a 0 is no fill */
			cyc->prev = value;
		} else if (value == 0 && ((cyc->prev + 1) & cyc->mask) != 0U) {
			cyc->zeros++; /* the module's fill: counts as continuing */
			cyc->prev = (cyc->prev + 1) & cyc->mask;
		} else {
			if (value != ((cyc->prev + 1) & cyc->mask)) {
				cyc->breaks++;
			}
			cyc->prev = value;
		}
		cyc->have = 1;
	}
}

/* A failed read: true when -N counts it and the capture goes on, false when it ends the capture. */
static int read_failed(struct cycle *cyc, const struct options *opts, int code)
{
	cyc->errs++;
	if (!opts->keep_on_error) {
		fprintf(stderr, "readStream: %s\n", SoapySDR_errToStr(code));
		return 0;
	}
	if (cyc->errs == 1) {
		fprintf(stderr, "readStream: %s\n", SoapySDR_errToStr(code));
	}
	cyc->errs_after_set += set_done_s > 0 && now_s() > set_done_s;
	cyc->total_at_last_err = cyc->total;
	usleep(10000);
	return 1;
}

static void burst_seen(struct capture *cap)
{
	struct cycle *cyc = &cap->cyc;

	cyc->bursts++;
	if (!cap->opts->no_getters &&
	    (SoapySDRDevice_getSampleRate(cap->dev, SOAPY_SDR_RX, 0) >= 80e6) != cyc->four) {
		/* a run at the other item width begins: its counter is another one */
		cyc->four = !cyc->four;
		cyc->mask = cyc->four ? 0xffU : 0xffffU;
		cyc->have = 0;
	}
}

/* -Z: the storm of sets starts a quarter of the way in, by time, also when the samples have stopped. */
static void storm_maybe_start(struct capture *cap)
{
	struct cycle *cyc = &cap->cyc;

	if (cap->opts->storm && !cap->have_x_thread && cyc->total > 0 &&
	    now_s() - cyc->tfirst > cap->opts->secs / 4) {
		/* (a stream taken by another host) */
		cap->xa.storm = 1;
		pthread_create(&cap->x_thread, NULL, xthread, &cap->xa);
		cap->have_x_thread = 1;
	}
}

/* The control calls in a thread of their own, as an application has: reading goes on. */
static void switch_maybe_start(struct capture *cap)
{
	const struct options *opts = cap->opts;
	struct cycle *cyc = &cap->cyc;

	if (cyc->switched || !(opts->rate2 > 0 || opts->freq2 > 0 || opts->gain2 > -2 || opts->automode) ||
	    cyc->total == 0 || now_s() - cyc->tfirst <= opts->secs / 2) {
		return;
	}
	cyc->switched = 1;
	cap->sw.dev = cap->dev;
	cap->sw.rate2 = opts->rate2;
	cap->sw.rate3 = opts->rate3;
	cap->sw.freq2 = opts->freq2;
	cap->sw.freq3 = opts->freq3;
	cap->sw.gain2 = opts->gain2;
	cap->sw.t0 = now_s() - cyc->tfirst;
	cap->sw.wait3 = opts->wait3;
	cap->sw.unauto = opts->automode;
	pthread_create(&cap->sw_thread, NULL, switcher, &cap->sw);
	cap->have_sw_thread = 1;
}

/* Reads until the time is up (secs from the first sample) or a read fails for good. */
static void read_loop(struct capture *cap)
{
	struct cycle *cyc = &cap->cyc;

	while (now_s() < cyc->tend) {
		void *bufs[1] = {cap->buf};
		int flags = 0, count;
		long long time_ns = 0;

		storm_maybe_start(cap);
		count = SoapySDRDevice_readStream(cap->dev, cap->stream, bufs, cap->nbuf, &flags, &time_ns,
						  200000);
		if (count == SOAPY_SDR_TIMEOUT) {
			/* before the first sample it is the start (load, a first context): counted apart */
			if (cyc->total == 0) {
				cyc->startup_timeouts++;
			} else {
				cyc->timeouts++;
			}
			continue;
		}
		if (count < 0) {
			if (read_failed(cyc, cap->opts, count)) {
				continue;
			}
			break;
		}
		if (flags & SOAPY_SDR_END_BURST) {
			burst_seen(cap);
		}
		if (cyc->total == 0) {
			cyc->tfirst = now_s();
			cyc->tend = cyc->tfirst + cap->opts->secs;
		}
		switch_maybe_start(cap);
		ramp_check(cyc, cap->buf, cap->item, count);
		cyc->total += (uint64_t)count;
	}
}

static void sensors_print(SoapySDRDevice *dev)
{
	size_t count;
	char **keys = SoapySDRDevice_listSensors(dev, &count);

	for (size_t k = 0; k < count; k++) {
		char *value = SoapySDRDevice_readSensor(dev, keys[k]);

		printf("sensor %s = %s\n", keys[k], value ? value : "?");
		free(value);
	}
	SoapySDRStrings_clear(&keys, count);
}

/* The end of a cycle: threads joined, sensors, stream closed, the counters told. */
static void cycle_finish(struct capture *cap, int cycle_nr)
{
	const struct options *opts = cap->opts;
	struct cycle *cyc = &cap->cyc;
	double elapsed_s;

	if (cap->have_sw_thread) {
		pthread_join(cap->sw_thread, NULL);
		cap->have_sw_thread = 0;
	}
	if (cap->have_x_thread) {
		pthread_join(cap->x_thread, NULL);
		if (opts->storm) {
			printf("storm: %d sets, max set call %.0f ms\n", cap->xa.sets, cap->xa.max_ms);
		}
	}
	elapsed_s = now_s() - (cyc->tfirst > 0 ? cyc->tfirst : cyc->t0);
	if (opts->sensors && cycle_nr == opts->cycles - 1) {
		sensors_print(cap->dev);
	}
	SoapySDRDevice_deactivateStream(cap->dev, cap->stream, 0, 0);
	SoapySDRDevice_closeStream(cap->dev, cap->stream);
	printf("cycle %d: %llu samples in %.2f s = %.3f MS/s, timeouts %llu, END_BURST %llu, zero "
	       "samples %llu, breaks %llu%s (first sample after %.2f s, %llu timeouts before)\n",
	       cycle_nr, (unsigned long long)cyc->total, elapsed_s, (double)cyc->total / elapsed_s / 1e6,
	       (unsigned long long)cyc->timeouts, (unsigned long long)cyc->bursts,
	       (unsigned long long)cyc->zeros, (unsigned long long)cyc->breaks,
	       cyc->errs ? ", READ ERROR" : "",
	       cyc->tfirst > 0 ? cyc->tfirst - cyc->t0 : -1.0, (unsigned long long)cyc->startup_timeouts);
	if (opts->keep_on_error) {
		printf("errors: %llu read errors, %llu after the last switch, %llu samples after the last error\n",
		       (unsigned long long)cyc->errs, (unsigned long long)cyc->errs_after_set,
		       (unsigned long long)(cyc->total - cyc->total_at_last_err));
	}
}

/* One cycle: 0, 1 when a read failed, -1 when the stream did not activate. */
static int cycle_run(struct capture *cap, int cycle_nr)
{
	const struct options *opts = cap->opts;
	SoapySDRDevice *dev = cap->dev;
	struct cycle *cyc = &cap->cyc;
	int act;

	if (cycle_nr > 0 && opts->reset_rate &&
	    SoapySDRDevice_setSampleRate(dev, SOAPY_SDR_RX, 0, opts->rate) != 0) {
		fprintf(stderr, "setSampleRate: %s\n", SoapySDRDevice_lastError());
	}
	cap->stream = SoapySDRDevice_setupStream(dev, SOAPY_SDR_RX, opts->fmt, &cap->channel, 1, NULL);
	cap->xa = (struct x_args){dev, opts->xfreq, opts->xdelay, opts->freq, 0, 0, 0, opts->xrate};
	cap->have_x_thread = 0;
	*cyc = (struct cycle){0};
	if (opts->xfreq > 0 || opts->xrate > 0) {
		pthread_create(&cap->x_thread, NULL, xthread, &cap->xa);
		cap->have_x_thread = 1;
	}
	act = cap->stream == NULL ? -1 : SoapySDRDevice_activateStream(dev, cap->stream, 0, 0, 0);
	if (act != 0) {
		fprintf(stderr, "stream: activateStream returned %d: %s\n", act, SoapySDRDevice_lastError());
		if (opts->keepgoing) {
			printf("cycle %d: activation failed; now rate %.0f, freq %.0f, gain %.0f\n", cycle_nr,
			       SoapySDRDevice_getSampleRate(dev, SOAPY_SDR_RX, 0),
			       SoapySDRDevice_getFrequency(dev, SOAPY_SDR_RX, 0),
			       SoapySDRDevice_getGain(dev, SOAPY_SDR_RX, 0));
		}
		return -1;
	}
	cyc->t0 = now_s();
	cyc->tend = cyc->t0 + opts->secs + 5; /* the capture proper is secs from the first sample */
	cyc->four = SoapySDRDevice_getSampleRate(dev, SOAPY_SDR_RX, 0) >= 80e6;
	cyc->mask = cyc->four ? 0xffU : 0xffffU;
	read_loop(cap);
	cycle_finish(cap, cycle_nr);
	return cyc->errs ? 1 : 0;
}

int main(int argc, char **argv)
{
	struct options opts;
	struct capture cap = {0};
	double open_s;
	int status = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: soapy_capture <args> [options]\n");
		return 2;
	}
	options_defaults(&opts);
	opts.dev_args = argv[1];
	if (parse_options(argc, argv, &opts) != 0) {
		return 2;
	}
	open_s = now_s();
	cap.dev = SoapySDRDevice_makeStrArgs(opts.dev_args);
	open_s = now_s() - open_s;
	if (cap.dev == NULL) {
		fprintf(stderr, "soapy_capture: cannot open: %s\n", SoapySDRDevice_lastError());
		return 1;
	}
	cap.opts = &opts;
	cap.item = strcmp(opts.fmt, SOAPY_SDR_CF32) == 0 ? 8 : strcmp(opts.fmt, SOAPY_SDR_CS16) == 0 ? 4 : 2;
	cap.nbuf = 1 << 16;
	cap.buf = malloc(cap.nbuf * cap.item);
	device_configure(cap.dev, &opts);
	device_print(cap.dev, open_s);
	for (int cycle_nr = 0; cycle_nr < opts.cycles; cycle_nr++) {
		int result = cycle_run(&cap, cycle_nr);

		if (result != 0) {
			status = 1;
		}
		if (result < 0 && !opts.keepgoing) {
			break;
		}
	}
	free(cap.buf);
	SoapySDRDevice_unmake(cap.dev);
	return status;
}
