/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host simulator for the demodulator (the reference gfsk_ref.c, which the production gfsk_demod.c
 * matches bit for bit): Bluetooth LE and BR bursts as GFSK at 16 MS/s with the
 * impairments of the S3 receive path, then the exact ring front end (analog low pass, 10 bit
 * ADC, mix by -fs/4, every 4th sample), then the real demodulator. Prints symbol and packet
 * error rates against SNR for variants of the demodulator's parameters.
 *
 *   cc -O2 -Wall -DGFSK_REF_TUNABLE -I../src -I../../../include ../src/gfsk_ref.c ../src/ubt_rssi.c gfsk_sim.c \
 *      -lm -o gfsk_sim
 *   MOD=ble SNRS=8:20:1 ./gfsk_sim                 (BER table, one line per SNR)
 *   MOD=br CFO=100000 PPM=-100 SWEEP=disc:1,2 ./gfsk_sim
 *   MODE=squelch SQ=130 HOLD=8 GAP=300 ./gfsk_sim  (detector: opening, false alarms, preamble)
 *   MODE=power ./gfsk_sim                          (reported pwr against the true level)
 *
 * SNR is the carrier power over the noise power in 1 MHz (Eb/N0 at 1 Mb/s). Environment:
 *   MOD (ble, br), SNRS (min:max:step), SNR (one point), NB (bursts per chunk), MINBITS,
 *   MAXERR, PL (payload bits), CFO (Hz), PPM (symbol clock offset), DC (ADC codes, I and Q),
 *   AMP (signal dBFS), ACI (dB, a neighbour channel at ACIOFF MHz, default 1 for br and 2 for
 *   ble), WIFI (dB, band limited noise WBW MHz wide, WFC MHz from the LO), GAP (us), SEED,
 *   CHUNK (largest push), ALWAYS (1/0), SQ (squelch pwr), HOLD, SWEEP=name:v1,v2,..,
 *   VARIANTS="name=v,name=v;..." with the names of struct gfsk_ref_tune, REF (1: also run a
 *   floating point discriminator receiver at 16 MS/s with genie timing), REF4 (1: a genie on the
 *   ring's 4 MS/s stream, its filter, discriminator and timing switchable to the demodulator's:
 *   REF4F, REF4D, REF4T, REF4BW, REF4OFF, see ref4_demod()), QUANT (ADC bits), SUM
 *   (1, the default: the ring sums 4 pairs after the mix, a boxcar; 0: takes every 4th), LOOFF
 *   (the channel's offset from the LO, MHz: 4, the channel at DC as the demodulator takes it since
 *   2026-11-12; 5 with the sums before), RING8 (the app's 8 bit sample ring after the decimation:
 *   3, the default, the sink's floor x >> 6 up to 127 read at the middle of its step, as the
 *   demodulator does since 2026-11-12; 1 the floor read at its bottom, before; 2 rounded; 0
 *   none), PAIR (1: every second burst
 *   150 +- 2 us after the end of the one before, PAIRDB stronger, its carrier offset random within
 *   +-PAIRCFO Hz: an advertisement and the CONNECT_IND behind it), LEAD (us of noise before the
 *   first burst), SQAUTO (the squelch as the modes set it: this many pwr units over the floor
 *   tracked while always emitting over the LEAD). For LE the table also counts the packets as the
 *   finder takes them ("find", "2nd" for the second of each pair): the access address exactly in
 *   the emitted bits, then every payload bit after it.
 *   MOD=ble SUM=1 AMP=-31 SNRS=16:24:4 LEAD=1500 SQAUTO=14 HOLD=16 PAIR=1 PAIRDB=25 \
 *     PAIRCFO=60000 VARIANTS="restep=0;restep=1" ./gfsk_sim   (the board at gain 40)
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <esp_sdr/esp_sdr_dsp.h>

#include "gfsk_ref.h"

#define FS16   16.0e6

/* ---------------------------------------------------------------------------------------- */
/* Environment, random numbers                                                              */
/* ---------------------------------------------------------------------------------------- */

static double env_f(const char *k, double fallback)
{
	const char *value = getenv(k);

	return value ? atof(value) : fallback;
}

static const char *env_s(const char *k, const char *fallback)
{
	const char *value = getenv(k);

	return value ? value : fallback;
}

static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;

static uint32_t rnd32(void)
{
	rng_state ^= rng_state >> 12;
	rng_state ^= rng_state << 25;
	rng_state ^= rng_state >> 27;
	return (uint32_t)((rng_state * 0x2545F4914F6CDD1DULL) >> 32);
}

static double rnd01(void)
{
	return (rnd32() + 0.5) / 4294967296.0;
}

static double randn(void)
{
	static int have;
	static double spare;
	double uniform_a, uniform_b, radius;

	if (have) {
		have = 0;
		return spare;
	}
	uniform_a = rnd01();
	uniform_b = rnd01();
	radius = sqrt(-2.0 * log(uniform_a));
	spare = radius * sin(ESP_SDR_TAU * uniform_b);
	have = 1;
	return radius * cos(ESP_SDR_TAU * uniform_b);
}

/* ---------------------------------------------------------------------------------------- */
/* Packets and the GFSK modulator                                                           */
/* ---------------------------------------------------------------------------------------- */

struct cf {
	float re, im;
};

struct burst {
	double t16;     /* start of the first symbol, 16 MS/s samples from the run start */
	double ts16;    /* symbol period in samples */
	uint32_t nsym, nwarm, naa;
	uint8_t *bits;
};

static void put_bits(uint8_t *bits, uint32_t *bit_count, uint32_t value, unsigned int len)
{
	for (unsigned int k = 0; k < len; k++) {
		bits[(*bit_count)++] = (value >> k) & 1U; /* LSB first, as on air */
	}
}

/* Advertising-like LE packet: 0xAA preamble, access address, random PDU and CRC. */
static void make_ble(struct burst *burst, unsigned int payload_bits)
{
	uint32_t bit_count = 0;

	burst->bits = malloc(8 + 32 + payload_bits + 8);
	put_bits(burst->bits, &bit_count, 0xAAU, 8);
	put_bits(burst->bits, &bit_count, 0x8E89BED6U, 32);
	burst->naa = 32;
	burst->nwarm = bit_count;
	for (unsigned int k = 0; k < payload_bits; k++) {
		burst->bits[bit_count++] = rnd32() & 1U;
	}
	burst->nsym = bit_count;
}

/* BR-like: 4 bit preamble, 64 bit sync word (random), 4 bit trailer, random payload. */
static void make_br(struct burst *burst, unsigned int payload_bits)
{
	uint32_t bit_count = 0;
	uint8_t sync[64];

	burst->bits = malloc(4 + 64 + 4 + payload_bits + 8);
	for (int k = 0; k < 64; k++) {
		sync[k] = rnd32() & 1U;
	}
	/* alternating, the last bit opposite to the first sync bit (until 2026-11-12 equal to it) */
	for (int k = 0; k < 4; k++) {
		burst->bits[bit_count++] = (uint8_t)(((3 - k) & 1) ? sync[0] : !sync[0]);
	}
	for (int k = 0; k < 64; k++) {
		burst->bits[bit_count++] = sync[k];
	}
	for (int k = 0; k < 4; k++) {
		burst->bits[bit_count++] = (uint8_t)(((k & 1) == 0) ? !sync[63] : sync[63]);
	}
	burst->naa = 64;
	burst->nwarm = bit_count;
	for (unsigned int k = 0; k < payload_bits; k++) {
		burst->bits[bit_count++] = rnd32() & 1U;
	}
	burst->nsym = bit_count;
}

#define GH 18
static double gauss_taps[2 * GH + 1];

static void gauss_init(double bandwidth_time)
{
	double sigma = sqrt(log(2.0)) / (ESP_SDR_TAU * bandwidth_time * 1.0e6) * FS16; /* in samples */
	double sum = 0;

	for (int j = -GH; j <= GH; j++) {
		gauss_taps[j + GH] = exp(-0.5 * (j / sigma) * (j / sigma));
		sum += gauss_taps[j + GH];
	}
	for (int j = 0; j <= 2 * GH; j++) {
		gauss_taps[j] /= sum;
	}
}

/*
 * Add one GFSK burst to dst[0..len): symbols a[0..nsym) starting at sample t0 (fractional),
 * period ts, modulation index h, amplitude amp, frequency f_off + cfo from the LO, global
 * sample index base (for the carrier phase).
 */
static void modulate(struct cf *dst, size_t len, const uint8_t *bits, uint32_t nsym, double start_sample,
		     double symbol_samples, double mod_index, double amp, double f_hz, double phase0, int64_t base,
		     int ramp)
{
	double *nrz = calloc(len, sizeof(double));
	double phi = 0;

	for (uint32_t k = 0; k < nsym; k++) {
		double sign = bits[k] ? 1.0 : -1.0;
		double sym_begin = start_sample + k * symbol_samples, sym_end = sym_begin + symbol_samples;
		long first_sample = (long)ceil(sym_begin - 0.5), last_sample = (long)floor(sym_end + 0.5);

		for (long sample = first_sample; sample <= last_sample; sample++) {
			double overlap_lo = sym_begin > sample - 0.5 ? sym_begin : sample - 0.5, overlap_hi = sym_end < sample + 0.5 ? sym_end : sample + 0.5;

			if (sample >= 0 && (size_t)sample < len && overlap_hi > overlap_lo) {
				nrz[sample] += sign * (overlap_hi - overlap_lo);
			}
		}
	}
	for (size_t sample = 0; sample < len; sample++) {
		double acc = 0, env = 1.0;
		double tend = start_sample + nsym * symbol_samples;

		for (int j = -GH; j <= GH; j++) {
			long tap_sample = (long)sample - j;

			if (tap_sample >= 0 && (size_t)tap_sample < len) {
				acc += gauss_taps[j + GH] * nrz[tap_sample];
			}
		}
		phi += ESP_SDR_TAU * (mod_index * 1.0e6 / 2.0 * acc) / FS16;
		if (ramp) {
			double position = (double)sample;

			if (position < start_sample - 16) {
				env = 0;
			} else if (position < start_sample) {
				env = 0.5 - 0.5 * cos(ESP_SDR_TAU / 2.0 * (position - (start_sample - 16)) / 16.0);
			} else if (position > tend + 16) {
				env = 0;
			} else if (position > tend) {
				env = 0.5 + 0.5 * cos(ESP_SDR_TAU / 2.0 * (position - tend) / 16.0);
			}
		}
		if (env > 0) {
			double ang = phi + ESP_SDR_TAU * f_hz * (double)(base + (int64_t)sample) / FS16 + phase0;

			dst[sample].re += (float)(amp * env * cos(ang));
			dst[sample].im += (float)(amp * env * sin(ang));
		}
	}
	free(nrz);
}

/* ---------------------------------------------------------------------------------------- */
/* Front end                                                                                */
/* ---------------------------------------------------------------------------------------- */

struct biquad {
	double b0, b1, b2, a1, a2, z1, z2;
};

/* 4th order Butterworth low pass, two sections. */
static void lpf_design(struct biquad sections[2], double cutoff_hz)
{
	double warp = tan(ESP_SDR_TAU / 2.0 * cutoff_hz / FS16);

	for (int k = 0; k < 2; k++) {
		double pole_angle = ESP_SDR_TAU / 2.0 * (2 * k + 1) / 8.0 + ESP_SDR_TAU / 4.0; /* pole angles */
		double q = -1.0 / (2.0 * cos(pole_angle));
		double norm = 1.0 + warp / q + warp * warp;

		sections[k].b0 = warp * warp / norm;
		sections[k].b1 = 2.0 * sections[k].b0;
		sections[k].b2 = sections[k].b0;
		sections[k].a1 = 2.0 * (warp * warp - 1.0) / norm;
		sections[k].a2 = (1.0 - warp / q + warp * warp) / norm;
		sections[k].z1 = sections[k].z2 = 0;
	}
}

static double lpf_run(struct biquad sections[2], double input)
{
	for (int k = 0; k < 2; k++) {
		double output = sections[k].b0 * input + sections[k].z1;

		sections[k].z1 = sections[k].b1 * input - sections[k].a1 * output + sections[k].z2;
		sections[k].z2 = sections[k].b2 * input - sections[k].a2 * output;
		input = output;
	}
	return input;
}

struct params {
	int ble;
	double snr_db, h, bt;
	double cfo, ppm, dc, amp_dbfs, aci_db, aci_off, wifi_db, wbw, wfc, gap_us;
	int quant, payload, ref, sigoff, sum, ring8, ref4;
	double lo_off;
	/* DECIM: the ring's decimation filter at 16 MS/s after the mix (0 taps: SUM or every 4th) */
	int decim_n;
	double decim_h[64];
};

struct stream {
	int16_t *i, *q;
	size_t n;
	struct burst *bu;
	int nb;
	int ph0;          /* subsample phase */
	double t_off;     /* 16 MS/s time of stream sample k's centre, less 4 k */
	size_t clipped;
	/* genie reference receiver decisions, per burst per symbol (or NULL); the 4 MS/s one's */
	uint8_t **ref_bits;
	uint8_t **ref4_bits;
};

static double amp_of(const struct params *params)
{
	return 8192.0 * pow(10.0, params->amp_dbfs / 20.0);
}

/* Each symbol's bit: the sign of the phase steps summed over the symbol's samples. */
static void decide_symbols(uint8_t *bits, const struct burst *burst, const double *phase_step,
			   size_t span_begin, size_t span_end)
{
	for (uint32_t k = 0; k < burst->nsym; k++) {
		double sym_begin = burst->t16 + k * burst->ts16, sym_end = sym_begin + burst->ts16, acc = 0;

		for (long sample = (long)ceil(sym_begin + 0.5); (double)sample - 0.5 < sym_end; sample++) {
			if ((size_t)sample > span_begin && (size_t)sample < span_end) {
				acc += phase_step[sample];
			}
		}
		bits[k] = acc > 0;
	}
}

/*
 * Genie reference: floating point at 16 MS/s on the noisy signal before the analog filter, exact
 * carrier derotation and symbol timing, a Gaussian IF filter, delay-1 phase discriminator
 * integrated over the symbol. The best a non-coherent FM receiver gets without the 4 MS/s front end.
 */
static void ref_demod(struct stream *stream, const struct params *params, const float *noisy_i, const float *noisy_q,
		      size_t len)
{
	enum { RH = 40 };
	double bandwidth_mhz = env_f("RBW", 0.6), sigma = sqrt(log(2.0)) / (ESP_SDR_TAU * bandwidth_mhz * 1e6) * FS16;
	double taps[2 * RH + 1], sum = 0;
	double *derot_i = malloc(len * sizeof(double)), *derot_q = malloc(len * sizeof(double));
	double *phase_step = calloc(len, sizeof(double));
	double carrier_hz = params->lo_off * 1.0e6 + params->cfo;

	for (int j = -RH; j <= RH; j++) {
		taps[j + RH] = exp(-0.5 * (j / sigma) * (j / sigma));
		sum += taps[j + RH];
	}
	for (size_t sample = 0; sample < len; sample++) {
		double angle = -ESP_SDR_TAU * carrier_hz * (double)sample / FS16;

		derot_i[sample] = noisy_i[sample] * cos(angle) - noisy_q[sample] * sin(angle);
		derot_q[sample] = noisy_i[sample] * sin(angle) + noisy_q[sample] * cos(angle);
	}
	stream->ref_bits = calloc((size_t)stream->nb, sizeof(uint8_t *));
	for (int burst_index = 0; burst_index < stream->nb; burst_index++) {
		const struct burst *burst = &stream->bu[burst_index];
		size_t span_begin = (size_t)(burst->t16 - 20.0), span_end = (size_t)(burst->t16 + burst->nsym * burst->ts16 + 20.0);
		double prev_i = 0, prev_q = 0;

		stream->ref_bits[burst_index] = malloc(burst->nsym);
		memset(stream->ref_bits[burst_index], 0, burst->nsym);
		if (span_end > len - RH - 2) {
			span_end = len - RH - 2;
		}
		for (size_t sample = span_begin; sample < span_end; sample++) {
			double angle = 0, filt_q = 0;

			for (int j = -RH; j <= RH; j++) {
				angle += taps[j + RH] * derot_i[sample + (size_t)(long)j];
				filt_q += taps[j + RH] * derot_q[sample + (size_t)(long)j];
			}
			angle /= sum;
			filt_q /= sum;
			phase_step[sample] = atan2(filt_q * prev_i - angle * prev_q, angle * prev_i + filt_q * prev_q); /* arg(y[n] conj(y[n-1])) */
			prev_i = angle;
			prev_q = filt_q;
		}
		decide_symbols(stream->ref_bits[burst_index], burst, phase_step, span_begin, span_end);
	}
	free(derot_i);
	free(derot_q);
	free(phase_step);
}

/*
 * Genie on the ring's 4 MS/s stream (REF4=1), to split the gap between the demodulator and the
 * 16 MS/s genie above. Exact carrier derotation and symbol timing as there; its filter,
 * discriminator and timing each switch to the demodulator's:
 *   REF4F  gauss (the genie's, RBW or REF4BW MHz) or box (4 taps, the demodulator's FIR);
 *   REF4D  arg (phase steps summed over a symbol, the genie's) or cross (Im(z conj z[n-2]) summed
 *          over 2 samples, the demodulator's disc 2 and win 2);
 *   REF4T  exact (between samples, interpolated) or round (the nearest sample: 4 phases a symbol);
 *   REF4OFF samples added to the decision instant (the analog filter's delay is not modelled).
 */
static void ref4_demod(struct stream *stream, const struct params *params)
{
	enum { GT = 5 };
	int box = strcmp(env_s("REF4F", "gauss"), "box") == 0;
	int cross = strcmp(env_s("REF4D", "arg"), "cross") == 0;
	int round_t = strcmp(env_s("REF4T", "exact"), "round") == 0;
	double bandwidth_mhz = env_f("REF4BW", env_f("RBW", 0.6)), off = env_f("REF4OFF", 0);
	double sigma = sqrt(log(2.0)) / (ESP_SDR_TAU * bandwidth_mhz * 1e6) * 4.0e6, taps[2 * GT + 1], tsum = 0;
	size_t sample_count = stream->n;
	double *derot_i = malloc(sample_count * sizeof(double)), *derot_q = malloc(sample_count * sizeof(double));
	double *filt_i = calloc(sample_count, sizeof(double)), *filt_q = calloc(sample_count, sizeof(double));
	double *disc = calloc(sample_count, sizeof(double)), *disc_sum = calloc(sample_count, sizeof(double));
	/* The channel's frequency in the stream: the -fs/4 mix, then folded to +-2 MHz. */
	double carrier_hz = fmod(params->lo_off * 1e6 + params->cfo - 4e6, 4e6), group_delay, center_offset;
	double base = stream->t_off;

	carrier_hz = carrier_hz > 2e6 ? carrier_hz - 4e6 : (carrier_hz <= -2e6 ? carrier_hz + 4e6 : carrier_hz);
	for (int j = -GT; j <= GT; j++) {
		taps[j + GT] = exp(-0.5 * (j / sigma) * (j / sigma));
		tsum += taps[j + GT];
	}
	for (size_t k = 0; k < sample_count; k++) {
		double angle = -ESP_SDR_TAU * carrier_hz * (double)k / 4.0e6;

		derot_i[k] = stream->i[k] * cos(angle) - stream->q[k] * sin(angle);
		derot_q[k] = stream->i[k] * sin(angle) + stream->q[k] * cos(angle);
	}
	/* The filter, and its delay in samples. */
	group_delay = box ? 1.5 : 0.0;
	for (size_t k = GT + 4; k + GT < sample_count; k++) {
		if (box) {
			for (int tap = 0; tap < 4; tap++) {
				filt_i[k] += derot_i[k - (size_t)tap];
				filt_q[k] += derot_q[k - (size_t)tap];
			}
		} else {
			for (int j = -GT; j <= GT; j++) {
				filt_i[k] += taps[j + GT] * derot_i[k - (size_t)(long)j] / tsum;
				filt_q[k] += taps[j + GT] * derot_q[k - (size_t)(long)j] / tsum;
			}
		}
	}
	/* The discriminator, summed into s[k], whose window is centred c samples before k. */
	for (size_t k = 3; k < sample_count; k++) {
		if (cross) {
			disc[k] = filt_q[k] * filt_i[k - 2] - filt_i[k] * filt_q[k - 2];
			disc_sum[k] = disc[k] + disc[k - 1];
		} else {
			disc[k] = atan2(filt_q[k] * filt_i[k - 1] - filt_i[k] * filt_q[k - 1],
				     filt_i[k] * filt_i[k - 1] + filt_q[k] * filt_q[k - 1]);
			disc_sum[k] = disc[k] + disc[k - 1] + disc[k - 2] + disc[k - 3];
		}
	}
	center_offset = (cross ? 1.5 : 2.0) + group_delay;
	stream->ref4_bits = calloc((size_t)stream->nb, sizeof(uint8_t *));
	for (int burst_index = 0; burst_index < stream->nb; burst_index++) {
		const struct burst *burst = &stream->bu[burst_index];

		stream->ref4_bits[burst_index] = calloc(burst->nsym, 1);
		for (uint32_t k = 0; k < burst->nsym; k++) {
			double instant = (burst->t16 + (k + 0.5) * burst->ts16 - base) / 4.0 + center_offset + off, decision;
			long tap = round_t ? lround(instant) : (long)floor(instant);

			if (tap < 0 || (size_t)tap + 1 >= sample_count) {
				continue;
			}
			decision = round_t ? disc_sum[tap] : disc_sum[tap] + (instant - (double)tap) * (disc_sum[tap + 1] - disc_sum[tap]);
			stream->ref4_bits[burst_index][k] = decision > 0;
		}
	}
	free(derot_i);
	free(derot_q);
	free(filt_i);
	free(filt_q);
	free(disc);
	free(disc_sum);
}

/* Lay the bursts out on the 16 MS/s axis; returns the time after the last one. */
static double place_bursts(struct burst *bursts, int count, const struct params *params, double ts16)
{
	int pair = (int)env_f("PAIR", 0);
	double time16 = 200.0 + 16.0 * env_f("LEAD", 0);

	for (int index = 0; index < count; index++) {
		struct burst *burst = &bursts[index];

		if (params->ble) {
			make_ble(burst, (unsigned int)params->payload);
		} else {
			make_br(burst, (unsigned int)params->payload);
		}
		if (pair && (index & 1) != 0) {
			/* T_IFS after the burst before: 150 +- 2 us from its end */
			burst->t16 = time16 - 16.0 * 12.0 + 16.0 * (148.0 + 4.0 * rnd01());
		} else {
			time16 += params->gap_us * 16.0 * (0.5 + rnd01()) + 16.0 * 20.0;
			burst->t16 = time16 + rnd01();
		}
		burst->ts16 = ts16;
		time16 = burst->t16 + burst->nsym * ts16 + 16.0 * 12.0;
	}
	return time16;
}

static void render_bursts(struct cf *signal, size_t len, const struct burst *bursts, int count,
			  const struct params *params, double ts16, double amp)
{
	int pair = (int)env_f("PAIR", 0);
	double pair_gain = pow(10.0, env_f("PAIRDB", 0) / 20.0), pair_cfo = env_f("PAIRCFO", 0);

	for (int index = 0; index < count; index++) {
		const struct burst *burst = &bursts[index];
		/* each burst into its own span so the dst array stays small */
		size_t start = (size_t)(burst->t16 - 64.0), end = (size_t)(burst->t16 + burst->nsym * ts16 + 64.0);

		if (end > len) {
			end = len;
		}
		int second = pair && (index & 1) != 0;
		double cfo_burst = params->cfo + (second ? pair_cfo * (2.0 * rnd01() - 1.0) : 0.0);

		modulate(signal + start, end - start, burst->bits, burst->nsym, burst->t16 - (double)start, ts16,
			 params->h, params->sigoff ? 0.0 : amp * (second ? pair_gain : 1.0),
			 params->lo_off * 1.0e6 + cfo_burst, ESP_SDR_TAU * rnd01(), (int64_t)start, 1);
	}
}

/* A continuous neighbour channel with random data. */
static void add_neighbour(struct cf *signal, size_t len, const struct params *params, double amp)
{
	size_t nsym = (size_t)((double)len / 16.0) + 4;
	uint8_t *random_bits = malloc(nsym);

	for (size_t k = 0; k < nsym; k++) {
		random_bits[k] = rnd32() & 1U;
	}
	modulate(signal, len, random_bits, (uint32_t)nsym, 16.0 * rnd01(), 16.0, params->h,
		 amp * pow(10.0, params->aci_db / 20.0), (params->lo_off + params->aci_off) * 1.0e6,
		 ESP_SDR_TAU * rnd01(), 0, 0);
	free(random_bits);
}

/* Band-limited WiFi noise: white noise through a windowed-sinc low pass, shifted to its centre. */
static void add_wifi(struct cf *signal, size_t len, const struct params *params, double amp)
{
	enum { WT = 64 };
	double taps[WT + 1], sum = 0;
	double power = amp * amp * pow(10.0, params->wifi_db / 10.0);
	float *noise_i = malloc((len + WT) * sizeof(float)), *noise_q = malloc((len + WT) * sizeof(float));
	double cutoff = params->wbw / 2.0 * 1e6 / FS16;

	for (int j = 0; j <= WT; j++) {
		double offset = j - WT / 2.0;
		double tap = offset == 0 ? 2.0 * cutoff
					 : sin(ESP_SDR_TAU * cutoff * offset) / (ESP_SDR_TAU / 2.0 * offset);

		taps[j] = tap * (0.54 - 0.46 * cos(ESP_SDR_TAU * j / WT));
		sum += taps[j] * taps[j];
	}
	for (size_t index = 0; index < len + WT; index++) {
		noise_i[index] = (float)randn();
		noise_q[index] = (float)randn();
	}
	for (size_t index = 0; index < len; index++) {
		double acc_i = 0, acc_q = 0, gain, angle;

		for (int j = 0; j <= WT; j++) {
			acc_i += taps[j] * noise_i[index + (size_t)j];
			acc_q += taps[j] * noise_q[index + (size_t)j];
		}
		/* complex noise: unit power per complex sample after normalisation */
		gain = sqrt(power / (2.0 * sum));
		angle = ESP_SDR_TAU * params->wfc * 1e6 * (double)index / FS16;
		signal[index].re += (float)(gain * (acc_i * cos(angle) - acc_q * sin(angle)));
		signal[index].im += (float)(gain * (acc_i * sin(angle) + acc_q * cos(angle)));
	}
	free(noise_i);
	free(noise_q);
}

/* The receiver's analog and ADC state, run over the 16 MS/s signal. */
struct front_end {
	struct biquad lpf_i[2], lpf_q[2];
	double sigma;
	double lsb;
	int hi, lo;
	long acc_i, acc_q;
	double hist_i[64], hist_q[64];
};

/* Noise, low pass, ADC with clipping, then the mix by -fs/4, i.e. times (-j)^n. */
static void quantise(struct front_end *front, struct stream *stream, const struct params *params,
		     const struct cf *sample, size_t index, float *ref_i, float *ref_q, long *out_i, long *out_q)
{
	double noisy_i = sample->re + front->sigma * randn(), noisy_q = sample->im + front->sigma * randn();
	double volts_i = lpf_run(front->lpf_i, noisy_i) + params->dc * 16.0;
	double volts_q = lpf_run(front->lpf_q, noisy_q) + params->dc * 16.0;
	long mixed_i, mixed_q;

	if (ref_i) {
		ref_i[index] = (float)noisy_i;
		ref_q[index] = (float)noisy_q;
	}
	long code_i = lrint(volts_i / front->lsb), code_q = lrint(volts_q / front->lsb);

	if (code_i > front->hi || code_i < front->lo || code_q > front->hi || code_q < front->lo) {
		stream->clipped++;
	}
	code_i = code_i > front->hi ? front->hi : (code_i < front->lo ? front->lo : code_i);
	code_q = code_q > front->hi ? front->hi : (code_q < front->lo ? front->lo : code_q);
	mixed_i = code_i * (long)front->lsb;
	mixed_q = code_q * (long)front->lsb;
	switch (index & 3U) { /* (-j)^index */
	case 0: *out_i = mixed_i; *out_q = mixed_q; break;
	case 1: *out_i = mixed_q; *out_q = -mixed_i; break;
	case 2: *out_i = -mixed_i; *out_q = -mixed_q; break;
	default: *out_i = -mixed_q; *out_q = mixed_i; break;
	}
}

/* Decimate: DECIM filter, SUM of 4, or every 4th sample. Returns 0 if sample n gives no output. */
static int pick_output(struct front_end *front, const struct stream *stream, const struct params *params,
		       size_t index, long *out_i, long *out_q)
{
	size_t phase = (index - (size_t)stream->ph0) & 3U;

	if (params->decim_n) {
		/* The filter at the last sample of each group of 4, at the box's scale. */
		double acc_i = 0, acc_q = 0;

		front->hist_i[index & 63U] = (double)*out_i;
		front->hist_q[index & 63U] = (double)*out_q;
		if (phase != 3U || index < (size_t)stream->ph0 + (size_t)params->decim_n) {
			return 0;
		}
		for (int k = 0; k < params->decim_n; k++) {
			acc_i += params->decim_h[k] * front->hist_i[(index - (size_t)k) & 63U];
			acc_q += params->decim_h[k] * front->hist_q[(index - (size_t)k) & 63U];
		}
		*out_i = (long)floor(acc_i);
		*out_q = (long)floor(acc_q);
	} else if (params->sum) {
		/* The group of 4 from the phase on, at the ring's scale (4 x the codes). */
		front->acc_i += *out_i;
		front->acc_q += *out_q;
		if (phase != 3U || index < (size_t)stream->ph0 + 3U) {
			if (phase == 3U) {
				front->acc_i = front->acc_q = 0;
			}
			return 0;
		}
		*out_i = front->acc_i / 4;
		*out_q = front->acc_q / 4;
		front->acc_i = front->acc_q = 0;
	} else if (phase != 0U || index < (size_t)stream->ph0) {
		return 0;
	}
	return 1;
}

/* The sink: x >> 6 up to 127 (int8), back to the int16 scale. */
static void ring8_sink(const struct params *params, long *out_i, long *out_q)
{
	long rounding = params->ring8 == 2 ? 32 : 0; /* RING8=2: rounded */

	*out_i = ((*out_i + rounding) >> 6) > 127 ? 127 : ((*out_i + rounding) >> 6);
	*out_q = ((*out_q + rounding) >> 6) > 127 ? 127 : ((*out_q + rounding) >> 6);
	/* RING8=3: the floor, read at the middle of its step (mid-rise) */
	*out_i = *out_i * 64 + (params->ring8 == 3 ? 32 : 0);
	*out_q = *out_q * 64 + (params->ring8 == 3 ? 32 : 0);
}

/* The receiver: noise, analog low pass, ADC, mix by -fs/4, every 4th pair or sums of 4. */
static void run_front_end(struct stream *stream, const struct params *params, const struct cf *signal,
			  size_t len, double amp, float *ref_i, float *ref_q)
{
	struct front_end front = {0};
	size_t out_count = 0;

	lpf_design(front.lpf_i, 6.5e6);
	lpf_design(front.lpf_q, 6.5e6);
	front.sigma = sqrt(16.0 * amp * amp / pow(10.0, params->snr_db / 10.0) / 2.0);
	front.lsb = 16.0 * pow(2.0, 10 - params->quant);
	front.hi = (1 << (params->quant - 1)) - 1;
	front.lo = -(1 << (params->quant - 1));
	for (size_t index = 0; index < len; index++) {
		long out_i, out_q;

		quantise(&front, stream, params, &signal[index], index, ref_i, ref_q, &out_i, &out_q);
		if (!pick_output(&front, stream, params, index, &out_i, &out_q)) {
			continue;
		}
		if (params->ring8) {
			ring8_sink(params, &out_i, &out_q);
		}
		stream->i[out_count] = (int16_t)out_i;
		stream->q[out_count] = (int16_t)out_q;
		out_count++;
	}
	stream->n = out_count;
}

/* The subsample phase and where the first output sits in time. */
static void set_phase(struct stream *stream, const struct params *params)
{
	stream->ph0 = (int)(rnd32() & 3U);
	if (params->decim_n) {
		/* The first output: the end of a group of 4 with the filter's taps all in. */
		int first = stream->ph0 + 3;

		while (first < stream->ph0 + params->decim_n) {
			first += 4;
		}
		stream->t_off = first - (params->decim_n - 1) / 2.0;
	} else {
		stream->t_off = stream->ph0 + (params->sum ? 1.5 : 0.0);
	}
}

/* Build one run: count bursts, noise, interferers, front end. */
static void make_stream(struct stream *stream, const struct params *params, int count)
{
	double amp = amp_of(params);
	double ts16 = FS16 / 1.0e6 * (1.0 + params->ppm * 1e-6);
	struct burst *bursts = calloc((size_t)count, sizeof(*bursts));
	float *ref_i = NULL, *ref_q = NULL;
	size_t len = (size_t)(place_bursts(bursts, count, params, ts16) + params->gap_us * 16.0 + 4000.0);
	struct cf *signal;

	len &= ~(size_t)3;
	signal = calloc(len, sizeof(*signal));
	render_bursts(signal, len, bursts, count, params, ts16, amp);
	if (params->aci_db > -200.0) {
		add_neighbour(signal, len, params, amp);
	}
	if (params->wifi_db > -200.0) {
		add_wifi(signal, len, params, amp);
	}

	set_phase(stream, params);
	stream->i = malloc(len / 4 * sizeof(int16_t) + 16);
	stream->q = malloc(len / 4 * sizeof(int16_t) + 16);
	stream->clipped = 0;
	if (params->ref) {
		ref_i = malloc(len * sizeof(float));
		ref_q = malloc(len * sizeof(float));
	}
	run_front_end(stream, params, signal, len, amp, ref_i, ref_q);
	stream->bu = bursts;
	stream->nb = count;
	stream->ref_bits = NULL;
	stream->ref4_bits = NULL;

	if (params->ref) {
		ref_demod(stream, params, ref_i, ref_q, len);
		free(ref_i);
		free(ref_q);
	}
	if (params->ref4) {
		ref4_demod(stream, params);
	}
	free(signal);
}

static void free_stream(struct stream *stream)
{
	for (int burst_index = 0; burst_index < stream->nb; burst_index++) {
		free(stream->bu[burst_index].bits);
		if (stream->ref_bits) {
			free(stream->ref_bits[burst_index]);
		}
		if (stream->ref4_bits) {
			free(stream->ref4_bits[burst_index]);
		}
	}
	free(stream->ref_bits);
	free(stream->ref4_bits);
	free(stream->bu);
	free(stream->i);
	free(stream->q);
}

/* ---------------------------------------------------------------------------------------- */
/* Evaluation                                                                               */
/* ---------------------------------------------------------------------------------------- */

static int trace_left;

struct stats {
	uint64_t bits, errs;       /* payload */
	uint64_t wbits, werrs;     /* preamble and sync/AA */
	uint64_t pkts, pkt_ok, aa_ok, miss;
	uint64_t syms, dups, samples;
	uint64_t ref_bits, ref_errs, ref_pkt_ok;
	uint64_t ref4_bits, ref4_errs, ref4_pkt_ok;
	double sum_t_err;
	uint64_t n_t;
	double pw_sum, pw_sum2;
	uint64_t pw_n;
	/* as the finder: the AA exactly in the emitted bits, then the payload; [1] second of a pair */
	uint64_t f_pkts[2], f_aa[2], f_ok[2];
	uint64_t acqs; /* acquisitions (the demodulator's acquire()) */
};

/*
 * Feed the stream through the demodulator in random push sizes and collect the symbols.
 * Returns how many symbols landed in all[].
 */
static size_t push_stream(struct gfsk_ref *demod, const struct stream *stream, size_t pos, size_t max_chunk,
			  struct gfsk_sym *buf, size_t cap, struct gfsk_sym *all, size_t cap_all)
{
	size_t total = 0, got;

	while (pos < stream->n) {
		size_t chunk = 128 + rnd32() % (max_chunk - 127);

		if (pos + chunk > stream->n) {
			chunk = stream->n - pos;
		}
		got = gfsk_ref_push(demod, stream->i + pos, stream->q + pos, chunk, buf, cap);
		if (total + got <= cap_all) {
			memcpy(all + total, buf, got * sizeof(*buf));
			total += got;
		}
		pos += chunk;
	}
	got = gfsk_ref_flush(demod, buf, cap);
	if (total + got <= cap_all) {
		memcpy(all + total, buf, got * sizeof(*buf));
		total += got;
	}
	return total;
}

/* Set the squelch; with SQAUTO first track the floor over the noise before the bursts. Returns the samples used. */
static size_t set_squelch(struct gfsk_ref *demod, const struct stream *stream, int sq_pwr, int hold,
			  int always, struct gfsk_sym *buf, size_t cap)
{
	int sq_auto = (int)env_f("SQAUTO", 0);
	size_t pos = 0;

	if (sq_auto == 0) {
		gfsk_ref_set_squelch(demod, (uint8_t)sq_pwr, (uint16_t)hold, always != 0);
		return 0;
	}
	/* As the modes: the floor tracked always emitting over the noise before the bursts. */
	size_t lead = (size_t)(env_f("LEAD", 0) * 4.0);

	while (pos < lead) {
		size_t chunk = lead - pos < 256U ? lead - pos : 256U;

		(void)gfsk_ref_push(demod, stream->i + pos, stream->q + pos, chunk, buf, cap);
		pos += chunk;
	}
	sq_pwr = gfsk_ref_noise_floor(demod) + sq_auto;
	gfsk_ref_set_squelch(demod, (uint8_t)(sq_pwr > 255 ? 255 : sq_pwr), (uint16_t)hold, false);
	return pos;
}

/* Assign each demodulated symbol to the transmitted one it is nearest in time to. */
static void match_symbols(const struct burst *burst, const struct gfsk_sym *all, size_t first, size_t total,
			  double tc0, double ts4, int *got, double *dist, struct stats *stats)
{
	for (size_t j = first; j < total && (double)all[j].t < tc0 + (burst->nsym + 6) * ts4; j++) {
		double k_exact = ((double)all[j].t - tc0) / ts4;
		long k = lround(k_exact);

		if (k < 0 || (uint32_t)k >= burst->nsym) {
			continue;
		}
		if (got[k] >= 0) {
			stats->dups++;
			if (fabs(k_exact - (double)k) >= dist[k]) {
				continue;
			}
		}
		got[k] = all[j].bit;
		dist[k] = fabs(k_exact - (double)k);
		if ((uint32_t)k >= burst->nwarm) {
			stats->pw_sum += all[j].pwr;
			stats->pw_sum2 += (double)all[j].pwr * all[j].pwr;
			stats->pw_n++;
		}
		stats->sum_t_err += k_exact - (double)k;
		stats->n_t++;
	}
}

static void count_errors(const struct burst *burst, const int *got, uint32_t *errs_payload,
			 uint32_t *errs_warm, uint32_t *errs_aa, struct stats *stats)
{
	for (uint32_t k = 0; k < burst->nsym; k++) {
		int bad = got[k] != burst->bits[k];

		if (got[k] < 0) {
			stats->miss++;
		}
		if (k >= burst->nwarm) {
			*errs_payload += bad;
		} else {
			*errs_warm += bad;
			if (k >= burst->nwarm - burst->naa) {
				*errs_aa += bad;
			}
		}
	}
}

static void trace_burst(const struct burst *burst, int burst_index, const int *got, double tc0,
			const struct gfsk_sym *all, size_t first, size_t total)
{
	printf("burst %d: t4=%.1f first demod t=%u\n exp: ", burst_index, tc0, first < total ? all[first].t : 0);
	for (uint32_t k = 0; k < burst->nsym && k < 140; k++) {
		putchar('0' + burst->bits[k]);
	}
	printf("\n got: ");
	for (uint32_t k = 0; k < burst->nsym && k < 140; k++) {
		putchar(got[k] < 0 ? '.' : '0' + got[k]);
	}
	printf("\n err: ");
	for (uint32_t k = 0; k < burst->nsym && k < 140; k++) {
		putchar(got[k] != burst->bits[k] ? 'X' : ' ');
	}
	printf("\n errpos:");
	for (uint32_t k = 0; k < burst->nsym; k++) {
		if (got[k] != burst->bits[k]) {
			printf(" %u", k);
		}
	}
	printf("\n");
}

/* As the finder: the AA exactly in the emitted bits, then the payload. */
static void find_packet(const struct burst *burst, int burst_index, const struct gfsk_sym *all, size_t first,
			size_t total, double tc0, double ts4, struct stats *stats)
{
	int which = (getenv("PAIR") && atoi(getenv("PAIR")) && (burst_index & 1)) ? 1 : 0;
	size_t begin = first, end;
	int aa_found = 0, payload_ok = 0;

	while (begin > 0 && (double)all[begin - 1].t >= tc0 - 8.0 * ts4) {
		begin--;
	}
	for (end = begin; end < total && (double)all[end].t < tc0 + (burst->nsym + 8) * ts4; end++) {
	}
	for (size_t j = begin; j + burst->nsym - 8U <= end && !aa_found; j++) {
		uint32_t k;

		for (k = 0; k < burst->naa && all[j + k].bit == burst->bits[8U + k]; k++) {
		}
		if (k == burst->naa) {
			aa_found = 1;
			for (k = 0; k < burst->nsym - burst->nwarm &&
				    all[j + burst->naa + k].bit == burst->bits[burst->nwarm + k];
			     k++) {
			}
			payload_ok = k == burst->nsym - burst->nwarm;
		}
	}
	stats->f_pkts[which]++;
	stats->f_aa[which] += (uint64_t)aa_found;
	stats->f_ok[which] += (uint64_t)payload_ok;
}

/* A genie receiver's decisions for one burst against what was sent. */
static void score_reference(const struct burst *burst, const uint8_t *decisions, uint64_t *bits, uint64_t *errs,
			    uint64_t *pkt_ok)
{
	uint32_t errors = 0, warm_errors = 0;

	for (uint32_t k = 0; k < burst->nsym; k++) {
		if (decisions[k] != burst->bits[k]) {
			if (k >= burst->nwarm) {
				errors++;
			} else {
				warm_errors++;
			}
		}
	}
	*bits += burst->nsym - burst->nwarm;
	*errs += errors;
	*pkt_ok += (errors + warm_errors == 0);
}

/* Compare one burst with the symbols the demodulator emitted; *first is the search start, moved on. */
static void score_burst(const struct stream *stream, const struct params *params, struct stats *stats,
			int burst_index, const struct gfsk_sym *all, size_t total, size_t *first)
{
	const struct burst *burst = &stream->bu[burst_index];
	double ts4 = burst->ts16 / 4.0;
	double tc0 = (burst->t16 + 0.5 * burst->ts16 -
		      (params->decim_n ? stream->t_off : (double)stream->ph0)) / 4.0;
	int *got = malloc(burst->nsym * sizeof(int));
	double *dist = malloc(burst->nsym * sizeof(double));
	uint32_t errs_payload = 0, errs_warm = 0, errs_aa = 0;

	for (uint32_t k = 0; k < burst->nsym; k++) {
		got[k] = -1;
		dist[k] = 1e9;
	}
	while (*first < total && (double)all[*first].t < tc0 - 6.0 * ts4) {
		(*first)++;
	}
	match_symbols(burst, all, *first, total, tc0, ts4, got, dist, stats);
	count_errors(burst, got, &errs_payload, &errs_warm, &errs_aa, stats);
	if (getenv("TRACE") && errs_payload + errs_warm > 0 && trace_left > 0) {
		trace_left--;
		trace_burst(burst, burst_index, got, tc0, all, *first, total);
	}
	if (params->ble) {
		find_packet(burst, burst_index, all, *first, total, tc0, ts4, stats);
	}
	if (stream->ref_bits) {
		score_reference(burst, stream->ref_bits[burst_index], &stats->ref_bits, &stats->ref_errs,
				&stats->ref_pkt_ok);
	}
	if (stream->ref4_bits) {
		score_reference(burst, stream->ref4_bits[burst_index], &stats->ref4_bits, &stats->ref4_errs,
				&stats->ref4_pkt_ok);
	}
	stats->bits += burst->nsym - burst->nwarm;
	stats->errs += errs_payload;
	stats->wbits += burst->nwarm;
	stats->werrs += errs_warm;
	stats->pkts++;
	stats->pkt_ok += (errs_payload + errs_warm == 0);
	stats->aa_ok += params->ble ? (errs_aa == 0) : (errs_aa <= 2);
	free(got);
	free(dist);
}

/*
 * Run the demodulator over the stream (random push sizes) and compare with the burst data.
 * Symbols map to transmitted ones by their time stamp.
 */
static void evaluate(const struct stream *stream, const struct params *params, struct stats *stats,
		     int sq_pwr, int hold, int always, size_t max_chunk, enum gfsk_modulation modulation)
{
	struct gfsk_ref *demod = malloc(sizeof(*demod));
	size_t cap = GFSK_REF_OUT_CAP(max_chunk) + 8, cap_all = stream->n / 2 + 64, total, first = 0;
	struct gfsk_sym *buf = malloc(cap * sizeof(*buf));
	struct gfsk_sym *all = malloc(cap_all * sizeof(*all));
	unsigned long acq_before = gfsk_ref_acquisitions;

	gfsk_ref_init(demod, modulation);
	total = push_stream(demod, stream, set_squelch(demod, stream, sq_pwr, hold, always, buf, cap), max_chunk,
			    buf, cap, all, cap_all);
	stats->syms += total;
	stats->samples += stream->n;
	stats->acqs += gfsk_ref_acquisitions - acq_before;

	for (int burst_index = 0; burst_index < stream->nb; burst_index++) {
		score_burst(stream, params, stats, burst_index, all, total, &first);
	}
	free(demod);
	free(buf);
	free(all);
}

#ifdef GFSK_REF_TUNABLE
static const struct {
	const char *name;
	int *ref;
} tune_names[] = {
	{"disc", &gfsk_ref_tune.disc},           {"win", &gfsk_ref_tune.win},
	{"dd_k", &gfsk_ref_tune.dd_k},           {"nseed", &gfsk_ref_tune.nseed},
	{"seed_skip", &gfsk_ref_tune.seed_skip}, {"el_period", &gfsk_ref_tune.el_period},
	{"el_shift", &gfsk_ref_tune.el_shift},   {"el_stride", &gfsk_ref_tune.el_stride},   {"sq_shift", &gfsk_ref_tune.sq_shift},
	{"toff", &gfsk_ref_tune.toff},           {"floor_up", &gfsk_ref_tune.floor_up},
	{"restep", &gfsk_ref_tune.restep},
};

static struct gfsk_ref_tune tune_default;

static void tune_set(const char *name, int value)
{
	for (size_t k = 0; k < sizeof(tune_names) / sizeof(tune_names[0]); k++) {
		if (strcmp(tune_names[k].name, name) == 0) {
			*tune_names[k].ref = value;
			return;
		}
	}
	fprintf(stderr, "unknown parameter %s\n", name);
	exit(2);
}

/* "a=1,b=2", on top of the defaults */
static void tune_apply(const char *spec)
{
	char *copy = strdup(spec), *tok, *save;

	gfsk_ref_tune = tune_default;
	for (tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
		char *equals_sign = strchr(tok, '=');

		if (equals_sign) {
			*equals_sign = 0;
			tune_set(tok, atoi(equals_sign + 1));
		}
	}
	free(copy);
}
#endif

/* ---------------------------------------------------------------------------------------- */
/* Main                                                                                     */
/* ---------------------------------------------------------------------------------------- */

static double q_inv_cross(const double *snr, const double *ber, int count, double target)
{
	for (int k = 0; k + 1 < count; k++) {
		if (ber[k] >= target && ber[k + 1] < target && ber[k + 1] > 0) {
			double log_lo = log10(ber[k]), log_hi = log10(ber[k + 1]), log_target = log10(target);

			return snr[k] + (snr[k + 1] - snr[k]) * (log_target - log_lo) / (log_hi - log_lo);
		}
	}
	return NAN;
}

/* One sweep: the channel parameters, the receiver settings and the SNR points x variants grid. */
struct sweep {
	struct params params;
	const char *mod_name;
	enum gfsk_modulation modulation;
	int burst_count, squelch, hold, always;
	uint64_t min_bits, max_errs;
	size_t max_chunk;
	char *variants[256];
	int variant_count;
	double snr_points[64];
	int snr_count;
};

static struct stats results[256][64];
static double ber_by_snr[256][64];

/*
 * DECIM: box (the sums of 4 as a filter), cic2, cic3 (the box convolved with itself): the
 * box convolved with itself `order` times.
 */
static void decim_box(struct params *params, int order)
{
	params->decim_n = 1;
	params->decim_h[0] = 1;
	for (int pass = 0; pass < order; pass++) {
		double conv[64] = {0};

		for (int tap = 0; tap < params->decim_n; tap++) {
			for (int step = 0; step < 4; step++) {
				conv[tap + step] += params->decim_h[tap];
			}
		}
		params->decim_n += 3;
		memcpy(params->decim_h, conv, sizeof(conv));
	}
}

/* lpN: N taps of a Hamming windowed sinc, cut off at DECIMFC MHz. */
static void decim_lowpass(struct params *params, const char *name)
{
	double cutoff = env_f("DECIMFC", 2.0) * 1e6 / FS16;

	params->decim_n = atoi(name + 2);
	for (int k = 0; k < params->decim_n; k++) {
		double offset = k - (params->decim_n - 1) / 2.0;
		double window = params->decim_n > 1 ? 0.54 - 0.46 * cos(ESP_SDR_TAU * k / (params->decim_n - 1)) : 1;

		params->decim_h[k] = (offset == 0 ? 2.0 * cutoff
						  : sin(ESP_SDR_TAU * cutoff * offset) / (ESP_SDR_TAU / 2.0 * offset)) * window;
	}
}

/* The ring's decimation filter from DECIM, at DC gain 1. */
static void design_decim(struct params *params)
{
	const char *name = env_s("DECIM", "");
	double sum = 0;

	if (strcmp(name, "box") == 0 || strcmp(name, "cic2") == 0 || strcmp(name, "cic3") == 0) {
		decim_box(params, name[0] == 'b' ? 1 : name[3] - '0');
	} else if (strncmp(name, "lp", 2) == 0) {
		decim_lowpass(params, name);
	}
	for (int k = 0; k < params->decim_n; k++) {
		sum += params->decim_h[k];
	}
	for (int k = 0; k < params->decim_n; k++) {
		params->decim_h[k] /= sum;
	}
}

static void read_params(struct sweep *sweep)
{
	struct params *params = &sweep->params;

	memset(params, 0, sizeof(*params));
	params->ble = strcmp(sweep->mod_name, "br") != 0;
	sweep->modulation = params->ble ? GFSK_BLE : GFSK_BR;
	params->h = params->ble ? 0.5 : 0.32;
	params->bt = 0.5;
	params->cfo = env_f("CFO", 0);
	params->ppm = env_f("PPM", 0);
	params->dc = env_f("DC", 0);
	params->amp_dbfs = env_f("AMP", -24);
	params->aci_db = getenv("ACI") ? env_f("ACI", 0) : -300;
	params->aci_off = env_f("ACIOFF", params->ble ? 2 : 1);
	params->wifi_db = getenv("WIFI") ? env_f("WIFI", 0) : -300;
	params->wbw = env_f("WBW", 4);
	params->wfc = env_f("WFC", 5);
	params->gap_us = env_f("GAP", 40);
	params->quant = (int)env_f("QUANT", 10);
	params->payload = (int)env_f("PL", params->ble ? 320 : 300);
	params->ref = (int)env_f("REF", 0);
	params->ref4 = (int)env_f("REF4", 0);
	params->sigoff = (int)env_f("SIGOFF", 0);
	params->sum = (int)env_f("SUM", 1);
	/*
	 * The channel at DC after the -fs/4 mix, as the demodulator takes it since 2026-11-12 (until
	 * then at +1 MHz: LOOFF 5 with the sums, -3 taking every 4th pair). Every 4th pair with the
	 * channel at DC folds the LO's leakage (DC) onto it.
	 */
	params->lo_off = env_f("LOOFF", 4.0);
	params->ring8 = (int)env_f("RING8", 3);
	design_decim(params);
}

#ifdef GFSK_REF_TUNABLE
/* Variants: explicit list first, else a one parameter sweep, else the defaults. */
static void read_variants(struct sweep *sweep, const char *variants, const char *sweep_spec)
{
	if (variants[0]) {
		char *copy = strdup(variants), *save, *tok;

		for (tok = strtok_r(copy, ";", &save); tok && sweep->variant_count < 256;
		     tok = strtok_r(NULL, ";", &save)) {
			sweep->variants[sweep->variant_count++] = strdup(tok);
		}
		free(copy);
	} else if (sweep_spec[0]) {
		char *copy = strdup(sweep_spec), *colon = strchr(copy, ':'), *save, *tok;

		if (colon) {
			*colon = 0;
			for (tok = strtok_r(colon + 1, ",", &save); tok && sweep->variant_count < 256;
			     tok = strtok_r(NULL, ",", &save)) {
				char text[64];

				snprintf(text, sizeof(text), "%s=%s", copy, tok);
				sweep->variants[sweep->variant_count++] = strdup(text);
			}
		}
		free(copy);
	}
}
#endif

/* All variants over fresh streams at one SNR, until enough bits or errors are in. */
static void measure_point(struct sweep *sweep, int point)
{
	uint64_t seed_base = rng_state;
	int chunk = 0;
	int done = 0;

	sweep->params.snr_db = sweep->snr_points[point];
	if (getenv("SQREL")) {
		/* threshold above the noise floor seen by the detector (5.1 dB folding loss) */
		sweep->squelch = (int)lrint(200.0 + 2.0 * (5.1 + sweep->params.amp_dbfs - sweep->params.snr_db +
							   env_f("SQREL", 8)));
	}
	while (!done) {
		struct stream stream;
		int all_done = 1;

		rng_state = seed_base ^ ((uint64_t)(chunk + 1) * 0xD1B54A32D192ED03ULL);
		make_stream(&stream, &sweep->params, sweep->burst_count);
		for (int variant = 0; variant < sweep->variant_count; variant++) {
			struct stats *stats = &results[variant][point];

#ifdef GFSK_REF_TUNABLE
			tune_apply(sweep->variants[variant]);
#endif
			evaluate(&stream, &sweep->params, stats, sweep->squelch, sweep->hold, sweep->always,
				 sweep->max_chunk, sweep->modulation);
			if (stats->bits < sweep->min_bits && stats->errs < sweep->max_errs) {
				all_done = 0;
			}
		}
		free_stream(&stream);
		chunk++;
		done = all_done || chunk > 200;
	}
}

/* BER at each SNR, then SNR at 1e-3 / 1e-2. */
static void print_summary(const struct sweep *sweep)
{
	printf("# summary: BER at each SNR, then SNR at 1e-3 / 1e-2\n#");
	for (int point = 0; point < sweep->snr_count; point++) {
		printf("   %5.1f dB ", sweep->snr_points[point]);
	}
	printf("\n");
	for (int variant = 0; variant < sweep->variant_count; variant++) {
		const struct stats *last = &results[variant][sweep->snr_count - 1];
		double snr_1e3, snr_1e2;

		for (int point = 0; point < sweep->snr_count; point++) {
			ber_by_snr[variant][point] = (double)results[variant][point].errs / (double)results[variant][point].bits;
			printf(" %.2e ", ber_by_snr[variant][point]);
		}
		snr_1e3 = q_inv_cross(sweep->snr_points, ber_by_snr[variant], sweep->snr_count, 1e-3);
		snr_1e2 = q_inv_cross(sweep->snr_points, ber_by_snr[variant], sweep->snr_count, 1e-2);
		printf(" | %5.2f %5.2f | per %.3f sync %.3f warm %.1e | %s\n", snr_1e3, snr_1e2,
		       1.0 - (double)last->pkt_ok / (double)last->pkts,
		       1.0 - (double)last->aa_ok / (double)last->pkts,
		       (double)last->werrs / (double)last->wbits, sweep->variants[variant]);
	}
}

/* The finder's rates for the first (0) or second (1) burst of a pair. */
static void print_find(const struct stats *stats, int which, const char *prefix)
{
	printf("%sno AA %.4f, bad %.4f of %llu", prefix, 1.0 - (double)stats->f_aa[which] / (double)stats->f_pkts[which],
	       1.0 - (double)stats->f_ok[which] / (double)stats->f_pkts[which],
	       (unsigned long long)stats->f_pkts[which]);
}

/* One SNR row of a variant's table. */
static void print_row(const struct sweep *sweep, int variant, int point)
{
	const struct stats *stats = &results[variant][point];
	double packet_err;

	ber_by_snr[variant][point] = (double)stats->errs / (double)stats->bits;
	packet_err = 1.0 - (double)stats->pkt_ok / (double)stats->pkts;
	printf("  %5.1f  %.2e  %.3f  %.3f  %.2e  %llu", sweep->snr_points[point], ber_by_snr[variant][point], packet_err,
	       1.0 - (double)stats->aa_ok / (double)stats->pkts, (double)stats->werrs / (double)stats->wbits,
	       (unsigned long long)stats->miss);
	if (stats->ref_bits) {
		printf("   ref %.2e  %.3f", (double)stats->ref_errs / (double)stats->ref_bits,
		       1.0 - (double)stats->ref_pkt_ok / (double)stats->pkts);
	}
	if (stats->ref4_bits) {
		printf("   ref4 %.2e  %.3f", (double)stats->ref4_errs / (double)stats->ref4_bits,
		       1.0 - (double)stats->ref4_pkt_ok / (double)stats->pkts);
	}
	printf("  emit/burst %.1f of %d  (%.1f sym/ms, %.2f acq/burst)", (double)stats->syms / (double)stats->pkts,
	       sweep->params.payload + (sweep->params.ble ? 40 : 72),
	       (double)stats->syms / ((double)stats->samples / 4000.0), (double)stats->acqs / (double)stats->pkts);
	if (stats->pw_n) {
		double mean = stats->pw_sum / (double)stats->pw_n;

		printf("  pwr %.1f +-%.1f", mean, sqrt(stats->pw_sum2 / (double)stats->pw_n - mean * mean));
	}
	if (stats->n_t) {
		printf("  t-err %.2f smp", 4.0 * stats->sum_t_err / (double)stats->n_t);
	}
	if (stats->f_pkts[0]) {
		printf("  find: ");
		print_find(stats, 0, "");
	}
	if (stats->f_pkts[1]) {
		printf(" | 2nd: ");
		print_find(stats, 1, "");
	}
	printf("\n");
}

/* The genie receivers' SNR at BER 1e-3 and 1e-2, for REF (16 MS/s) and REF4 (4 MS/s). */
static void print_genie_snr(const struct sweep *sweep, int variant)
{
	for (int genie = 0; genie < 2; genie++) {
		double genie_ber[64];
		int any = 0;

		for (int point = 0; point < sweep->snr_count; point++) {
			const struct stats *stats = &results[variant][point];
			uint64_t bits = genie ? stats->ref4_bits : stats->ref_bits;
			uint64_t errs = genie ? stats->ref4_errs : stats->ref_errs;

			genie_ber[point] = bits ? (double)errs / (double)bits : 0;
			any |= bits != 0;
		}
		if (any) {
			const char *name = genie ? "genie at 4 MS/s (REF4)" : "genie at 16 MS/s (REF)";

			printf("# %s SNR at BER 1e-3: %.2f dB, 1e-2: %.2f dB\n", name,
			       q_inv_cross(sweep->snr_points, genie_ber, sweep->snr_count, 1e-3),
			       q_inv_cross(sweep->snr_points, genie_ber, sweep->snr_count, 1e-2));
		}
	}
}

static void print_variants(const struct sweep *sweep)
{
	for (int variant = 0; variant < sweep->variant_count; variant++) {
		printf("# variant [%s]\n", sweep->variants[variant]);
		printf("#  snr    ber     per   syncfail  warmerr  missing\n");
		for (int point = 0; point < sweep->snr_count; point++) {
			print_row(sweep, variant, point);
		}
		printf("# variant [%s] SNR at BER 1e-3: %.2f dB, 1e-2: %.2f dB\n", sweep->variants[variant],
		       q_inv_cross(sweep->snr_points, ber_by_snr[variant], sweep->snr_count, 1e-3),
		       q_inv_cross(sweep->snr_points, ber_by_snr[variant], sweep->snr_count, 1e-2));
		print_genie_snr(sweep, variant);
	}
}

/* The SNR points: SNR, else SNRS "min:max:step". */
static void read_snr_points(struct sweep *sweep)
{
	double snr_min = 8, snr_max = 20, snr_step = 1;

	if (getenv("SNR")) {
		snr_min = snr_max = env_f("SNR", 15);
	} else {
		sscanf(env_s("SNRS", "8:20:1"), "%lf:%lf:%lf", &snr_min, &snr_max, &snr_step);
	}
	for (double snr = snr_min; snr <= snr_max + 1e-9 && sweep->snr_count < 64; snr += snr_step) {
		sweep->snr_points[sweep->snr_count++] = snr;
	}
}

int main(void)
{
	static struct sweep sweep;
	const char *mode = env_s("MODE", "ber");

	sweep.mod_name = env_s("MOD", "ble");
	sweep.burst_count = (int)env_f("NB", 100);
	sweep.squelch = (int)env_f("SQ", 0);
	sweep.hold = (int)env_f("HOLD", 8);
	sweep.always = (int)env_f("ALWAYS", sweep.squelch == 0 ? 1 : 0);
	sweep.min_bits = (uint64_t)env_f("MINBITS", 120000);
	sweep.max_errs = (uint64_t)env_f("MAXERR", 400);
	sweep.max_chunk = (size_t)env_f("CHUNK", 700);
#ifdef GFSK_REF_TUNABLE
	tune_default = gfsk_ref_tune;
#endif
	read_params(&sweep);
	trace_left = (int)env_f("TRACE", 0);
	rng_state ^= (uint64_t)env_f("SEED", 1) * 0x9e3779b97f4a7c15ULL;
	gauss_init(sweep.params.bt);
	read_snr_points(&sweep);
#ifdef GFSK_REF_TUNABLE
	read_variants(&sweep, env_s("VARIANTS", ""), env_s("SWEEP", ""));
#endif
	if (sweep.variant_count == 0) {
		sweep.variants[sweep.variant_count++] = strdup("");
	}

	if (strcmp(mode, "ber") == 0) {
		for (int point = 0; point < sweep.snr_count; point++) {
			measure_point(&sweep, point);
		}
		printf("# mod=%s cfo=%g ppm=%g dc=%g amp=%g dBFS aci=%g wifi=%g payload=%d quant=%d\n",
		       sweep.mod_name, sweep.params.cfo, sweep.params.ppm, sweep.params.dc, sweep.params.amp_dbfs,
		       sweep.params.aci_db, sweep.params.wifi_db, sweep.params.payload, sweep.params.quant);
		if (getenv("SUMMARY")) {
			print_summary(&sweep);
		} else {
			print_variants(&sweep);
		}
	}
	return 0;
}
