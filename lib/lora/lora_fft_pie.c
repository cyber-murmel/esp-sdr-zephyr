/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The 16 bit FFT of the soft LoRa receiver on the ESP32-S3's vector unit: esp-dsp's
 * dsps_fft2r_sc16_aes3_ (natural order in, bit reversed out, 1/2 per stage), as apps/link's OFDM
 * receiver uses it. Only built for the S3 (CONFIG_ESP_SDR_LORA_PIE_FFT).
 */

#include <stdint.h>

#include <esp_sdr/esp_sdr_place.h>
#include <zephyr/kernel.h>

#include <esp_sdr/esp_sdr_xtensa.h>

extern int dsps_fft2r_sc16_aes3_(int16_t *data, int n, int16_t *w);

/* What the esp-dsp kernel expects of its surroundings: the table (ours, passed in) is ready, and
 * the size is a power of two (the receiver only has those). */
uint8_t dsps_fft2r_sc16_initialized = 1;

__attribute__((visibility("hidden"))) int dsp_is_power_of_two(int value)
{
	return value > 0 && (value & (value - 1)) == 0;
}

/*
 * The vector registers are not part of the thread context: no other thread may run on this CPU
 * while they are live, so interrupts are off for the transform (4 us at N 128, 50 us at N 4096).
 * data and twiddles are 16 byte aligned.
 */
ESP_SDR_CODE(PACED_SAMPLE, lora_fft_pie) __attribute__((noinline)) void lora_fft_pie(int16_t *data, uint32_t point_count, const int16_t *twiddles)
{
	unsigned int key = arch_irq_lock();

	esp_sdr_pie_enable();
	(void)dsps_fft2r_sc16_aes3_(data, (int)point_count, (int16_t *)twiddles);
	arch_irq_unlock(key);
}

/* The transform inside lora_pie_begin()/lora_pie_end(): the caller holds the interrupt lock and has the unit on. */
ESP_SDR_CODE(PACED_SAMPLE, lora_fft_pie_held) __attribute__((noinline)) void lora_fft_pie_held(int16_t *data, uint32_t point_count, const int16_t *twiddles)
{
	(void)dsps_fft2r_sc16_aes3_(data, (int)point_count, (int16_t *)twiddles);
}

/* The vector unit for a run of kernel calls (lora_pie.S): interrupts off, unit enabled. */
ESP_SDR_CODE(PACED_SAMPLE, lora_pie_begin) unsigned int lora_pie_begin(void)
{
	unsigned int key = arch_irq_lock();

	esp_sdr_pie_enable();
	return key;
}

ESP_SDR_CODE(PACED_SAMPLE, lora_pie_end) void lora_pie_end(unsigned int key)
{
	arch_irq_unlock(key);
}
