/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host check of the link PHY and RS codec (no Zephyr):
 *
 *   cc -O2 -Isrc -I../../include src/qam.c src/rs.c src/hamming.c tools/qam_sim.c -lm -o /tmp/qam_sim
 *   /tmp/qam_sim            simulated channel sweep
 *   /tmp/qam_sim file.bin   decode raw receive words (little endian u32)
 *
 * The channel loops the frame like the DAC does and cuts a capture window
 * at a random offset, with carrier offset, phase noise, a short ISI filter,
 * DC, white noise and 10-bit quantization.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <esp_sdr/esp_sdr_dsp.h>

#include "qam.h"
#include "hamming.h"
#include "rs.h"

#define WIN 16380

static struct qam_tx tx;
static struct qam_rx rx;
static uint32_t frame[QAM_FRAME_MAX_SAMPLES], win[WIN];
static uint8_t data[QAM_NCW_MAX * QAM_UNIT], got[QAM_NCW_MAX * QAM_UNIT];

static double gauss(void)
{
	double uniform_a = (rand() + 1.0) / (RAND_MAX + 2.0), uniform_b = (rand() + 1.0) / (RAND_MAX + 2.0);

	return sqrt(-2.0 * log(uniform_a)) * cos(ESP_SDR_TAU * uniform_b);
}

static int rs_selftest(void)
{
	uint8_t codeword[RS_N], ref[RS_N];
	int bad = 0;

	for (int trial = 0; trial < 2000; trial++) {
		int nerr = trial % 20, ret;

		for (int i = 0; i < RS_K; i++) {
			codeword[i] = (uint8_t)rand();
		}
		rs_encode(codeword);
		memcpy(ref, codeword, RS_N);
		for (int error = 0; error < nerr; error++) {
			codeword[rand() % RS_N] ^= (uint8_t)(1 + rand() % 255);
		}
		ret = rs_decode(codeword);
		if (nerr <= RS_NROOTS / 2 && (ret < 0 || memcmp(codeword, ref, RS_N) != 0)) {
			bad++;
		}
		if (nerr > RS_NROOTS / 2 && ret >= 0 && memcmp(codeword, ref, RS_N) != 0) {
			/* miscorrection, possible but rare */
		}
	}
	printf("rs: %d failures in 2000 (<= %d errors must all correct)\n", bad, RS_NROOTS / 2);
	return bad;
}

static int ham_selftest(void)
{
	uint8_t word[HAM_N], ref[HAM_N];
	int bad = 0;

	for (int trial = 0; trial < 3000; trial++) {
		int nerr = trial % 3, ret;

		for (int i = 0; i < HAM_K; i++) {
			word[i] = (uint8_t)rand();
		}
		ham_encode(word);
		memcpy(ref, word, HAM_N);
		for (int error = 0, previous = -1; error < nerr; error++) {
			int position = rand() % (HAM_N * 8);

			if (position == previous) {
				position = (position + 1) % (HAM_N * 8);
			}
			word[position / 8] ^= (uint8_t)(1U << (position % 8));
			previous = position;
		}
		ret = ham_decode(word);
		if ((nerr < 2 && (ret < 0 || memcmp(word, ref, HAM_K) != 0)) || (nerr == 2 && ret >= 0)) {
			bad++;
		}
	}
	printf("hamming: %d failures in 3000 (1 error corrected, 2 detected)\n", bad);
	return bad;
}

struct chan {
	double snr_db, cfo_hz, pn_rad, dc, gain;
	double isi[3];
};

/* Loop the frame, cut WIN samples at a random offset, apply the channel. */
static void channel(const uint32_t *frame_words, size_t len, const struct chan *impair)
{
	size_t off = (size_t)rand() % len;

	if (getenv("SEG")) {
		printf("true start %zu (and +%zu)\n", (len - off) % len, len);
	}
	double phase = ESP_SDR_TAU * rand() / RAND_MAX, sig = 0.0, prev[2][2] = {{0}};
	double cfo_step = impair->cfo_hz / 80e6;
	static double rot_i[WIN], rot_q[WIN];

	for (int index = 0; index < WIN; index++) {
		uint32_t word = frame_words[(off + index) % len];
		double i = (double)((int32_t)(word << 22) >> 22), q = (double)((int32_t)(word << 12) >> 22);
		/* 3 tap ISI at the sample rate */
		double isi_i = impair->isi[0] * prev[1][0] + impair->isi[1] * prev[0][0] + impair->isi[2] * i;
		double isi_q = impair->isi[0] * prev[1][1] + impair->isi[1] * prev[0][1] + impair->isi[2] * q;

		prev[1][0] = prev[0][0];
		prev[1][1] = prev[0][1];
		prev[0][0] = i;
		prev[0][1] = q;
		phase += ESP_SDR_TAU * cfo_step + impair->pn_rad * gauss();
		rot_i[index] = impair->gain * (isi_i * cos(phase) - isi_q * sin(phase));
		rot_q[index] = impair->gain * (isi_i * sin(phase) + isi_q * cos(phase));
		sig += rot_i[index] * rot_i[index] + rot_q[index] * rot_q[index];
	}
	sig /= WIN;
	for (int index = 0; index < WIN; index++) {
		double noise = sqrt(sig / 2.0 / pow(10.0, impair->snr_db / 10.0));
		long out_i = lround(rot_i[index] + impair->dc + noise * gauss()), out_q = lround(rot_q[index] - impair->dc + noise * gauss());

		out_i = out_i > 511 ? 511 : (out_i < -512 ? -512 : out_i);
		out_q = out_q > 511 ? 511 : (out_q < -512 ? -512 : out_q);
		win[index] = ((uint32_t)out_q & 0x3ffU) | (((uint32_t)out_i & 0x3ffU) << 10);
	}
}

static double now_us(void)
{
	struct timespec stamp;

	clock_gettime(CLOCK_MONOTONIC, &stamp);
	return stamp.tv_sec * 1e6 + stamp.tv_nsec / 1e3;
}

/* The impaired channel of the sweeps; the CFO draws from rand(). */
static struct chan chan_random(double snr_db)
{
	return (struct chan){.snr_db = snr_db, .cfo_hz = -60e3 + 120e3 * rand() / RAND_MAX,
			     .pn_rad = 0.002, .dc = 6, .gain = 0.4, .isi = {0.1, 0.25, 1.0}};
}

/* One pair trial: the first decoded frame and the other one, counted into *first and *other. */
static size_t pair_trial(int mod, double snr_db, int trial, int *first, int *other)
{
	static uint8_t data_b[QAM_NCW_MAX * QAM_UNIT];
	static struct qam_rx rx2;
	static uint8_t cw2[QAM_RX_CW_BYTES];
	struct qam_hdr first_hdr = {.mod = mod, .fec = QAM_FEC_RS, .full = 1, .pair = 1,
			     .seq = (uint16_t)(2 * trial)};
	struct qam_hdr second_hdr = first_hdr, rx_first, rh2;
	struct qam_rx_info info, info2;
	struct chan chan = chan_random(snr_db);
	size_t bytes = qam_hdr_payload_bytes(&first_hdr), total;
	int ret, other_start;

	rx2.cw = cw2;
	if (getenv("IDEAL")) {
		chan = (struct chan){.snr_db = snr_db, .gain = 1.0, .isi = {0, 0, 1}};
	}
	second_hdr.seq = (uint16_t)(2 * trial + 1);
	for (size_t i = 0; i < bytes; i++) {
		data[i] = (uint8_t)rand();
		data_b[i] = (uint8_t)rand();
	}
	total = qam_tx_build_pair(&tx, &first_hdr, data, &second_hdr, data_b, frame);
	if (total == 0) {
		printf("pair build failed for mod %d\n", mod);
		return 0;
	}
	channel(frame, total, &chan);
	ret = qam_rx_begin(&rx, win, WIN, &rx_first, &info);
	if (ret == 0) {
		ret = qam_rx_finish(&rx, &rx_first, &info);
	}
	if (ret != 0) {
		return total;
	}
	qam_rx_data(&rx, &rx_first, got);
	*first += memcmp(got, rx_first.seq & 1 ? data_b : data, bytes) == 0;
	/* The other frame starts one frame length later (or earlier). */
	other_start = info.start + (int)(total / 2);
	if (other_start + QAM_SEARCH_MARGIN > WIN) {
		other_start -= (int)total;
	}
	if (other_start < 0) {
		other_start = info.start - (int)(total / 2);
	}
	if (qam_rx_begin_at(&rx2, win, WIN, other_start, info.cfo_hz, &rh2, &info2) == 0 &&
	    qam_rx_finish(&rx2, &rh2, &info2) == 0 && rh2.seq == (rx_first.seq ^ 1)) {
		qam_rx_data(&rx2, &rh2, got);
		*other += memcmp(got, rh2.seq & 1 ? data_b : data, bytes) == 0;
	}
	return total;
}

/* All trials of one modulation at one SNR; false if the pair could not be built. */
static bool pair_point(int mod, double snr_db)
{
	int first = 0, other = 0;
	const int trials = 40;
	size_t total = 0;

	qam_tx_init(&tx, mod, 150);
	for (int trial = 0; trial < trials; trial++) {
		total = pair_trial(mod, snr_db, trial, &first, &other);
		if (total == 0) {
			return false;
		}
	}
	printf("pair mod %d (%zu B x 2, %zu samples) snr %.0f: first %d/%d, other %d/%d\n", mod,
	       qam_hdr_payload_bytes(&(struct qam_hdr){.mod = mod, .full = 1, .pair = 1}), total,
	       snr_db, first, trials, other, trials);
	return true;
}

/* Two frames looped as a pair: decode the one the search finds, then the other. */
static void pair_test(void)
{
	const double snrs[] = {24, 30, 36};

	for (int mod = 0; mod < QAM_MODS - 1; mod++) {
		for (size_t index = 0; index < sizeof(snrs) / sizeof(snrs[0]); index++) {
			if (!pair_point(mod, snrs[index])) {
				return;
			}
		}
	}
}

/* The ideal channel of the sweeps, with impairments switched on by environment variables. */
static void chan_ideal(struct chan *chan)
{
	double cfo = chan->cfo_hz;

	*chan = (struct chan){.snr_db = 60, .gain = 1.0, .isi = {0, 0, 1}};
	if (getenv("CFO")) {
		chan->cfo_hz = cfo;
	}
	if (getenv("PN")) {
		chan->pn_rad = atof(getenv("PN"));
	}
	if (getenv("DC")) {
		chan->dc = 6;
	}
	if (getenv("ISI")) {
		chan->isi[0] = 0.1;
		chan->isi[1] = 0.25;
	}
}

struct sweep_acc {
	int ok, hdr, none, dat, corr;
	double mer, cfo_err, decode_us;
	size_t len;
};

/* One frame through the channel and the decoder, counted into @p acc. */
static void sweep_trial(struct qam_hdr *hdr, double snr_db, struct sweep_acc *acc)
{
	struct chan chan = chan_random(snr_db);
	struct qam_hdr rx_hdr;
	struct qam_rx_info info;
	double began;
	int ret;

	if (getenv("IDEAL")) {
		chan_ideal(&chan);
	}
	hdr->seq = (uint16_t)rand();
	for (size_t i = 0; i < qam_hdr_payload_bytes(hdr); i++) {
		data[i] = (uint8_t)rand();
	}
	acc->len = qam_tx_build(&tx, hdr, data, frame);
	channel(frame, acc->len, &chan);
	began = now_us();
	ret = qam_rx_decode(&rx, win, WIN, &rx_hdr, &info);
	acc->decode_us += now_us() - began;
	if (ret == 0) {
		qam_rx_data(&rx, &rx_hdr, got);
		if (rx_hdr.seq == hdr->seq && memcmp(got, data, qam_hdr_payload_bytes(hdr)) == 0) {
			acc->ok++;
		}
	} else if (ret == QAM_RX_NONE) {
		acc->none++;
	} else if (ret == QAM_RX_HEADER) {
		acc->hdr++;
	} else {
		acc->dat++;
	}
	if (ret == 0 || ret == QAM_RX_DATA) {
		acc->mer += info.mer_db;
		acc->corr += info.corrected;
	}
	acc->cfo_err += fabs(info.cfo_hz - chan.cfo_hz);
#ifdef QAM_DEBUG
	if (getenv("SEG")) {
		extern void qam_debug_dump(void);
		printf("ret %d start %d cfo %.0f\n", ret, info.start, info.cfo_hz);
		qam_debug_dump();
	}
#endif
	if (getenv("DBG") && ret != 0) printf("  ret %d start %d len %zu wrapbound %d corr %d failed %d mer %.1f\n", ret, info.start, acc->len, (int)(WIN - acc->len), info.corrected, info.failed, info.mer_db);
}

static void sweep(void)
{
	static const char *names[] = {"qpsk", "16qam", "64qam", "256qam", "1024qam", "4096qam"};
	static const char *fecs[] = {"rs", "ham", "none"};
	const double snrs[] = {12, 16, 20, 24, 28, 32, 36, 40, 45, 50};
	const int trials = 40;

	for (int combo = 0; combo < QAM_MODS * QAM_FECS; combo++) {
		int mod = combo % QAM_MODS, fec = combo / QAM_MODS;
		unsigned int ncw = getenv("WHOLE") ? qam_ncw_max(mod, fec) : 0;
		struct qam_hdr hdr = {.type = 0, .mod = mod, .fec = fec, .ncw = ncw,
				      .full = ncw == 0, .dst = 2, .src = 1};

		qam_tx_init(&tx, mod, 150);
		for (size_t index = 0; index < sizeof(snrs) / sizeof(snrs[0]); index++) {
			struct sweep_acc acc = {0};

			for (int trial = 0; trial < trials; trial++) {
				sweep_trial(&hdr, snrs[index], &acc);
			}
			printf("%-4s %-6s ncw %2u len %5zu snr %4.1f: ok %2d/%d none %d hdr %d data %d, "
			       "MER %5.1f dB, corrected %5.1f B/frame, |cfo err| %6.0f Hz, %4.0f us, "
			       "clipped %u\n",
			       fecs[fec], names[mod], ncw, acc.len, snrs[index], acc.ok, trials,
			       acc.none, acc.hdr, acc.dat,
			       acc.ok + acc.dat ? acc.mer / (acc.ok + acc.dat) : 0.0,
			       acc.ok + acc.dat ? (double)acc.corr / (acc.ok + acc.dat) : 0.0,
			       acc.cfo_err / trials, acc.decode_us / trials, tx.clipped);
		}
	}
}

int main(int argc, char **argv)
{
	static uint8_t cw1[QAM_RX_CW_BYTES];

	srand(1);
	rx.cw = cw1;
	rs_init();
	ham_init();
	if (rs_selftest() != 0 || ham_selftest() != 0) {
		return 1;
	}
	if (argc > 1) {
		FILE *fp = fopen(argv[1], "rb");
		size_t bytes;
		struct qam_hdr rx_hdr;
		struct qam_rx_info info;
		int ret;

		if (fp == NULL) {
			perror(argv[1]);
			return 1;
		}
		bytes = fread(win, 4, WIN, fp);
		fclose(fp);
		rx.avg = getenv("AVG") ? atoi(getenv("AVG")) : 0;
		/* Real captures: the sample clocks differ like the carriers. */
		rx.carrier_hz = getenv("CARRIER") ? (float)atof(getenv("CARRIER")) : 2412e6f;
		ret = qam_rx_decode(&rx, win, bytes, &rx_hdr, &info);
		printf("ret %d metric %.3f start %d cfo %.0f Hz MER %.1f dB isi %.1f dB "
		       "corrected %d failed %d; type %u mod %u ncw %u dst %u src %u seq %u\n",
		       ret, info.metric, info.start, info.cfo_hz, info.mer_db, info.isi_db,
		       info.corrected, info.failed, rx_hdr.type, rx_hdr.mod, rx_hdr.ncw, rx_hdr.dst, rx_hdr.src,
		       rx_hdr.seq);
		return 0;
	}
	if (getenv("PAIR")) {
		pair_test();
		return 0;
	}
	sweep();
	return 0;
}

#ifdef QAM_DEBUG
struct cf {
	float re, im;
};
static double seg_err[64], seg_sig[64];
void qam_debug_sym(size_t index, struct cf output, struct cf decision)
{
	size_t segment = index / 64;
	static FILE *syms;

	if (getenv("SYMS")) {
		if (syms == NULL) {
			syms = fopen(getenv("SYMS"), "w");
		}
		fprintf(syms, "%g %g %g %g\n", output.re, output.im, decision.re, decision.im);
	}

	if (segment < 64) {
		seg_err[segment] += (output.re - decision.re) * (output.re - decision.re) + (output.im - decision.im) * (output.im - decision.im);
		seg_sig[segment] += decision.re * decision.re + decision.im * decision.im;
	}
}
void qam_debug_dump(void)
{
	for (int segment = 0; segment < 64; segment++) {
		if (seg_sig[segment] > 0) {
			printf("%5.1f%s", 10 * log10(seg_sig[segment] / seg_err[segment]), segment % 16 == 15 ? "\n" : " ");
		}
		seg_err[segment] = seg_sig[segment] = 0;
	}
	printf("\n");
}
#endif
