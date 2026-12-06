/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Crystal calibration against an LTE cell: scan, find a cell, collect estimates, apply.
 * The signal processing is include/esp_sdr/esp_sdr_lte.h.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_cal.h>
#include <esp_sdr/esp_sdr_lte.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_rx.h>

#include "esp_sdr_priv.h"

LOG_MODULE_DECLARE(esp_sdr, CONFIG_ESP_SDR_LOG_LEVEL);

/*
 * The estimator runs at 2 MS/s on captures of up to LTE_SAMPLES, which with a symbol to spare
 * fit the largest transform (CONFIG_ESP_SDR_LTE_CAL_FFT); a shorter capture (the C6's 0.2 ms)
 * takes a smaller one.
 */
#define LTE_FS        2000000U
#define LTE_NFFT_MAX  ((uint32_t)CONFIG_ESP_SDR_LTE_CAL_FFT)
#define LTE_SAMPLES   (LTE_NFFT_MAX - 140U)
/* With 1 MHz LO steps a carrier is at most 500 kHz from one of them. */
#define LTE_MAX_OFS   520e3
#define LTE_MIN_RATIO 20.0f
/* Power captures per LO step for the survey (the downlink's power comes in bursts). */
#define SURVEY_CAPS   3
#define MAX_STEPS     512U
/* Estimates further apart than this mean the cell or the capture is not to be trusted. */
#define MAX_SPREAD    500
/* Estimates kept per run (a scan may ask for fewer). */
#define LTE_MAX_ESTIMATES 32

#if defined(CONFIG_SOC_SERIES_ESP32C6)
/*
 * The C6 captures 0.2 ms (80 MS/s only): a 1024 point transform does. Its work memory sits in
 * the SRAM above the capture bank, as the image leaves little DRAM below it.
 */
#define LTE_STATIC_NFFT 1024U
static float lte_mem[ESP_SDR_LTE_WORK_FLOATS(LTE_STATIC_NFFT)] __aligned(4)
	ESP_SDR_DATA_F(SCRATCH, lte_mem, NOINIT);
static struct esp_sdr_iq16 lte_buf[LTE_STATIC_NFFT] __aligned(4)
	ESP_SDR_DATA_F(SCRATCH, lte_buf, NOINIT);
#endif

struct lte_ctx {
	enum esp_sdr_rate rate;
	unsigned int m;
	size_t count;
	struct esp_sdr_iq16 *buf;
	size_t max_n;
	size_t n;
	uint32_t n_fft;
	struct esp_sdr_lte_work w;
	float *mem;
};

/* The slowest native rate that 2 MS/s divides: the longest capture. */
static int pick_rate(struct lte_ctx *ctx)
{
	static const enum esp_sdr_rate rates[] = {
		ESP_SDR_RATE_4MSPS,  ESP_SDR_RATE_8MSPS,  ESP_SDR_RATE_10MSPS, ESP_SDR_RATE_16MSPS,
		ESP_SDR_RATE_20MSPS, ESP_SDR_RATE_40MSPS, ESP_SDR_RATE_80MSPS,
	};

	for (size_t i = 0; i < ARRAY_SIZE(rates); i++) {
		uint32_t rate_hz = esp_sdr_rx_rate_hz(rates[i]);

		if (rate_hz == 0U || rate_hz % LTE_FS != 0U) {
			continue;
		}
		ctx->rate = rates[i];
		ctx->m = rate_hz / LTE_FS;
		ctx->count = MIN((size_t)ESP_SDR_SAMPLES_MAX, (LTE_SAMPLES + 3U) * ctx->m);
		/* The CIC drops its first 3 outputs. */
		ctx->max_n = ctx->count / ctx->m - 3U;
		ctx->n_fft = 256U;
		while (ctx->n_fft < ctx->max_n + esp_sdr_lte_symbol_len(LTE_FS) + 1U) {
			ctx->n_fft <<= 1;
		}
		return 0;
	}
	return -ENOTSUP;
}

static int capture(struct lte_ctx *ctx)
{
	uint64_t start_cycles;

	return esp_sdr_rx_capture_decimated(ctx->rate, ctx->count, ctx->m, ctx->buf, ctx->max_n,
					    &ctx->n, &start_cycles);
}

static float power(const struct lte_ctx *ctx)
{
	float sum = 0.0f;

	for (size_t i = 0; i < ctx->n; i++) {
		sum += (float)ctx->buf[i].i * ctx->buf[i].i + (float)ctx->buf[i].q * ctx->buf[i].q;
	}
	return ctx->n > 0U ? sum / (float)ctx->n : 0.0f;
}

static int cmp_i32(const void *left, const void *right)
{
	int32_t left_value = *(const int32_t *)left, right_value = *(const int32_t *)right;

	return (left_value > right_value) - (left_value < right_value);
}

/* A step the LO does not reach (esp_sdr_set_freq() -ERANGE): no power measured. */
#define PW_UNREACHABLE (-1.0f)

/*
 * 6 dB over the median power of the reachable steps (an unreachable step, below 0, never passes
 * it). False when no step is reachable or memory is short.
 */
static bool search_threshold(const float *step_power, size_t steps, float *threshold_out)
{
	float *sorted = k_malloc(steps * sizeof(float));
	size_t measured = 0;

	if (sorted == NULL) {
		return false;
	}
	for (size_t i = 0; i < steps; i++) {
		float sample_power = step_power[i];
		size_t j = measured;

		if (sample_power < 0.0f) {
			continue;
		}
		for (; j > 0 && sorted[j - 1] > sample_power; j--) {
			sorted[j] = sorted[j - 1];
		}
		sorted[j] = sample_power;
		measured++;
	}
	if (measured != 0U) {
		*threshold_out = MAX(4.0f * sorted[measured / 2], 0.0f);
	}
	k_free(sorted);
	return measured != 0U;
}

/* The strongest run of steps above threshold that is not taken yet; false when there is none. */
static bool find_strongest_run(const float *step_power, size_t steps, const bool *used,
			       float threshold, size_t *run_start, size_t *run_end)
{
	float best_mean = 0.0f;

	for (size_t i = 0; i < steps;) {
		size_t j = i;
		float sum = 0.0f;

		if (step_power[i] < threshold || used[i]) {
			i++;
			continue;
		}
		while (j < steps && step_power[j] >= threshold && !used[j]) {
			sum += step_power[j++];
		}
		if (sum / (float)(j - i) > best_mean) {
			best_mean = sum / (float)(j - i);
			*run_start = i;
			*run_end = j;
		}
		i = j;
	}
	return best_mean != 0.0f;
}

/* Appends the steps of [run_start, run_end) to order from the run's centre outwards. */
static size_t append_run_from_centre(uint16_t *order, size_t taken, size_t max, size_t run_start,
				     size_t run_end)
{
	size_t mid = (run_start + run_end - 1U) / 2U;

	for (size_t offset = 0; taken < max && offset <= run_end - run_start; offset++) {
		if (mid + offset < run_end) {
			order[taken++] = (uint16_t)(mid + offset);
		}
		if (offset > 0U && mid >= run_start + offset && taken < max) {
			order[taken++] = (uint16_t)(mid - offset);
		}
	}
	return taken;
}

/* The reachable steps not taken yet, strongest first. */
static size_t order_strongest_steps(const float *step_power, size_t steps, bool *used,
				    uint16_t *order, size_t max)
{
	size_t taken = 0;

	while (taken < max) {
		size_t best = steps;

		for (size_t i = 0; i < steps; i++) {
			if (step_power[i] >= 0.0f && !used[i] &&
			    (best == steps || step_power[i] > step_power[best])) {
				best = i;
			}
		}
		if (best == steps) {
			break;
		}
		used[best] = true;
		order[taken++] = (uint16_t)best;
	}
	return taken;
}

/*
 * The order to search the LO steps in: a downlink carrier is 5 to 20 MHz wide and its
 * synchronization signals sit at its centre, so take runs of steps well above the median
 * power of the reachable ones, strongest run first, and each run from its centre outwards.
 * Where nothing stands out, a band the carriers fill (band 1 at the desk, 2026-11-03: every
 * step 6 to 9 dB over the floor beyond it, the median with them) or a span of one step, the
 * strongest steps.
 */
static size_t search_order(const float *step_power, size_t steps, uint16_t *order, size_t max)
{
	float threshold;
	size_t taken = 0;
	bool *used;

	if (!search_threshold(step_power, steps, &threshold)) {
		return 0;
	}
	used = k_calloc(steps, sizeof(bool));
	if (used == NULL) {
		return 0;
	}
	while (taken < max) {
		size_t run_start = 0, run_end = 0;

		if (!find_strongest_run(step_power, steps, used, threshold, &run_start, &run_end)) {
			break;
		}
		taken = append_run_from_centre(order, taken, max, run_start, run_end);
		for (size_t i = run_start; i < run_end; i++) {
			used[i] = true;
		}
	}
	if (taken == 0U) {
		taken = order_strongest_steps(step_power, steps, used, order, max);
	}
	k_free(used);
	return taken;
}

/* What the search keeps between its places: the estimates of one cell and its temperatures. */
struct lte_search {
	int32_t estimates_ppb[LTE_MAX_ESTIMATES];
	int estimate_count;
	int found_cell;
	uint32_t found_raster_khz;
	int16_t temp_first_dc, temp_last_dc;
};

/* Memory of one run: -ENOMEM when any of it is short. */
static int lte_alloc(struct lte_ctx *ctx, size_t steps, size_t candidates, float **step_power,
		     uint16_t **order)
{
#if defined(LTE_STATIC_NFFT)
	ctx->buf = lte_buf;
	ctx->mem = lte_mem;
#else
	ctx->buf = k_malloc(ctx->max_n * sizeof(*ctx->buf));
	ctx->mem = k_malloc(ESP_SDR_LTE_WORK_FLOATS(ctx->n_fft) * sizeof(float));
#endif
	*step_power = k_calloc(steps, sizeof(float));
	*order = k_malloc(MAX(candidates, 1U) * sizeof(uint16_t));
	if (ctx->buf == NULL || ctx->mem == NULL || *step_power == NULL || *order == NULL) {
		return -ENOMEM;
	}
	return 0;
}

static void lte_free(struct lte_ctx *ctx, float *step_power, uint16_t *order)
{
	k_free(order);
	k_free(step_power);
#if !defined(LTE_STATIC_NFFT)
	k_free(ctx->mem);
	k_free(ctx->buf);
#endif
}

/* Survey: received power at each LO step the chip reaches. */
static int lte_survey(struct lte_ctx *ctx, const struct esp_sdr_lte_scan *scan, size_t steps,
		      float *step_power, struct esp_sdr_lte_result *res)
{
	int ret;

	for (size_t step = 0; step < steps; step++) {
		ret = esp_sdr_set_freq(scan->start_mhz + step);
		if (ret == -ERANGE) {
			step_power[step] = PW_UNREACHABLE;
			res->unreachable++;
			continue;
		}
		if (ret != 0) {
			return ret;
		}
		for (int k = 0; k < SURVEY_CAPS; k++) {
			ret = capture(ctx);
			if (ret != 0) {
				return ret;
			}
			step_power[step] += power(ctx) / SURVEY_CAPS;
			res->captures++;
		}
	}
	return 0;
}

/* One capture's cell, if it decoded: found cell and carrier first, then one estimate each. */
static void lte_take_cell(struct lte_ctx *ctx, const struct esp_sdr_lte_scan *scan, double lo_hz,
			  uint32_t mhz, struct esp_sdr_lte_result *res, struct lte_search *search,
			  int *budget)
{
	struct esp_sdr_lte_cell cell;
	double raster, ppb;

	/* A cell decoded with margin whose reference signals cohere: an SSS alone
	 * decodes "cells" on noise now and then. */
	if (esp_sdr_lte_detect((const struct esp_sdr_lte_iq *)ctx->buf, ctx->n, LTE_FS, LTE_MAX_OFS,
			       LTE_MIN_RATIO, &ctx->w, &cell) != 0 ||
	    !cell.valid || cell.crs_symbols == 0) {
		return;
	}
	res->decoded++;
	ppb = esp_sdr_lte_ppb(lo_hz, cell.offset_hz, &raster);
	if (search->found_cell < 0) {
		search->found_cell = cell.cell_id;
		search->found_raster_khz = (uint32_t)(raster / 1e3);
		/* A cell here: give it the captures the estimates need. */
		*budget = scan->tries * scan->estimates;
		LOG_INF("cell %d at %u kHz (LO %u MHz %+d Hz)", search->found_cell,
			search->found_raster_khz, mhz, (int)cell.offset_hz);
	}
	if (cell.cell_id != search->found_cell ||
	    (uint32_t)(raster / 1e3) != search->found_raster_khz) {
		return;
	}
	search->estimates_ppb[search->estimate_count++] = (int32_t)ppb;
	if (esp_sdr_get_temp_dc(&search->temp_last_dc) != 0) {
		search->temp_last_dc = ESP_SDR_CAL_TEMP_UNKNOWN;
	} else if (search->temp_first_dc == ESP_SDR_CAL_TEMP_UNKNOWN) {
		search->temp_first_dc = search->temp_last_dc;
	}
	LOG_DBG("estimate %d: %d ppb (sss %d %%)", search->estimate_count, (int32_t)ppb,
		(int)(cell.sss_metric * 100.0f));
}

/* Captures at one place until the tries run out; a place the LO cannot reach is skipped. */
static int lte_search_place(struct lte_ctx *ctx, const struct esp_sdr_lte_scan *scan,
			    uint32_t mhz, struct esp_sdr_lte_result *res,
			    struct lte_search *search)
{
	int budget = scan->tries;
	/* Where the LO is: the correction in force, rounded to whole kHz, leaves a rest. */
	double lo_hz;
	int ret = esp_sdr_set_freq(mhz);

	if (ret != 0) {
		return 0;
	}
	lo_hz = (double)mhz * 1e6 + (double)esp_sdr_get_lo_residual_hz();
	for (int attempt = 0; attempt < budget && search->estimate_count < scan->estimates;
	     attempt++) {
		ret = capture(ctx);
		if (ret != 0) {
			return ret;
		}
		res->captures++;
		lte_take_cell(ctx, scan, lo_hz, mhz, res, search, &budget);
	}
	return 0;
}

/* The result from the estimates, and the model in force plus this point stored. */
static int lte_store_result(struct esp_sdr_lte_result *res, struct lte_search *search,
			    int32_t old_ppb)
{
	struct esp_sdr_cal_record rec;
	int ret;

	if (search->estimate_count == 0) {
		return -ENOENT;
	}
	qsort(search->estimates_ppb, search->estimate_count, sizeof(search->estimates_ppb[0]),
	      cmp_i32);
	res->delta_ppb = search->estimates_ppb[search->estimate_count / 2];
	res->spread_ppb = (search->estimates_ppb[search->estimate_count - 1] -
			   search->estimates_ppb[0]) / 2;
	res->estimates = search->estimate_count;
	res->cell_id = search->found_cell;
	res->carrier_khz = search->found_raster_khz;
	if (res->spread_ppb > MAX_SPREAD) {
		return -ERANGE;
	}
	res->ppb = old_ppb + res->delta_ppb;
	if (search->temp_first_dc != ESP_SDR_CAL_TEMP_UNKNOWN &&
	    search->temp_last_dc != ESP_SDR_CAL_TEMP_UNKNOWN) {
		res->temp_dc = (search->temp_first_dc + search->temp_last_dc) / 2;
		res->temp_drift_dc = search->temp_last_dc - search->temp_first_dc;
	}

	/* The model in force plus this point (without a temperature: a constant). */
	rec = (struct esp_sdr_cal_record){
		.ppb = res->ppb,
		.spread_ppb = res->spread_ppb,
		.carrier_khz = res->carrier_khz,
		.cell_id = (int16_t)res->cell_id,
		.estimates = (uint16_t)res->estimates,
		.temp_dc = (int16_t)res->temp_dc,
	};
	esp_sdr_corr_frozen = false;
	ret = esp_sdr_cal_update(&rec, &rec);
	if (ret == -EINVAL) {
		return ret;
	}
	if (ret != 0 && ret != -ENOTSUP) {
		LOG_WRN("calibration not stored: %d", ret);
	}
	res->points = rec.points;
	return 0;
}

/* The measurement itself: survey, search, result. The caller restores the radio and frees. */
static int lte_measure(struct lte_ctx *ctx, const struct esp_sdr_lte_scan *scan,
		       struct esp_sdr_lte_result *res, size_t steps, float *step_power,
		       uint16_t *order)
{
	struct lte_search search = {.found_cell = -1,
				    .temp_first_dc = ESP_SDR_CAL_TEMP_UNKNOWN,
				    .temp_last_dc = ESP_SDR_CAL_TEMP_UNKNOWN};
	int32_t old_ppb;
	size_t order_count;
	int ret;

	esp_sdr_lte_work_init(&ctx->w, ctx->mem, ctx->n_fft);
	/* Every estimate is against the correction in force now, held for the run. */
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	esp_sdr_corr_refresh();
	old_ppb = esp_sdr_corr_ppb;
	esp_sdr_corr_frozen = true;
	k_mutex_unlock(&esp_sdr_lock);
	ret = esp_sdr_rx_set_gain(scan->gain);
	if (ret != 0) {
		return ret;
	}
	ret = esp_sdr_set_freq_offset(0);
	if (ret != 0 && ret != -ERANGE) {
		return ret;
	}
	ret = lte_survey(ctx, scan, steps, step_power, res);
	if (ret != 0) {
		return ret;
	}
	order_count = search_order(step_power, steps, order, MAX(scan->candidates, 1U));
	LOG_INF("LTE survey %u to %u MHz: %u steps out of the LO's reach, %u places to search",
		scan->start_mhz, scan->stop_mhz, (unsigned int)res->unreachable,
		(unsigned int)order_count);

	/* Search: captures at each place until a cell decodes, then estimates from that cell. */
	for (size_t place = 0; place < order_count && search.estimate_count < scan->estimates;
	     place++) {
		ret = lte_search_place(ctx, scan, scan->start_mhz + order[place], res, &search);
		if (ret != 0) {
			return ret;
		}
		if (search.found_cell >= 0) {
			break;
		}
	}
	return lte_store_result(res, &search, old_ppb);
}

ESP_SDR_CODE(COLD, esp_sdr_lte_calibrate)
int esp_sdr_lte_calibrate(const struct esp_sdr_lte_scan *scan, struct esp_sdr_lte_result *res)
{
	static const struct esp_sdr_lte_scan defaults = ESP_SDR_LTE_SCAN_DEFAULT;
	struct lte_ctx ctx = {0};
	uint32_t old_mhz = esp_sdr_get_freq();
	int32_t old_khz = esp_sdr_fofs_khz;
	int old_gain = esp_sdr_rx_get_gain();
	size_t steps;
	float *step_power = NULL;
	uint16_t *order = NULL;
	int ret;

	if (scan == NULL) {
		scan = &defaults;
	}
	*res = (struct esp_sdr_lte_result){.cell_id = -1, .temp_dc = ESP_SDR_CAL_TEMP_UNKNOWN};
	if (scan->stop_mhz < scan->start_mhz || scan->stop_mhz - scan->start_mhz + 1U > MAX_STEPS ||
	    scan->estimates == 0U || scan->estimates > LTE_MAX_ESTIMATES) {
		return -EINVAL;
	}
	ret = pick_rate(&ctx);
	if (ret != 0) {
		return ret;
	}
	steps = scan->stop_mhz - scan->start_mhz + 1U;
#if defined(LTE_STATIC_NFFT)
	if (ctx.n_fft > LTE_STATIC_NFFT) {
		return -ENOMEM;
	}
#endif
	ret = lte_alloc(&ctx, steps, scan->candidates, &step_power, &order);
	if (ret == 0) {
		ret = lte_measure(&ctx, scan, res, steps, step_power, order);
	}
	esp_sdr_corr_frozen = false;
	(void)esp_sdr_rx_set_gain(old_gain);
	(void)esp_sdr_set_lo(old_mhz, old_khz);
	lte_free(&ctx, step_power, order);
	return ret;
}
