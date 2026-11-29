/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit test of the esp_sdr 802.15.4 driver's signal processing
 * (lib/ieee802154/ieee154_dsp.h) end to end: frame -> DAC words at 40 MS/s
 * -> channel (resampling to 16 MS/s, delay, CFO, DC, noise, 10-bit receive
 * words) -> -fs/4 mix and decimation (the burst FIR, the ring's boxcar of
 * 4, or a plain pick-every-4th) -> PHY. Runs on native_sim.
 *
 * Besides the pass/fail cases, this file also holds the decimator sweep table
 * (test_decimator_table), opt-in with IEEE154_TABLES (see doc/dev/testing.md): the
 * decoded fraction over SNR through the three decimators. The case is skipped
 * unless the variable is set; with it, test_cfo_estimator_accuracy also prints
 * its estimates.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <esp_sdr/ieee154_phy.h>
#include <multiapp/stage.h>
#include <test_rng.h>
#include <ieee154_dsp.h>

#define AMP          300.0
#define FRAMES       60  /* pass/fail cases: fewer than the table's, still exact at these margins */
#define TABLE_FRAMES 200 /* per point of the decimator table */

static ieee154_dsp_tmpl_t tmpl;
static struct ieee154_dsp_tx tx = {.tmpl = (const ieee154_dsp_tmpl_t *)&tmpl};

#define RNG_SEED 88172645463325252ULL

static uint8_t expect[IEEE154_PHY_PSDU_MAX];
static uint8_t expect_len;
static int got;

static void cb(const uint8_t *p, uint8_t len, int lqi, void *user)
{
	ARG_UNUSED(lqi);
	ARG_UNUSED(user);
	if (len == expect_len && memcmp(p, expect, len) == 0) {
		got++;
	}
}

static int16_t s10(uint32_t v)
{
	return (int16_t)((int32_t)(v << 22) >> 22);
}

static uint32_t rx_word(double i, double q)
{
	long ri = lrint(i), rq = lrint(q);

	ri = ri > 511 ? 511 : (ri < -512 ? -512 : ri);
	rq = rq > 511 ? 511 : (rq < -512 ? -512 : rq);
	/* Receive words: I in bits 19:10, Q in bits 9:0 (esp_sdr_rx_i/q). */
	return (((uint32_t)ri & 0x3ffU) << 10) | ((uint32_t)rq & 0x3ffU);
}

/* The ring's ESP_SDR_RING_DECIM_BOX4 (esp_sdr_ring.c), grid aligned. */
static size_t box4(const uint32_t *w, size_t n, int16_t *out)
{
	size_t outs = n / 4U;

	for (size_t k = 0; k < outs; k++) {
		const uint32_t *x = &w[4 * k];
		int32_t ai = esp_sdr_rx_i(x[0]) + esp_sdr_rx_q(x[1]) - esp_sdr_rx_i(x[2]) -
			     esp_sdr_rx_q(x[3]);
		int32_t aq = esp_sdr_rx_q(x[0]) - esp_sdr_rx_i(x[1]) - esp_sdr_rx_q(x[2]) +
			     esp_sdr_rx_i(x[3]);

		out[2 * k] = (int16_t)(ai * 4);
		out[2 * k + 1] = (int16_t)(aq * 4);
	}
	return outs;
}

/* Every 4th pair: the channel, 4 MHz above the LO, aliases to 0 Hz; no filter at all. */
static size_t pick4(const uint32_t *w, size_t n, int16_t *out)
{
	size_t outs = n / 4U;

	for (size_t k = 0; k < outs; k++) {
		out[2 * k] = (int16_t)(esp_sdr_rx_i(w[4 * k]) * 16);
		out[2 * k + 1] = (int16_t)(esp_sdr_rx_q(w[4 * k]) * 16);
	}
	return outs;
}

/*
 * Fraction of frames decoded, out of the given number, at snr_db with carrier offset cfo_hz,
 * through decimator dec (0 the burst FIR, 1 box4, 2 pick4).
 */
static double run(int dec, double snr_db, double cfo_hz, int frames)
{
	static uint32_t dac[(6 + 127) * 64 * 20 + 40];
	static uint32_t words[(6 + 127) * 64 * 8 + 4096];
	static int16_t iq[2 * ((6 + 127) * 64 * 2 + 1024)];
	double sigma = AMP / sqrt(2 * pow(10, snr_db / 10));
	int ok = 0;

	for (int f = 0; f < frames; f++) {
		uint8_t psdu[IEEE154_PHY_PSDU_MAX];
		int plen = 3 + (int)(test_rng_u32() % 123);
		uint64_t n40;
		size_t lead = 200 + test_rng_u32() % 64, n16, nout;
		double ph = test_rng_uniform() * ESP_SDR_TAU;

		for (int i = 0; i < plen; i++) {
			psdu[i] = (uint8_t)test_rng_u32();
		}
		expect_len = (uint8_t)ieee154_phy_append_fcs(psdu, (size_t)plen);
		memcpy(expect, psdu, expect_len);
		ieee154_dsp_tx_build(&tx, psdu, expect_len);
		n40 = ieee154_dsp_tx_samples(&tx);
		/* In two calls, as the DAC stream fills block by block. */
		ieee154_dsp_tx_gen(&tx, dac, 0, 777);
		ieee154_dsp_tx_gen(&tx, dac + 777, 777, (uint32_t)n40 - 777);

		n16 = (size_t)(n40 * 2 / 5) + lead + 400;
		for (size_t m = 0; m < n16; m++) {
			double vi = 0, vq = 0, th, ri, rq;

			if (m >= lead) {
				double tt = (double)(m - lead) * 2.5, fr;
				size_t a = (size_t)tt;

				fr = tt - (double)a;
				if (a + 1 < n40) {
					vi = s10(dac[a]) * (1 - fr) + s10(dac[a + 1]) * fr;
					vq = s10(dac[a] >> 10) * (1 - fr) +
					     s10(dac[a + 1] >> 10) * fr;
				}
			}
			th = ph + ESP_SDR_TAU * cfo_hz * (double)m / 16e6;
			ri = vi * cos(th) - vq * sin(th) + sigma * test_rng_gauss() + 20;
			rq = vi * sin(th) + vq * cos(th) + sigma * test_rng_gauss() - 15;
			words[m] = rx_word(ri, rq);
		}
		nout = dec == 0 ? ieee154_dsp_mix_decimate(words, n16, iq, 1)
				: dec == 1 ? box4(words, n16, iq) : pick4(words, n16, iq);
		got = 0;
		ieee154_phy_rx_reset();
		ieee154_phy_rx_block(iq, nout);
		ok += got == 1;
	}
	return (double)ok / frames;
}

/* IEEE154_TABLES enables the tables when set to anything. */
static bool tables_enabled(void)
{
	return getenv("IEEE154_TABLES") != NULL;
}

static void *suite_setup(void)
{
	ieee154_phy_init();
	ieee154_dsp_tmpl_init(&tmpl, (float)AMP, false);
	ieee154_phy_set_rx_cb(cb, NULL);
	return NULL;
}

static ieee154_dsp_tx_gen_fn_t gold_gen;
static void lib_gen(void *user, uint32_t *dst, uint64_t index, uint32_t n);

static void before_each(void *fixture)
{
	ARG_UNUSED(fixture);
	test_rng_seed(RNG_SEED);
	ieee154_phy_rx_reset();
	gold_gen = lib_gen;
}

ZTEST_SUITE(ieee154_dsp, NULL, suite_setup, before_each, NULL, NULL);

/*
 * Comfortable margins: every point is 3 dB or more above the SNR at which its decimator first
 * reads 1.000 in test_decimator_table.
 */
ZTEST(ieee154_dsp, test_decodes_at_operating_points)
{
	static const char *const name[] = {"fir", "box4", "pick"};
	static const struct {
		int dec;
		double snr, cfo;
	} pts[] = {
		{0, 3, 0}, {1, 3, 0}, {0, 6, 100e3}, {1, 6, 100e3}, {0, 40, 0}, {1, 40, 0},
		{2, 9, 0}, {2, 12, 100e3}, {2, 40, 0},
	};

	ARRAY_FOR_EACH(pts, k) {
		double r = run(pts[k].dec, pts[k].snr, pts[k].cfo, FRAMES);

		zassert_equal(r, 1.0, "%s snr %.0f dB cfo %.0f Hz: %.3f decoded, expected 1.0",
			      name[pts[k].dec], pts[k].snr, pts[k].cfo, r);
	}
}

/*
 * The sweep table, opt-in with IEEE154_TABLES: the decoded fraction over SNR through each
 * decimator. Every column must read 1.000 from 2 dB above the SNR where it first does (-2, 0 and
 * 6 dB for fir, box4 and pick).
 */
ZTEST(ieee154_dsp, test_decimator_table)
{
	/* Per decimator, as run() numbers them (fir, box4, pick): the SNR from which all decode. */
	static const int all_from_db[] = {0, 2, 8};
	int bad = 0;

	if (!tables_enabled()) {
		ztest_test_skip();
	}

	printk("decoded fraction, %d frames/point, SNR over 16 MHz\n", TABLE_FRAMES);
	for (int snr = -6; snr <= 10; snr += 2) {
		double r[ARRAY_SIZE(all_from_db)];

		/*
		 * Pick, box4, fir, one statement each: the three runs share one RNG stream, so
		 * their order decides the numbers, and an argument list would leave it to the
		 * compiler.
		 */
		r[2] = run(2, snr, 0, TABLE_FRAMES);
		r[1] = run(1, snr, 0, TABLE_FRAMES);
		r[0] = run(0, snr, 0, TABLE_FRAMES);
		printk("%4d dB: fir %.3f  box4 %.3f  pick %.3f\n", snr, r[0], r[1], r[2]);

		ARRAY_FOR_EACH(r, d) {
			if (snr >= all_from_db[d] && r[d] < 1.0) {
				bad++;
			}
		}
	}
	/* Asserted only now, so that a failing run shows the whole table. */
	zassert_equal(bad, 0,
		      "%d points below 1.000 (fir from %d dB, box4 from %d dB, pick from %d dB)",
		      bad, all_from_db[0], all_from_db[1], all_from_db[2]);
}

/* ieee154_dsp_cfo() and ieee154_dsp_freq() through the FIR chain, at 30 dB SNR. */
ZTEST(ieee154_dsp, test_cfo_estimator_accuracy)
{
	static uint32_t dac[(6 + 127) * 64 * 20 + 40];
	static uint32_t words[(6 + 127) * 64 * 8 + 4096];
	static int16_t iq[2 * ((6 + 127) * 64 * 2 + 1024)];
	static const double offs[] = {0, 40e3, -120e3, 250e3, -350e3, 500e3, -700e3};
	double sigma = AMP / sqrt(2 * pow(10, 30.0 / 10));
	uint8_t psdu[IEEE154_PHY_PSDU_MAX];

	for (int i = 0; i < 100; i++) {
		psdu[i] = (uint8_t)test_rng_u32();
	}
	ieee154_dsp_tx_build(&tx, psdu, (uint8_t)ieee154_phy_append_fcs(psdu, 100));
	ieee154_dsp_tx_gen(&tx, dac, 0, (uint32_t)ieee154_dsp_tx_samples(&tx));
	ARRAY_FOR_EACH(offs, o) {
		size_t n16 = (size_t)(ieee154_dsp_tx_samples(&tx) * 2 / 5), nout, used;
		float p, f, fc;

		for (size_t m = 0; m < n16; m++) {
			double tt = (double)m * 2.5, fr, vi, vq, th;
			size_t a = (size_t)tt;

			fr = tt - (double)a;
			vi = s10(dac[a]) * (1 - fr) + s10(dac[a + 1]) * fr;
			vq = s10(dac[a] >> 10) * (1 - fr) + s10(dac[a + 1] >> 10) * fr;
			/* Sender's carrier feedthrough: 20 % at the channel centre (+4 MHz). */
			vi += 0.2 * AMP * cos(ESP_SDR_TAU * 4e6 * (double)m / 16e6 + 0.3);
			vq += 0.2 * AMP * sin(ESP_SDR_TAU * 4e6 * (double)m / 16e6 + 0.3);
			th = ESP_SDR_TAU * offs[o] * (double)m / 16e6;
			words[m] = rx_word(vi * cos(th) - vq * sin(th) + sigma * test_rng_gauss(),
					   vi * sin(th) + vq * cos(th) + sigma * test_rng_gauss());
		}
		nout = ieee154_dsp_mix_decimate(words, n16, iq, 1);
		f = ieee154_dsp_cfo(iq, nout, &p, &used);
		fc = ieee154_dsp_freq(iq, nout);

		if (tables_enabled()) {
			printk("cfo %8.0f Hz: estimated %8.0f Hz (%zu samples), coarse %8.0f Hz\n",
			       offs[o], (double)f, used, (double)fc);
		}
		/* The fine estimate wraps at +-500 kHz. */
		if (fabs(offs[o]) < 450e3) {
			zassert_true(fabs((double)f - offs[o]) <= 10e3,
				     "fine cfo at %.0f Hz: estimated %.0f Hz", offs[o], (double)f);
		}
		zassert_true(fabs((double)fc - offs[o]) <= 30e3 + 0.1 * fabs(offs[o]),
			     "coarse cfo at %.0f Hz: estimated %.0f Hz", offs[o], (double)fc);
	}
}

/* The decimator as it was, tap by tap with the mix in a switch: the reference. */
static size_t mix_decimate_ref(const uint32_t *w, size_t n, int16_t *out, int32_t qsign)
{
	const int16_t *h = ieee154_dsp_taps;
	size_t outs = IEEE154_DSP_DECIM_OUT(n);

	for (size_t k = 0; k < outs; k++) {
		const uint32_t *x = &w[IEEE154_DSP_DECIM * k];
		int32_t ai = 0, aq = 0;

		for (size_t t = 0; t < IEEE154_DSP_NTAPS; t++) {
			int32_t i = esp_sdr_rx_i(x[t]), q = esp_sdr_rx_q(x[t]);

			switch (t & 3U) {
			case 0:
				ai += h[t] * i;
				aq += h[t] * q;
				break;
			case 1:
				ai += h[t] * q;
				aq -= h[t] * i;
				break;
			case 2:
				ai -= h[t] * i;
				aq -= h[t] * q;
				break;
			default:
				ai -= h[t] * q;
				aq += h[t] * i;
				break;
			}
		}
		out[2 * k] = (int16_t)(ai >> 10);
		out[2 * k + 1] = (int16_t)(qsign * (aq >> 10));
	}
	return outs;
}

/*
 * The in-place premix and the symmetric taps give the tap-by-tap result exactly, for any word
 * (the bits above the samples are the receiver's state: random here too), any length, both signs.
 */
ZTEST(ieee154_dsp, test_mix_decimate_bit_exact)
{
	static const size_t lens[] = {27, 28, 30, 31, 101, 1024, 1027, 4099};
	static uint32_t raw[4099], work[4099];
	static int16_t got[2 * 1024], want[2 * 1024];

	for (size_t l = 0; l < ARRAY_SIZE(lens); l++) {
		for (int s = -1; s <= 1; s += 2) {
			const size_t n = lens[l];
			size_t ng, nw;

			for (size_t m = 0; m < n; m++) {
				raw[m] = test_rng_u32();
				work[m] = raw[m];
			}
			nw = mix_decimate_ref(raw, n, want, s);
			ng = ieee154_dsp_mix_decimate(work, n, got, s);
			zassert_equal(ng, nw, "%zu words: %zu outputs, want %zu", n, ng, nw);
			for (size_t k = 0; k < 2U * nw; k++) {
				zassert_equal(got[k], want[k], "%zu words, qsign %d: output %zu is %d, want %d",
					      n, s, k / 2U, got[k], want[k]);
			}
		}
	}
}

/* ------------------------------------------------------- golden words */

/*
 * ieee154_dsp_tx_gen() as it was before the shift register and vector copy rewrite, kept
 * verbatim (and its own chip lookup) as the reference: the words of any (index, n) must be equal.
 */
static int ref_chip(const struct ieee154_dsp_tx *t, uint32_t n)
{
	if (n >= t->nchips) {
		return 0;
	}
	return 1 + (int)((t->chips[n / 32U] >> (31U - n % 32U)) & 1U);
}

static void ref_tx_gen(const struct ieee154_dsp_tx *t, uint32_t *dst, uint64_t index, uint32_t n)
{
	uint32_t s = (uint32_t)(index / IEEE154_DSP_SLOT);
	uint32_t o = (uint32_t)(index % IEEE154_DSP_SLOT);
	int prv = s == 0U ? 0 : ref_chip(t, s - 1U);

	while (n > 0U) {
		int cur = ref_chip(t, s);
		const uint32_t *src = (*t->tmpl)[s & 1U][cur][prv];

		if (o == 0U && n >= IEEE154_DSP_SLOT) {
			for (uint32_t k = 0; k < IEEE154_DSP_SLOT; k += 4U) {
				uint32_t w0 = src[k], w1 = src[k + 1U], w2 = src[k + 2U],
					 w3 = src[k + 3U];

				dst[k] = w0;
				dst[k + 1U] = w1;
				dst[k + 2U] = w2;
				dst[k + 3U] = w3;
			}
			dst += IEEE154_DSP_SLOT;
			n -= IEEE154_DSP_SLOT;
		} else {
			uint32_t cnt = n < IEEE154_DSP_SLOT - o ? n : IEEE154_DSP_SLOT - o;

			for (uint32_t k = 0; k < cnt; k++) {
				dst[k] = src[o + k];
			}
			dst += cnt;
			n -= cnt;
			o = 0;
		}
		prv = cur;
		s++;
	}
}

/* The library's generator, as the stage tx_gen's type has it (the user argument is the frame). */
static void lib_gen(void *user, uint32_t *dst, uint64_t index, uint32_t n)
{
	ieee154_dsp_tx_gen(user, dst, index, n);
}

#define GOLD_MAX_WORDS ((6U + IEEE154_PHY_PSDU_MAX + 2U) * 64U * IEEE154_DSP_SLOT)
#define GOLD_PAD       8U
#define GOLD_SENTINEL  0xdeadbeefU

static uint32_t gold_ref[GOLD_MAX_WORDS + 2U * GOLD_PAD];
static uint32_t gold_new[GOLD_MAX_WORDS + 2U * GOLD_PAD];

/*
 * Both generators write samples [index, index + n) at buffer offset off (words, so any
 * alignment): the words and the sentinels around them must be equal.
 */
static void gold_compare(uint64_t index, uint32_t n, uint32_t off, const char *what)
{
	const uint32_t total = n + 2U * GOLD_PAD;

	zassert_true(total <= ARRAY_SIZE(gold_ref), "buffer");
	for (uint32_t k = 0; k < total; k++) {
		gold_ref[k] = GOLD_SENTINEL;
		gold_new[k] = GOLD_SENTINEL;
	}
	ref_tx_gen(&tx, &gold_ref[GOLD_PAD + off], index, n);
	gold_gen(&tx, &gold_new[GOLD_PAD + off], index, n);
	for (uint32_t k = 0; k < total; k++) {
		zassert_equal(gold_new[k], gold_ref[k],
			      "%s: index %llu n %u off %u nchips %u: word %u is %08x, want %08x", what,
			      (unsigned long long)index, n, off, tx.nchips, k, gold_new[k],
			      gold_ref[k]);
	}
}

static void gold_build_random(uint8_t len)
{
	uint8_t psdu[IEEE154_PHY_PSDU_MAX];

	for (uint32_t i = 0; i < len; i++) {
		psdu[i] = (uint8_t)test_rng_u32();
	}
	ieee154_dsp_tx_build(&tx, psdu, len);
}

/* Random frames of every PSDU length 1..127: whole, and cut at random points. */
static void golden_random_frames(void)
{
	for (uint32_t len = 1; len <= IEEE154_PHY_PSDU_MAX; len++) {
		gold_build_random((uint8_t)len);
		const uint32_t total = (uint32_t)ieee154_dsp_tx_samples(&tx);

		gold_compare(0, total, 0, "whole");
		/* Past the end: all zero words. */
		gold_compare(0, total + 3U * IEEE154_DSP_SLOT + 1U, 0, "past end");
		gold_compare((uint64_t)total - 1U, 1U + IEEE154_DSP_SLOT, 1, "tail");
		gold_compare((uint64_t)total + 7U, 90U, 0, "beyond");
		for (int c = 0; c < 6; c++) {
			uint32_t pos = test_rng_u32() % (total + 1U);
			uint32_t n = 1U + test_rng_u32() % 1500U;

			gold_compare(pos, n, test_rng_u32() % 4U, "chunk");
		}
	}
}

/* Walk the whole frame in random chunk sizes (1 to 450 words, odd sizes among them). */
static void golden_chunk_walk(void)
{
	static const uint8_t lens[] = {1, 2, 5, 31, 32, 33, 64, 100, 126, 127};

	ARRAY_FOR_EACH(lens, l) {
		gold_build_random(lens[l]);
		const uint32_t total = (uint32_t)ieee154_dsp_tx_samples(&tx);

		for (int pass = 0; pass < 3; pass++) {
			uint32_t pos = 0;

			while (pos < total + 60U) {
				uint32_t n = pass == 0 ? 400U : 1U + test_rng_u32() % 450U;

				if (pass == 1 && (test_rng_u32() & 1U)) {
					/* Whole slots and groups of 4, off alignment. */
					n = IEEE154_DSP_SLOT * (1U + test_rng_u32() % 20U) +
					    (test_rng_u32() % 4U);
				}
				gold_compare(pos, n, test_rng_u32() % 4U, "walk");
				pos += n;
			}
		}
	}
}

/*
 * ACKs (5 byte PSDU, random sequence number and frame pending bit, the FCS appended): whole,
 * split at 777 as the decode test does, and the ring's variable part from slot 416 on.
 */
static void golden_ack(void)
{
	const uint32_t first = 416U * IEEE154_DSP_SLOT;

	for (int i = 0; i < 300; i++) {
		uint8_t ack[5] = {(uint8_t)(0x02U | ((i & 1) ? 0x10U : 0U)), 0x00U,
				  (uint8_t)(i < 256 ? i : test_rng_u32())};

		(void)ieee154_phy_append_fcs(ack, 3U);
		ieee154_dsp_tx_build(&tx, ack, sizeof(ack));
		const uint32_t total = (uint32_t)ieee154_dsp_tx_samples(&tx);

		gold_compare(0, total, 0, "ack");
		gold_compare(0, 777U, 0, "ack head");
		gold_compare(777U, total - 777U, 0, "ack rest");
		gold_compare(first, total - first, 0, "ack from 416");
		gold_compare(first, 400U, 1, "ack slice");
		gold_compare(first + 400U, 400U, 0, "ack slice 2");
		/* The whole tail in the ring's 400 word slices, then odd ones. */
		for (uint32_t pos = first; pos < total; pos += 400U) {
			gold_compare(pos, MIN(400U, total - pos), 0, "ack slices");
		}
	}
}

ZTEST(ieee154_dsp, test_golden_words_random_frames)
{
	golden_random_frames();
}

ZTEST(ieee154_dsp, test_golden_words_chunk_walk)
{
	golden_chunk_walk();
}

ZTEST(ieee154_dsp, test_golden_words_ack)
{
	golden_ack();
}

/* ------------------------------------------------- the hot-swap kernels */

/*
 * tests/bench/wpan/kernels, linked in: the driver's stage tx_gen (lib/ieee802154/ieee154_esp_sdr.c) can run
 * tx_gen_ref in place of its built-in generator, and tx_gen_alt, which is wrong on purpose. Both are
 * called through the descriptors they export, as the host does.
 */
extern const struct multiapp_kernel_desc multiapp_kernel_ref, multiapp_kernel_alt;

ZTEST(ieee154_dsp, test_kernel_descriptors_name_the_stage)
{
	const struct multiapp_kernel_desc *const k[] = {&multiapp_kernel_ref, &multiapp_kernel_alt};

	ARRAY_FOR_EACH(k, i) {
		zassert_equal(k[i]->magic, MULTIAPP_KERNEL_MAGIC);
		zassert_str_equal(k[i]->stage, "tx_gen");
		/* The spelling the driver's stage declares (MULTIAPP_STAGE_DEFINE(tx_gen, <this>, ...)). */
		zassert_str_equal(k[i]->sig_text, "ieee154_dsp_tx_gen_fn_t");
		zassert_not_null(k[i]->fn);
	}
	zassert_not_equal(multiapp_kernel_ref.fn, multiapp_kernel_alt.fn);
}

/* The kernel as the stage runs it: the same words as the library's generator for any frame and chunk. */
ZTEST(ieee154_dsp, test_kernel_ref_golden_words_random_frames)
{
	gold_gen = multiapp_kernel_ref.fn;
	golden_random_frames();
}

ZTEST(ieee154_dsp, test_kernel_ref_golden_words_chunk_walk)
{
	gold_gen = multiapp_kernel_ref.fn;
	golden_chunk_walk();
}

ZTEST(ieee154_dsp, test_kernel_ref_golden_words_ack)
{
	gold_gen = multiapp_kernel_ref.fn;
	golden_ack();
}

/* The kernel's words against the library's directly, the compare "wpan bench ack" makes on the board. */
ZTEST(ieee154_dsp, test_kernel_ref_equals_library_generator)
{
	static uint32_t lib[GOLD_MAX_WORDS], ker[GOLD_MAX_WORDS];
	const ieee154_dsp_tx_gen_fn_t fn = multiapp_kernel_ref.fn;

	for (int i = 0; i < 40; i++) {
		uint8_t ack[5] = {0x02, 0x00, (uint8_t)i};

		(void)ieee154_phy_append_fcs(ack, 3U);
		ieee154_dsp_tx_build(&tx, ack, sizeof(ack));
		const uint32_t total = (uint32_t)ieee154_dsp_tx_samples(&tx);

		ieee154_dsp_tx_gen(&tx, lib, 0, total);
		fn(&tx, ker, 0, total);
		zassert_mem_equal(ker, lib, 4U * total, "ack %d", i);
	}
	gold_build_random(IEEE154_PHY_PSDU_MAX);
	const uint32_t total = (uint32_t)ieee154_dsp_tx_samples(&tx);

	ieee154_dsp_tx_gen(&tx, lib, 0, total);
	fn(&tx, ker, 0, total);
	zassert_mem_equal(ker, lib, 4U * total, "longest frame");
}

/*
 * tx_gen_alt: the library's words with chip 500 inverted, and nothing else: the oracle sees a number
 * of words that differ (the two slots the chip is in, at most 2 x 20), and the rest is the same.
 */
ZTEST(ieee154_dsp, test_kernel_alt_inverts_one_chip)
{
	static uint32_t lib[GOLD_MAX_WORDS], ker[GOLD_MAX_WORDS], flip[GOLD_MAX_WORDS];
	const ieee154_dsp_tx_gen_fn_t fn = multiapp_kernel_alt.fn;
	static const uint8_t lens[] = {3, 5, 6, 40, 127};

	ARRAY_FOR_EACH(lens, l) {
		gold_build_random(lens[l]);
		const uint32_t total = (uint32_t)ieee154_dsp_tx_samples(&tx);
		struct ieee154_dsp_tx inv = tx;
		uint32_t differ = 0, first = UINT32_MAX, last = 0;

		inv.chips[500U / 32U] ^= 1U << (31U - 500U % 32U);
		ieee154_dsp_tx_gen(&tx, lib, 0, total);
		ieee154_dsp_tx_gen(&inv, flip, 0, total);
		fn(&tx, ker, 0, total);
		/* The same as the library's generator on a frame with that one chip the other way. */
		zassert_mem_equal(ker, flip, 4U * total, "len %u", lens[l]);
		for (uint32_t k = 0; k < total; k++) {
			if (ker[k] != lib[k]) {
				differ++;
				first = MIN(first, k);
				last = k;
			}
		}
		zassert_between_inclusive(differ, 1U, 2U * IEEE154_DSP_SLOT, "len %u: %u words differ",
					  lens[l], differ);
		zassert_true(first >= 500U * IEEE154_DSP_SLOT && last < 502U * IEEE154_DSP_SLOT,
			     "len %u: words differ from %u to %u", lens[l], first, last);
	}
}

/* Chunks that cut the two slots anywhere give the same words as the whole frame in one call. */
ZTEST(ieee154_dsp, test_kernel_alt_chunks_agree_with_the_whole_frame)
{
	static uint32_t whole[GOLD_MAX_WORDS], part[GOLD_MAX_WORDS];
	const ieee154_dsp_tx_gen_fn_t fn = multiapp_kernel_alt.fn;

	gold_build_random(60);
	const uint32_t total = (uint32_t)ieee154_dsp_tx_samples(&tx);

	fn(&tx, whole, 0, total);
	for (uint32_t chunk = 1; chunk < 3U * IEEE154_DSP_SLOT; chunk += 7U) {
		for (uint32_t pos = 0; pos < total; pos += chunk) {
			fn(&tx, &part[pos], pos, MIN(chunk, total - pos));
		}
		zassert_mem_equal(part, whole, 4U * total, "chunk %u", chunk);
	}
}
