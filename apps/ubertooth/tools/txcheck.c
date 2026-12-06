/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host cross-check of the Ubertooth transmit and spectrum analyser math, with the
 * reference receiver and ideal model of the unit test (tests/unit/ubertooth_tx/src/txref.h).
 *
 *   txcheck mod [-d dev_hz] [-i if_hz] [-n bits] [-r ramp] [-e hold] [-s seed] [-o words.txt]
 *       Random burst through the modulator: bit errors of the discriminator receiver, weakest
 *       symbol, error vector against the ideal GFSK, envelope, spectrum occupancy and mask,
 *       carrier placement. -o writes the DAC words (hex, one per line).
 *   txcheck adv <mac aa:bb:cc:dd:ee:ff> <channel mhz> [adv data hex]
 *       The BTLE_SLAVE packet: PDU, CRC and the air bytes, decoded with upstream's receive path.
 *   txcheck tables
 *       The constant tables of gfsk_mod.c and ubt_specan.c as C source, from libm.
 *   txcheck specan [retune_us] [capture_us]
 *       Plans for typical ranges and the sweep rate table.
 *
 * Build, from this directory:
 *   cc -O2 -I../src -I../../../lib/bluetooth_le -I../../../include -o txcheck txcheck.c ../src/gfsk_mod.c ../src/ubt_tx.c ../src/ubt_specan.c \
 *      ../../../lib/bluetooth_le/bluetooth_le.c -lm
 */

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfsk_mod.h"
#include "ubt_specan.h"
#include "ubt_tx.h"
#include "bluetooth_le.h"
#include "../../../tests/unit/ubertooth_tx/src/txref.h"

#define NFFT (1U << 17)

static uint32_t rng_state = 0x2545f491U;

static uint32_t rnd(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

static struct gfsk_lut lut;
static struct gfsk_tab tab;
static struct gfsk_mod mod;
static uint32_t words[NFFT];
static double freq[NFFT], symmean[NFFT / 40U], phase[NFFT], re[NFFT], im[NFFT], psd[NFFT];

static const char *arg_of(int argc, char **argv, const char *flag, const char *def)
{
	for (int i = 2; i + 1 < argc; i++) {
		if (strcmp(argv[i], flag) == 0) {
			return argv[i + 1];
		}
	}
	return def;
}

static uint8_t burst_bits[4096];

/* Slice the modulated burst's symbol means; returns the bit errors. */
static unsigned int check_symbols(unsigned int nbits, long dev_hz)
{
	unsigned int errors = 0;
	double weakest = 1e12;

	for (unsigned int symbol = 0; symbol < nbits; symbol++) {
		errors += (symmean[symbol] > 0) != (txref_bit(burst_bits, symbol, 0) != 0);
		weakest = fabs(symmean[symbol]) < weakest ? fabs(symmean[symbol]) : weakest;
	}
	printf("receiver: %u bit errors of %u, weakest symbol %.0f Hz (%.0f %% of the deviation)\n",
	       errors, nbits, weakest, 100.0 * weakest / (double)dev_hz);
	return errors;
}

/* The error vector and the envelope of the words against the ideal GFSK, between the ramps. */
static void print_error_vector(const struct txref_burst *ref_burst, long dev_hz, long if_hz, unsigned int ramp,
			       uint32_t total)
{
	double err_power = 0, sig = 0, env_min = 1e9, env_max = 0;

	txref_phase(ref_burst, (double)dev_hz, (double)if_hz, 0.5, total, phase);
	for (unsigned int sample = ramp; sample < total - ramp; sample++) {
		double angle = 2.0 * (ESP_SDR_TAU / 2.0) * phase[sample];
		double err_i = txref_i(words[sample]) - GFSK_MOD_AMP * cos(angle),
		       err_q = txref_q(words[sample]) - GFSK_MOD_AMP * sin(angle);
		double radius = hypot(txref_i(words[sample]), txref_q(words[sample]));

		err_power += err_i * err_i + err_q * err_q;
		sig += (double)GFSK_MOD_AMP * GFSK_MOD_AMP;
		env_min = radius < env_min ? radius : env_min;
		env_max = radius > env_max ? radius : env_max;
	}
	printf("error vector against the ideal GFSK: %.1f dB (%.2f %% rms); envelope %.1f to %.1f "
	       "of %d (%.2f %% p-p)\n",
	       10.0 * log10(err_power / sig), 100.0 * sqrt(err_power / sig), env_min, env_max, GFSK_MOD_AMP,
	       100.0 * (env_max - env_min) / GFSK_MOD_AMP);
}

static void print_spectrum(uint32_t total, long if_hz)
{
	double all;

	txref_psd(words, total, NFFT, re, im, psd);
	all = txref_band(psd, NFFT, -20e6, 20e6);
	printf("power within +-0.5 MHz of the carrier %.2f %%, +-0.6 MHz %.2f %%, +-1 MHz %.3f "
	       "%%\n",
	       100.0 * txref_band(psd, NFFT, (double)if_hz - 0.5e6, (double)if_hz + 0.5e6) / all,
	       100.0 * txref_band(psd, NFFT, (double)if_hz - 0.6e6, (double)if_hz + 0.6e6) / all,
	       100.0 * txref_band(psd, NFFT, (double)if_hz - 1e6, (double)if_hz + 1e6) / all);
	printf("1 MHz bands, dBc to the total power:\n  offset MHz    below     above\n");
	for (double off = 1.0; off <= 12.0; off += off < 4.0 ? 0.5 : 2.0) {
		double below = txref_band(psd, NFFT, (double)if_hz - off * 1e6 - 0.5e6,
					  (double)if_hz - off * 1e6 + 0.5e6);
		double above = txref_band(psd, NFFT, (double)if_hz + off * 1e6 - 0.5e6,
					  (double)if_hz + off * 1e6 + 0.5e6);

		printf("  %8.1f  %8.1f  %8.1f\n", off, 10.0 * log10(below / all), 10.0 * log10(above / all));
	}
	{
		double image = txref_band(psd, NFFT, -(double)if_hz - 1e6, -(double)if_hz + 1e6);

		printf("mirror image at -IF: %.1f dBc\n", 10.0 * log10(image / all));
	}
}

static int dump_words(const char *path, uint32_t total)
{
	FILE *file = fopen(path, "w");

	if (file == NULL) {
		perror(path);
		return 1;
	}
	for (uint32_t sample = 0; sample < total; sample++) {
		fprintf(file, "%05x\n", words[sample]);
	}
	fclose(file);
	return 0;
}

static int cmd_mod(int argc, char **argv)
{
	long dev_hz = atol(arg_of(argc, argv, "-d", "250000"));
	long if_hz = atol(arg_of(argc, argv, "-i", "4000000"));
	unsigned int nbits = (unsigned int)atoi(arg_of(argc, argv, "-n", "1500"));
	unsigned int ramp = (unsigned int)atoi(arg_of(argc, argv, "-r", "120"));
	int hold = atoi(arg_of(argc, argv, "-e", "0"));
	const char *out = arg_of(argc, argv, "-o", NULL);
	struct gfsk_burst burst = {.kind = GFSK_BURST,
				   .bits = burst_bits,
				   .nbits = nbits,
				   .end = hold ? GFSK_END_HOLD : GFSK_END_CENTRE,
				   .lead = 4,
				   .trail = 4,
				   .ramp = (uint16_t)ramp};
	struct txref_burst ref_burst;
	uint32_t total;
	unsigned int errors;

	rng_state ^= (uint32_t)atoi(arg_of(argc, argv, "-s", "0")) * 2654435761U;
	if (nbits == 0U || nbits > 4096U * 8U - 8U || (nbits + 8U) * 40U > NFFT) {
		fprintf(stderr, "bits: 1 to %u\n", NFFT / 40U - 8U);
		return 2;
	}
	for (unsigned int i = 0; i < sizeof(burst_bits); i++) {
		burst_bits[i] = (uint8_t)(rnd() >> 11);
	}
	gfsk_lut_init(&lut, GFSK_MOD_AMP, false);
	gfsk_tab_init(&tab, (int32_t)dev_hz, (int32_t)if_hz);
	total = gfsk_mod_start(&mod, &tab, &lut, &burst);
	gfsk_mod_gen(&mod, words, 0, total);
	ref_burst = (struct txref_burst){
		.bits = burst_bits, .nbits = nbits, .lead = 4, .trail = 4, .hold = hold};

	printf("burst: %u bits, %u samples (%.1f us), dev %ld Hz, IF %ld Hz, LUT %u bits (%zu "
	       "bytes), tab %zu bytes\n",
	       nbits, total, total / 40.0, dev_hz, if_hz, GFSK_LUT_BITS, sizeof(lut), sizeof(tab));

	txref_freq(words, total, freq);
	txref_dump(freq, 4U * 40U, nbits, (double)if_hz, symmean);
	errors = check_symbols(nbits, dev_hz);
	print_error_vector(&ref_burst, dev_hz, if_hz, ramp, total);
	print_spectrum(total, if_hz);
	if (out != NULL && dump_words(out, total) != 0) {
		return 1;
	}
	return errors != 0U;
}

static int parse_hex(const char *text, uint8_t *out, unsigned int max)
{
	unsigned int count = 0;

	for (; text[0] != '\0' && text[1] != '\0' && count < max; text += 2) {
		unsigned int byte_value;

		if (sscanf(text, "%2x", &byte_value) != 1) {
			return -1;
		}
		out[count++] = (uint8_t)byte_value;
	}
	return (int)count;
}

static int cmd_adv(int argc, char **argv)
{
	uint8_t mac[6], adv[UBT_TX_ADV_DATA_MAX + 1U] = {0x02, 0x01, 0x05};
	unsigned int advlen = 3, parsed[6];
	struct ubt_tx_pkt pkt;
	uint8_t air_bytes[64], pdu[40];
	int count;

	if (argc < 4 || sscanf(argv[2], "%2x:%2x:%2x:%2x:%2x:%2x", &parsed[0], &parsed[1], &parsed[2], &parsed[3],
			       &parsed[4], &parsed[5]) != 6) {
		fprintf(stderr,
			"usage: txcheck adv aa:bb:cc:dd:ee:ff channel_mhz [adv data hex]\n");
		return 2;
	}
	for (int i = 0; i < 6; i++) {
		mac[i] = (uint8_t)parsed[i];
	}
	if (argc > 4) {
		count = parse_hex(argv[4], adv, sizeof(adv));
		if (count < 0) {
			fprintf(stderr, "bad adv data\n");
			return 2;
		}
		advlen = (unsigned int)count;
	}
	count = ubt_tx_build_adv(&pkt, mac, adv, advlen, (uint16_t)atoi(argv[3]),
			     UBT_TX_ADV_CRC_INIT_REV);
	if (count < 0) {
		fprintf(stderr, "ubt_tx_build_adv: %d\n", count);
		return 1;
	}
	count = ubt_tx_adv_pdu(pdu, mac, adv, advlen, false);
	printf("channel %u MHz = index %u, %u bits (%u us), deviation %d Hz\n", pkt.channel_mhz,
	       ubt_tx_adv_index(pkt.channel_mhz), pkt.nbits, pkt.nbits, pkt.dev_hz);
	printf("PDU    :");
	for (int i = 0; i < count; i++) {
		printf(" %02x", pdu[i]);
	}
	printf("\nair    :");
	for (unsigned int i = 0; i < pkt.nbits / 8U; i++) {
		printf(" %02x", pkt.bits[i]);
	}
	printf("\n(preamble, access address d6 be 89 8e, whitened PDU, whitened CRC; every byte "
	       "sent low bit first)\n");
	/* the receive path of a sniffer built from upstream code */
	memset(air_bytes, 0, sizeof(air_bytes));
	for (unsigned int i = 0; i < 8U * (unsigned int)(count + 3); i++) {
		if (txref_bit(pkt.bits, 40U + i, 0)) {
			air_bytes[i / 8U] |= (uint8_t)(0x80U >> (i % 8U));
		}
	}
	le_dewhiten(air_bytes, (unsigned int)count + 3U, pkt.channel_mhz);
	{
		uint32_t crc = btle_crcgen_lut(UBT_TX_ADV_CRC_INIT_REV, air_bytes, count);

		printf("le_dewhiten() + btle_crcgen_lut(): PDU %s, CRC %02x %02x %02x %s\n",
		       memcmp(air_bytes, pdu, (size_t)count) == 0 ? "matches" : "DIFFERS", air_bytes[count], air_bytes[count + 1],
		       air_bytes[count + 2],
		       (air_bytes[count] == (uint8_t)crc && air_bytes[count + 1] == (uint8_t)(crc >> 8) &&
			air_bytes[count + 2] == (uint8_t)(crc >> 16))
			       ? "ok"
			       : "BAD");
	}
	return 0;
}

static void print_table(const char *name, const long *values, unsigned int count, unsigned int per_line)
{
	printf("/* %s */\n", name);
	for (unsigned int i = 0; i < count; i++) {
		printf("%ld,%s", values[i], (i % per_line == per_line - 1U || i == count - 1U) ? "\n" : " ");
	}
}

static int cmd_tables(void)
{
	static long values[257];
	double pulse_lo, pulse_hi;

	pulse_lo = txref_pulse(-1.5, 0.5);
	pulse_hi = txref_pulse(1.5, 0.5);
	for (unsigned int j = 0; j <= 120U; j++) {
		values[j] = lround(32768.0 * (txref_pulse(j / 40.0 - 1.5, 0.5) - pulse_lo) / (pulse_hi - pulse_lo));
	}
	print_table(
		"gfsk_mod.c gauss: integrated Gaussian pulse, BT 0.5, Q15, 3 symbols x 40 points",
		values, 121, 13);
	for (unsigned int i = 0; i <= 256U; i++) {
		values[i] = lround(32768.0 * sin((ESP_SDR_TAU / 2.0) / 2 * i / 256.0));
	}
	print_table("gfsk_mod.c qsin: 32768 sin(pi/2 i/256)", values, 257, 13);
	for (unsigned int bin = 0; bin <= 128U; bin++) {
		values[bin] = lround(32768.0 * 0.5 * (1.0 - cos(2.0 * (ESP_SDR_TAU / 2.0) * bin / 256.0)));
	}
	print_table("ubt_specan.c hann: periodic Hann, Q15, half", values, 129, 15);
	for (unsigned int i = 0; i <= 32U; i++) {
		values[i] = lround(65536.0 * log2(1.0 + i / 32.0));
	}
	print_table("ubt_specan.c log2_tab", values, 33, 11);
	for (unsigned int i = 0; i < 128U; i++) {
		unsigned int reversed = 0;

		for (unsigned int bit = 0; bit < 7U; bit++) {
			reversed |= ((i >> bit) & 1U) << (6U - bit);
		}
		values[2U * i] = lround(32767.0 * cos(2.0 * (ESP_SDR_TAU / 2.0) * reversed / 256.0));
		values[2U * i + 1U] = lround(32767.0 * sin(2.0 * (ESP_SDR_TAU / 2.0) * reversed / 256.0));
	}
	print_table("ubt_specan.c ubt_specan_w256 (esp-dsp layout: cos, sin, bit reversed)", values, 256,
		    13);
	return 0;
}

static int cmd_specan(int argc, char **argv)
{
	struct ubt_specan_model model = {.retune_us = (uint32_t)(argc > 2 ? atoi(argv[2]) : 3500),
				     .capture_us = (uint32_t)(argc > 3 ? atoi(argv[3]) : 205),
				     .decode_us = 22,
				     .fft_us = 16,
				     .accum_us = 11,
				     .sweep_us = 150};
	const unsigned int ranges[][2] = {
		{2402, 2480}, {2400, 2483}, {2412, 2432}, {2440, 2440}, {2049, 3072}};
	struct ubt_specan_plan plan;

	printf("placements (usable +-%u MHz, skip +-%u):\n", UBT_SPECAN_SPAN_MHZ,
	       UBT_SPECAN_EXCL_MHZ - 1U);
	for (unsigned int range_index = 0; range_index < sizeof(ranges) / sizeof(ranges[0]); range_index++) {
		int ret = ubt_specan_plan(&plan, (uint16_t)ranges[range_index][0], (uint16_t)ranges[range_index][1], NULL);

		printf("  %u..%u: ", ranges[range_index][0], ranges[range_index][1]);
		if (ret != 0) {
			printf("error %d\n", ret);
			continue;
		}
		printf("%u LO:", plan.n_lo);
		for (unsigned int i = 0; i < plan.n_lo && i < 6U; i++) {
			printf(" %u", plan.lo_mhz[i]);
		}
		printf("%s\n", plan.n_lo > 6U ? " ..." : "");
	}
	printf("\nretune %u us, capture %u us; per frame decode %u + FFT %u + accumulate %u us\n",
	       model.retune_us, model.capture_us, model.decode_us, model.fft_us, model.accum_us);
	printf("LOs frames  DSP/placement  overlapped sweep (rate)   serial sweep (rate)\n");
	for (unsigned int lo_count = 1; lo_count <= 3; lo_count++) {
		for (unsigned int frames = 32; frames <= 63; frames += 31) {
			uint32_t overlapped_us, ser;

			model.overlap = true;
			overlapped_us = ubt_specan_sweep_us(lo_count, frames, &model);
			model.overlap = false;
			ser = ubt_specan_sweep_us(lo_count, frames, &model);
			printf("%3u %5u  %9u us   %9u us %5.0f/s   %9u us %5.0f/s\n", lo_count, frames,
			       frames * (model.decode_us + model.fft_us + model.accum_us), overlapped_us, 1e6 / overlapped_us, ser,
			       1e6 / ser);
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "mod") == 0) {
		return cmd_mod(argc, argv);
	}
	if (argc >= 2 && strcmp(argv[1], "adv") == 0) {
		return cmd_adv(argc, argv);
	}
	if (argc >= 2 && strcmp(argv[1], "tables") == 0) {
		return cmd_tables();
	}
	if (argc >= 2 && strcmp(argv[1], "specan") == 0) {
		return cmd_specan(argc, argv);
	}
	fprintf(stderr, "usage: txcheck mod|adv|tables|specan ... (see the header of txcheck.c)\n");
	return 2;
}
