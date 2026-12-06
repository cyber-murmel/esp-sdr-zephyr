/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Definitions the zsdr module's sources share, MicroPython's and the plain Zephyr ones
 * (zsdr_remote.c, zsdr_local.c, zsdr_gl.c) alike: no MicroPython headers here.
 */

#ifndef ZSDR_DEFS_H
#define ZSDR_DEFS_H

#include <math.h>
#include <stdint.h>

/* The transmit generator's waveforms: gnuradio.analog's (GR_CONST_WAVE and so on, 100 + n). */
enum zsdr_wave {
	ZSDR_WAVE_CONST,
	ZSDR_WAVE_SIN,
	ZSDR_WAVE_COS,
	ZSDR_WAVE_SQR,
	ZSDR_WAVE_TRI,
	ZSDR_WAVE_SAW,
};

/* Generator settings: @p cycles is the frequency over the rate, @p amp and the offsets in full
 * scale. */
struct zsdr_gen {
	enum zsdr_wave wave;
	float cycles, amp, dc_i, dc_q;
};

/*
 * @p freq_hz as the LO takes it (zsdr_set_freq(), zsdr_set_freq_offset()): the nearest whole
 * MHz and the rest in kHz, rounded.
 */
static inline void zsdr_split_hz(double freq_hz, uint32_t *mhz, int32_t *khz)
{
	*mhz = (uint32_t)llround(freq_hz / 1e6);
	*khz = (int32_t)llround((freq_hz - (double)*mhz * 1e6) / 1e3);
}

#endif /* ZSDR_DEFS_H */
