/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The 256 point 16 bit FFT of the spectrum analyser on the ESP32-S3 vector unit: the esp-dsp kernel
 * dsps_fft2r_sc16_aes3_() with the contract ubt_specan.h states (natural order in, bit reversed out,
 * every stage halves) and the twiddle table of ubt_specan_w256.
 */

#include <stdint.h>

#include <zephyr/kernel.h>

#include <esp_sdr/esp_sdr_xtensa.h>

#include "ubt_pie.h"
#include "ubt_specan.h"

extern int dsps_fft2r_sc16_aes3_(int16_t *data, int N, int16_t *w);

/* The twiddle table the kernel reads: a RAM copy of ubt_specan_w256 (set by ubt_pie_init()). */
static int16_t *w256;

/* What the esp-dsp 16 bit kernel expects of its surroundings: its table is ours, passed in. */
uint8_t dsps_fft2r_sc16_initialized = 1;

__attribute__((visibility("hidden"))) int dsp_is_power_of_two(int value)
{
	return value > 0 && (value & (value - 1)) == 0;
}

void ubt_pie_init(int16_t *w_ram)
{
	for (unsigned int i = 0; i < UBT_SPECAN_N; i++) {
		w_ram[i] = ubt_specan_w256[i];
	}
	w256 = w_ram;
}

/*
 * The vector registers are not part of the thread context: no other thread may run on this CPU while
 * they are live, so interrupts stay masked for the 10 us of one transform.
 */
void ubt_pie_fft256(int16_t *iq_data)
{
	unsigned int key = arch_irq_lock();

	esp_sdr_pie_enable();
	(void)dsps_fft2r_sc16_aes3_(iq_data, (int)UBT_SPECAN_N, w256);
	arch_irq_unlock(key);
}
