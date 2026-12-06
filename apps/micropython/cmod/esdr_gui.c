/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Drawing for the qtgui stand-ins (modules/gnuradio/qtgui.py) on the board's display:
 * spectra (window, FFT, averaging, one value per screen column), I/Q columns, traces,
 * waterfall rows and scrolling in an RGB565 framebuffer (a bytearray whose colours the caller
 * stores in LVGL's native order, for an lv.canvas). The work buffers are PSRAM.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>

#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_place.h>
#if defined(CONFIG_SOC_SERIES_ESP32S3)
#include <esp_sdr/esp_sdr.h>
#endif

#include "py/obj.h"
#include "py/runtime.h"

#include "esdr_board.h"
#include "esdr_defs.h"
#include "esdr_gui.h"
#include "esdr_rx.h"
#include "esdr_scan.h"
#include "esdr_wf.h"

#define FULL_SCALE 16384.0f

static ESP_SDR_DATA(BULK, fft) struct esdr_fft fft;
static uint32_t tw_n, win_n;
static int win_kind = -1;

struct esdr_fft *esdr_fft_tables(uint32_t fft_size, int kind)
{
	if (tw_n != fft_size) {
		esp_sdr_fft_twiddles(fft.tw_cos, fft.tw_sin, fft_size);
		tw_n = fft_size;
	}
	if (win_n != fft_size || win_kind != kind) {
		enum esp_sdr_window shape = kind >= 0 && kind <= ESP_SDR_WINDOW_RECT
						    ? (enum esp_sdr_window)kind
						    : ESP_SDR_WINDOW_BLACKMAN_HARRIS;

		fft.win_sum = 0.0f;
		for (uint32_t k = 0; k < fft_size; k++) {
			fft.win[k] = esp_sdr_window(shape, k, fft_size - 1U);
			fft.win_sum += fft.win[k];
		}
		win_n = fft_size;
		win_kind = kind;
	}
	return &fft;
}

/* rx_latest(buf) -> int: the latest samples of a monitored capture into buf (int16 I, Q). */
static mp_obj_t esdr_rx_latest_fn(mp_obj_t buf_in)
{
	size_t len;
	int16_t *buf = esdr_buffer(buf_in, &len, MP_BUFFER_WRITE, 4);

	return mp_obj_new_int_from_ull(esdr_rx_latest(buf, len / 4U));
}
MP_DEFINE_CONST_FUN_OBJ_1(esdr_rx_latest_obj, esdr_rx_latest_fn);

/*
 * psd(src, out, state, alpha, window): power spectrum of src (int16 I, Q; a power of two of
 * samples up to 4096) in dB relative to a full-scale tone, DC centred, one value per entry of
 * out (float32; the strongest bin each covers). state (float32, at least as many entries as
 * samples) holds the linear average, alpha its weight of the new spectrum (1: none).
 */
static mp_obj_t esdr_psd(size_t n_args, const mp_obj_t *args)
{
	size_t len, cols, slen;
	const int16_t *src = esdr_buffer(args[0], &len, MP_BUFFER_READ, 2);
	float *out = esdr_buffer(args[1], &cols, MP_BUFFER_WRITE, 4);
	float *state = esdr_buffer(args[2], &slen, MP_BUFFER_WRITE, 4);
	float alpha = (float)mp_obj_get_float(args[3]);
	int kind = (int)mp_obj_get_int(args[4]);
	uint32_t sample_count = (uint32_t)(len / 4U);

	ARG_UNUSED(n_args);
	cols /= 4U;
	if (sample_count < 16U || sample_count > ESDR_FFT_MAX ||
	    (sample_count & (sample_count - 1U)) != 0U || slen / 4U < sample_count || cols == 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("psd: 16..4096 samples, a power of two"));
	}
	if (!(alpha > 0.0f) || alpha > 1.0f) {
		alpha = 1.0f;
	}
	struct esdr_fft *fft_tables = esdr_fft_tables(sample_count, kind);

	for (uint32_t k = 0; k < sample_count; k++) {
		fft_tables->re[k] = (float)src[2U * k] * fft_tables->win[k] / FULL_SCALE;
		fft_tables->im[k] = (float)src[2U * k + 1U] * fft_tables->win[k] / FULL_SCALE;
	}
	esp_sdr_fft(fft_tables->re, fft_tables->im, sample_count, fft_tables->tw_cos,
		    fft_tables->tw_sin, sample_count);

	float norm = 1.0f / (fft_tables->win_sum * fft_tables->win_sum);

	for (uint32_t k = 0; k < sample_count; k++) {
		uint32_t shifted_bin = (k + sample_count / 2U) & (sample_count - 1U);
		float power = (fft_tables->re[k] * fft_tables->re[k] +
			       fft_tables->im[k] * fft_tables->im[k]) *
			      norm;

		state[shifted_bin] =
			alpha >= 1.0f ? power : alpha * power + (1.0f - alpha) * state[shifted_bin];
	}
	for (size_t column = 0; column < cols; column++) {
		uint32_t bin_start = (uint32_t)(column * sample_count / cols);
		uint32_t bin_end = (uint32_t)((column + 1U) * sample_count / cols);
		float peak_power = 0.0f;

		if (bin_end <= bin_start) {
			bin_end = bin_start + 1U;
		}
		for (uint32_t bin = bin_start; bin < bin_end; bin++) {
			peak_power = MAX(peak_power, state[bin]);
		}
		out[column] = 10.0f * log10f(peak_power + 1e-20f);
	}
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_psd_obj, 5, 5, esdr_psd);

/* stretch(src, dst): src's floats spread over dst's (one per screen column), each the largest
 * of the entries it covers. */
static mp_obj_t esdr_stretch(mp_obj_t src_in, mp_obj_t dst_in)
{
	size_t slen, dlen;
	const float *src = esdr_buffer(src_in, &slen, MP_BUFFER_READ, 4);
	float *dst = esdr_buffer(dst_in, &dlen, MP_BUFFER_WRITE, 4);
	size_t src_count = slen / 4U, dst_count = dlen / 4U;

	if (src_count == 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("stretch: empty source"));
	}
	for (size_t column = 0; column < dst_count; column++) {
		size_t from_bin = column * src_count / dst_count,
		       to_bin = MAX((column + 1U) * src_count / dst_count, from_bin + 1U);
		float peak = src[from_bin];

		for (size_t k = from_bin + 1U; k < to_bin; k++) {
			peak = MAX(peak, src[k]);
		}
		dst[column] = peak;
	}
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_2(esdr_stretch_obj, esdr_stretch);

/*
 * scan_hop(src, segs, recent, maxh, avg, floor, alpha, rise=1.0, corr=None, frames=0,
 *          clip_max=-1) -> (clipped, peak_max, floor_mean)
 * The Scan app's hop (esdr_scan.c): src's spectrum (int16 I, Q, 4-byte aligned; frames of 256 at
 * most, 0: all, Blackman-Harris, each frame's centre out), plus corr (float32[256] dB, the filter's
 * roll-off) where given, folded into the panorama's float32 arrays along segs (array('H') of
 * triples: first bin of the hop's 256, first panorama bin, bins): recent the larger of itself and
 * the mean, and unless alpha is 0 or the hop clipped (more than clip_max samples, -1: never):
 * maxh the strongest frame held, avg the mean averaged in power (weight alpha), floor the quietest
 * readings rising rise dB a hop at most. A bin at -200 or below is empty. Returns the samples with I or Q at 16320 or beyond, the hop's strongest peak and its
 * mean in dB.
 */
static ESP_SDR_DATA(BULK, scan) struct esdr_scan scan;
static ESP_SDR_DATA(BULK, scan_mean) float scan_mean[ESDR_SCAN_N], scan_peak[ESDR_SCAN_N];

/*
 * scan_start(src, frames=0) -> bool
 * scan_wait(src=None)
 * With two CPUs a hop's spectrum on the second (the worker): scan_start() hands it src, a capture
 * done, and returns at once; MicroPython tunes the next hop on the first meanwhile (and on the P4
 * captures it: on the S3 and the S31 the capture runs on the second CPU, ahead of the worker),
 * and scan_hop() of the same src and frames folds the result (waiting for it where it is not
 * ready). False where there is no second CPU: scan_hop() makes the spectrum then, as before.
 * scan_wait() waits until the worker is done with src (with any, without one): before a capture
 * goes into it again. One job at a time; a newer one waits for the last and drops its result.
 * A continuous capture on the second CPU (a ring, a monitor, a gapless run) holds the worker until
 * it stops: the waits let Ctrl-C through.
 */
MP_REGISTER_ROOT_POINTER(mp_obj_t esdr_scan_src);

#if defined(CONFIG_SMP) && CONFIG_MP_MAX_NUM_CPUS > 1
#define SCAN_WORKER 1
/*
 * On the other CPU from the interpreter, at or below its priority (the S3's and S31's at 0, the
 * P4's at 10): this CPU's radio and engine threads first.
 */
#if defined(ESDR_SCAN_PRIO)
#define SCAN_PRIO  ESDR_SCAN_PRIO
#else
#define SCAN_PRIO  K_PRIO_PREEMPT(10)
#endif
/* frame32()'s two int32 arrays (2 KB), the 16-bit kind's 1 KB frame. */
#define SCAN_STACK 3584

/*
 * The stack in PSRAM, which a flash write turns off with the cache: the other CPU waits in an
 * interrupt meanwhile, so the worker does not run. The kernel objects in internal RAM, standalone;
 * a multiapp extension's bss, these among it, is PSRAM, whose atomics the pinned Zephyr emulates
 * (doc/dev/code-placement.md), as for the Pcap engine's.
 */
static Z_KERNEL_STACK_DEFINE_IN(scan_stack, SCAN_STACK, ESP_SDR_DATA_F(STACK, scan_stack, NOINIT));
/* On the S3 above the capture bank: the standalone Communicator's DRAM is full. */
static ESP_SDR_DATA_F2(STATE, sk, NOINIT, ATOMIC) struct {
	struct k_thread thread;
	struct k_sem go, done;
} sk;

/* The job: written by MicroPython while the worker waits, got and clipped by the worker. */
static ESP_SDR_DATA(BULK, job) struct {
	const int16_t *src;
	uint32_t n, frames, got, clipped;
	/* MicroPython's: the thread made; a job handed over and not yet waited for; its result. */
	bool up, pending, ready;
} sw;

static void scan_worker_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		(void)k_sem_take(&sk.go, K_FOREVER);
		sw.got = esdr_scan_spectrum(&scan, sw.src, sw.n, sw.frames, scan_mean, scan_peak,
					    &sw.clipped);
		k_sem_give(&sk.done);
	}
}

static void scan_worker_up(void)
{
	if (sw.up) {
		return;
	}
	k_sem_init(&sk.go, 0, 1);
	k_sem_init(&sk.done, 0, 1);
	k_thread_create(&sk.thread, scan_stack, K_KERNEL_STACK_SIZEOF(scan_stack), scan_worker_fn,
			NULL, NULL, NULL, SCAN_PRIO, K_FP_REGS, K_FOREVER);
	k_thread_name_set(&sk.thread, "esdr_scan");
#if defined(CONFIG_SCHED_CPU_MASK)
	/* Not runnable yet (K_FOREVER): the pin takes. */
	(void)k_thread_cpu_pin(&sk.thread, CONFIG_MP_MAX_NUM_CPUS - 1);
#endif
	k_thread_start(&sk.thread);
	sw.up = true;
}

/* The job handed over, done: its result ready. */
static void scan_sync(void)
{
	if (sw.pending) {
		(void)k_sem_take(&sk.done, K_FOREVER);
		sw.pending = false;
		sw.ready = true;
	}
}

/*
 * As scan_sync(), for Python: a continuous capture on the radio's CPU (a ring, a monitor, a
 * gapless run) holds the worker until it stops, so Ctrl-C and the scheduler run meanwhile. An
 * exception leaves the job pending: esdr_scan_deinit() waits for it after the capture stops.
 */
static void scan_sync_py(void)
{
	if (!sw.pending) {
		return;
	}
	while (k_sem_take(&sk.done, K_MSEC(10)) != 0) {
		mp_handle_pending(true);
	}
	sw.pending = false;
	sw.ready = true;
}
#endif /* SCAN_WORKER */

void esdr_scan_deinit(void)
{
#if defined(SCAN_WORKER)
	/*
	 * Before the heap is used again (and after the captures stopped, which may hold the
	 * worker): it may be reading a buffer there.
	 */
	scan_sync();
	sw.ready = false;
#endif
	MP_STATE_PORT(esdr_scan_src) = MP_OBJ_NULL;
}

static mp_obj_t esdr_scan_start(size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args)
{
	static const mp_arg_t allowed[] = {
		{MP_QSTR_src, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_frames, MP_ARG_INT, {.u_int = 0}},
	};
	mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
	size_t slen;

	mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed), allowed, a);
	const int16_t *src = esdr_buffer(a[0].u_obj, &slen, MP_BUFFER_READ, 4);

	if (a[1].u_int < 0 || slen / 4U < ESDR_SCAN_N) {
		mp_raise_ValueError(MP_ERROR_TEXT("scan_start: 256 samples at least"));
	}
#if defined(SCAN_WORKER)
	scan_sync_py();
	sw.ready = false;
	if (scan.ref_db == 0.0f) {
		esdr_scan_init(&scan);
	}
	scan_worker_up();
	sw.src = src;
	sw.n = (uint32_t)(slen / 4U);
	sw.frames = (uint32_t)a[1].u_int;
	MP_STATE_PORT(esdr_scan_src) = a[0].u_obj;
	sw.pending = true;
	k_sem_give(&sk.go);
	return mp_const_true;
#else
	ARG_UNUSED(src);
	return mp_const_false;
#endif
}
MP_DEFINE_CONST_FUN_OBJ_KW(esdr_scan_start_obj, 1, esdr_scan_start);

static mp_obj_t esdr_scan_wait(size_t n_args, const mp_obj_t *args)
{
#if defined(SCAN_WORKER)
	if (n_args == 0 || args[0] == mp_const_none || args[0] == MP_STATE_PORT(esdr_scan_src)) {
		scan_sync_py();
	}
#else
	ARG_UNUSED(n_args);
	ARG_UNUSED(args);
#endif
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_scan_wait_obj, 0, 1, esdr_scan_wait);

static float *scan_floats(mp_obj_t obj, size_t *count_out)
{
	size_t len;
	float *floats = esdr_buffer(obj, &len, MP_BUFFER_WRITE, 4);

	*count_out = len / 4U;
	return floats;
}

/* scan_hop()'s result: (clipped, peak_max, floor_mean). */
static mp_obj_t scan_hop_result(uint32_t clipped, float peak_max, float floor_mean)
{
	mp_obj_t out[3] = {
		mp_obj_new_int_from_uint(clipped),
		mp_obj_new_float(peak_max),
		mp_obj_new_float(floor_mean),
	};

	return mp_obj_new_tuple(3, out);
}

static mp_obj_t esdr_scan_hop(size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args)
{
	enum {
		ARG_src, ARG_segs, ARG_recent, ARG_maxh, ARG_avg, ARG_floor, ARG_alpha, ARG_rise,
		ARG_corr, ARG_frames, ARG_clip_max
	};
	static const mp_arg_t allowed[] = {
		{MP_QSTR_src, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_segs, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_recent, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_maxh, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_avg, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_floor, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_alpha, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_rise, MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_corr, MP_ARG_OBJ, {.u_obj = mp_const_none}},
		{MP_QSTR_frames, MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_clip_max, MP_ARG_INT, {.u_int = -1}},
	};
	mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
	size_t slen, glen, recent_count, maxh_count, avg_count, floor_count, corr_count = 0;
	uint32_t clipped = 0;
	float peak_max = ESDR_SCAN_EMPTY, floor_mean = ESDR_SCAN_EMPTY;
	const float *corr = NULL;

	mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed), allowed, a);
	const int16_t *src = esdr_buffer(a[ARG_src].u_obj, &slen, MP_BUFFER_READ, 4);
	const uint16_t *segs = esdr_buffer(a[ARG_segs].u_obj, &glen, MP_BUFFER_READ, 2);
	float *recent = scan_floats(a[ARG_recent].u_obj, &recent_count);
	float *maxh = scan_floats(a[ARG_maxh].u_obj, &maxh_count);
	float *avg = scan_floats(a[ARG_avg].u_obj, &avg_count);
	float *floor_db = scan_floats(a[ARG_floor].u_obj, &floor_count);
	float alpha = (float)mp_obj_get_float(a[ARG_alpha].u_obj);
	float rise = a[ARG_rise].u_obj != MP_OBJ_NULL ? (float)mp_obj_get_float(a[ARG_rise].u_obj)
						       : 1.0f;

	if (a[ARG_corr].u_obj != mp_const_none) {
		corr = scan_floats(a[ARG_corr].u_obj, &corr_count);
	}
	if (a[ARG_frames].u_int < 0 || maxh_count != recent_count || avg_count != recent_count ||
	    floor_count != recent_count || glen % 6U != 0U ||
	    (corr != NULL && corr_count != ESDR_SCAN_N) || !(alpha >= 0.0f) || alpha > 1.0f) {
		mp_raise_ValueError(MP_ERROR_TEXT("scan_hop: buffers"));
	}
	uint32_t got = 0;

#if defined(SCAN_WORKER)
	/* The worker's result where it made this one (scan_start()), else made here. */
	scan_sync_py();
	if (sw.ready && MP_STATE_PORT(esdr_scan_src) == a[ARG_src].u_obj && sw.src == src &&
	    sw.n == (uint32_t)(slen / 4U) && sw.frames == (uint32_t)a[ARG_frames].u_int) {
		got = sw.got;
		clipped = sw.clipped;
	}
	sw.ready = false;
#endif
	MP_STATE_PORT(esdr_scan_src) = MP_OBJ_NULL;
	/* Made at the first hop (ref_db is some 75 or 81 dB then: never 0). No flag in internal
	 * RAM: the standalone Communicator has 40 bytes of it to spare. */
	if (scan.ref_db == 0.0f) {
		esdr_scan_init(&scan);
	}
	if (got == 0U) {
		const uint32_t frames = (uint32_t)a[ARG_frames].u_int;

		got = esdr_scan_spectrum(&scan, src, (uint32_t)(slen / 4U), frames, scan_mean,
					 scan_peak, &clipped);
	}
	if (got == 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("scan_hop: 256 samples at least"));
	}
	/* Clipping spreads over the whole hop: only the history row (recent) takes it. */
	if (a[ARG_clip_max].u_int >= 0 && clipped > (uint32_t)a[ARG_clip_max].u_int) {
		alpha = 0.0f;
	}
	if (esdr_scan_fold(scan_mean, scan_peak, corr, segs, (uint32_t)(glen / 6U), recent, maxh,
			   avg, floor_db, (uint32_t)recent_count, alpha, rise, &peak_max,
			   &floor_mean) != 0) {
		mp_raise_ValueError(MP_ERROR_TEXT("scan_hop: a segment outside"));
	}
	return scan_hop_result(clipped, peak_max, floor_mean);
}
MP_DEFINE_CONST_FUN_OBJ_KW(esdr_scan_hop_obj, 7, esdr_scan_hop);

/* scan_q8(src, dst): src's floats (dB) as bytes in 0.5 dB steps (esdr_scan_q8()) into dst. */
static mp_obj_t esdr_scan_q8_fn(mp_obj_t src_in, mp_obj_t dst_in)
{
	size_t count, dlen;
	const float *src = scan_floats(src_in, &count);
	uint8_t *dst = esdr_buffer(dst_in, &dlen, MP_BUFFER_WRITE, 1);

	if (dlen < count) {
		mp_raise_ValueError(MP_ERROR_TEXT("scan_q8: dst shorter than src"));
	}
	esdr_scan_q8(src, dst, (uint32_t)count);
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_2(esdr_scan_q8_obj, esdr_scan_q8_fn);

/* iq_cols(src, out_i, out_q): src (int16 I, Q) spread over the entries of out_i, out_q (±1). */
static mp_obj_t esdr_iq_cols(mp_obj_t src_in, mp_obj_t i_in, mp_obj_t q_in)
{
	size_t len, cols, qlen;
	const int16_t *src = esdr_buffer(src_in, &len, MP_BUFFER_READ, 2);
	float *out_i = esdr_buffer(i_in, &cols, MP_BUFFER_WRITE, 4);
	float *out_q = esdr_buffer(q_in, &qlen, MP_BUFFER_WRITE, 4);
	size_t sample_count = len / 4U;

	cols = MIN(cols, qlen) / 4U;
	for (size_t column = 0; column < cols && sample_count > 0U; column++) {
		size_t k = column * sample_count / cols;

		out_i[column] = (float)src[2U * k] / FULL_SCALE;
		out_q[column] = (float)src[2U * k + 1U] / FULL_SCALE;
	}
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_3(esdr_iq_cols_obj, esdr_iq_cols);

/* The framebuffer and a rectangle in it, checked against its size. */
struct fb_rect {
	uint16_t *px;
	int stride, x, y, w, h;
};

static void fb_rect(struct fb_rect *rect, const mp_obj_t *args)
{
	size_t len;

	rect->px = esdr_buffer(args[0], &len, MP_BUFFER_WRITE, 2);
	rect->stride = (int)mp_obj_get_int(args[1]);
	rect->x = (int)mp_obj_get_int(args[2]);
	rect->y = (int)mp_obj_get_int(args[3]);
	rect->w = (int)mp_obj_get_int(args[4]);
	rect->h = (int)mp_obj_get_int(args[5]);
	if (rect->stride <= 0 || rect->x < 0 || rect->y < 0 || rect->w <= 0 || rect->h <= 0 ||
	    rect->x + rect->w > rect->stride ||
	    (size_t)(rect->y + rect->h) * (size_t)rect->stride * 2U > len) {
		mp_raise_ValueError(MP_ERROR_TEXT("rectangle outside the framebuffer"));
	}
}

static int scale(float value, float vmin, float vmax, int steps)
{
	float fraction = (value - vmin) / (vmax - vmin);

	if (!(fraction > 0.0f)) {
		return 0;
	}
	if (fraction >= 1.0f) {
		return steps - 1;
	}
	return (int)(fraction * (float)(steps - 1) + 0.5f);
}

/* fb_trace(fb, stride, x, y, w, h, values, vmin, vmax, colour): a trace across the rectangle. */
static mp_obj_t esdr_fb_trace(size_t n_args, const mp_obj_t *args)
{
	struct fb_rect rect;
	size_t len;
	const float *values;
	float vmin = (float)mp_obj_get_float(args[7]);
	float vmax = (float)mp_obj_get_float(args[8]);
	uint16_t colour = (uint16_t)mp_obj_get_int(args[9]);
	int prev = -1;

	ARG_UNUSED(n_args);
	fb_rect(&rect, args);
	values = esdr_buffer(args[6], &len, MP_BUFFER_READ, 4);
	if (len / 4U < (size_t)rect.w || !(vmax > vmin)) {
		mp_raise_ValueError(MP_ERROR_TEXT("fb_trace: a value per column, vmax > vmin"));
	}
	for (int column = 0; column < rect.w; column++) {
		int y_px = rect.y + rect.h - 1 - scale(values[column], vmin, vmax, rect.h);
		int top = prev < 0 ? y_px : MIN(prev, y_px);
		int bottom = prev < 0 ? y_px : MAX(prev, y_px);

		/* Join the previous column's point vertically. */
		for (int row = top; row <= bottom; row++) {
			rect.px[row * rect.stride + rect.x + column] = colour;
		}
		prev = y_px;
	}
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_fb_trace_obj, 10, 10, esdr_fb_trace);

/* fb_wf_row(fb, stride, x, y, w, 1, values, vmin, vmax, palette): one waterfall row. */
static mp_obj_t esdr_fb_wf_row(size_t n_args, const mp_obj_t *args)
{
	struct fb_rect rect;
	size_t len, plen;
	const float *values;
	const uint16_t *pal;
	float vmin = (float)mp_obj_get_float(args[7]);
	float vmax = (float)mp_obj_get_float(args[8]);

	ARG_UNUSED(n_args);
	fb_rect(&rect, args);
	values = esdr_buffer(args[6], &len, MP_BUFFER_READ, 4);
	pal = esdr_buffer(args[9], &plen, MP_BUFFER_READ, 2);
	plen /= 2U;
	if (len / 4U < (size_t)rect.w || plen == 0U || !(vmax > vmin)) {
		mp_raise_ValueError(MP_ERROR_TEXT("fb_wf_row: a value per column, a palette"));
	}
	for (int column = 0; column < rect.w; column++) {
		rect.px[rect.y * rect.stride + rect.x + column] =
			pal[scale(values[column], vmin, vmax, (int)plen)];
	}
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_fb_wf_row_obj, 10, 10, esdr_fb_wf_row);

/* fb_scroll(fb, stride, x, y, w, h): the rectangle's rows one down, the top row stays. */
static mp_obj_t esdr_fb_scroll(size_t n_args, const mp_obj_t *args)
{
	struct fb_rect rect;

	ARG_UNUSED(n_args);
	fb_rect(&rect, args);
	for (int row = rect.y + rect.h - 1; row > rect.y; row--) {
		memmove(&rect.px[row * rect.stride + rect.x],
			&rect.px[(row - 1) * rect.stride + rect.x], (size_t)rect.w * 2U);
	}
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_fb_scroll_obj, 6, 6, esdr_fb_scroll);

/*
 * fb_wf_compose(fb, stride, x, y, w, h, img, head, col0, marks, view, fill, lines, coarse, fine):
 * the waterfall's rows out of their ring, with the grid over them (esdr_wf.h): img holds h rows
 * of w pixels, col0 (int32) and marks (bytes) an entry per row, lines (uint16) the columns.
 */
static mp_obj_t esdr_fb_wf_compose(size_t n_args, const mp_obj_t *args)
{
	struct fb_rect rect;
	struct esdr_wf_src source;
	size_t ilen, clen, mlen, llen;

	ARG_UNUSED(n_args);
	fb_rect(&rect, args);
	source.img = esdr_buffer(args[6], &ilen, MP_BUFFER_READ, 2);
	source.head = (int)mp_obj_get_int(args[7]);
	source.col0 = esdr_buffer(args[8], &clen, MP_BUFFER_READ, 4);
	source.marks = esdr_buffer(args[9], &mlen, MP_BUFFER_READ, 1);
	source.view = (int32_t)mp_obj_get_int(args[10]);
	source.fill = (uint16_t)mp_obj_get_int(args[11]);
	source.lines = esdr_buffer(args[12], &llen, MP_BUFFER_READ, 2);
	source.coarse = (uint16_t)mp_obj_get_int(args[13]);
	source.fine = (uint16_t)mp_obj_get_int(args[14]);
	source.w = rect.w;
	source.rows = rect.h;
	source.nlines = (int)(llen / 2U);
	if (ilen < (size_t)rect.w * (size_t)rect.h * 2U || clen / 4U < (size_t)rect.h ||
	    mlen < (size_t)rect.h || source.head < 0 || source.head >= rect.h) {
		mp_raise_ValueError(MP_ERROR_TEXT("fb_wf_compose: a ring of h rows of w, head in it"));
	}
	esdr_wf_compose(&rect.px[rect.y * rect.stride + rect.x], rect.stride, &source);
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_fb_wf_compose_obj, 15, 15, esdr_fb_wf_compose);

/*
 * fb_points(fb, stride, x, y, w, h, samples, xmin, xmax, ymin, ymax, colour): a constellation,
 * one dot per sample (int16 I, Q pairs, in sample units) inside the rectangle.
 */
static mp_obj_t esdr_fb_points(size_t n_args, const mp_obj_t *args)
{
	struct fb_rect rect;
	size_t len;
	const int16_t *points;
	float xmin = (float)mp_obj_get_float(args[7]);
	float xmax = (float)mp_obj_get_float(args[8]);
	float ymin = (float)mp_obj_get_float(args[9]);
	float ymax = (float)mp_obj_get_float(args[10]);
	uint16_t colour = (uint16_t)mp_obj_get_int(args[11]);

	ARG_UNUSED(n_args);
	fb_rect(&rect, args);
	points = esdr_buffer(args[6], &len, MP_BUFFER_READ, 2);
	if (!(xmax > xmin) || !(ymax > ymin)) {
		mp_raise_ValueError(MP_ERROR_TEXT("fb_points: xmax > xmin, ymax > ymin"));
	}
	float scale_x = (float)(rect.w - 1) / (xmax - xmin);
	float scale_y = (float)(rect.h - 1) / (ymax - ymin);

	for (size_t k = 0; k + 1U < len / 2U; k += 2U) {
		int x_px = (int)(((float)points[k] - xmin) * scale_x);
		int y_px = rect.h - 1 - (int)(((float)points[k + 1U] - ymin) * scale_y);

		if (x_px >= 0 && x_px < rect.w && y_px >= 0 && y_px < rect.h) {
			rect.px[(rect.y + y_px) * rect.stride + rect.x + x_px] = colour;
		}
	}
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_fb_points_obj, 12, 12, esdr_fb_points);
