/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * channelize() of the esdr module on the ESP32-P4: a triggered snapshot (esdr.trig_get(), 80
 * MS/s of int8 I, Q) as a bank of FFT channels, their power over the snapshot and over time.
 * Some 8 ms per snapshot of 16320 samples (nfft 64) on the 360 MHz core, its buffers in PSRAM
 * as in SRAM (the SRAM is LVGL's draw buffers').
 */

/* The per-sample loops: -Os leaves them a third slower. */
#pragma GCC optimize("O3")

#include <math.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_place.h>

#include "py/obj.h"
#include "py/runtime.h"

#include "esdr_board.h"
#include "esdr_defs.h"
#include "esdr_gui.h"

#define NFFT_MAX 1024U

/* Per channel: the sum and the largest over the snapshot, the largest over the image row. */
static ESP_SDR_DATA(BULK, sum) float sum[NFFT_MAX], big[NFFT_MAX], rowbig[NFFT_MAX];

static void image_row(uint8_t *pixels, uint32_t bin_count, float low_db, float span)
{
	for (uint32_t bin = 0; bin < bin_count; bin++) {
		float level = (10.0f * log10f(rowbig[bin] + 1e-20f) - low_db) * 255.0f / span;

		pixels[bin] = level <= 0.0f ? 0U : level >= 255.0f ? 255U : (uint8_t)level;
		rowbig[bin] = 0.0f;
	}
}

/* The mean of I and of Q over the first count pairs of src. */
static void snapshot_mean(const int8_t *src, uint32_t count, float *mean_i, float *mean_q)
{
	int32_t sum_i = 0, sum_q = 0;

	for (uint32_t k = 0; k < count; k++) {
		sum_i += src[2U * k];
		sum_q += src[2U * k + 1U];
	}
	*mean_i = (float)sum_i / (float)count;
	*mean_q = (float)sum_q / (float)count;
}

/* One frame: window, transform, and add each channel's power (DC centred) to sum, big and rowbig.
 */
static void channel_powers(struct esdr_fft *tables, uint32_t nfft, const int8_t *frame_samples,
			   float mean_i, float mean_q, float norm)
{
	for (uint32_t k = 0; k < nfft; k++) {
		tables->re[k] = ((float)frame_samples[2U * k] - mean_i) * tables->win[k];
		tables->im[k] = ((float)frame_samples[2U * k + 1U] - mean_q) * tables->win[k];
	}
	esp_sdr_fft(tables->re, tables->im, nfft, tables->tw_cos, tables->tw_sin, nfft);
	for (uint32_t k = 0; k < nfft; k++) {
		uint32_t shifted_bin = (k + nfft / 2U) & (nfft - 1U);
		float power =
			(tables->re[k] * tables->re[k] + tables->im[k] * tables->im[k]) * norm;

		sum[shifted_bin] += power;
		big[shifted_bin] = MAX(big[shifted_bin], power);
		rowbig[shifted_bin] = MAX(rowbig[shifted_bin], power);
	}
}

/* The mean and the peak level of each channel in dB, into whichever buffers were given. */
static void channel_levels(float *mean, float *peak, uint32_t nfft, uint32_t frames)
{
	for (uint32_t shifted_bin = 0; shifted_bin < nfft; shifted_bin++) {
		if (mean != NULL) {
			mean[shifted_bin] =
				10.0f * log10f(sum[shifted_bin] / (float)frames + 1e-20f);
		}
		if (peak != NULL) {
			peak[shifted_bin] = 10.0f * log10f(big[shifted_bin] + 1e-20f);
		}
	}
}

/*
 * channelize(snap, nfft, mean=None, peak=None, image=None, lo=-100, hi=-20) -> frames: snap
 * (int8 I, Q, full scale 128), its mean taken off, cut into frames of nfft samples (a power of
 * two, 16 to 1024), each Hann windowed (psd()'s window) and transformed: nfft channels, DC
 * centred. mean and peak (float32, nfft entries) get each channel's mean and largest power over
 * the frames in dB relative to a full-scale tone; image (bytes, rows of nfft) one row per group
 * of frames, the largest power, lo..hi dB as 0..255. Returns the number of frames.
 */
static mp_obj_t esdr_channelize(size_t n_args, const mp_obj_t *pos, mp_map_t *kwargs)
{
	enum { ARG_snap, ARG_nfft, ARG_mean, ARG_peak, ARG_image, ARG_lo, ARG_hi };
	static const mp_arg_t allowed[] = {
		{MP_QSTR_snap, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_nfft, MP_ARG_REQUIRED | MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_mean, MP_ARG_OBJ, {.u_obj = mp_const_none}},
		{MP_QSTR_peak, MP_ARG_OBJ, {.u_obj = mp_const_none}},
		{MP_QSTR_image, MP_ARG_OBJ, {.u_obj = mp_const_none}},
		{MP_QSTR_lo, MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_hi, MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
	};
	mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
	size_t len, mlen = 0, plen = 0, ilen = 0;
	float *mean = NULL, *peak = NULL;
	uint8_t *image = NULL;

	mp_arg_parse_all(n_args, pos, kwargs, MP_ARRAY_SIZE(allowed), allowed, a);

	const int8_t *src = esdr_buffer(a[ARG_snap].u_obj, &len, MP_BUFFER_READ, 1);
	uint32_t nfft = (uint32_t)a[ARG_nfft].u_int;
	uint32_t samples = (uint32_t)(len / 2U);
	uint32_t frames = samples / (nfft != 0U ? nfft : 1U), rows = 0;
	/* Any number (a GUI slider gives floats). */
	float low_db = -100.0f, high_db = -20.0f, span;

	if (a[ARG_lo].u_obj != MP_OBJ_NULL) {
		low_db = (float)mp_obj_get_float(a[ARG_lo].u_obj);
	}
	if (a[ARG_hi].u_obj != MP_OBJ_NULL) {
		high_db = (float)mp_obj_get_float(a[ARG_hi].u_obj);
	}
	span = high_db - low_db;

	if (nfft < 16U || nfft > NFFT_MAX || (nfft & (nfft - 1U)) != 0U || frames == 0U ||
	    !(span > 0.0f)) {
		mp_raise_ValueError(MP_ERROR_TEXT("channelize: nfft 16..1024, a power of two"));
	}
	if (a[ARG_mean].u_obj != mp_const_none) {
		mean = esdr_buffer(a[ARG_mean].u_obj, &mlen, MP_BUFFER_WRITE, 4);
	}
	if (a[ARG_peak].u_obj != mp_const_none) {
		peak = esdr_buffer(a[ARG_peak].u_obj, &plen, MP_BUFFER_WRITE, 4);
	}
	if (a[ARG_image].u_obj != mp_const_none) {
		image = esdr_buffer(a[ARG_image].u_obj, &ilen, MP_BUFFER_WRITE, 1);
		rows = (uint32_t)MIN(ilen / nfft, frames);
		if (rows == 0U) {
			image = NULL;
		}
	}
	if ((mean != NULL && mlen / 4U < nfft) || (peak != NULL && plen / 4U < nfft)) {
		mp_raise_ValueError(MP_ERROR_TEXT("channelize: mean, peak of nfft floats"));
	}
	/* The FFT's buffers and tables are esdr_gui.c's, as psd() uses them. */
	struct esdr_fft *tables = esdr_fft_tables(nfft, ESDR_FFT_HANN);

	/* The receiver's DC (the raw samples keep it): the snapshot's mean. */
	float mean_i, mean_q;

	snapshot_mean(src, frames * nfft, &mean_i, &mean_q);

	float norm = 1.0f / (tables->win_sum * tables->win_sum * 128.0f * 128.0f);
	uint32_t row = 0;

	memset(sum, 0, nfft * sizeof(float));
	memset(big, 0, nfft * sizeof(float));
	memset(rowbig, 0, nfft * sizeof(float));
	for (uint32_t frame = 0; frame < frames; frame++) {
		const int8_t *frame_samples = src + 2U * frame * nfft;

		channel_powers(tables, nfft, frame_samples, mean_i, mean_q, norm);
		/* Frames spread evenly over the rows: row r takes frames r * frames / rows on. */
		if (image != NULL && (frame + 1U) * rows >= (row + 1U) * frames) {
			image_row(image + (size_t)row * nfft, nfft, low_db, span);
			row++;
		}
	}
	channel_levels(mean, peak, nfft, frames);
	return mp_obj_new_int_from_uint(frames);
}
MP_DEFINE_CONST_FUN_OBJ_KW(esdr_channelize_obj, 2, esdr_channelize);

/*
 * fb_image(fb, stride, x, y, w, h, image, cols, palette): image (bytes, rows of cols, 0..255,
 * channelize()'s) stretched over the rectangle of an RGB565 framebuffer through the palette.
 */
static mp_obj_t esdr_fb_image(size_t n_args, const mp_obj_t *args)
{
	size_t flen, ilen, plen;
	uint16_t *framebuffer = esdr_buffer(args[0], &flen, MP_BUFFER_WRITE, 2);
	int stride = mp_obj_get_int(args[1]), left_px = mp_obj_get_int(args[2]);
	int top_px = mp_obj_get_int(args[3]), width_px = mp_obj_get_int(args[4]),
	    height_px = mp_obj_get_int(args[5]);
	const uint8_t *img = esdr_buffer(args[6], &ilen, MP_BUFFER_READ, 1);
	int cols = mp_obj_get_int(args[7]);
	const uint16_t *pal = esdr_buffer(args[8], &plen, MP_BUFFER_READ, 2);
	int rows = cols > 0 ? (int)(ilen / (size_t)cols) : 0;

	ARG_UNUSED(n_args);
	plen /= 2U;
	if (left_px < 0 || top_px < 0 || width_px <= 0 || height_px <= 0 ||
	    left_px + width_px > stride ||
	    (size_t)(top_px + height_px) * (size_t)stride * 2U > flen || rows == 0 || plen == 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("fb_image: rectangle, image, palette"));
	}
	for (int row = 0; row < height_px; row++) {
		const uint8_t *src = img + (size_t)(row * rows / height_px) * (size_t)cols;
		uint16_t *dst = framebuffer + (size_t)(top_px + row) * (size_t)stride + left_px;

		for (int column = 0; column < width_px; column++) {
			dst[column] = pal[src[column * cols / width_px] * plen / 256U];
		}
	}
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_fb_image_obj, 9, 9, esdr_fb_image);

