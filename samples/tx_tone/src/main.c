/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A continuous tone from the transmitter, for the bench: the radio's LO is
 * CONFIG_TX_TONE_FREQ_MHZ, the tone sits CONFIG_TX_TONE_OFFSET_KHZ above it, at the weakest
 * power the API has. Nothing is transmitted unless CONFIG_TX_TONE_ENABLE is set.
 *
 * The chips differ in what drives the carrier, the rest is the same:
 * - ESP32-S3: the DAC plays a bank of I/Q words over and over (esp_sdr_tx_loop_*()). The
 *   bank holds a whole number of tone periods, so the loop has no phase jump.
 * - ESP32-S31: the PHY's own tone generator (esp_sdr_tx_tone_start()). To send other samples
 *   it has esp_sdr_tx_paced_start() (esp_sdr_paced.h, tests/integration/esp_sdr_tx_paced_api).
 */

#include <errno.h>
#include <math.h>
#include <stdio.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_tx.h>

#if defined(CONFIG_SOC_SERIES_ESP32S3)
/* Digital amplitude of the tone, of 511 at most (the DAC words are 10 bits). Low: it adds
 * to the gain step's backoff. */
#define AMPLITUDE 100
#define DAC_RATE  ESP_SDR_RATE_80MSPS

/* Fill a bank with whole periods of the tone and loop it. */
static int tone_start(void)
{
	double fs = (double)esp_sdr_tx_rate_hz(DAC_RATE);
	double hz = 1000.0 * CONFIG_TX_TONE_OFFSET_KHZ;
	size_t words, n;
	uint32_t *bank;
	long cycles;
	int ret;

	/* The weakest step of the vendor's power ladder, picked up by the next transmission. */
	ret = esp_sdr_tx_set_gain(0);
	if (ret != 0) {
		return ret;
	}
	/* Takes the radio and switches the front end to TX; receive calls wait until loop_end. */
	ret = esp_sdr_tx_loop_begin(DAC_RATE);
	if (ret != 0) {
		return ret;
	}
	bank = esp_sdr_tx_loop_buf(0, &words);
	/* A period that holds a whole number of cycles of the tone, as near to it as it gets. */
	n = esp_sdr_tone_period(hz, fs, ESP_SDR_SAMPLES_MIN, MIN(words, ESP_SDR_SAMPLES_MAX),
				&cycles);
	for (size_t k = 0; k < n; k++) {
		double phase = esp_sdr_tone_phase(cycles, k, n);

		bank[k] = esp_sdr_tx_word((int16_t)lround(AMPLITUDE * cos(phase)),
					  (int16_t)lround(AMPLITUDE * sin(phase)));
	}
	ret = esp_sdr_tx_loop_start(0, n);
	if (ret != 0) {
		esp_sdr_tx_loop_end();
		return ret;
	}
	printf("tx_tone: DAC loop of %u words, tone at %+ld Hz, gain step %d\n", (unsigned int)n,
	       lround((double)cycles * fs / (double)n), esp_sdr_tx_get_gain());
	return 0;
}

static void tone_stop(void)
{
	/* Stops the loop, switches back to receive and gives the radio up. */
	esp_sdr_tx_loop_end();
}

#elif defined(CONFIG_SOC_SERIES_ESP32S31)
static int tone_start(void)
{
	/* Attenuation in quarter dB: the largest the call takes is the weakest carrier. */
	int ret = esp_sdr_tx_tone_start(CONFIG_TX_TONE_OFFSET_KHZ, ESP_SDR_TX_TONE_ATT_MAX);

	if (ret == 0) {
		printf("tx_tone: PHY tone generator, carrier %+d kHz, attenuation %u/4 dB\n",
		       CONFIG_TX_TONE_OFFSET_KHZ, ESP_SDR_TX_TONE_ATT_MAX);
	}
	return ret;
}

static void tone_stop(void)
{
	esp_sdr_tx_tone_stop();
}
#else
#error "tx_tone: the S3 and the S31 are the chips with a tone API (esp_sdr_tx.h)"
#endif

int main(void)
{
	int ret = esp_sdr_init();

	if (ret != 0) {
		printf("tx_tone: radio init failed: %d\n", ret);
		return 0;
	}
	printf("tx_tone: ready\n");
	/* Set before the transmit session starts: the LO is the radio's one tuning. */
	ret = esp_sdr_set_freq(CONFIG_TX_TONE_FREQ_MHZ);
	if (ret != 0) {
		printf("tx_tone: %d MHz refused: %d\n", CONFIG_TX_TONE_FREQ_MHZ, ret);
		return 0;
	}
	if (!IS_ENABLED(CONFIG_TX_TONE_ENABLE)) {
		printf("tx_tone: not transmitting, CONFIG_TX_TONE_ENABLE is off (see the README)\n");
		return 0;
	}
	ret = tone_start();
	if (ret != 0) {
		printf("tx_tone: start failed: %d\n", ret);
		return 0;
	}
	printf("tx_tone: on air at %u MHz for %d s\n", esp_sdr_get_freq(), CONFIG_TX_TONE_SECONDS);
	k_sleep(K_SECONDS(CONFIG_TX_TONE_SECONDS));
	tone_stop();
	printf("tx_tone: off\n");
	return 0;
}
