/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Definitions the esdr module's sources share, MicroPython's and the plain Zephyr ones
 * (esdr_remote.c, esdr_local.c, esdr_gl.c) alike: no MicroPython headers here.
 */

#ifndef ESDR_DEFS_H
#define ESDR_DEFS_H

#include <math.h>
#include <stdint.h>

/* The transmit generator's waveforms: gnuradio.analog's (GR_CONST_WAVE and so on, 100 + n). */
enum esdr_wave {
	ESDR_WAVE_CONST,
	ESDR_WAVE_SIN,
	ESDR_WAVE_COS,
	ESDR_WAVE_SQR,
	ESDR_WAVE_TRI,
	ESDR_WAVE_SAW,
};

/* Generator settings: @p cycles is the frequency over the rate, @p amp and the offsets in full
 * scale. */
struct esdr_gen {
	enum esdr_wave wave;
	float cycles, amp, dc_i, dc_q;
};

/*
 * @p freq_hz as the LO takes it (esp_sdr_set_freq(), esp_sdr_set_freq_offset()): the nearest whole
 * MHz and the rest in kHz, rounded.
 */
static inline void esdr_split_hz(double freq_hz, uint32_t *mhz, int32_t *khz)
{
	*mhz = (uint32_t)llround(freq_hz / 1e6);
	*khz = (int32_t)llround((freq_hz - (double)*mhz * 1e6) / 1e3);
}

#endif /* ESDR_DEFS_H */
