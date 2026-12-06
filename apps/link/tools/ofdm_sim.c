/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host simulator for ofdm.c. Checks the FFT against a direct DFT, then loops
 * a frame into a capture window at a random offset (as the DAC plays it),
 * through carrier offset, optional multipath, noise and 10 bit quantization,
 * and decodes it; or decodes a real capture (link_perf.py dump).
 *
 *   cc -O2 -Wall -Isrc -I../../include src/ofdm.c src/ofdm_frame.c src/qam.c src/rs.c src/bch.c \
 *      src/hamming.c tools/ofdm_sim.c -lm -o /tmp/ofdm_sim
 *   BW=16 CH=52 MOD=64qam /tmp/ofdm_sim [capture.bin]
 *
 * Environment: BW (MHz), CH, CPDIV, MOD (bpsk .. 64qam, default all), AMP,
 * SYMS, CFO (Hz), MP (1: multipath), GAIN (receive scale), RXDIV (1, 2:
 * receive at 40 MS/s), PILOTS, SMOOTH, HDR (header bits), TRIALS, FEC (the
 * frames' code: rs, none, bch<t>-<bytes>), CHAVG and FINEROT (0: the channel per frame,
 * measured again after the fine timing). SNR is over the receive bandwidth.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <esp_sdr/esp_sdr_dsp.h>

#include "ofdm.h"
#include "ofdm_frame.h"
#include "rs.h"

#define FS     80000000U
#define WIN    16380U

static uint32_t frame[WIN], win[WIN];
static uint8_t bits[WIN], got[WIN], hdr[OFDM_HDR_BITS_MAX / 8], hgot[OFDM_HDR_BITS_MAX / 8];
static struct ofdm_ctx ctx __attribute__((aligned(16)));
static struct ofdm_ctx ref __attribute__((aligned(16)));
static struct ofdm_txbuf tb;
static struct ofdm_fwork fwk;
static struct ofdm_worker wk2;
static const char *const mod_names[OFDM_MODS] = {"bpsk", "qpsk", "16qam", "64qam"};

static int dbg_sym;

void ofdm_debug_symbol(float err_sum, unsigned int channels, struct ofdm_cf rotation)
{
	if (getenv("SYMDBG")) {
		printf(" %d:%.0f/%.0f", dbg_sym, 10.0 * log10((double)channels / (err_sum + 1e-9)),
		       atan2((double)rotation.im, (double)rotation.re) * 57.2958);
	}
	dbg_sym++;
}

static double env_f(const char *k, double fallback)
{
	const char *text = getenv(k);

	return text ? atof(text) : fallback;
}

static double randn(void)
{
	double uniform_a = (rand() + 1.0) / ((double)RAND_MAX + 2.0), uniform_b = rand() / (double)RAND_MAX;

	return sqrt(-2.0 * log(uniform_a)) * cos(ESP_SDR_TAU * uniform_b);
}

static unsigned int bit_at(const uint8_t *bytes, size_t i)
{
	return (bytes[i >> 3] >> (7U - (i & 7U))) & 1U;
}

/* The FFT against a direct DFT: a build and decode round trip could hide an error both share. */
static int check_fft(void)
{
	unsigned int size = ctx.nfft;
	struct ofdm_cf input[OFDM_NFFT_MAX];
	double worst = 0.0;

	for (unsigned int i = 0; i < size; i++) {
		input[i] = (struct ofdm_cf){(float)randn(), (float)randn()};
	}
	ref = ctx;
	memcpy(ref.w0.buf, input, size * sizeof(input[0]));
	ofdm_test_fft(&ref);
	for (unsigned int k = 0; k < size; k++) {
		double sum_re = 0.0, sum_im = 0.0;

		for (unsigned int sample = 0; sample < size; sample++) {
			double angle = -ESP_SDR_TAU * (double)k * (double)sample / (double)size;

			sum_re += input[sample].re * cos(angle) - input[sample].im * sin(angle);
			sum_im += input[sample].re * sin(angle) + input[sample].im * cos(angle);
		}
		{
			struct ofdm_cf bin = ref.w0.buf[ref.rev[k]];
			double error = hypot(bin.re - sum_re, bin.im - sum_im);

			worst = error > worst ? error : worst;
		}
	}
	printf("fft %u vs DFT: max error %.2e (of ~%.0f)\n", size, worst, sqrt((double)size));
	return worst < 1e-3 * sqrt((double)size) ? 0 : -1;
}

/*
 * Loop the frame into the window from @p off: multipath and carrier offset at
 * the transmit rate, decimation by rx_div (a windowed sinc low pass, as the
 * radio's receive filter), then noise and 10 bits at the receive rate.
 */
static void channel(size_t len, unsigned int off, double snr_db, double cfo_hz, int multipath,
		    double gain, unsigned int rx_div, unsigned int *clipped)
{
	enum { TAPS = 31 };
	static const double taps_mp[3][2] = {{1.0, 0.0}, {0.25, -0.1}, {0.0, 0.08}};
	static double rot_i[2 * WIN + TAPS], rot_q[2 * WIN + TAPS];
	double lowpass[TAPS], power = 0.0, noise, phase_step = ESP_SDR_TAU * cfo_hz / FS, tap_sum = 0.0;
	unsigned int nfull = rx_div * WIN + TAPS;
	int ntaps = multipath ? 3 : 1;

	/* Low pass at 0.45 of the receive rate (Hann window), unity gain. */
	for (int k = 0; k < TAPS; k++) {
		double offset = k - (TAPS - 1) / 2.0, cutoff = 0.45 / rx_div;

		lowpass[k] = (offset == 0.0 ? 2.0 * cutoff
				 : sin(ESP_SDR_TAU * cutoff * offset) / (ESP_SDR_TAU / 2.0 * offset)) *
		       (0.5 - 0.5 * cos(ESP_SDR_TAU * k / (TAPS - 1)));
		tap_sum += lowpass[k];
	}
	for (int k = 0; k < TAPS; k++) {
		lowpass[k] /= tap_sum;
	}
	for (unsigned int i = 0; i < nfull; i++) {
		double mp_i = 0.0, mp_q = 0.0, cos_ph = cos(phase_step * i), sin_ph = sin(phase_step * i);

		for (int tap = 0; tap < ntaps; tap++) {
			uint32_t word = frame[(i + off + len - (unsigned int)tap) % len];
			double in_i = (int32_t)(word << 22) >> 22, in_q = (int32_t)(word << 12) >> 22;
			double tap_re = taps_mp[tap][0], tap_im = taps_mp[tap][1];

			mp_i += in_i * tap_re - in_q * tap_im;
			mp_q += in_i * tap_im + in_q * tap_re;
		}
		rot_i[i] = gain * (mp_i * cos_ph - mp_q * sin_ph);
		rot_q[i] = gain * (mp_i * sin_ph + mp_q * cos_ph);
	}
	for (unsigned int i = 0; i < WIN; i++) {
		double dec_i = 0.0, dec_q = 0.0;

		if (rx_div == 1) {
			dec_i = rot_i[i];
			dec_q = rot_q[i];
		} else {
			for (int k = 0; k < TAPS; k++) {
				dec_i += lowpass[k] * rot_i[i * rx_div + k];
				dec_q += lowpass[k] * rot_q[i * rx_div + k];
			}
		}
		rot_i[i] = dec_i;
		rot_q[i] = dec_q;
		power += dec_i * dec_i + dec_q * dec_q;
	}
	power /= WIN;
	noise = sqrt(power / pow(10.0, snr_db / 10.0) / 2.0);
	*clipped = 0;
	for (unsigned int i = 0; i < WIN; i++) {
		int quant_i = (int)lrint(rot_i[i] + noise * randn() + 3.0), quant_q = (int)lrint(rot_q[i] + noise * randn() - 2.0);

		if (quant_i > 511 || quant_i < -512 || quant_q > 511 || quant_q < -512) {
			(*clipped)++;
		}
		quant_i = quant_i > 511 ? 511 : (quant_i < -512 ? -512 : quant_i);
		quant_q = quant_q > 511 ? 511 : (quant_q < -512 ? -512 : quant_q);
		win[i] = (((uint32_t)quant_i & 0x3ffU) << 10) | ((uint32_t)quant_q & 0x3ffU);
	}
}

/* "errors per payload symbol" of a decoded capture. */
static void print_symbol_errors(size_t nbits_symbol, size_t symbols)
{
	printf("errors per payload symbol:");
	for (size_t sym = 0; sym < symbols; sym++) {
		int errors = 0;

		for (size_t i = sym * nbits_symbol; i < (sym + 1) * nbits_symbol; i++) {
			errors += bit_at(bits, i) != bit_at(got, i);
		}
		printf(" %d", errors);
	}
	printf("\n");
}

static void capture_hdr_only(const char *path, size_t count, struct ofdm_rx_info *info)
{
	struct ofdm_fhdr fhdr;
	int ret;

	rs_init();
	ret = ofdm_frame_begin(&ctx, win, count, &fhdr, info);
	printf("%s: frame_begin %d start %d metric %.3f cfo %.1f kHz", path, ret, info->start,
	       info->metric, info->cfo_hz / 1e3);
	if (ret == 0) {
		struct ofdm_fwork *work = &fwk;
		int corrected, payload = ofdm_frame_finish(&ctx, win, &fhdr, work, got, &corrected, info);

		printf(" type %u mod %u dst %02x src %02x seq %u; payload %d (RS fixed %d) MER %.1f",
		       fhdr.type, fhdr.mod, fhdr.dst, fhdr.src, fhdr.seq, payload, corrected,
		       info->mer_db);
	}
	printf("\n");
}

/* Decode a real capture (link_perf.py dump) as modulation @p mod. */
static int run_capture(const char *path, const struct ofdm_cfg *config, enum ofdm_mod mod)
{
	FILE *file = fopen(path, "rb");
	size_t count = file ? fread(win, 4, WIN, file) : 0;
	struct ofdm_rx_info info;
	size_t nbits = ofdm_frame_bits(&ctx, mod);
	int ret, errs = 0;

	if (file) {
		fclose(file);
	}
	ofdm_test_bits(bits, nbits, 1);
	if (getenv("HDRONLY")) {
		capture_hdr_only(path, count, &info);
		return 0;
	}
	ret = ofdm_rx_begin(&ctx, win, count, hgot, &info);
	if (ret == 0) {
		ofdm_rx_finish(&ctx, win, mod, got, &info);
	}
	for (size_t i = 0; ret == 0 && i < nbits; i++) {
		errs += bit_at(bits, i) != bit_at(got, i);
	}
	printf("%s: ret %d start %d metric %.3f cfo %.1f kHz MER %.1f dB errors %d/%zu\n", path, ret,
	       info.start, info.metric, info.cfo_hz / 1e3, info.mer_db, errs, nbits);
	if (ret == 0 && errs > 0) {
		print_symbol_errors(config->channels * ofdm_mod_bits(mod), ctx.ndata);
	}
	return 0;
}

struct ack_count {
	int ok, none, bad;
};

/* One acknowledgement frame through the channel; -1 if it cannot be built. */
static int ack_trial(const struct ofdm_cfg *config, struct ofdm_fhdr *sent, size_t samples,
		     size_t window, double snr_db, int trial, struct ack_count *count)
{
	struct ofdm_rx_info info;
	struct ofdm_fhdr got_hdr;
	unsigned int clipped;
	int ret;

	sent->seq = (uint16_t)(trial * 7);
	if (ofdm_frame_build_hdr(&ctx, &tb, sent, frame) != samples) {
		printf("ack build failed\n");
		return -1;
	}
	channel(samples, (unsigned int)rand() % samples, snr_db,
		env_f("CFO", 20000.0) * (0.5 + rand() / (double)RAND_MAX),
		(int)env_f("MP", 0), env_f("GAIN", 0.6), config->rx_div, &clipped);
	ret = ofdm_frame_begin_hdr(&ctx, win, window, &got_hdr, &info);
	if (ret == -1) {
		count->none++;
	} else if (ret != 0 || got_hdr.seq != sent->seq || got_hdr.type != 1 ||
		   got_hdr.dst != sent->dst) {
		count->bad++;
	} else {
		count->ok++;
	}
	return 0;
}

static int run_ack(const struct ofdm_cfg *config)
{
	struct ofdm_fhdr sent = {.type = 1, .mod = OFDM_BPSK, .dst = 0x80, .src = 0x00};
	size_t samples = ofdm_hdr_samples(&ctx);
	size_t window = ofdm_rx_window(&ctx, ofdm_hdr_rsamples(&ctx));
	const double snrs[] = {6, 9, 12, 18, 24, 30};
	int trials = (int)env_f("TRIALS", 50);

	printf("ack: %zu samples (%.1f us), window %zu\n", samples, (double)samples * 1e6 / FS,
	       window);
	for (size_t index = 0; index < sizeof(snrs) / sizeof(snrs[0]); index++) {
		struct ack_count count = {0};

		for (int trial = 0; trial < trials; trial++) {
			if (ack_trial(config, &sent, samples, window, snrs[index], trial, &count) != 0) {
				return 1;
			}
		}
		printf("  snr %4.0f dB: ok %d/%d, none %d, bad %d\n", snrs[index], count.ok, trials,
		       count.none, count.bad);
	}
	return 0;
}

struct frame_count {
	int ok, hdr_err, data_err, none, fixed;
};

/* One data frame through the channel; -1 if it cannot be built. */
static int frame_trial(const struct ofdm_cfg *config, struct ofdm_fhdr *sent, size_t user,
		       double snr_db, int trial, struct frame_count *count)
{
	struct ofdm_rx_info info;
	struct ofdm_fhdr got_hdr;
	unsigned int clipped;
	int corrected, ret;

	sent->seq = (uint16_t)trial;
	ofdm_test_bits(bits, user * 8U, (uint32_t)trial + 3U);
	if (ofdm_frame_build(&ctx, &tb, &fwk, sent, bits, frame) == 0) {
		printf("build failed\n");
		return -1;
	}
	channel(ctx.len, (unsigned int)rand() % ctx.len, snr_db,
		env_f("CFO", 20000.0) * (0.5 + rand() / (double)RAND_MAX),
		(int)env_f("MP", 0), env_f("GAIN", 0.6), config->rx_div, &clipped);
	ret = ofdm_frame_begin(&ctx, win, ofdm_rx_window(&ctx, ctx.rlen), &got_hdr, &info);
	if (ret == -1) {
		count->none++;
		return 0;
	}
	if (ret != 0 || got_hdr.seq != sent->seq || got_hdr.mod != sent->mod ||
	    got_hdr.fec != sent->fec || got_hdr.dst != sent->dst || got_hdr.src != sent->src) {
		count->hdr_err++;
		return 0;
	}
	ret = ofdm_frame_finish(&ctx, win, &got_hdr, &fwk, got, &corrected, &info);
	if (ret != 0 || memcmp(got, bits, user) != 0) {
		count->data_err++;
		return 0;
	}
	count->ok++;
	count->fixed += corrected;
	return 0;
}

/* The SNR sweep of one modulation with frames of the code @p fec; false if a build failed. */
static bool frame_mod(const struct ofdm_cfg *config, int index, int fec, const char *fname)
{
	struct ofdm_fhdr sent = {.type = 0, .mod = (enum ofdm_mod)index, .fec = (uint8_t)fec,
				 .dst = 2, .src = 1};
	size_t user = ofdm_frame_user_bytes(&ctx, sent.mod, sent.fec);
	const double snrs[] = {12, 15, 18, 21, 24, 27, 30};
	int trials = (int)env_f("TRIALS", 20);

	if (user == 0U) {
		printf("%s: no %s frame\n", mod_names[index], fname);
		return true;
	}
	printf("%s frames, %s: %zu user bytes of %zu = %.1f Mbit/s on air\n", mod_names[index],
	       fname, user, ofdm_frame_bits(&ctx, sent.mod) / 8U,
	       (double)user * 8.0 / ((double)ctx.len / FS) / 1e6);
	for (size_t point = 0; point < sizeof(snrs) / sizeof(snrs[0]); point++) {
		struct frame_count count = {0};

		for (int trial = 0; trial < trials; trial++) {
			if (frame_trial(config, &sent, user, snrs[point], trial, &count) != 0) {
				return false;
			}
		}
		printf("  snr %4.0f dB: ok %3d/%d, none %d, header %d, data %d, fixed %.1f/frame\n",
		       snrs[point], count.ok, trials, count.none, count.hdr_err, count.data_err,
		       count.ok ? (double)count.fixed / count.ok : 0.0);
	}
	return true;
}

static int run_frames(const struct ofdm_cfg *config, int first_mod, int last_mod)
{
	const char *fname = getenv("FEC") ? getenv("FEC") : "rs";
	int fec = ofdm_fec_parse(fname);

	if (fec < 0) {
		printf("no code %s\n", fname);
		return 1;
	}
	rs_init();
	for (int index = first_mod; index <= last_mod; index++) {
		if (!frame_mod(config, index, fec, fname)) {
			return 1;
		}
	}
	return 0;
}

/* Channel and impairments of one mode sweep, from the environment. */
struct mode_env {
	double cfo, gain;
	int trials, mp;
};

struct mode_acc {
	int ok, hbad;
	long errs;
	double mer, pe_sum, pe_max;
	unsigned int clipped;
};

/* Estimated against true start of a trial, for SYMDBG. */
static void print_start_error(const struct ofdm_cfg *config, int trial, unsigned int off,
			      double cfo_hz, const struct ofdm_rx_info *info)
{
	/* True start: the loop offset, and the decimator's delay (15 samples at the tx rate). */
	double truth = fmod(((double)ctx.len - off - (config->rx_div == 2 ? 15.0 : 0.0)) /
			    config->rx_div, (double)ctx.rlen);

	printf("    trial %d (cfo %.0f est %.0f, start %d true %.1f mod %zu: %.1f):", trial, cfo_hz,
	       info->cfo_hz, info->start, truth, ctx.rlen,
	       fmod((double)info->start, (double)ctx.rlen) - truth);
}

/* Two workers, as on two CPUs: fork before worker 0 moves on. */
static void decode_split(const struct ofdm_cfg *config, enum ofdm_mod mod,
			 struct ofdm_rx_info *info, struct mode_acc *acc)
{
	unsigned int mid = ctx.mid;
	size_t offset = (size_t)mid * config->channels * ofdm_mod_bits(mod) / 8U;
	float err = 0.0f, fork_phase, carried_phase, delta;

	ofdm_rx_fork(&ctx, &wk2, win);
	ofdm_rx_part(&ctx, &ctx.w0, win, mod, 0, mid, got, &err);
	/* The fork's phase against worker 0's carried to the same slot. */
	fork_phase = atan2f(wk2.trk.im, wk2.trk.re);
	carried_phase = atan2f(ctx.w0.trk.im, ctx.w0.trk.re) +
			atan2f(ctx.w0.rate.im, ctx.w0.rate.re);
	delta = fabsf(remainderf(fork_phase - carried_phase, ESP_SDR_TAU_F)) *
		(360.0f / ESP_SDR_TAU_F);
	acc->pe_sum += delta;
	acc->pe_max = delta > acc->pe_max ? delta : acc->pe_max;
	ofdm_rx_part(&ctx, &wk2, win, mod, mid, ctx.ndata, got + offset, &err);
	info->mer_db = ofdm_rx_mer(&ctx, err);
}

/* Count the payload bit errors of a trial into acc->errs; DBG names the first one. */
static void count_bit_errors(const struct ofdm_cfg *config, enum ofdm_mod mod, size_t nbits,
			     int trial, unsigned int off, double cfo_hz,
			     const struct ofdm_rx_info *info, struct mode_acc *acc)
{
	long before = acc->errs;
	long first = -1;

	for (size_t i = 0; i < nbits; i++) {
		int diff = bit_at(bits, i) != bit_at(got, i);

		acc->errs += diff;
		if (diff && first < 0) {
			first = (long)i;
		}
	}
	if (getenv("DBG") && acc->errs > before) {
		printf("    trial %d: %ld errors from symbol %ld (sub %ld), cfo %.0f est %.0f, MER %.1f, start %d off %u\n",
		       trial, acc->errs - before, first / (long)(config->channels * ofdm_mod_bits(mod)),
		       (first / (long)ofdm_mod_bits(mod)) % (long)config->channels, cfo_hz,
		       info->cfo_hz, info->mer_db, info->start, off);
	}
}

static void mode_trial(const struct ofdm_cfg *config, enum ofdm_mod mod, size_t nbits,
		       double snr_db, int trial, const struct mode_env *env, struct mode_acc *acc)
{
	struct ofdm_rx_info info;
	unsigned int off = (unsigned int)rand() % ctx.len;
	double cfo_hz = env->cfo * (0.5 + rand() / (double)RAND_MAX);

	channel(ctx.len, off, snr_db, cfo_hz, env->mp, env->gain, config->rx_div, &acc->clipped);
	if (ofdm_rx_begin(&ctx, win, ofdm_rx_window(&ctx, ctx.rlen), hgot, &info) != 0) {
		acc->errs += (long)nbits;
		return;
	}
	acc->ok++;
	acc->hbad += memcmp(hdr, hgot, config->hdr_bits / 8U) != 0;
	dbg_sym = 0;
	if (getenv("SYMDBG")) {
		print_start_error(config, trial, off, cfo_hz, &info);
	}
	if (getenv("SPLIT")) {
		decode_split(config, mod, &info, acc);
	} else {
		ofdm_rx_finish(&ctx, win, mod, got, &info);
	}
	acc->mer += info.mer_db;
	count_bit_errors(config, mod, nbits, trial, off, cfo_hz, &info, acc);
}

static void run_mode(const struct ofdm_cfg *config, int index)
{
	enum ofdm_mod mod = (enum ofdm_mod)index;
	size_t nbits = ofdm_frame_bits(&ctx, mod);
	const double snrs[] = {12, 18, 24, 27, 30, 33, 36};
	struct mode_env env = {.trials = (int)env_f("TRIALS", 20), .mp = (int)env_f("MP", 0),
			       .cfo = env_f("CFO", 20000.0), .gain = env_f("GAIN", 0.6)};

	ofdm_test_bits(bits, nbits, 1);
	(void)ofdm_tx_build(&ctx, &tb, mod, hdr, bits, frame);
	printf("%s: %zu bits = %.1f Mbit/s on air, tx clipped %u\n", mod_names[index], nbits,
	       (double)nbits / ((double)ctx.len / FS) / 1e6, tb.clipped);
	for (size_t point = 0; point < sizeof(snrs) / sizeof(snrs[0]); point++) {
		struct mode_acc acc = {0};

		for (int trial = 0; trial < env.trials; trial++) {
			mode_trial(config, mod, nbits, snrs[point], trial, &env, &acc);
		}
		printf("  snr %4.0f dB: found %2d/%d, header bad %d, BER %.2e, MER %5.1f dB%s",
		       snrs[point], acc.ok, env.trials, acc.hbad,
		       (double)acc.errs / ((double)nbits * env.trials),
		       acc.ok ? acc.mer / acc.ok : 0.0, acc.clipped ? ", rx clipped" : "");
		if (getenv("SPLIT") && acc.ok) {
			printf(", fork phase error %.2f deg avg, %.2f max", acc.pe_sum / acc.ok,
			       acc.pe_max);
		}
		printf("\n");
	}
}

int main(int argc, char **argv)
{
	const char *mod_env = getenv("MOD");
	struct ofdm_cfg cfg = {
		.sample_rate_hz = FS,
		.bandwidth_hz = (uint32_t)(env_f("BW", 16.0) * 1e6),
		.channels = (unsigned int)env_f("CH", 52),
		.cp_div = (unsigned int)env_f("CPDIV", 8),
		.amp = (int)env_f("AMP", 90),
		.symbols = (unsigned int)env_f("SYMS", 0),
		.max_samples = (size_t)env_f("MAXS", WIN - OFDM_RX_WRAP_MARGIN(OFDM_NFFT_MAX, OFDM_NFFT_MAX / 4U)),
		.rx_div = (unsigned int)env_f("RXDIV", 1),
		.pilots = (unsigned int)env_f("PILOTS", 1),
		.smooth = env_f("SMOOTH", 0) != 0.0,
		.hdr_bits = (unsigned int)env_f("HDR", 64),
		.mid_pilot = env_f("MIDP", 1) != 0.0,
	};
	int first_mod = 0, last_mod = OFDM_MODS - 1;

	/* The channel model has no sample clock drift: no correction for it. */
	ofdm_sfo = (int)env_f("SFO", 0);
	ofdm_chavg = env_f("CHAVG", 0) != 0.0;
	ofdm_finerot = env_f("FINEROT", 1) != 0.0;
	srand(1);
	if (mod_env) {
		for (int index = 0; index < OFDM_MODS; index++) {
			if (strcmp(mod_env, mod_names[index]) == 0) {
				first_mod = last_mod = index;
			}
		}
	}
	if (ofdm_init(&ctx, &cfg) != 0) {
		printf("no layout for these settings\n");
		return 1;
	}
	printf("rx fft %u at %u MS/s; nfft %u, spacing %.1f kHz, %u subcarriers = %.2f MHz, cp %u, "
	       "%u pilots, %u header + %u data symbols, %zu samples\n",
	       ctx.rnfft, FS / cfg.rx_div / 1000000U, ctx.nfft, ctx.spacing_hz / 1e3, cfg.channels,
	       ctx.bw_hz / 1e6, ctx.cp, cfg.pilots, ctx.nhdr, ctx.ndata, ctx.len);
	if (check_fft() != 0) {
		return 1;
	}
	ofdm_test_bits(hdr, cfg.hdr_bits, 7);

	if (argc > 1) {
		return run_capture(argv[1], &cfg, (enum ofdm_mod)last_mod);
	}
	if (getenv("ACK")) {
		return run_ack(&cfg);
	}
	if (getenv("FRAME")) {
		return run_frames(&cfg, first_mod, last_mod);
	}
	for (int index = first_mod; index <= last_mod; index++) {
		run_mode(&cfg, index);
	}
	return 0;
}
