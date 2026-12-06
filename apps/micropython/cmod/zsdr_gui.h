/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * zsdr_gui.c's FFT work buffers and tables, which zsdr_chan.c's channelize() borrows: both run
 * on the MicroPython thread only.
 */

#ifndef ZSDR_GUI_H
#define ZSDR_GUI_H

#include <stdint.h>

#define ZSDR_FFT_MAX 4096U
/* gnuradio.fft.window kinds: 0 Hamming, 1 Hann, 2 Blackman, 3 rectangular, others
 * Blackman-Harris. */
#define ZSDR_FFT_HANN 1

struct zsdr_mp_fft {
	float re[ZSDR_FFT_MAX], im[ZSDR_FFT_MAX];
	float tw_cos[ZSDR_FFT_MAX / 2], tw_sin[ZSDR_FFT_MAX / 2], win[ZSDR_FFT_MAX];
	/* The window's sum. */
	float win_sum;
};

/*
 * The work buffers with the twiddles and the window @p kind of an @p n point transform (a power
 * of two up to ZSDR_FFT_MAX), made again only when they change. The window spans n - 1, as
 * gnuradio's.
 */
struct zsdr_mp_fft *zsdr_fft_tables(uint32_t n, int kind);

/* The Scan app's worker (scan_start()) done and its buffer let go: before the heap goes. */
void zsdr_scan_deinit(void);

#endif /* ZSDR_GUI_H */
