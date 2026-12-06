/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit test of lib/lora/lora_tx.c on native_sim:
 * - the samples against lora_ref.modulate() (vectors.h, gen_vectors.py): phase and amplitude
 * - the frames through the host receiver lora_phy (every SF of the list, every bandwidth, both
 *   spectrum polarities, with a carrier offset): payload, CRC and header
 * - the output does not depend on the chunk size of lora_tx_render()
 * - the configuration checks and the sample count
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <esp_sdr/lora_phy.h>
#include <esp_sdr/lora_tx.h>

#include "vectors.h"

#define TAU 6.283185307179586

static struct lora_tx_state tx_state;
static struct lora_phy rx;
static struct lora_phy_frame frames[4];

static struct esp_sdr_iq16 *render_frame(const struct lora_tx_cfg *cfg, const uint8_t *payload,
					 size_t len, size_t chunk, size_t *count_out)
{
	int total = lora_tx_init(&tx_state, cfg, payload, len);
	struct esp_sdr_iq16 *samples;
	size_t done = 0;

	zassert_true(total > 0, "init: %d", total);
	samples = malloc((size_t)total * sizeof(*samples));
	zassert_not_null(samples);
	while (done < (size_t)total) {
		size_t want = (size_t)total - done < chunk ? (size_t)total - done : chunk;
		size_t got = lora_tx_render(&tx_state, samples + done, want);

		zassert_equal(got, want, "short render at %zu", done);
		done += got;
	}
	zassert_equal(lora_tx_render(&tx_state, samples, 16), 0, "samples after the end");
	*count_out = (size_t)total;
	return samples;
}

/* ------------------------------------------------------------------ against lora_ref.py */

static struct lora_tx_cfg cfg_of_case(const struct txv_case *vec)
{
	struct lora_tx_cfg cfg;

	lora_tx_cfg_defaults(&cfg);
	cfg.sf = vec->sf;
	cfg.cr = vec->cr;
	cfg.bw_hz = vec->bw;
	cfg.fs_hz = vec->fs;
	cfg.iq_invert = vec->inverted;
	cfg.if_hz = vec->if_hz;
	cfg.cfo_hz = vec->cfo_hz;
	cfg.amp = TXV_AMP;
	return cfg;
}

static void payload_fill(uint8_t *payload, uint8_t sf, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		payload[i] = (uint8_t)(i * 29 + sf * 7 + 5);
	}
}

ZTEST(lora_tx, test_samples_match_the_reference)
{
	for (size_t c = 0; c < ARRAY_SIZE(txv_cases); c++) {
		const struct txv_case *vec = &txv_cases[c];
		struct lora_tx_cfg cfg = cfg_of_case(vec);
		uint8_t payload[8];
		struct esp_sdr_iq16 *samples;
		size_t count, points = 0;
		double square_sum = 0, worst_cycles = 0, worst_amp = 0;

		payload_fill(payload, vec->sf, vec->len);
		samples = render_frame(&cfg, payload, vec->len, 4096, &count);
		zassert_equal(count, vec->count, "case %zu: %zu samples, the reference has %u", c, count,
			      vec->count);
		for (size_t k = 0; k * vec->stride < count; k++, points++) {
			const struct esp_sdr_iq16 *mine = &samples[k * vec->stride];
			const int16_t *ref = &txv_samples[2 * (vec->offset + k)];
			double phase_diff = atan2((double)mine->q * ref[0] - (double)mine->i * ref[1],
						  (double)mine->i * ref[0] + (double)mine->q * ref[1]);
			double amp_error = hypot(mine->i, mine->q) - TXV_AMP;

			square_sum += phase_diff * phase_diff;
			worst_cycles = fmax(worst_cycles, fabs(phase_diff) / TAU);
			worst_amp = fmax(worst_amp, fabs(amp_error));
		}
		printk("case %zu: %zu points, phase rms %.6f worst %.6f cycles, amplitude off by %.2f\n", c,
		       points, sqrt(square_sum / points) / TAU, worst_cycles, worst_amp);
		zassert_true(sqrt(square_sum / points) / TAU < 0.0005, "case %zu: phase rms %.5f cycles",
			     c, sqrt(square_sum / points) / TAU);
		zassert_true(worst_cycles < 0.001, "case %zu: worst phase %.5f cycles", c, worst_cycles);
		zassert_true(worst_amp < 3.0, "case %zu: amplitude off by %.2f", c, worst_amp);
		free(samples);
	}
}

/* ------------------------------------------------------------------ chunking */

static void chunk_independent(uint8_t sf, uint32_t bw, uint32_t fs, bool inverted)
{
	struct lora_tx_cfg cfg;
	uint8_t payload[5] = {1, 2, 3, 4, 250};
	size_t count_a, count_b, count_c;
	struct esp_sdr_iq16 *by_one, *by_big, *by_odd;

	lora_tx_cfg_defaults(&cfg);
	cfg.sf = sf;
	cfg.bw_hz = bw;
	cfg.fs_hz = fs;
	cfg.iq_invert = inverted;
	cfg.if_hz = 123456;
	cfg.cfo_hz = -777;
	by_one = render_frame(&cfg, payload, sizeof(payload), 1, &count_a);
	by_big = render_frame(&cfg, payload, sizeof(payload), 4096, &count_b);
	by_odd = render_frame(&cfg, payload, sizeof(payload), 997, &count_c);
	zassert_equal(count_a, count_b);
	zassert_equal(count_a, count_c);
	zassert_equal(memcmp(by_one, by_big, count_a * sizeof(*by_one)), 0, "SF%u: 1 vs 4096", sf);
	zassert_equal(memcmp(by_one, by_odd, count_a * sizeof(*by_one)), 0, "SF%u: 1 vs 997", sf);
	free(by_one);
	free(by_big);
	free(by_odd);
}

ZTEST(lora_tx, test_output_does_not_depend_on_the_chunk_size)
{
	chunk_independent(5, 1625000, 8000000, false);
	chunk_independent(7, 812500, 8000000, true);
	chunk_independent(9, 406250, 4000000, false);
}

/* ------------------------------------------------------------------ loopback */

static void *rx_mem;

static void loopback_at(uint8_t sf, uint32_t bw, bool inverted, double cfo_hz, uint32_t fs, int32_t if_hz)
{
	uint8_t payload[11], got[LORA_PHY_MAX_PAYLOAD];
	struct lora_phy_cfg rx_cfg = {.sf = sf, .bw_hz = bw, .fs_hz = fs, .sync_word = 0x12,
				      .iq_inverted = inverted, .gain_q8 = 256,
				      .cfo_prior_hz = (double)if_hz};
	struct lora_tx_cfg cfg;
	struct esp_sdr_iq16 *samples;
	int16_t *padded;
	size_t count, lead = (size_t)(2.5 * (1 << sf) * fs / bw), need;

	lora_tx_cfg_defaults(&cfg);
	cfg.sf = sf;
	cfg.bw_hz = bw;
	cfg.fs_hz = fs;
	cfg.iq_invert = inverted;
	cfg.if_hz = if_hz;
	cfg.cfo_hz = (int32_t)cfo_hz;
	cfg.amp = 4000;
	cfg.cr = 1 + sf % 4;
	for (size_t i = 0; i < sizeof(payload); i++) {
		payload[i] = (uint8_t)(i * 41 + sf);
	}
	memcpy(got, payload, sizeof(payload));
	samples = render_frame(&cfg, payload, sizeof(payload), 4096, &count);
	padded = calloc(2 * (count + 2 * lead), sizeof(int16_t));
	zassert_not_null(padded);
	memcpy(padded + 2 * lead, samples, count * sizeof(*samples));
	need = lora_phy_mem_size(&rx_cfg);
	zassert_true(need > 0);
	free(rx_mem);
	rx_mem = aligned_alloc(16, (need + 15) & ~15UL);
	zassert_not_null(rx_mem);
	zassert_equal(lora_phy_init(&rx, &rx_cfg, rx_mem, need, NULL, NULL), 0);
	zassert_equal(lora_phy_decode_buffer(&rx, padded, count + 2 * lead, 4096, frames,
					     ARRAY_SIZE(frames)), 1, "SF%u BW%u inv %d: no frame", sf, bw,
		      inverted);
	zassert_equal(frames[0].len, sizeof(payload));
	zassert_equal(memcmp(frames[0].payload, payload, sizeof(payload)), 0, "SF%u BW%u: payload", sf, bw);
	zassert_true(frames[0].crc_present && frames[0].crc_ok, "SF%u BW%u: crc", sf, bw);
	zassert_equal(frames[0].cr, cfg.cr);
	zassert_equal(frames[0].sf, sf);
	zassert_true(frames[0].sync_ok);
	zassert_true(fabs((double)frames[0].cfo_hz - (cfo_hz + if_hz)) < 0.01 * bw, "cfo %.0f want %.0f",
		     (double)frames[0].cfo_hz, cfo_hz + if_hz);
	free(samples);
	free(padded);
}

static void loopback(uint8_t sf, uint32_t bw, bool inverted, double cfo_hz)
{
	loopback_at(sf, bw, inverted, cfo_hz, 4000000, 0);
}

/* The device's settings: 5 MS/s, the carrier at an IF of 1.0 or 1.4 MHz, a small offset on top; the
 * receiver mixes the IF back down through cfo_prior_hz. */
ZTEST(lora_tx, test_frames_decode_at_the_device_rate_and_if)
{
	static const struct {
		uint8_t sf;
		uint32_t bw;
	} modes[] = {{7, 812500}, {12, 812500}, {7, 203125}};
	static const int32_t ifs[] = {1000000, 1400000};

	for (size_t m = 0; m < ARRAY_SIZE(modes); m++) {
		for (size_t i = 0; i < ARRAY_SIZE(ifs); i++) {
			for (int inverted = 0; inverted < 2; inverted++) {
				/* -53500 Hz is 0.26 BW at 203125: the receiver does not find the frame, so -12000 there */
				loopback_at(modes[m].sf, modes[m].bw, inverted, modes[m].bw < 400000 ? -12000 : -53500, 5000000, ifs[i]);
			}
		}
	}
}

ZTEST(lora_tx, test_frames_decode_in_the_host_receiver)
{
	static const uint32_t bandwidths[] = {203125, 406250, 812500, 1625000};
	static const uint8_t factors[] = {5, 7, 9, 12};

	for (size_t f = 0; f < ARRAY_SIZE(factors); f++) {
		for (size_t b = 0; b < ARRAY_SIZE(bandwidths); b++) {
			for (int inverted = 0; inverted < 2; inverted++) {
				loopback(factors[f], bandwidths[b], inverted, bandwidths[b] / 16.0 *
					 (inverted ? -1 : 1));
			}
		}
	}
}

/* ------------------------------------------------------------------ checks */

ZTEST(lora_tx, test_config_checks_and_sample_count)
{
	struct lora_tx_cfg cfg;
	uint8_t payload[4] = {1, 2, 3, 4}, big[LORA_PHY_MAX_PAYLOAD + 1] = {0};
	uint64_t chips;
	int total;

	lora_tx_cfg_defaults(&cfg);
	total = lora_tx_init(&tx_state, &cfg, payload, sizeof(payload));
	/* SF7 4/5 with CRC and 4 bytes: 8 preamble + 4.25 + 8 + 8 symbols of 128 chips, 812500 Hz at 4 MS/s */
	zassert_true(total > 0);
	chips = (8 + 4 + lora_phy_symbol_count(4, 7, 1, true, LORA_LDRO_AUTO)) * 128 + 32;
	zassert_equal(total, (int)((chips * 4000000ULL + 812499) / 812500), "count %d", total);
	cfg.sf = 4;
	zassert_equal(lora_tx_init(&tx_state, &cfg, payload, 4), -EINVAL);
	cfg.sf = 13;
	zassert_equal(lora_tx_init(&tx_state, &cfg, payload, 4), -EINVAL);
	lora_tx_cfg_defaults(&cfg);
	cfg.if_hz = 1500000;
	zassert_equal(lora_tx_init(&tx_state, &cfg, payload, 4), -EINVAL, "band edge");
	cfg.if_hz = 1400000 - 812500 / 2 - 1;
	zassert_true(lora_tx_init(&tx_state, &cfg, payload, 4) > 0);
	lora_tx_cfg_defaults(&cfg);
	cfg.fs_hz = 800000;
	zassert_equal(lora_tx_init(&tx_state, &cfg, payload, 4), -EINVAL, "fs below the bandwidth");
	lora_tx_cfg_defaults(&cfg);
	zassert_equal(lora_tx_init(&tx_state, &cfg, big, sizeof(big)), -EMSGSIZE);
	cfg.amp = 0;
	zassert_equal(lora_tx_init(&tx_state, &cfg, payload, 4), -EINVAL);
	lora_tx_cfg_defaults(&cfg);
	cfg.preamble = 0;
	zassert_equal(lora_tx_init(&tx_state, &cfg, payload, 4), -EINVAL);
}

ZTEST_SUITE(lora_tx, NULL, NULL, NULL, NULL, NULL);
