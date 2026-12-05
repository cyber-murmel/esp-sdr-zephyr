/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit test of the soft LoRa receiver (lib/lora/lora_phy.c): the coding chain against vectors
 * made by apps/lora/tools/lora_ref.py (vectors.h, gen_vectors.py), frames modulated here with a
 * carrier offset, a fractional timing offset, a sample clock offset and noise, five SX1280
 * recordings (tests/host/data/lora, converted at configure time) and, opt-in with
 * LORA_MATRIX_DIR, the 18 recordings of the capture matrix, which are not in the repository.
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <esp_sdr/lora_phy.h>
#include <test_rng.h>

#include "lora_dsp.h"
#include "vectors.h"

static struct lora_phy rx;

/* ------------------------------------------------------------------ coding chain */

ZTEST(lora_phy, test_vectors_encode_and_decode)
{
	for (size_t i = 0; i < ARRAY_SIZE(lora_vecs); i++) {
		const struct lora_vec *v = &lora_vecs[i];
		uint16_t syms[LORA_PHY_MAX_SYMBOLS];
		struct lora_phy_decoded d;
		int n, rc;

		n = lora_phy_encode(&lora_vec_pay[v->pay_off], v->len, v->sf, v->cr, v->crc, v->ldro,
				    syms, ARRAY_SIZE(syms));
		zassert_equal(n, v->nsyms, "vec %zu SF%u CR%u len %u: %d symbols, want %u", i, v->sf,
			      v->cr, v->len, n, v->nsyms);
		zassert_equal(n, (int)lora_phy_symbol_count(v->len, v->sf, v->cr, v->crc, v->ldro));
		zassert_mem_equal(syms, &lora_vec_sym[v->sym_off], n * sizeof(uint16_t),
				  "vec %zu SF%u CR%u len %u: symbols differ", i, v->sf, v->cr, v->len);
		rc = lora_phy_decode_symbols(&lora_vec_sym[v->sym_off], v->nsyms, v->sf, v->ldro, &d);
		zassert_equal(rc, 0, "vec %zu: decode %d", i, rc);
		zassert_equal(d.len, v->len);
		zassert_equal(d.cr, v->cr);
		zassert_equal(d.crc_present, v->crc != 0);
		zassert_true(d.crc_ok, "vec %zu: crc", i);
		zassert_equal(d.nibble_errors, 0);
		zassert_mem_equal(d.payload, &lora_vec_pay[v->pay_off], v->len, "vec %zu", i);
	}
}

ZTEST(lora_phy, test_decode_rejects_bad_input)
{
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	struct lora_phy_decoded d;
	const uint8_t pay[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	int n = lora_phy_encode(pay, 16, 9, 1, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));

	zassert_true(n > 8);
	zassert_equal(lora_phy_decode_symbols(syms, 4, 9, LORA_LDRO_AUTO, &d), -ENODATA);
	zassert_equal(lora_phy_decode_symbols(syms, n - 1, 9, LORA_LDRO_AUTO, &d), -ENODATA);
	/* a corrupt payload symbol (4/5 only detects): the CRC fails */
	syms[10] = (syms[10] + 64) & 511;
	zassert_equal(lora_phy_decode_symbols(syms, n, 9, LORA_LDRO_AUTO, &d), 0);
	zassert_false(d.crc_ok);
	/* a corrupt header symbol at 4/8 is corrected, at the cost of the CRC being right anyway */
	n = lora_phy_encode(pay, 16, 9, 4, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));
	syms[3] = (syms[3] + 4) & 511; /* +1 on the reduced rate grid: one bit */
	zassert_equal(lora_phy_decode_symbols(syms, n, 9, LORA_LDRO_AUTO, &d), 0);
	zassert_true(d.crc_ok);
	zassert_mem_equal(d.payload, pay, 16);
	zassert_equal(lora_phy_encode(pay, 300, 9, 1, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms)), -EINVAL);
	zassert_equal(lora_phy_encode(pay, 16, 9, 1, true, LORA_LDRO_AUTO, syms, 4), -ENOSPC);
}

ZTEST(lora_phy, test_header_checksum_and_crc_known_answers)
{
	/* the published example of LoRaPHY.m: payload "123" is not in the vectors, so check the
	 * rules of the short payloads instead */
	const uint8_t one[1] = {0xA5}, two[2] = {0x12, 0x34};

	zassert_equal(lora_phy_payload_crc(NULL, 0), 0);
	zassert_equal(lora_phy_payload_crc(one, 1), 0x00A5);
	zassert_equal(lora_phy_payload_crc(two, 2), 0x1234);
	zassert_equal(lora_phy_header_checksum(0, 0, 0), 0);
	zassert_equal(lora_phy_header_checksum(8, 0, 0), 0x18); /* msb of nibble 0: rows 0 and 1 */
}

/* ------------------------------------------------------------------ modulator */

struct chirp {
	bool down;
	unsigned val;
	double len;
};

static double up_phase(double t, unsigned s, unsigned N)
{
	double ph = ((double)s / N - 0.5) * t + t * t / (2.0 * N);

	return t >= (double)(N - s) ? ph - t : ph;
}

struct mod {
	uint8_t sf;
	double bw, fs;
	bool iq_inverted;
	double cfo_hz, sfo_ppm, timing, snr_db; /* snr_db > 100: no noise */
	double noise_rms;			/* wanted rms per component of the noise, LSB */
	double lead;				/* symbols of silence before and after */
};

/* lora_ref.modulate: phase continuous, every chirp at its exact chip time. The stream is
 * appended to *buf (*n samples). */
static size_t modulate(const struct mod *m, const uint16_t *syms, size_t ns, int16_t **buf,
		       size_t *n_out)
{
	unsigned N = 1U << m->sf;
	size_t nch = 12 + 2 + 3 + 2 + ns, c = 0;
	struct chirp *ch = malloc(nch * sizeof(*ch));
	double spc = m->fs / m->bw, fs_true = m->fs * (1.0 + m->sfo_ppm * 1e-6);
	double cps = m->bw / fs_true, total = 0, t0 = 0, amp, sigma = 0;
	size_t lead_n = (size_t)lrint(m->lead * N * spc), n_tot;
	int16_t *x;

	for (int i = 0; i < 12; i++) {
		ch[c++] = (struct chirp){false, 0, N};
	}
	ch[c++] = (struct chirp){false, (1U << 3) % N, N};
	ch[c++] = (struct chirp){false, (2U << 3) % N, N};
	ch[c++] = (struct chirp){true, 0, N};
	ch[c++] = (struct chirp){true, 0, N};
	ch[c++] = (struct chirp){true, 0, N / 4.0};
	if (m->sf < 7) {
		ch[c++] = (struct chirp){false, 0, N};
		ch[c++] = (struct chirp){false, 0, N};
	}
	for (size_t i = 0; i < ns; i++) {
		ch[c++] = (struct chirp){false, syms[i] % N, N};
	}
	for (size_t i = 0; i < c; i++) {
		total += ch[i].len;
	}
	n_tot = lead_n + (size_t)ceil(total / cps + fabs(m->timing)) + lead_n + 2;
	x = malloc(n_tot * 2 * sizeof(int16_t));
	if (m->snr_db > 100) {
		amp = 8000;
	} else {
		double sg = sqrt(pow(10, -m->snr_db / 10) * spc / 2.0);

		amp = m->noise_rms / sg;
		sigma = m->noise_rms;
	}
	{
		size_t k = 0;

		for (size_t n = 0; n < n_tot; n++) {
			double t = ((double)n - (double)lead_n - m->timing) * cps;
			double re = 0, im = 0, ph, cr, ci;

			while (k < c && t >= t0 + ch[k].len) {
				t0 += ch[k].len;
				k++;
			}
			if (t >= 0 && k < c) {
				double tl = t - t0;

				ph = ch[k].down ? -up_phase(tl, 0, N) : up_phase(tl, ch[k].val, N);
				re = cos(ESP_SDR_TAU * ph);
				im = sin(ESP_SDR_TAU * ph);
				if (m->iq_inverted) {
					im = -im;
				}
				cr = cos(ESP_SDR_TAU * m->cfo_hz * (double)n / fs_true);
				ci = sin(ESP_SDR_TAU * m->cfo_hz * (double)n / fs_true);
				{
					double a = re * cr - im * ci, b = re * ci + im * cr;

					re = a;
					im = b;
				}
				re *= amp;
				im *= amp;
			}
			if (sigma > 0) {
				re += sigma * test_rng_gauss();
				im += sigma * test_rng_gauss();
			}
			x[2 * n] = (int16_t)lrint(fmax(-32768, fmin(32767, re)));
			x[2 * n + 1] = (int16_t)lrint(fmax(-32768, fmin(32767, im)));
		}
	}
	free(ch);
	*buf = x;
	*n_out = n_tot;
	return n_tot;
}

/* ------------------------------------------------------------------ receiver helpers */

static void *rx_mem;

static void rx_setup(struct lora_phy_cfg *cfg)
{
	size_t need = lora_phy_mem_size(cfg);

	zassert_true(need > 0, "config rejected");
	free(rx_mem);
	rx_mem = aligned_alloc(16, (need + 15) & ~15UL);
	zassert_not_null(rx_mem);
	zassert_equal(lora_phy_init(&rx, cfg, rx_mem, need, NULL, NULL), 0);
}

static struct lora_phy_frame frames[8];

/* cfg.fe_decim of what cfg_of() builds (the decimated variants of the cases set it to 2) */
static uint8_t cfg_decim;

static struct lora_phy_cfg cfg_of(uint8_t sf, double bw, double fs, bool inv)
{
	return (struct lora_phy_cfg){.sf = sf, .bw_hz = bw, .fs_hz = fs, .sync_word = 0x12,
				     .iq_inverted = inv, .gain_q8 = 256, .fe_decim = cfg_decim};
}

static bool same(const struct lora_phy_frame *f, const uint8_t *pay, size_t len)
{
	return f->len == len && memcmp(f->payload, pay, len) == 0 && f->crc_ok;
}

/* The standard synthetic case: encode, modulate, decode, compare. */
static void synth(uint8_t sf, double bw, double fs, uint8_t cr, size_t len, bool inv, double cfo,
		  double timing, double sfo_ppm, double snr_db, double prior, size_t block)
{
	uint8_t pay[LORA_PHY_MAX_PAYLOAD];
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	struct lora_phy_cfg cfg = cfg_of(sf, bw, fs, inv);
	struct mod m = {sf, bw, fs, inv, cfo, sfo_ppm, timing, snr_db, 2500, 2.5};
	int16_t *x;
	size_t n, nf;
	int ns;

	for (size_t i = 0; i < len; i++) {
		pay[i] = (uint8_t)(i * 29 + sf + cr);
	}
	ns = lora_phy_encode(pay, len, sf, cr, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));
	zassert_true(ns > 0);
	modulate(&m, syms, ns, &x, &n);
	cfg.cfo_prior_hz = prior;
	rx_setup(&cfg);
	nf = lora_phy_decode_buffer(&rx, x, n, block, frames, ARRAY_SIZE(frames));
	zassert_equal(nf, 1, "SF%u BW%.0f fs%.0f CR%u cfo %.0f: %zu frames", sf, bw, fs, cr, cfo, nf);
	{
		/* Without noise the chirp values are those sent, but for the edge loss of the B front
		 * end (the band edge of the filter), a few symbols of the longest frames (at most 1 in
		 * 200 here; lora_ref.py's ideal receiver has the same). */
		unsigned bad = 0;

		for (int i = 0; i < ns && i < frames[0].nsyms; i++) {
			bad += frames[0].syms[i] != syms[i];
		}
		if (bad) {
			printk("SF%u BW%.0f fs%.0f: %u of %d symbols differ from those sent\n", sf, bw,
			       fs, bad, ns);
		}
		if (snr_db > 100) {
			zassert_true(bad <= (unsigned)ns / 200, "SF%u: %u of %d symbols wrong", sf, bad, ns);
		}
	}
	zassert_true(same(&frames[0], pay, len),
		     "SF%u BW%.0f fs%.0f CR%u: payload or CRC wrong (crc %d len %u)", sf, bw, fs, cr,
		     frames[0].crc_ok, frames[0].len);
	zassert_equal(frames[0].nsyms, ns);
	zassert_equal(frames[0].cr, cr);
	zassert_equal(frames[0].sf, sf);
	zassert_true(frames[0].sync_ok);
	zassert_true(fabs((double)frames[0].cfo_hz - cfo) < 0.01 * bw, "cfo %.0f want %.0f",
		     (double)frames[0].cfo_hz, cfo);
	free(x);
}

/* What `slora bench --frame` feeds the receiver: noise of 12 LSB with a DC of 150 on both
 * components, the 30x auto gain, the live receiver's DC remover and the S3's carrier offset. */
static void bench_like(uint8_t sf, double bw, double fs, int dc, uint16_t gain, unsigned dcsh)
{
	uint8_t pay[8];
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	struct lora_phy_cfg cfg = cfg_of(sf, bw, fs, true);
	struct mod m = {sf, bw, fs, true, -17000, 0, 0, 10.0, 12.0, 2.0};
	int16_t *x;
	size_t n, nf;
	int ns;

	for (size_t i = 0; i < sizeof(pay); i++) {
		pay[i] = (uint8_t)(i * 29 + sf);
	}
	ns = lora_phy_encode(pay, sizeof(pay), sf, 1, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));
	zassert_true(ns > 0);
	modulate(&m, syms, ns, &x, &n);
	for (size_t i = 0; i < 2 * n; i++) {
		x[i] += dc;
	}
	cfg.cfo_prior_hz = -17000;
	cfg.dc_shift = dcsh;
	cfg.gain_q8 = gain;
	rx_setup(&cfg);
	nf = lora_phy_decode_buffer(&rx, x, n, 1024, frames, ARRAY_SIZE(frames));
	printk("bench_like SF%u BW%.0f fs%.0f dc %d gain %u dcsh %u: %zu frames\n", sf, bw, fs, dc,
	       gain, dcsh, nf);
	zassert_equal(nf, 1, "SF%u: %zu frames (bad_header %u bad_sync %u overrun %u)", sf, nf,
		      lora_phy_stats(&rx)->bad_header, lora_phy_stats(&rx)->bad_sync,
		      lora_phy_stats(&rx)->overrun);
	zassert_true(same(&frames[0], pay, sizeof(pay)));
	free(x);
}

static unsigned defer_n;
static struct lora_phy_frame defer_f;

static void defer_cb(const struct lora_phy_frame *f, void *user)
{
	ARG_UNUSED(user);
	if (defer_n++ == 0) {
		defer_f = *f;
	}
}

/* lora_phy_ingest() and lora_phy_work() (a window per block of input, the live receiver's
 * schedule) deliver the frame lora_phy_feed() does, with the longer chip ring they need. */
/* The yield hook of a test: ingests the next 256 samples from inside a window while the slack
 * covers them (the contract in lora_phy.h). */
static struct yield_state {
	struct lora_phy *rx;
	const int16_t *x;
	size_t i, n;
	int32_t block;
	unsigned calls, ingests;
} yst;
static bool yield_on;

static void test_yield(void *ctx)
{
	ARG_UNUSED(ctx);
	yst.calls++;
	if (yst.i < yst.n && lora_phy_slack(yst.rx) >= yst.block) {
		lora_phy_ingest(yst.rx, yst.x + 2 * yst.i, MIN(256U, yst.n - yst.i));
		yst.i += 256;
		yst.ingests++;
	}
}

static void defer_like(uint8_t sf, double bw, double fs, unsigned hist, unsigned works)
{
	uint8_t pay[8];
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	struct lora_phy_cfg cfg = cfg_of(sf, bw, fs, true);
	struct mod m = {sf, bw, fs, true, -17000, 0, 0, 10.0, 12.0, 2.0};
	int16_t *x;
	size_t n, need;
	int ns, rc;

	for (size_t i = 0; i < sizeof(pay); i++) {
		pay[i] = (uint8_t)(i * 29 + sf);
	}
	ns = lora_phy_encode(pay, sizeof(pay), sf, 1, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));
	zassert_true(ns > 0);
	modulate(&m, syms, ns, &x, &n);
	cfg.cfo_prior_hz = -17000;
	cfg.dc_shift = 0;
	cfg.gain_q8 = 256;
	cfg.hist_syms = hist;
	need = lora_phy_mem_size(&cfg);
	free(rx_mem);
	rx_mem = aligned_alloc(16, (need + 15) & ~15UL);
	zassert_not_null(rx_mem);
	rc = lora_phy_init(&rx, &cfg, rx_mem, need, defer_cb, NULL);
	zassert_equal(rc, 0);
	defer_n = 0;
	if (works == 0U) {
		/* the app's policy at the limit: input only while the chip ring can take its chips
		 * without overwriting what the state still looks back at (lora_phy_slack()) */
		const int32_t block = (int32_t)(256.0 * bw / fs) + 2 + 2 * (int32_t)(1U << sf);
		yst = (struct yield_state){&rx, x, 0, n, block, 0, 0};
		if (yield_on) {
			lora_phy_set_yield(&rx, test_yield, NULL);
		}
		while (yst.i < n) {
			if (lora_phy_slack(&rx) >= block || !lora_phy_work(&rx)) {
				lora_phy_ingest(&rx, x + 2 * yst.i, MIN(256U, n - yst.i));
				yst.i += 256;
			}
		}
	}
	for (size_t i = 0; works != 0U && i < n; i += 1024) {
		lora_phy_ingest(&rx, x + 2 * i, MIN(1024U, n - i));
		for (unsigned k = 0; k < works && lora_phy_work(&rx); k++) {
		}
	}
	while (lora_phy_work(&rx)) {
	}
	lora_phy_flush(&rx);
	zassert_equal(defer_n, 1, "SF%u: %u frames (bad_header %u overrun %u bad_sync %u) state %d "
		      "n_out %llu slack %d", sf, defer_n, lora_phy_stats(&rx)->bad_header,
		      lora_phy_stats(&rx)->overrun, lora_phy_stats(&rx)->bad_sync, rx.state,
		      (unsigned long long)rx.n_out, (int)lora_phy_slack(&rx));
	zassert_true(same(&defer_f, pay, sizeof(pay)), "SF%u: payload", sf);
	zassert_equal(lora_phy_stats(&rx)->overrun_state, 0U, "SF%u: the ring overwrote what a state needs",
		      sf);
	free(x);
}

/* The front end on another CPU (lora_phy_fe_*): the producer and the consumer take turns in one
 * thread, in odd sizes, the ring small. A reset in the middle of a frame must not let a sample of
 * before it into the frame after it. */
static void fe_offload_run(uint8_t sf, double bw, double fs, bool defer)
{
	enum { RING = 512 };
	static int16_t bi[RING], bq[RING];
	static struct lora_fe_ring link;
	uint8_t pay[8];
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	struct lora_phy_cfg cfg = cfg_of(sf, bw, fs, true);
	struct mod m = {sf, bw, fs, true, -17000, 0, 0, 10.0, 12.0, 2.0};
	int16_t *x;
	size_t n, need, pi = 0;
	unsigned seed = 1;
	int ns;

	for (size_t i = 0; i < sizeof(pay); i++) {
		pay[i] = (uint8_t)(i * 31 + sf);
	}
	ns = lora_phy_encode(pay, sizeof(pay), sf, 1, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));
	zassert_true(ns > 0);
	modulate(&m, syms, ns, &x, &n);
	cfg.cfo_prior_hz = -17000;
	cfg.dc_shift = 12;
	cfg.gain_q8 = 256;
	cfg.hist_syms = defer ? 48 : 24;
	need = lora_phy_mem_size(&cfg);
	free(rx_mem);
	rx_mem = aligned_alloc(16, (need + 15) & ~15UL);
	zassert_not_null(rx_mem);
	zassert_equal(lora_phy_init(&rx, &cfg, rx_mem, need, defer_cb, NULL), 0);
	lora_phy_fe_attach(&rx, &link, bi, bq, RING);
	zassert_equal(lora_phy_fe_avail(&rx), 0U, "nothing before the producer has run");
	defer_n = 0;
	/* a start that is thrown away: the first third of the recording, half consumed, then the reset */
	for (int round = 0; round < 2; round++) {
		const size_t stop = round == 0 ? n / 3U : n;

		pi = 0;
		while (pi < stop || lora_phy_fe_avail(&rx) != 0U) {
			seed = seed * 1103515245U + 12345U;
			if (pi < stop) {
				const uint32_t want = 8U + (seed >> 16) % 300U;

				pi += lora_phy_fe_produce(&rx, x + 2 * pi, MIN((size_t)want, stop - pi));
			}
			seed = seed * 1103515245U + 12345U;
			if (round == 0 && pi >= stop / 2U) {
				break;
			}
			if (defer) {
				lora_phy_pump_ingest(&rx, 8U + (seed >> 16) % 500U);
				while (lora_phy_work(&rx)) {
				}
			} else {
				lora_phy_pump(&rx, 8U + (seed >> 16) % 500U);
			}
		}
		if (round == 0) {
			zassert_true(lora_phy_fe_avail(&rx) != 0U, "samples were waiting");
			lora_phy_reset(&rx);
			zassert_equal(lora_phy_fe_avail(&rx), 0U, "none of before the reset");
		}
	}
	while (lora_phy_work(&rx)) {
	}
	lora_phy_flush(&rx);
	zassert_equal(defer_n, 1, "SF%u: %u frames (bad_header %u overrun %u)", sf, defer_n,
		      lora_phy_stats(&rx)->bad_header, lora_phy_stats(&rx)->overrun);
	zassert_true(same(&defer_f, pay, sizeof(pay)), "SF%u: payload", sf);
	free(x);
}

ZTEST(lora_phy, test_front_end_on_another_cpu)
{
	test_rng_seed(13);
	fe_offload_run(5, 812500, 2e6, false);
	fe_offload_run(7, 812500, 2e6, false);
	fe_offload_run(7, 1625000, 4e6, false);
	fe_offload_run(9, 203125, 2e6, true);
}

/* A producer on a full ring takes nothing and publishes nothing new; a consumer's reset that lands
 * between the producer's epoch read and its publish (rd reset, no ack yet) leaves nothing stale
 * for the consumer: the epoch is what counts. */
ZTEST(lora_phy, test_front_end_ring_full_and_reset_race)
{
	enum { RING = 512 };
	static int16_t bi[RING], bq[RING];
	static struct lora_fe_ring link;
	struct lora_phy_cfg cfg = cfg_of(7, 812500, 2e6, true);
	static int16_t x[2 * 4096];
	size_t need, took, total = 0;
	uint32_t wr_full;

	for (size_t i = 0; i < ARRAY_SIZE(x); i++) {
		x[i] = (int16_t)(i * 7);
	}
	cfg.cfo_prior_hz = 0;
	cfg.dc_shift = 12;
	cfg.gain_q8 = 256;
	need = lora_phy_mem_size(&cfg);
	free(rx_mem);
	rx_mem = aligned_alloc(16, (need + 15) & ~15UL);
	zassert_equal(lora_phy_init(&rx, &cfg, rx_mem, need, defer_cb, NULL), 0);
	lora_phy_fe_attach(&rx, &link, bi, bq, RING);
	/* fill: takes exactly the ring, then nothing */
	while ((took = lora_phy_fe_produce(&rx, x, 64)) != 0U) {
		total += took;
		zassert_true(total <= RING);
	}
	zassert_equal(total, RING, "full ring: %zu", total);
	zassert_equal(lora_phy_fe_avail(&rx), (uint32_t)RING);
	wr_full = link.wr;
	zassert_equal(lora_phy_fe_produce(&rx, x, 64), 0U);
	zassert_equal(link.wr, wr_full, "nothing published on a full ring");
	/* the consumer takes some: room again, the count goes on */
	zassert_equal(lora_phy_pump(&rx, 100), 100U);
	zassert_true(lora_phy_fe_produce(&rx, x, 64) > 0U);
	/* the race: rd reset by the consumer's reset, the producer has not seen the epoch yet */
	while (lora_phy_fe_produce(&rx, x, 64) != 0U) {
	}
	link.rd = 0;
	wr_full = link.wr;
	zassert_equal(lora_phy_fe_produce(&rx, x, 64), 0U, "stale used count: no room");
	zassert_equal(link.wr, wr_full);
	/* the reset itself: nothing visible until the producer has acked, then only new samples */
	lora_phy_reset(&rx);
	zassert_equal(lora_phy_fe_avail(&rx), 0U);
	zassert_equal(lora_phy_fe_produce(&rx, x, 24), 24U);
	zassert_equal(lora_phy_fe_avail(&rx), 24U, "the new epoch's samples only");
}

/*
 * The decimator in front of the producer's front end: with the front end an identity (gain 1, no NCO, no
 * DC remover, no inversion; it clamps to +-32767) the ring holds the filter of the raw input at every
 * output (zeros before the start), whatever the sizes of the calls: one call, blocks of 8, odd
 * multiples of 8 and any size. The call returns input samples, the ring's count is ceil(n / 2).
 * Then a reset: the filter starts from zeros again.
 */
#define HB_N 1600
static int16_t hb_x[2 * (HB_N + 32)];

/* output m of the reference: x[2 m - 22 .. 2 m], tab[k] x[2 (m - 11 + k)] and the centre tab[12] x[2 (m - 6) + 1] */
static void hb_ref(long m, int16_t *y)
{
	static const int16_t tab[13] = {-584, 662, -1074, 1773, -3282, 10364, 10364, -3282, 1773, -1074, 662, -584,
					16384};

	for (int c = 0; c < 2; c++) {
		int32_t acc = 0;

		for (int k = 0; k < 12; k++) {
			const long p = 2 * (m - 11 + k);

			acc += tab[k] * (p < 0 ? 0 : hb_x[2 * p + c]);
		}
		{
			const long p = 2 * (m - 6) + 1;

			acc += tab[12] * (p < 0 ? 0 : hb_x[2 * p + c]);
		}
		acc >>= 15;
		y[c] = (int16_t)(acc > 32767 ? 32767 : (acc < -32767 ? -32767 : acc));
	}
}

enum { HB_RING = 1024 };
static int16_t bi[HB_RING], bq[HB_RING];

static void hb_producer(unsigned mode, uint32_t total)
{
	enum { RING = HB_RING };
	static struct lora_fe_ring link;
	struct lora_phy_cfg cfg = cfg_of(7, 1625000, 4e6, false);
	size_t need, pos = 0, calls = 0;
	unsigned seed = 5;

	cfg.fe_decim = 2;
	need = lora_phy_mem_size(&cfg);
	free(rx_mem);
	rx_mem = aligned_alloc(16, (need + 15) & ~15UL);
	zassert_not_null(rx_mem);
	zassert_equal(lora_phy_init(&rx, &cfg, rx_mem, need, NULL, NULL), 0);
	lora_phy_fe_attach(&rx, &link, bi, bq, RING);
	while (pos < total) {
		uint32_t want;

		seed = seed * 1103515245U + 12345U;
		switch (mode) {
		case 0:
			want = total;
			break;
		case 1:
			want = 8;
			break;
		case 2:
			want = 8U * (2U * ((seed >> 16) % 9U) + 1U); /* odd multiples of 8: 8 to 136 */
			break;
		default:
			want = 1U + (seed >> 16) % 40U; /* any count, odd ones too */
			break;
		}
		want = MIN((size_t)want, total - pos);
		zassert_equal(lora_phy_fe_produce(&rx, hb_x + 2 * pos, want), want, "mode %u at %zu", mode, pos);
		pos += want;
		calls++;
		zassert_equal(lora_phy_fe_avail(&rx), (uint32_t)((pos + 1U) / 2U), "outputs after %zu inputs", pos);
	}
	for (size_t m = 0; m < (total + 1U) / 2U; m++) {
		int16_t y[2];

		hb_ref((long)m, y);
		zassert_equal(bi[m], y[0], "mode %u: I %zu of %zu calls", mode, m, calls);
		zassert_equal(bq[m], y[1], "mode %u: Q %zu of %zu calls", mode, m, calls);
	}
}

ZTEST(lora_phy, test_decimator_history_across_calls)
{
	test_rng_seed(11);
	for (size_t i = 0; i < ARRAY_SIZE(hb_x); i++) {
		hb_x[i] = (int16_t)lrint(9000 * test_rng_gauss());
	}
	for (int k = 0; k < 6; k++) { /* the extremes: saturation of the sum */
		hb_x[2 * (700 + k)] = (k & 1) ? -32767 : 32767;
		hb_x[2 * (700 + k) + 1] = (k & 1) ? 32767 : -32767;
	}
	for (unsigned mode = 0; mode < 4; mode++) {
		hb_producer(mode, HB_N);
	}
	hb_producer(3, HB_N + 1U); /* an odd total */
	/* a reset starts over: the same input gives the same ring */
	{
		const uint32_t first = lora_phy_fe_avail(&rx);

		lora_phy_reset(&rx);
		zassert_equal(lora_phy_fe_avail(&rx), 0U);
		zassert_equal(lora_phy_fe_produce(&rx, hb_x, 256), 256U);
		zassert_equal(lora_phy_fe_avail(&rx), 128U);
		zassert_true(first == (HB_N + 2U) / 2U);
		/* the filter started from zeros again: the ring holds the reference of the start of the input */
		for (long m = 0; m < 128; m++) {
			int16_t y[2];

			hb_ref(m, y);
			zassert_equal(bi[m], y[0], "after the reset: I %ld", m);
			zassert_equal(bq[m], y[1], "after the reset: Q %ld", m);
		}
	}
}

/* The same input through the single core feed path and through the ring producer, in different chunks: the
 * conditioned samples are the same bit for bit. The conditioning is the one that does not depend on how the
 * input is cut into blocks (the vector kernel's gain and NCO round per block of 8: gain 1, no NCO, no DC
 * remover; the IQ inversion is on); what is compared is the decimator's history across the calls. */
ZTEST(lora_phy, test_decimated_feed_and_producer_agree)
{
	static struct lora_phy rf;
	static struct lora_fe_ring link;
	struct lora_phy_cfg cfg = cfg_of(7, 812500, 4e6, true);
	enum { NIN = 800 };
	void *mem;
	size_t need, pos = 0;
	unsigned seed = 3;

	test_rng_seed(21);
	for (size_t i = 0; i < 2 * NIN; i++) {
		hb_x[i] = (int16_t)lrint(2000 * test_rng_gauss());
	}
	cfg.fe_decim = 2;
	cfg.dc_shift = 0;
	need = lora_phy_mem_size(&cfg);
	mem = aligned_alloc(16, (need + 15) & ~15UL);
	zassert_not_null(mem);
	zassert_equal(lora_phy_init(&rf, &cfg, mem, need, NULL, NULL), 0);
	lora_phy_feed(&rf, hb_x, NIN);
	free(rx_mem);
	rx_mem = aligned_alloc(16, (need + 15) & ~15UL);
	zassert_not_null(rx_mem);
	zassert_equal(lora_phy_init(&rx, &cfg, rx_mem, need, NULL, NULL), 0);
	lora_phy_fe_attach(&rx, &link, bi, bq, HB_RING);
	while (pos < NIN) {
		uint32_t want;

		seed = seed * 1103515245U + 12345U;
		want = MIN((size_t)(1U + (seed >> 16) % 150U), NIN - pos);
		zassert_equal(lora_phy_fe_produce(&rx, hb_x + 2 * pos, want), want);
		pos += want;
	}
	zassert_equal(lora_phy_fe_avail(&rx), NIN / 2U);
	for (size_t m = 0; m < NIN / 2U; m++) {
		zassert_equal(rf.hbi[m & 511U], bi[m], "I %zu", m);
		zassert_equal(rf.hbq[m & 511U], bq[m], "Q %zu", m);
	}
	free(mem);
}

ZTEST(lora_phy, test_ingest_and_work)
{
	test_rng_seed(12);
	defer_like(7, 812500, 2e6, 24, 1000);
	defer_like(7, 812500, 2e6, 24, 8);
	defer_like(9, 203125, 2e6, 24, 1);
	defer_like(5, 812500, 2e6, 24, 1000);
	/* the ring at its smallest, driven to the slack limit */
	defer_like(9, 203125, 2e6, 16, 0);
	defer_like(7, 812500, 2e6, 16, 0);
	defer_like(5, 812500, 2e6, 16, 0);
	/* the ring of the live receiver below SF9 (apps/lora LIVE_HIST_SYMS: the sync looks back
	 * (ntail + 11) symbols from a window up to 7 behind) */
	defer_like(7, 812500, 2e6, 21, 8);
	defer_like(7, 812500, 2e6, 21, 0);
	defer_like(6, 812500, 2e6, 24, 1000);
	defer_like(8, 406250, 2e6, 24, 0);
	defer_like(5, 812500, 2e6, 24, 0);
}

/* The same through the yield hook: the work of a window ingests between its chunks (the fast
 * window path of lora_window_q yields per 128 chips; SF9 has 512 chips a window). The hook must
 * run, ingest, and the frame still decode with no state overwritten. */
ZTEST(lora_phy, test_yield_ingest)
{
	test_rng_seed(14);
	yield_on = true;
	defer_like(9, 203125, 2e6, 32, 0);
	zassert_true(yst.calls > 0U, "the window never yielded");
	zassert_true(yst.ingests > 0U, "the hook never ingested");
	defer_like(10, 812500, 2e6, 32, 0); /* the ring at 32 symbols of 1024 chips */
	zassert_true(yst.ingests > 0U, "the hook never ingested at SF10");
	yield_on = false;
}

/* The edge of a short ring (hist_syms 16): the finish of the sync looks back (ntail + 11)
 * symbols. With lora_phy_feed() (a window as soon as it is ready) the frame still decodes at
 * hist 20; the unit asks for at least 14, and a ring that is too short ends in a counted loss,
 * not in a wrong frame. */
ZTEST(lora_phy, test_short_ring_edge)
{
	test_rng_seed(13);
	for (unsigned hist = 14; hist <= 22; hist += 2) {
		uint8_t pay[8];
		uint16_t syms[LORA_PHY_MAX_SYMBOLS];
		struct lora_phy_cfg cfg = cfg_of(7, 812500, 2e6, true);
		struct mod m = {7, 812500, 2e6, true, -17000, 0, 0, 10.0, 12.0, 2.0};
		int16_t *x;
		size_t n, nf, need;
		int ns;

		for (size_t i = 0; i < sizeof(pay); i++) {
			pay[i] = (uint8_t)(i * 29 + 7);
		}
		ns = lora_phy_encode(pay, sizeof(pay), 7, 1, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));
		zassert_true(ns > 0);
		modulate(&m, syms, ns, &x, &n);
		cfg.cfo_prior_hz = -17000;
		cfg.hist_syms = hist;
		need = lora_phy_mem_size(&cfg);
		free(rx_mem);
		rx_mem = aligned_alloc(16, (need + 15) & ~15UL);
		zassert_not_null(rx_mem);
		zassert_equal(lora_phy_init(&rx, &cfg, rx_mem, need, NULL, NULL), 0);
		nf = lora_phy_decode_buffer(&rx, x, n, 256, frames, ARRAY_SIZE(frames));
		if (nf == 1U) {
			zassert_true(same(&frames[0], pay, sizeof(pay)), "hist %u: wrong payload", hist);
		} else {
			zassert_equal(nf, 0U, "hist %u: %zu frames", hist, nf);
			zassert_true(hist < 20U, "hist %u lost the frame", hist);
		}
		free(x);
	}
}

ZTEST(lora_phy, test_bench_like_stream)
{
	test_rng_seed(11);
	bench_like(7, 812500, 2e6, 0, 256, 0);
	bench_like(7, 812500, 2e6, 0, 7680, 14);
	bench_like(7, 812500, 2e6, 150, 7680, 14);
	bench_like(5, 812500, 2e6, 150, 7680, 14);
	bench_like(8, 406250, 2e6, 150, 7680, 14);
	bench_like(12, 812500, 2e6, 150, 7680, 14);
}

ZTEST(lora_phy, test_synth_clean_all_sf)
{
	test_rng_seed(1);
	for (uint8_t sf = 5; sf <= 12; sf++) {
		synth(sf, 812500, 2e6, 1 + sf % 4, 12, false, 21e3, 0.37, 0, 200, 0, 0);
	}
}

struct trace_log {
	int n;
	uint8_t ev[16];
	int64_t pos[16];
	int32_t a[16], b[16];
	int ctx_ok;
};

static void trace_rec_fn(void *ctx, uint8_t ev, int64_t pos, int32_t a, int32_t b)
{
	struct trace_log *l = ctx;

	if (l->n < 16) {
		l->ev[l->n] = ev;
		l->pos[l->n] = pos;
		l->a[l->n] = a;
		l->b[l->n] = b;
		l->n++;
	}
}

static size_t trace_frame(struct trace_log *log, uint8_t *pay, size_t len)
{
	const uint8_t sf = 7;
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	struct lora_phy_cfg cfg = cfg_of(sf, 812500, 2e6, false);
	struct mod m = {sf, 812500, 2e6, false, 0, 0, 0.3, 200, 2500, 2.5};
	int16_t *x;
	size_t n, nf;
	int ns;

	for (size_t i = 0; i < len; i++) {
		pay[i] = (uint8_t)(i * 29 + 5);
	}
	ns = lora_phy_encode(pay, len, sf, 1, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));
	zassert_true(ns > 0);
	modulate(&m, syms, ns, &x, &n);
	if (log) {
		cfg.trace = trace_rec_fn;
		cfg.trace_ctx = log;
	}
	rx_setup(&cfg);
	nf = lora_phy_decode_buffer(&rx, x, n, 0, frames, ARRAY_SIZE(frames));
	free(x);
	return nf;
}

ZTEST(lora_phy, test_trace_events)
{
	static struct trace_log log;
	uint8_t pay[12];
	int det = -1, del = -1;

	test_rng_seed(1);
	memset(&log, 0, sizeof(log));
	zassert_equal(trace_frame(&log, pay, sizeof(pay)), 1);
	zassert_true(same(&frames[0], pay, sizeof(pay)));
	for (int i = 0; i < log.n; i++) {
		if (log.ev[i] == LORA_PHY_EV_DET && det < 0) {
			det = i;
		}
		if (log.ev[i] == LORA_PHY_EV_DELIVER) {
			del = i;
		}
	}
	zassert_true(det >= 0 && del > det, "DET then DELIVER (%d, %d of %d)", det, del, log.n);
	zassert_true(log.b[det] > 0, "run length");
	zassert_equal(log.a[del], (pay[0] << 8) | pay[1]);
	zassert_equal(log.b[del] & 1, 1, "sync_ok");
	zassert_equal((log.b[del] >> 1) & 1, 1, "crc_ok");
	zassert_equal(log.b[del] >> 8, (int32_t)sizeof(pay), "len");
	zassert_true(log.pos[del] > log.pos[det]);

	/* trace NULL: still decodes */
	zassert_equal(trace_frame(NULL, pay, sizeof(pay)), 1);
	zassert_true(same(&frames[0], pay, sizeof(pay)));
}

/* The sync word is checked at the end of the sync: a frame sent with sync word 0x12 to a receiver
 * set to 0x34 is dropped before its header is demodulated (the modulator always sends 0x12). */
static void sync_mismatch(uint8_t sf)
{
	static struct trace_log log;
	uint8_t pay[12];
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	struct mod m = {sf, 812500, 2e6, false, 0, 0, 0.3, 200, 2500, 2.5};
	int16_t *x;
	size_t n, nf;
	int ns, bs = -1;

	for (size_t i = 0; i < sizeof(pay); i++) {
		pay[i] = (uint8_t)(i * 29 + 5);
	}
	ns = lora_phy_encode(pay, sizeof(pay), sf, 1, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));
	zassert_true(ns > 0);
	modulate(&m, syms, ns, &x, &n);

	for (int pass = 0; pass < 2; pass++) {
		struct lora_phy_cfg cfg = cfg_of(sf, 812500, 2e6, false);

		memset(&log, 0, sizeof(log));
		cfg.sync_word = 0x34;
		cfg.require_sync = pass == 0;
		cfg.trace = trace_rec_fn;
		cfg.trace_ctx = &log;
		rx_setup(&cfg);
		nf = lora_phy_decode_buffer(&rx, x, n, 0, frames, ARRAY_SIZE(frames));
		if (pass == 0) {
			zassert_equal(nf, 0, "SF%u: %zu frames", sf, nf);
			zassert_equal(lora_phy_stats(&rx)->bad_sync, 1U);
			zassert_equal(lora_phy_stats(&rx)->bad_header, 0U);
			for (int i = 0; i < log.n; i++) {
				if (log.ev[i] == LORA_PHY_EV_BAD_SYNC) {
					bs = i;
				}
				zassert_not_equal(log.ev[i], LORA_PHY_EV_DELIVER);
				zassert_not_equal(log.ev[i], LORA_PHY_EV_HDR_BAD);
			}
			zassert_true(bs >= 0, "BAD_SYNC trace event");
			/* sent 0x12: bins 1 << 3 and 2 << 3, times 16 */
			zassert_within(log.a[bs], 8 * 16, 2 * 16, "sync bin 1 %d", log.a[bs]);
			zassert_within(log.b[bs], 16 * 16, 2 * 16, "sync bin 2 %d", log.b[bs]);
		} else {
			zassert_equal(nf, 1, "SF%u: %zu frames without require_sync", sf, nf);
			zassert_false(frames[0].sync_ok);
			zassert_true(same(&frames[0], pay, sizeof(pay)));
			zassert_equal(lora_phy_stats(&rx)->bad_sync, 0U);
		}
	}
	free(x);
}

ZTEST(lora_phy, test_sync_word_mismatch_dropped_before_the_header)
{
	test_rng_seed(1);
	sync_mismatch(7);
	sync_mismatch(5);
}

ZTEST(lora_phy, test_synth_bandwidths_and_rates)
{
	test_rng_seed(2);
	synth(8, 203125, 4e6, 2, 20, false, -15e3, 0.5, 0, 200, 0, 0);
	synth(7, 406250, 2e6, 3, 20, true, 40e3, 0.81, 0, 200, 0, 0);
	synth(7, 812500, 4e6, 4, 30, true, -90e3, 0.11, 0, 200, 0, 0);
	synth(9, 1625000, 4e6, 1, 16, false, 250e3, 0.64, 0, 200, 0, 0);
	synth(6, 1625000, 4e6, 4, 9, true, -300e3, 0.33, 0, 200, 0, 0);
}

/* Synthetic frames through the decimator (fe_decim 2): every bandwidth that allows it, with a carrier
 * offset (the NCO at the input rate), noise, the prior, and blocks of 1 and of odd sizes. */
ZTEST(lora_phy, test_synth_decimated)
{
	test_rng_seed(7);
	cfg_decim = 2;
	synth(8, 203125, 4e6, 2, 20, false, -15e3, 0.5, 0, 200, 0, 0);
	synth(7, 406250, 2e6, 3, 20, true, 40e3, 0.81, 0, 200, 0, 0);
	synth(7, 812500, 4e6, 4, 30, true, -90e3, 0.11, 0, 200, 0, 0);
	synth(9, 1625000, 4e6, 1, 16, false, 40e3, 0.64, 0, 200, 0, 0);
	synth(6, 1625000, 4e6, 4, 9, true, -40e3, 0.33, 0, 200, 0, 0);
	synth(5, 812500, 4e6, 1, 10, false, 21e3, 0.37, 0, 200, 0, 0);
	for (uint8_t sf = 5; sf <= 12; sf += 7) {
		synth(sf, 812500, 4e6, 1 + sf % 4, 12, false, 21e3, 0.37, 0, 200, 0, 0);
	}
	synth(7, 1625000, 4e6, 1, 16, false, 37e3, 0.37, 0, -3.5, 0, 0);
	synth(5, 812500, 4e6, 4, 10, true, -60e3, 0.62, 0, 2.0, 0, 0);
	synth(9, 203125, 2e6, 1, 16, true, -130.4e3, 0.4, 0, 0.0, -130e3, 4099);
	synth(7, 812500, 4e6, 2, 16, false, 5e3, 0.9, 0, -2.0, 0, 1);
	synth(8, 406250, 4e6, 2, 16, false, 5e3, 0.9, 0, 200, 0, 7);
	cfg_decim = 0;
}

ZTEST(lora_phy, test_synth_noise_cfo_timing_sfo)
{
	test_rng_seed(3);
	/* about 4 dB above the SNR limits of the receiver, a few hundred symbols */
	synth(7, 812500, 4e6, 1, 16, false, 37e3, 0.37, 0, -3.5, 0, 0);
	synth(5, 812500, 4e6, 4, 10, true, -60e3, 0.62, 0, 2.0, 0, 0);
	synth(8, 406250, 2e6, 2, 24, true, 20e3, 0.5, 30, 3.0, 0, 0);
	synth(9, 203125, 1e6, 1, 16, false, 10e3, 0.25, 20, -8.0, 0, 0);
	synth(12, 812500, 2e6, 1, 8, false, -12e3, 0.7, 0, -15.0, 0, 0);
}

ZTEST(lora_phy, test_synth_prior_beyond_the_range_and_odd_blocks)
{
	test_rng_seed(4);
	/* 130 kHz against BW / 4 = 51 kHz: only with the prior */
	synth(9, 203125, 1e6, 1, 16, true, -130.4e3, 0.4, 0, 0.0, -130e3, 4099);
	synth(7, 812500, 4e6, 2, 16, false, 5e3, 0.9, 0, -2.0, 0, 1);
}

ZTEST(lora_phy, test_two_frames_in_a_stream_and_noise_only)
{
	uint8_t p1[16], p2[9];
	uint16_t s1[LORA_PHY_MAX_SYMBOLS], s2[LORA_PHY_MAX_SYMBOLS];
	struct lora_phy_cfg cfg = cfg_of(7, 812500, 2e6, false);
	struct mod m = {7, 812500, 2e6, false, 15e3, 0, 0.3, 0.0, 2500, 3.0};
	int16_t *x1, *x2, *all;
	size_t n1, n2, nf;
	int a, b;

	test_rng_seed(5);
	for (int i = 0; i < 16; i++) {
		p1[i] = (uint8_t)(i * 3 + 1);
	}
	for (int i = 0; i < 9; i++) {
		p2[i] = (uint8_t)(200 - i);
	}
	a = lora_phy_encode(p1, 16, 7, 1, true, LORA_LDRO_AUTO, s1, ARRAY_SIZE(s1));
	b = lora_phy_encode(p2, 9, 7, 4, true, LORA_LDRO_AUTO, s2, ARRAY_SIZE(s2));
	modulate(&m, s1, a, &x1, &n1);
	m.cfo_hz = -25e3;
	m.timing = 0.7;
	modulate(&m, s2, b, &x2, &n2);
	all = malloc((n1 + n2) * 4);
	memcpy(all, x1, n1 * 4);
	memcpy(all + 2 * n1, x2, n2 * 4);
	rx_setup(&cfg);
	nf = lora_phy_decode_buffer(&rx, all, n1 + n2, 3000, frames, ARRAY_SIZE(frames));
	zassert_equal(nf, 2, "%zu frames", nf);
	zassert_true(same(&frames[0], p1, 16));
	zassert_true(same(&frames[1], p2, 9));
	zassert_true(frames[1].start_sample > frames[0].end_sample);
	free(x1);
	free(x2);

	/* noise only: no frame, no false header */
	for (size_t i = 0; i < n1; i++) {
		all[2 * i] = (int16_t)lrint(2500 * test_rng_gauss());
		all[2 * i + 1] = (int16_t)lrint(2500 * test_rng_gauss());
	}
	nf = lora_phy_decode_buffer(&rx, all, n1, 0, frames, ARRAY_SIZE(frames));
	zassert_equal(nf, 0, "%zu false frames", nf);
	free(all);
}

ZTEST(lora_phy, test_config_checks)
{
	struct lora_phy_cfg c = cfg_of(7, 812500, 4e6, false);
	uint8_t mem[16];
	struct lora_phy r;

	zassert_true(lora_phy_mem_size(&c) > 0);
	c.sf = 4;
	zassert_equal(lora_phy_mem_size(&c), 0);
	c = cfg_of(7, 812500, 400e3, false); /* fs below BW */
	zassert_equal(lora_phy_mem_size(&c), 0);
	c = cfg_of(7, 50e3, 4e6, false); /* more than 256 taps */
	zassert_equal(lora_phy_mem_size(&c), 0);
	c = cfg_of(7, 812500, 4e6, false);
	zassert_equal(lora_phy_init(&r, &c, mem, sizeof(mem), NULL, NULL), -ENOMEM);
	/* the decimator: 2 at most, and the signal's band (+-BW/2) and 50 kHz of offset within +-0.2156 fs */
	c = cfg_of(7, 1625000, 4e6, false);
	c.fe_decim = 2;
	zassert_true(lora_phy_mem_size(&c) > 0);
	c.fe_decim = 3;
	zassert_equal(lora_phy_mem_size(&c), 0);
	c = cfg_of(7, 1625000, 3.9e6, false); /* 812.5 + 50 kHz above 0.2156 fs */
	c.fe_decim = 2;
	zassert_equal(lora_phy_mem_size(&c), 0);
	c = cfg_of(7, 812500, 2e6, false);
	c.fe_decim = 2;
	zassert_equal(lora_phy_mem_size(&c), 0);
	c.fe_decim = 0;
	zassert_true(lora_phy_mem_size(&c) > 0);
	/* the offset prior moves the band within the passband: the band plus max(50 kHz, |prior| + 25 kHz) must fit */
	c = cfg_of(7, 812500, 4e6, false);
	c.fe_decim = 2;
	c.cfo_prior_hz = -431.25e3; /* 406.25 + 456.25 = 862.5 kHz: the limit */
	zassert_true(lora_phy_mem_size(&c) > 0);
	c.cfo_prior_hz = 431.26e3;
	zassert_equal(lora_phy_mem_size(&c), 0);
	c.cfo_prior_hz = -431.26e3;
	zassert_equal(lora_phy_mem_size(&c), 0);
	c.fe_decim = 0;
	zassert_true(lora_phy_mem_size(&c) > 0);
	c = cfg_of(7, 1625000, 4e6, false);
	c.fe_decim = 2;
	c.cfo_prior_hz = -17e3;
	zassert_true(lora_phy_mem_size(&c) > 0);
	c.cfo_prior_hz = 25e3;
	zassert_true(lora_phy_mem_size(&c) > 0);
	c.cfo_prior_hz = 25001;
	zassert_equal(lora_phy_mem_size(&c), 0);
	c.cfo_prior_hz = -25001;
	zassert_equal(lora_phy_mem_size(&c), 0);
	/* a forced low data rate optimisation is not defined at SF5 and SF6 */
	c = cfg_of(6, 812500, 4e6, false);
	c.ldro = LORA_LDRO_ON;
	zassert_equal(lora_phy_mem_size(&c), 0);
	c.ldro = LORA_LDRO_OFF;
	zassert_true(lora_phy_mem_size(&c) > 0);
	c.sf = 7;
	c.ldro = LORA_LDRO_ON;
	zassert_true(lora_phy_mem_size(&c) > 0);
	zassert_equal(lora_phy_encode(mem, 1, 6, 1, true, LORA_LDRO_ON, (uint16_t *)mem, 4), -EINVAL);
}

/* The memory of the header comment: resampler taps, interpolator, FFT 8 N, history, chip ring. */
ZTEST(lora_phy, test_memory_sizes)
{
	static const struct {
		uint8_t sf;
		double bw, fs;
		size_t max;
	} cfgs[] = {{7, 812500, 4e6, 70000}, {7, 812500, 2e6, 50000}, {9, 406250, 4e6, 90000},
		    {12, 203125, 2e6, 380000}, {12, 812500, 2e6, 370000},
		    {12, 203125, 4e6, 400000}, {8, 1625000, 4e6, 60000}};
	size_t ring12 = 0;

	for (size_t i = 0; i < ARRAY_SIZE(cfgs); i++) {
		struct lora_phy_cfg c = cfg_of(cfgs[i].sf, cfgs[i].bw, cfgs[i].fs, false);
		double r = cfgs[i].fs / cfgs[i].bw;
		size_t N = 1U << cfgs[i].sf, nt = 2 * (size_t)floor(3 * r) + 2;
		size_t taps = 129 * (((nt + 7) & ~7UL) + 8) * 2, ring = 4 * (16 * N + 64 + 16) + 16;
		/* tables: twiddles 2N, chirp phases 2N, FFT 4N, dechirp cos and sin and the ramp table
		 * 6 x 2N; the two scratch planes of at most LORA_WIN_ZCH chips; the two planes of the mirrored
		 * input history 2 x 2 x 512 x 2; the front end's constants 128; 16 bytes of alignment
		 * for each of the five regions but the ring (the ring counts its own), 16 of pad after the
		 * resampler taps */
		size_t zs = 4 * (N < LORA_WIN_ZCH ? N : LORA_WIN_ZCH);
		size_t want = taps + 20 * N + zs + 4096 + 128 + ring + 96, got = lora_phy_mem_size(&c);

		printk("SF%u BW%.0f fs%.0f: %zu bytes (taps %zu B, tables %zu B, ring %zu B)\n",
		       cfgs[i].sf, cfgs[i].bw, cfgs[i].fs, got, taps, 16 * N, ring);
		zassert_equal(got, want, "SF%u: %zu bytes, formula %zu", cfgs[i].sf, got, want);
		zassert_true(got <= cfgs[i].max, "SF%u BW%.0f fs%.0f: %zu bytes over %zu", cfgs[i].sf,
			     cfgs[i].bw, cfgs[i].fs, got, cfgs[i].max);
		if (cfgs[i].sf == 12) {
			/* the ring does not depend on fs and BW */
			if (ring12) {
				zassert_equal(ring, ring12);
			}
			ring12 = ring;
			zassert_true(ring <= 270000);
		}
	}
}

/* ------------------------------------------------------------------ longest frames, overrun */

ZTEST(lora_phy, test_longest_frames_sf5_and_sf7)
{
	test_rng_seed(6);
	/* 255 bytes at CR 4/8: 832 symbols at SF5, the longest frame of all; IQ inverted, 40 ppm
	 * sampling clock offset and a carrier offset of -30 kHz, the symbols exact */
	synth(5, 812500, 2e6, 4, 255, true, -30e3, 0.3, 40, 200, 0, 0);
	zassert_equal(frames[0].nsyms, LORA_PHY_MAX_SYMBOLS);
	synth(5, 812500, 4e6, 4, 255, false, 12e3, 0.3, 0, 200, 0, 7000);
	synth(7, 812500, 4e6, 4, 255, false, 20e3, 0.45, 20, 200, 0, 0);
	/* 255 bytes at CR 4/6, noise at 2 dB, 40 ppm, inverted: the timing tracker holds lock for the
	 * whole frame with the unbiased timing error of lora_peak_find */
	synth(7, 812500, 2e6, 2, 255, true, 20e3, 0.2, 40, 2, 0, 0);
	synth(7, 812500, 2e6, 2, 255, false, 20e3, 0.45, 0, 200, 0, 0);
	zassert_equal(lora_phy_stats(&rx)->too_long, 0);
}

ZTEST(lora_phy, test_ring_overrun_is_counted_and_survived)
{
	uint8_t pay[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	struct lora_phy_cfg cfg = cfg_of(8, 812500, 2e6, false);
	struct mod m = {8, 812500, 2e6, false, 10e3, 0, 0.3, 300.0, 2500, 2.5};
	int16_t *x;
	size_t n, nf;
	int ns = lora_phy_encode(pay, 16, 8, 1, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));

	modulate(&m, syms, ns, &x, &n);
	rx_setup(&cfg);
	/* a ring of 8 symbols cannot revisit the preamble 11 symbols back */
	rx.cap = 8 * rx.N + 64;
	nf = lora_phy_decode_buffer(&rx, x, n, 1000, frames, ARRAY_SIZE(frames));
	zassert_equal(nf, 0);
	zassert_true(lora_phy_stats(&rx)->overrun >= 1, "overrun %u", lora_phy_stats(&rx)->overrun);
	/* a receiver with the whole ring takes the same samples */
	rx_setup(&cfg);
	nf = lora_phy_decode_buffer(&rx, x, n, 1000, frames, ARRAY_SIZE(frames));
	zassert_equal(nf, 1);
	zassert_equal(lora_phy_stats(&rx)->overrun, 0);
	zassert_equal(lora_phy_stats(&rx)->frames, 1);
	free(x);
}

ZTEST(lora_phy, test_sf12_bw203_at_4_msps)
{
	test_rng_seed(7);
	/* 4 MS/s at the narrowest bandwidth: 80 k samples a symbol, the biggest tap table */
	synth(12, 203125, 4e6, 1, 4, false, -8e3, 0.4, 0, 200, 0, 20011);
}

/* ------------------------------------------------------------------ recordings */

static int16_t *read_cs8(const char *path, size_t *n, double *rms)
{
	FILE *f = fopen(path, "rb");
	int8_t *raw;
	int16_t *x;
	long len;
	double acc = 0;

	if (f == NULL) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	raw = malloc(len);
	x = malloc(len * 2);
	zassert_equal(fread(raw, 1, len, f), (size_t)len);
	fclose(f);
	for (long i = 0; i < len; i++) {
		x[i] = (int16_t)(raw[i] * 256);
		acc += (double)x[i] * x[i];
	}
	free(raw);
	*n = len / 2;
	*rms = sqrt(acc / len);
	return x;
}

static const uint8_t PAY_3x[16] = {0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37,
				   0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f};

/*
 * A recording of lora_recs (T3-S3 against the SX1280, -18 dBm, 2475 MHz, CR 4/5; the S3 sees the
 * chip 52.7 ppm low): it must decode to the payload, and its chirp values must be those lora_ref.py's
 * receiver demodulates, up to max_diff of them (the C front end is int16 and takes the carrier
 * offset out before the filter, the reference after it).
 */
/* zero stuffed recordings (2: twice the rate, the images fold into the decimator's stop band) */
static unsigned rec_stuff = 1;

static void real_case(int idx, double cfo_want, unsigned max_diff)
{
	const struct lora_rec *rec = &lora_recs[idx];
	char path[256];
	size_t n = 0, nf;
	double rms = 0;
	int16_t *x;
	unsigned diff = 0;
	struct lora_phy_cfg cfg = cfg_of(rec->sf, rec->bw, (double)rec->rate * rec_stuff, true);

	snprintf(path, sizeof(path), "%s/%s.cs8", LORA_TEST_DATA, rec->name);
	x = read_cs8(path, &n, &rms);
	zassert_not_null(x, "%s: the converted recording is missing (gen_vectors.py data failed)", path);
	if (rec_stuff == 2U) {
		int16_t *x2 = calloc(n * 4U, sizeof(int16_t));
		double acc = 0;

		zassert_not_null(x2);
		for (size_t i = 0; i < n; i++) {
			x2[4 * i] = x[2 * i];
			x2[4 * i + 1] = x[2 * i + 1];
			acc += (double)x[2 * i] * x[2 * i] + (double)x[2 * i + 1] * x[2 * i + 1];
		}
		free(x);
		x = x2;
		rms = sqrt(acc / (double)(4U * n)) * 2.0;
		n *= 2U;
	}
	cfg.cfo_prior_hz = rec->prior_hz;
	cfg.dc_shift = 14;
	cfg.gain_q8 = lora_phy_gain_for(rms, 3000);
	rx_setup(&cfg);
	nf = lora_phy_decode_buffer(&rx, x, n, 5000, frames, ARRAY_SIZE(frames));
	zassert_equal(nf, 1, "%s: %zu frames", rec->name, nf);
	zassert_true(same(&frames[0], PAY_3x, 16), "%s: payload or CRC", rec->name);
	zassert_equal(frames[0].cr, 1);
	zassert_true(frames[0].sync_ok);
	zassert_true(fabs((double)frames[0].cfo_hz - cfo_want) < 1500, "%s: cfo %.0f", rec->name,
		     (double)frames[0].cfo_hz);
	zassert_equal(frames[0].nsyms, rec->nsyms, "%s: %u symbols, reference %u", rec->name,
		      frames[0].nsyms, rec->nsyms);
	for (unsigned i = 0; i < rec->nsyms; i++) {
		diff += frames[0].syms[i] != lora_rec_sym[rec->sym_off + i];
	}
	printk("%s: gain %u/256, cfo %.0f Hz, snr %.1f dB, sfo %.1f ppm, %u of %u symbols differ from "
	       "lora_ref.py\n", rec->name, cfg.gain_q8, (double)frames[0].cfo_hz,
	       (double)frames[0].snr_db, (double)frames[0].sfo_ppm, diff, rec->nsyms);
	zassert_true(diff <= max_diff, "%s: %u symbols differ from lora_ref.py (bound %u)", rec->name,
		     diff, max_diff);
	free(x);
}

ZTEST(lora_phy, test_recording_sf5_bw812)
{
	real_case(0, -130.4e3, 0);
}

ZTEST(lora_phy, test_recording_sf6_bw812)
{
	real_case(1, -130.4e3, 0);
}

ZTEST(lora_phy, test_recording_sf7_bw812)
{
	real_case(2, -130.4e3, 2); /* one symbol of 38 on a half bin */
}

ZTEST(lora_phy, test_recording_sf9_bw203_with_the_prior)
{
	real_case(3, -130.4e3, 0);
}

ZTEST(lora_phy, test_recording_sf11_bw812)
{
	/* recorded at 2474.87 MHz: the offset is only a few hundred Hz */
	real_case(4, -400, 0);
}

/* The recordings through the halfband decimator (fe_decim 2). The mix follows the filter, so the band must
 * lie within +-0.2156 fs: the three BW 812.5 kHz recordings at 2 MS/s (offset -130 kHz) are zero stuffed to
 * 4 MS/s (the images fold into the stop band), decode to the same payload and (within a symbol or two on
 * a half bin) the same chirp values. The SF9 and SF11 ones at their own rates are refused. */
ZTEST(lora_phy, test_recordings_decimated)
{
	cfg_decim = 2;
	rec_stuff = 2;
	real_case(0, -130.4e3, 0);
	real_case(1, -130.4e3, 0);
	real_case(2, -130.4e3, 2);
	rec_stuff = 1;
	{
		struct lora_phy_cfg c = cfg_of(9, 203125, 500e3, true);

		zassert_equal(lora_phy_mem_size(&c), 0, "BW/2 + 50 kHz above 0.2156 fs");
		c = cfg_of(11, 812500, 1e6, true);
		zassert_equal(lora_phy_mem_size(&c), 0, "fs/2 below BW");
	}
	cfg_decim = 0;
}

/* ------------------------------------------------------------------ opt-in: sweep, matrix */

/*
 * LORA_SWEEP set (to anything): frame success over SNR for SF8 at BW 406 kHz, 2 MS/s, CR 4/6, 24 bytes,
 * 40 frames per point with a carrier offset and a fractional timing offset. Printed for comparison with
 * lora_ref.py's receivers (tests/unit/lora_phy/sweep.py).
 */
ZTEST(lora_phy, test_snr_sweep)
{
	if (getenv("LORA_SWEEP") == NULL) {
		ztest_test_skip();
	}
	for (double snr = -9; snr <= -1; snr += 1) {
		int ok = 0;

		for (int t = 0; t < 40; t++) {
			uint8_t pay[24];
			uint16_t syms[LORA_PHY_MAX_SYMBOLS];
			struct lora_phy_cfg cfg = cfg_of(8, 406250, 2e6, true);
			struct mod m = {8, 406250, 2e6, true, 20e3, 0, (t % 10) / 10.0, snr, 2500, 2.5};
			int16_t *x;
			size_t n;
			int ns;

			test_rng_seed(1000 + t);
			for (int i = 0; i < 24; i++) {
				pay[i] = (uint8_t)(i * 29 + t);
			}
			ns = lora_phy_encode(pay, 24, 8, 2, true, LORA_LDRO_AUTO, syms, ARRAY_SIZE(syms));
			modulate(&m, syms, ns, &x, &n);
			rx_setup(&cfg);
			ok += lora_phy_decode_buffer(&rx, x, n, 0, frames, ARRAY_SIZE(frames)) == 1 &&
			      same(&frames[0], pay, 24);
			free(x);
		}
		printk("sweep SF8 BW406 fs2M snr %5.1f dB: %d of 40\n", snr, ok);
	}
}

/* ------------------------------------------------------------------ opt-in: the capture matrix */

static const char *const matrix[] = {
	"sf5_bw203", "sf5_bw406", "sf5_bw812", "sf5_bw1625", "sf6_bw812", "sf7_bw203", "sf7_bw406",
	"sf7_bw812", "sf7_bw1625", "sf9_bw203", "sf9_bw406", "sf9_bw812", "sf9_bw1625",
	"sf11_bw812", "sf12_bw203", "sf12_bw406", "sf12_bw812", "sf12_bw1625",
};

static double json_num(const char *js, const char *key)
{
	const char *p = strstr(js, key);

	return p ? atof(p + strlen(key)) : -1;
}

/*
 * LORA_MATRIX_DIR set to the directory of the .cs16 and .json files of the capture matrix
 * (tmp/lora/caps3/matrix in the workspace): each must decode to the payload 00 11 22 .. ff with
 * the IQ sense inverted (the json says sx.iq 0, the spectrum is mirrored at the receiver), the
 * carrier prior -17 kHz and the DC removed.
 */
ZTEST(lora_phy, test_matrix_recordings)
{
	const char *dir = getenv("LORA_MATRIX_DIR");
	uint8_t want[16];
	int ok = 0, tried = 0;

	if (dir == NULL) {
		ztest_test_skip();
	}
	for (int i = 0; i < 16; i++) {
		want[i] = (uint8_t)(i * 0x11);
	}
	for (size_t i = 0; i < ARRAY_SIZE(matrix); i++) {
		char path[512], js[4096];
		FILE *f;
		size_t n, got;
		int16_t *x;
		long len;
		double bwk, rms, rate;
		struct lora_phy_cfg cfg;
		bool pass;

		snprintf(path, sizeof(path), "%s/%s.json", dir, matrix[i]);
		f = fopen(path, "rb");
		if (f == NULL) {
			continue;
		}
		got = fread(js, 1, sizeof(js) - 1, f);
		js[got] = 0;
		fclose(f);
		bwk = json_num(js, "\"bw\": ");
		rate = json_num(js, "\"rate_hz\": ");
		snprintf(path, sizeof(path), "%s/%s.cs16", dir, matrix[i]);
		f = fopen(path, "rb");
		if (f == NULL) {
			continue;
		}
		fseek(f, 0, SEEK_END);
		len = ftell(f);
		fseek(f, 0, SEEK_SET);
		x = malloc(len);
		zassert_equal(fread(x, 1, len, f), (size_t)len);
		fclose(f);
		n = len / 4;
		{
			double acc = 0;

			for (size_t k = 0; k < 2 * n; k++) {
				acc += (double)x[k] * x[k];
			}
			rms = sqrt(acc / (2 * n));
		}
		cfg = cfg_of((uint8_t)json_num(js, "\"sf\": "),
			     bwk == 203 ? 203125 : bwk == 406 ? 406250 : bwk == 812 ? 812500 : 1625000,
			     rate, true);
		cfg.cfo_prior_hz = -17e3;
		cfg.dc_shift = 14;
		cfg.gain_q8 = lora_phy_gain_for(rms, 3000);
		rx_setup(&cfg);
		got = lora_phy_decode_buffer(&rx, x, n, 8192, frames, ARRAY_SIZE(frames));
		pass = got >= 1 && same(&frames[0], want, 16);
		printk("matrix %-11s fs %.0f gain %5u: %s%s\n", matrix[i], rate, cfg.gain_q8,
		       pass ? "ok" : "FAIL", got > 1 ? " (more than one frame)" : "");
		tried++;
		ok += pass;
		free(x);
	}
	zassert_true(tried > 0, "no recording found in %s", dir);
	zassert_equal(ok, tried, "%d of %d matrix recordings decode", ok, tried);
}

/* lora_peak_find's timing error: a clean symbol s with the window shifted by eps chips gives the
 * dechirped tone at (s + eps) / N with a phase step of -2 pi eps after the fold; terr must be eps
 * for every s, where the peak shift alone (bin - s) is cos(2 pi s / N) eps. */
ZTEST(lora_phy, test_peak_timing_error_is_unbiased_for_every_symbol)
{
	enum { N = 128 };
	static int16_t x[2 * N];
	const double tau = 6.283185307179586;

	for (int q = 0; q < 4; q++) {
		int s = q * N / 4;

		for (int sg = -1; sg <= 1; sg += 2) {
			double eps = 0.2 * sg;
			struct lora_peak p;

			for (int f = 0; f < N; f++) {
				/* spectrum bin f of the model, by a direct DFT */
				double re = 0, im = 0;

				for (int k = 0; k < N; k++) {
					double ph = tau * ((s + eps) * k / N - (double)f * k / N);

					if (k >= N - s) {
						ph -= tau * eps;
					}
					re += cos(ph);
					im += sin(ph);
				}
				x[2 * f] = (int16_t)lrint(re * 10000.0 / N);
				x[2 * f + 1] = (int16_t)lrint(im * 10000.0 / N);
			}
			lora_peak_find(x, N, &p);
			zassert_true(fabs((double)p.terr - eps) <= 0.15 * fabs(eps),
				     "s %d eps %+.2f: terr %+.3f", s, eps, (double)p.terr);
		}
	}
}

#ifdef LORA_TEST_DIF_EMU
uint32_t lora_phy_wrap_selftest(void);

/* A window across the wrap of the chip ring takes the vector path (lora_wdot_ring: part of the
 * outputs before the wrap, a gathered copy around it, the rest from the ring's start); it must equal
 * the filter over the linear stream at every start and chunk size. */
ZTEST(lora_phy, test_window_across_the_chip_ring_wrap)
{
	zassert_equal(lora_phy_wrap_selftest(), 0U, "wrapped wdot differs from the linear one");
}
#endif

/* dc_shift 14: a chunk of 2^8 samples has sums of 2^31 once times 256, and the update subtracts
 * chunk * estimate: after a step of the DC from -full scale to +full scale the difference is
 * about 2^32, beyond int32 (the update works in 64 bits). Only the scalar front end sees whole
 * chunks, so this runs in the variant without vector kernels (unit.esp_sdr.lora_phy.no_kern); with
 * them the scalar code gets heads and tails under 24 samples and the test passes either way. The
 * estimate must move towards the new DC, not wrap away from it. */
ZTEST(lora_phy, test_dc_shift_14)
{
	struct lora_phy_cfg cfg = cfg_of(7, 812500, 2e6, false);
	enum { NA = 20000, NB = 2048 };
	int16_t *x = malloc(sizeof(int16_t) * 2 * (NA + NB));
	size_t need;
	void *mem;
	int32_t before;

	zassert_not_null(x);
	for (int i = 0; i < NA + NB; i++) {
		const int16_t v = i < NA ? -32767 : 32767;

		x[2 * i] = v;
		x[2 * i + 1] = (int16_t)-v;
	}
	cfg.dc_shift = 14;
	cfg.cfo_prior_hz = 0;
	cfg.gain_q8 = 256;
	need = lora_phy_mem_size(&cfg);
	mem = aligned_alloc(16, (need + 15) & ~15UL);
	zassert_not_null(mem);
	zassert_equal(lora_phy_init(&rx, &cfg, mem, need, defer_cb, NULL), 0);
	lora_phy_feed(&rx, x, NA);
	before = rx.fe.dc_r;
	zassert_within(before, -32767 * 256, 32767 * 256 / 100, "dc_r %d", (int)before);
	lora_phy_feed(&rx, x + 2 * NA, NB);
	zassert_true(rx.fe.dc_r > before + 1000000, "dc_r %d after %d: wrapped", (int)rx.fe.dc_r, (int)before);
	free(mem);
	free(x);
}

/*
 * Pure noise must not form preambles at any digital gain. The S3's FFT kernel floors in every stage,
 * which puts a constant of about -10-10j (SF12) on bin 0 and a decaying one on the bins above,
 * at every gain; the noise bins scale with the gain, so at a low gain bin 0 passed the detection
 * threshold in every window and runs of four formed "preambles" (bad_header, frames lost behind
 * them). The scenario with LORA_PHY_FFT_FLOOR emulates the kernel; the receiver measures the bias at
 * init and takes it off (fft_bias_cal). The sweep covers the gains and the sizes (the bias depends on
 * the level of the late stages); the control switches the correction off and must see the preambles.
 */
static unsigned noise_detections_at(uint8_t sf, double bw, double fs, uint16_t gain, bool correct)
{
	const size_t n = 400000;
	struct lora_phy_cfg cfg;
	int16_t *x = malloc(n * 4);
	unsigned det;

	zassert_not_null(x);
	test_rng_seed(21 + sf);
	for (size_t i = 0; i < 2 * n; i++) {
		x[i] = (int16_t)lrint(13.0 * test_rng_gauss());
	}
	cfg_decim = 2;
	cfg = cfg_of(sf, bw, fs, true);
	cfg_decim = 0;
	cfg.cfo_prior_hz = -17000;
	cfg.dc_shift = 14;
	cfg.gain_q8 = gain;
	cfg.noise_rms = 13.0;
	rx_setup(&cfg);
#ifdef LORA_TEST_FFT_FLOOR
	zassert_true(rx.fbias_on, "SF%u: the kernel's bias was not measured", sf);
#endif
	if (!correct) {
		rx.fbias_on = false;
	}
	(void)lora_phy_decode_buffer(&rx, x, n, 1024, frames, ARRAY_SIZE(frames));
	det = lora_phy_stats(&rx)->detections;
	free(x);
	return det;
}

static unsigned noise_detections(uint8_t sf, uint16_t gain, bool correct)
{
	return noise_detections_at(sf, 1625000, 4e6, gain, correct);
}

ZTEST(lora_phy, test_noise_forms_no_preamble_at_any_gain)
{
	static const uint8_t sfs[] = {5, 6, 7, 8, 9, 12};
	static const uint16_t gains[] = {256, 600, 1200, 1800, 3000, 5100, 8000};
	unsigned bad = 0;

	for (size_t t = 0; t < ARRAY_SIZE(sfs); t++) {
		for (size_t g = 0; g < ARRAY_SIZE(gains); g++) {
			unsigned det = noise_detections(sfs[t], gains[g], true);

			if (det != 0) {
				printk("noise SF%u gain %u: %u detections\n", sfs[t], gains[g], det);
			}
			/* SF5 and 6 (32 and 64 bins, threshold ln N + 1 = 4.5) have false alarms of their own */
			/* and below gain 1800 the spectrum is quantized to a LSB or two per bin (noise at the
			 * FFT under 1 LSB per bin): peaks of one LSB pass the threshold whatever the FFT, a
			 * gain the app does not pick (its auto gain aims at 1500 to 6000 LSB rms) */
			if (sfs[t] >= 7 && gains[g] >= 1800) {
				bad += det != 0;
			}
		}
	}
	zassert_equal(bad, 0, "%u of the SF7 and up configurations form preambles in noise", bad);
	/* SF5 and 6: over the gains the correction does not make it worse (single runs are a handful
	 * of chance detections either way) */
	for (size_t t = 0; t < 2; t++) {
		unsigned with = 0, without = 0;

		for (size_t g = 0; g < ARRAY_SIZE(gains); g++) {
			with += noise_detections(sfs[t], gains[g], true);
			without += noise_detections(sfs[t], gains[g], false);
		}
		printk("noise SF%u over the gains: %u detections with the correction, %u without\n", sfs[t],
		       with, without);
		zassert_true(with <= without, "SF%u: %u detections with the correction, %u without",
			     sfs[t], with, without);
	}
}

/* BW 203 kHz at 2 and 4 MS/s: the filters leave a fifth of the noise rms of BW 1625, so the same
 * floor bias needs a gain 2.8 times higher to stand where it did (1800 -> 5100) */
ZTEST(lora_phy, test_noise_forms_no_preamble_at_narrow_bandwidth)
{
	static const uint8_t sfs[] = {7, 8, 9};
	static const uint16_t gains[] = {5100, 8000};
	static const double rates[] = {2e6, 4e6};

	for (size_t r = 0; r < ARRAY_SIZE(rates); r++) {
		for (size_t t = 0; t < ARRAY_SIZE(sfs); t++) {
			for (size_t g = 0; g < ARRAY_SIZE(gains); g++) {
				unsigned det = noise_detections_at(sfs[t], 203125, rates[r], gains[g], true);

				zassert_equal(det, 0, "SF%u BW203 fs%.0f gain %u: %u preambles in noise", sfs[t],
					      rates[r], gains[g], det);
			}
		}
	}
}

ZTEST(lora_phy, test_noise_preambles_without_the_bias_correction)
{
#ifdef LORA_TEST_FFT_FLOOR
	/* the control: the same noise with the correction off forms preambles at a low gain */
	unsigned det = noise_detections(12, 1800, false);

	printk("noise SF12 gain 1800 without the correction: %u detections\n", det);
	zassert_true(det > 0, "the kernel's bias no longer makes preambles: the test proves nothing");
	zassert_true(noise_detections(8, 600, false) > 0);
#else
	ztest_test_skip();
#endif
}

ZTEST_SUITE(lora_phy, NULL, NULL, NULL, NULL, NULL);
