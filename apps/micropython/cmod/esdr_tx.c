/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The transmit engine: a cooperative thread pinned to CPU 0 (the fillers of the DAC stream run on
 * CPU 1, MicroPython shares CPU 0) generates or copies samples into the stream's ring whenever
 * less than about 50 ms are queued. The generator's parameters live in internal RAM, written by
 * the REPL's CPU and read here; a chunk may mix two settings, which is harmless.
 *
 * Periodic signals can instead loop from a DAC bank at the DAC's own 40 or 80 MS/s (loop
 * playback, esdr_tx_loop_*()): no interpolation, no feeding, the full DAC bandwidth. A loop holds
 * a whole number of periods in at most ESP_SDR_SAMPLES_MAX samples; a change is written into the
 * idle bank and playback restarts on it. Loop sessions run in the MicroPython thread (the radio
 * lock is a mutex its taker must release).
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_tx.h>

#include "esdr_defs.h"
#include "esdr_rx.h"
#include "esdr_tx.h"

/*
 * Not CPU 1: the leading filler of the DAC stream (CONFIG_ESP_SDR_TX_DAC_LEADER_CPU) runs there with
 * the scheduler and interrupts locked in turns, and a feeder below it starves. Cooperative, to
 * run ahead of the MicroPython thread that shares CPU 0; it sleeps between short bursts.
 */
#define TX_CPU 0
#define CHUNK 256U
#define SINE_N 1024U

#if !defined(CONFIG_ESP_SDR_TX)
#error "esdr_tx needs CONFIG_ESP_SDR_TX"
#endif

static ESP_SDR_DATA(TABLE, sine_tab) int16_t sine_tab[SINE_N + 1U];
static struct esp_sdr_iq16 chunk[CHUNK] ESP_SDR_DATA_F(SCRATCH, chunk, NOINIT);

static struct {
	uint32_t mhz, rate;
	int32_t khz;
	int gain;
	const int16_t *buf;
	size_t len, pos;
	bool repeat;
	uint64_t count, sent;
	int start_ret;
} job;

/* Written by the REPL's CPU while running. */
static struct esdr_gen gen;
static float scale = 1.0f;
static uint32_t phase;

static atomic_t busy, stop_req;
static struct esdr_tx_stats stats;
/* A loop session is open (see the loop playback section). */
static bool loop_on;
static K_SEM_DEFINE(start_sem, 0, 1);
static K_SEM_DEFINE(ready_sem, 0, 1);
static K_SEM_DEFINE(done_sem, 0, 1);

static inline int32_t sine(uint32_t phase)
{
	uint32_t idx = phase >> 22;
	int32_t sample_lo = sine_tab[idx], sample_hi = sine_tab[idx + 1U];

	return sample_lo + (((sample_hi - sample_lo) * (int32_t)((phase >> 6) & 0xFFFFU)) >> 16);
}

static inline int16_t clip(int32_t value)
{
	return (int16_t)(value > 32767 ? 32767 : (value < -32767 ? -32767 : value));
}

/* The waveform at phase @p phase (a full turn is 2^32), full scale +-32767. */
static inline void wave_at(enum esdr_wave wave, uint32_t phase, int32_t *i, int32_t *q)
{
	*q = 0;
	switch (wave) {
	case ESDR_WAVE_SIN:
		*i = sine(phase);
		*q = -sine(phase + 0x40000000U);
		break;
	case ESDR_WAVE_COS:
		*i = sine(phase + 0x40000000U);
		*q = sine(phase);
		break;
	case ESDR_WAVE_SQR:
		*i = phase < 0x80000000U ? 32767 : -32767;
		break;
	case ESDR_WAVE_TRI: {
		int32_t sawtooth = (int32_t)(phase >> 16) - 32768; /* -32768 .. 32767 sawtooth */

		*i = (sawtooth < 0 ? -sawtooth : sawtooth) * 2 - 32767;
		break;
	}
	case ESDR_WAVE_SAW:
		*i = (int32_t)(phase >> 16) - 32768;
		break;
	default:
		*i = 32767;
		break;
	}
}

/* Next @p count_samples generator samples. */
static void generate(struct esp_sdr_iq16 *out, size_t count_samples)
{
	struct esdr_gen settings = gen;
	/* Q14, so that a 16 bit sample times it fits 32 bits (amplitudes up to 2). */
	int32_t amp = (int32_t)(MIN(settings.amp, 1.99f) * 16384.0f);
	int32_t dci = (int32_t)(settings.dc_i * 32767.0f),
		dcq = (int32_t)(settings.dc_q * 32767.0f);
	uint32_t inc = (uint32_t)(int32_t)(int64_t)(settings.cycles * 4294967296.0f);

	for (size_t k = 0; k < count_samples; k++) {
		int32_t i, q;

		wave_at(settings.wave, phase, &i, &q);
		out[k].i = clip(((i * amp) >> 14) + dci);
		out[k].q = clip(((q * amp) >> 14) + dcq);
		phase += inc;
	}
}

/* Next samples of the buffer; fewer than @p count_samples when it ends. */
static size_t from_buffer(struct esp_sdr_iq16 *out, size_t count_samples)
{
	int32_t gain_q14 = (int32_t)(MIN(scale, 1.99f) * 16384.0f);
	size_t k = 0;

	while (k < count_samples) {
		if (job.pos >= job.len) {
			if (!job.repeat || job.len == 0U) {
				break;
			}
			job.pos = 0;
		}
		out[k].i = clip((job.buf[2U * job.pos] * gain_q14) >> 14);
		out[k].q = clip((job.buf[2U * job.pos + 1U] * gain_q14) >> 14);
		job.pos++;
		k++;
	}
	return k;
}

static void tx_run(void)
{
	struct esp_sdr_tx_dac_stats dac_stats;
	uint32_t target = MIN(job.rate / 20U + CHUNK, CONFIG_ESP_SDR_TX_DAC_RING_SAMPLES / 2U);
	bool done = false;
	int ret;

	/* MHz and offset in one step (only the final LO is checked); esp_sdr_tx_start() then keeps
	 * the offset and retunes to the same LO. */
	ret = esp_sdr_set_lo(job.mhz, job.khz);
	if (ret == 0) {
		ret = esp_sdr_tx_set_gain(job.gain);
	}
	if (ret == 0) {
		ret = esp_sdr_tx_start((uint64_t)job.mhz * 1000000U, job.rate);
	}
	job.start_ret = ret;
	k_sem_give(&ready_sem);
	if (ret != 0) {
		stats.last_error = ret;
		return;
	}

	while (!atomic_get(&stop_req)) {
		if (done || esp_sdr_tx_dac_queued() >= target) {
			if (done && esp_sdr_tx_dac_queued() == 0U) {
				/* The last samples need a moment to reach the air. */
				k_sleep(K_MSEC(30));
				break;
			}
			k_sleep(K_MSEC(4));
			continue;
		}

		size_t chunk_samples = CHUNK;

		if (job.count != 0U && job.count - job.sent < chunk_samples) {
			chunk_samples = (size_t)(job.count - job.sent);
		}
		if (job.buf != NULL) {
			chunk_samples = from_buffer(chunk, chunk_samples);
		} else {
			generate(chunk, chunk_samples);
		}
		if (chunk_samples == 0U ||
		    (job.count != 0U && job.sent + chunk_samples >= job.count)) {
			done = true;
		}
		for (size_t off = 0; off < chunk_samples && !atomic_get(&stop_req);) {
			ret = esp_sdr_tx_write(&chunk[off], chunk_samples - off);
			if (ret < 0) {
				stats.last_error = ret;
				atomic_set(&stop_req, 1);
				break;
			}
			if (ret == 0) {
				k_sleep(K_MSEC(2));
			}
			off += (size_t)ret;
			job.sent += (uint64_t)ret;
		}
	}

	esp_sdr_tx_dac_get_stats(&dac_stats);
	stats.fed = job.sent;
	stats.played = dac_stats.played;
	stats.dropped = dac_stats.dropped;
	stats.underruns = dac_stats.underruns;
	stats.restarts = dac_stats.restarts;
	stats.errors = dac_stats.errors;
	stats.switches = dac_stats.switches;
	stats.fill_us_max = dac_stats.fill_us_max;
	stats.wake_late_us_max = dac_stats.wake_late_us_max;
	stats.idle_us_max = dac_stats.idle_us_max;
	stats.switch_us_max = dac_stats.switch_us_max;
	stats.slack_us_min = dac_stats.slack_us_min;
	stats.start_margin_us = dac_stats.start_margin_us;
	stats.simd = dac_stats.simd;
	(void)esp_sdr_tx_stop();
}

static void tx_thread_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		(void)k_sem_take(&start_sem, K_FOREVER);
		tx_run();
		atomic_set(&busy, 0);
		k_sem_give(&done_sem);
	}
}

ESP_SDR_STACK_DEFINE(esdr_tx_stack, 2048);
static struct k_thread tx_thread;

static void tables(void)
{
	static bool ready;

	if (ready) {
		return;
	}
	for (uint32_t k = 0; k <= SINE_N; k++) {
		sine_tab[k] =
			(int16_t)lroundf(32767.0f * sinf(ESP_SDR_TAU_F * (float)k / (float)SINE_N));
	}
	ready = true;
}

int esdr_tx_start(uint32_t mhz, int32_t khz, uint32_t rate_hz, int gain, const int16_t *buf,
		  size_t len, bool repeat, const struct esdr_gen *generator, float scale_in,
		  uint64_t count)
{
	static bool started;
	int ret = esdr_rx_init();

	if (ret != 0) {
		return ret;
	}
	if (esdr_rx_busy()) {
		return -EBUSY;
	}
	if (!atomic_cas(&busy, 0, 1)) {
		return -EBUSY;
	}
	tables();
	if (!started) {
		k_thread_create(&tx_thread, esdr_tx_stack, K_KERNEL_STACK_SIZEOF(esdr_tx_stack),
				tx_thread_fn, NULL, NULL, NULL, K_PRIO_COOP(3), K_FP_REGS, K_FOREVER);
		k_thread_name_set(&tx_thread, "esdr_tx");
#if defined(CONFIG_SCHED_CPU_MASK)
		if (arch_num_cpus() > 1) {
			k_thread_cpu_pin(&tx_thread, TX_CPU);
		}
#endif
		k_thread_start(&tx_thread);
		started = true;
	}
	job.mhz = mhz;
	job.khz = khz;
	job.rate = rate_hz;
	job.gain = gain;
	job.buf = buf;
	job.len = len;
	job.pos = 0;
	job.repeat = repeat;
	job.count = count;
	job.sent = 0;
	if (generator != NULL) {
		gen = *generator;
	}
	scale = scale_in;
	phase = 0;
	memset(&stats, 0, sizeof(stats));
	atomic_set(&stop_req, 0);
	k_sem_reset(&ready_sem);
	k_sem_reset(&done_sem);
	k_sem_give(&start_sem);
	k_sem_take(&ready_sem, K_FOREVER);
	if (job.start_ret != 0) {
		/* The thread has ended the run. */
		(void)k_sem_take(&done_sem, K_FOREVER);
		return job.start_ret;
	}
	return 0;
}

void esdr_tx_set_gen(const struct esdr_gen *generator)
{
	gen = *generator;
}

void esdr_tx_set_scale(float new_scale)
{
	scale = new_scale;
}

void esdr_tx_stop(void)
{
	if (atomic_get(&busy)) {
		atomic_set(&stop_req, 1);
	}
}

bool esdr_tx_busy(void)
{
	return atomic_get(&busy) != 0;
}

bool esdr_tx_wait(int32_t timeout_ms)
{
	if (!atomic_get(&busy)) {
		return true;
	}
	if (k_sem_take(&done_sem, timeout_ms < 0 ? K_FOREVER : K_MSEC(timeout_ms)) == 0) {
		k_sem_give(&done_sem);
		return true;
	}
	return !atomic_get(&busy);
}

void esdr_tx_get_stats(struct esdr_tx_stats *out)
{
	*out = stats;
	/* A loop does not go through the DAC stream: its counters are another session's. */
	if (atomic_get(&busy) && !loop_on) {
		struct esp_sdr_tx_dac_stats dac_stats;

		esp_sdr_tx_dac_get_stats(&dac_stats);
		out->fed = job.sent;
		out->played = dac_stats.played;
		out->dropped = dac_stats.dropped;
		out->underruns = dac_stats.underruns;
		out->restarts = dac_stats.restarts;
		out->errors = dac_stats.errors;
		out->switches = dac_stats.switches;
		out->fill_us_max = dac_stats.fill_us_max;
		out->wake_late_us_max = dac_stats.wake_late_us_max;
		out->idle_us_max = dac_stats.idle_us_max;
		out->switch_us_max = dac_stats.switch_us_max;
		out->slack_us_min = dac_stats.slack_us_min;
		out->start_margin_us = dac_stats.start_margin_us;
		out->simd = dac_stats.simd;
	}
	out->queued = esp_sdr_tx_dac_queued();
}


/* ---- loop playback at the DAC rate ---- */

static int loop_bank;
static const int16_t *loop_src;
static size_t loop_len;
static uint32_t loop_interp;

void esdr_tx_period(float cycles, int32_t *k_out, uint32_t *n_out)
{
	/* Best k / n with n <= ESP_SDR_SAMPLES_MAX: continued fraction convergents of |cycles|,
	 * then the best semiconvergent below the limit. */
	const int64_t nmax = ESP_SDR_SAMPLES_MAX;
	double remainder = fabs((double)cycles), target = remainder;
	int64_t num_prev2 = 0, num_prev = 1, den_prev2 = 1, den_prev = 0;
	int64_t best_num = 0, best_den = 1;

	for (int iteration = 0; iteration < 40; iteration++) {
		int64_t term = (int64_t)floor(remainder);
		int64_t num_next = term * num_prev + num_prev2,
			den_next = term * den_prev + den_prev2;

		if (den_next > nmax) {
			int64_t steps = (nmax - den_prev2) / den_prev;
			int64_t sh = steps * num_prev + num_prev2,
				semi_den = steps * den_prev + den_prev2;

			if (steps > 0 &&
			    fabs((double)sh / (double)semi_den - target) <
				    fabs((double)best_num / (double)best_den - target)) {
				best_num = sh;
				best_den = semi_den;
			}
			break;
		}
		num_prev2 = num_prev;
		den_prev2 = den_prev;
		num_prev = num_next;
		den_prev = den_next;
		best_num = num_prev;
		best_den = den_prev;
		double frac = remainder - (double)term;

		if (frac < 1e-12) {
			break;
		}
		remainder = 1.0 / frac;
	}
	/* At least ESP_SDR_SAMPLES_MIN samples, a multiple of 4: whole repeats of the period. */
	int64_t repeats = 1;

	while (best_den * repeats < ESP_SDR_SAMPLES_MIN || (best_den * repeats) % 4 != 0) {
		repeats++;
	}
	if (best_den * repeats > nmax) {
		repeats = 1;
		while (best_den * repeats < ESP_SDR_SAMPLES_MIN) {
			repeats++;
		}
	}
	*k_out = (int32_t)(cycles < 0 ? -best_num * repeats : best_num * repeats);
	*n_out = (uint32_t)(best_den * repeats);
}

/* One period of the generator: @p k whole cycles in @p period_samples samples, exact phases. */
static void loop_fill_gen(uint32_t *words, uint32_t period_samples, int32_t k)
{
	struct esdr_gen settings = gen;
	int32_t amp = (int32_t)(MIN(settings.amp * scale, 1.99f) * 16384.0f);
	int32_t dci = (int32_t)(settings.dc_i * 32767.0f),
		dcq = (int32_t)(settings.dc_q * 32767.0f);
	/* The phase step k / n turns, as 2^32 * k / n = step + rest / n, accumulated exactly. */
	uint64_t turn =
		((uint64_t)((int64_t)k % (int64_t)period_samples + (int64_t)period_samples) %
		 period_samples)
		<< 32;
	uint32_t step = (uint32_t)(turn / period_samples), rest = (uint32_t)(turn % period_samples);
	uint32_t turn_phase = 0, acc = 0;

	for (uint32_t j = 0; j < period_samples; j++) {
		int32_t i, q;

		wave_at(settings.wave, turn_phase, &i, &q);
		words[j] = esp_sdr_tx_word(clip(((i * amp) >> 14) + dci) >> 6,
					   clip(((q * amp) >> 14) + dcq) >> 6);
		turn_phase += step;
		acc += rest;
		if (acc >= period_samples) {
			acc -= period_samples;
			turn_phase++;
		}
	}
}

/* The buffer interpolated linearly by loop_interp, cyclically. */
static uint32_t loop_fill_buf(uint32_t *words)
{
	int32_t gain_q14 = (int32_t)(MIN(scale, 1.99f) * 16384.0f);
	uint32_t interp = loop_interp, out_words = 0;

	for (size_t j = 0; j < loop_len; j++) {
		size_t next_index = j + 1U == loop_len ? 0U : j + 1U;
		int32_t i_from = (loop_src[2U * j] * gain_q14) >> 14,
			q_from = (loop_src[2U * j + 1U] * gain_q14) >> 14;
		int32_t i_to = (loop_src[2U * next_index] * gain_q14) >> 14,
			q_to = (loop_src[2U * next_index + 1U] * gain_q14) >> 14;

		for (uint32_t step = 0; step < interp; step++) {
			words[out_words++] = esp_sdr_tx_word(
				clip(i_from + (i_to - i_from) * (int32_t)step / (int32_t)interp) >>
					6,
				clip(q_from + (q_to - q_from) * (int32_t)step / (int32_t)interp) >>
					6);
		}
	}
	return out_words;
}

static int loop_play(int bank)
{
	size_t words;
	uint32_t *loop_buf = esp_sdr_tx_loop_buf(bank, &words);
	uint32_t period_samples;

	if (loop_buf == NULL) {
		return -EINVAL;
	}
	if (loop_src != NULL) {
		period_samples = loop_fill_buf(loop_buf);
	} else {
		int32_t k;

		esdr_tx_period(gen.cycles, &k, &period_samples);
		loop_fill_gen(loop_buf, period_samples, k);
	}
	return esp_sdr_tx_loop_start(bank, period_samples);
}

int esdr_tx_loop_start(uint32_t mhz, int32_t khz, uint32_t fs_hz, int gain, const int16_t *buf,
		       size_t len, uint32_t interp, const struct esdr_gen *generator,
		       float scale_in)
{
	enum esp_sdr_rate rate = fs_hz == 80000000U ? ESP_SDR_RATE_80MSPS : ESP_SDR_RATE_40MSPS;
	int ret = esdr_rx_init();

	if (ret != 0) {
		return ret;
	}
	if (esdr_rx_busy() || !atomic_cas(&busy, 0, 1)) {
		return -EBUSY;
	}
	if (buf != NULL && (len == 0U || interp == 0U || len * interp < ESP_SDR_SAMPLES_MIN ||
			    len * interp > ESP_SDR_SAMPLES_MAX)) {
		atomic_set(&busy, 0);
		return -EINVAL;
	}
	tables();
	loop_src = buf;
	loop_len = len;
	loop_interp = interp;
	if (generator != NULL) {
		gen = *generator;
	}
	scale = scale_in;
	memset(&stats, 0, sizeof(stats));
	k_sem_reset(&done_sem);
	ret = esp_sdr_set_lo(mhz, khz);
	if (ret == 0) {
		ret = esp_sdr_tx_set_gain(gain);
	}
	if (ret == 0) {
		ret = esp_sdr_tx_loop_begin(rate);
	}
	if (ret != 0) {
		atomic_set(&busy, 0);
		return ret;
	}
	loop_on = true;
	loop_bank = 0;
	ret = loop_play(0);
	if (ret != 0) {
		esdr_tx_loop_stop();
	}
	return ret;
}

bool esdr_tx_looping(void)
{
	return loop_on;
}

int esdr_tx_loop_update(void)
{
	if (!loop_on) {
		return -ENOTCONN;
	}
	/* The idle bank, then playback moves over to it. */
	int next_bank = ESP_SDR_BANKS > 1 ? 1 - loop_bank : 0;

	if (ESP_SDR_BANKS == 1) {
		esp_sdr_tx_loop_halt();
	}
	loop_bank = next_bank;
	return loop_play(next_bank);
}

void esdr_tx_loop_stop(void)
{
	if (!loop_on) {
		return;
	}
	esp_sdr_tx_loop_end();
	loop_on = false;
	loop_src = NULL;
	atomic_set(&busy, 0);
	k_sem_give(&done_sem);
}
