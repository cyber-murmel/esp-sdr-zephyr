/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The gateware's DSP chain (gateware/zsdr_fpga/dsp.py), configured in dB: window, averaging
 * table, the offset that puts a full-scale tone at 0 dB (as zsdr.psd() does) and the scales
 * from dB to waterfall index and trace row. The arithmetic matches gateware/zsdr_fpga/model.py.
 */

#include <math.h>

#include <zephyr/device.h>
#include <zephyr/sys/util.h>

#include <zsdr/zsdr_fpga.h>
#include <zsdr/zsdr_fpga_regs.h>
#include <zsdr/zsdr_dsp.h>
#include <zsdr/util/check.h>

/* dB per L unit: L is 256 log2 of power. */
#define DB_PER_L (10.0f * 0.30103f / 256.0f)

/* The gateware's waterfall indices: 0 .. ZSDR_FPGA_PAL_BG - 1. */
#define WF_TOP (ZSDR_FPGA_PAL_BG - 1)

static int16_t sat16(float value)
{
	return (int16_t)CLAMP(lroundf(value), INT16_MIN, INT16_MAX);
}

int16_t zsdr_fpga_db_to_l(float level_db)
{
	return sat16(level_db / DB_PER_L);
}

float zsdr_fpga_l_to_db(int16_t level_l)
{
	return level_l * DB_PER_L;
}

int zsdr_fpga_dsp_config(const struct device *dev, const struct zsdr_fpga_dsp *cfg)
{
	const uint32_t fft_size = 1U << cfg->log2n;
	uint16_t buf[512];
	float sum = 0.0f;

	if (cfg->log2n < 4 || cfg->log2n > 9 || cfg->cols == 0 || cfg->cols > 320 ||
	    cfg->wf_max_db <= cfg->wf_min_db || cfg->tr_top_db <= cfg->tr_bottom_db ||
	    cfg->alpha <= 0.0f || cfg->alpha > 1.0f) {
		return -EINVAL;
	}

	/* The first half of a periodic window (the gateware mirrors it), Q15. */
	for (uint32_t k = 0; k < fft_size; k++) {
		float tap = zsdr_window(cfg->window, k, fft_size);

		sum += tap;
		if (k < fft_size / 2) {
			buf[k] = (uint16_t)MIN(lroundf(32768.0f * tap), 32767);
		}
	}
	ZSDR_RETURN_IF_ERROR(zsdr_fpga_reg_write(dev, ZSDR_FPGA_WINDOW, buf, fft_size / 2));

	/* Average: s += F(L - s), F(d) = 256 log2((1 - a) + a 2^(d / 256)), d = 8 (i - 256). */
	for (int i = 0; i < 512; i++) {
		float delta = 8.0f * (i - 256);
		float gain = (1.0f - cfg->alpha) + cfg->alpha * exp2f(delta / 256.0f);

		buf[i] = (uint16_t)sat16(256.0f * log2f(gain));
	}
	ZSDR_RETURN_IF_ERROR(zsdr_fpga_reg_write(dev, ZSDR_FPGA_AVG_LUT, buf, 512));

	/*
	 * |X|^2 of a full-scale tone (amplitude fs) is (fs sum w)^2: that is 0 dB. The
	 * waterfall maps wf_min_db..wf_max_db onto its indices, the trace tr_top_db..tr_bottom_db
	 * onto its rows; the gains are 8.8 and below 128.
	 */
	float full_scale = cfg->full_scale > 0.0f ? cfg->full_scale : 32768.0f;
	float l_offset = -512.0f * log2f(full_scale * sum);
	float wf_span = zsdr_fpga_db_to_l(cfg->wf_max_db) - zsdr_fpga_db_to_l(cfg->wf_min_db);
	float tr_span = zsdr_fpga_db_to_l(cfg->tr_top_db) - zsdr_fpga_db_to_l(cfg->tr_bottom_db);
	uint16_t avg = cfg->alpha < 1.0f;
	const uint16_t regs[] = {
		/* DSP_CTRL is written last, by zsdr_fpga_dsp_run(). */
		[ZSDR_FPGA_REG_FFT_CFG - ZSDR_FPGA_REG_FFT_CFG] = cfg->log2n | cfg->frames_per_line << 8,
		[ZSDR_FPGA_REG_L_OFFSET - ZSDR_FPGA_REG_FFT_CFG] = (uint16_t)sat16(l_offset),
		[ZSDR_FPGA_REG_AVG_C_HI - ZSDR_FPGA_REG_FFT_CFG] =
			(uint16_t)sat16(256.0f * log2f(cfg->alpha)),
		[ZSDR_FPGA_REG_AVG_C_LO - ZSDR_FPGA_REG_FFT_CFG] =
			avg ? (uint16_t)sat16(256.0f * log2f(1.0f - cfg->alpha)) : (uint16_t)INT16_MIN,
		[ZSDR_FPGA_REG_COLS - ZSDR_FPGA_REG_FFT_CFG] = cfg->cols,
		[ZSDR_FPGA_REG_ZOOM_START - ZSDR_FPGA_REG_FFT_CFG] = cfg->zoom_start,
		[ZSDR_FPGA_REG_ZOOM_STEP - ZSDR_FPGA_REG_FFT_CFG] =
			cfg->zoom_step ? cfg->zoom_step : (uint16_t)((fft_size << 8) / cfg->cols),
		[ZSDR_FPGA_REG_WF_LO - ZSDR_FPGA_REG_FFT_CFG] =
			(uint16_t)zsdr_fpga_db_to_l(cfg->wf_min_db),
		[ZSDR_FPGA_REG_WF_GAIN - ZSDR_FPGA_REG_FFT_CFG] =
			(uint16_t)MIN(lroundf(WF_TOP * 256.0f / wf_span), 32767),
		[ZSDR_FPGA_REG_TR_TOP - ZSDR_FPGA_REG_FFT_CFG] =
			(uint16_t)zsdr_fpga_db_to_l(cfg->tr_top_db),
		[ZSDR_FPGA_REG_TR_GAIN - ZSDR_FPGA_REG_FFT_CFG] =
			(uint16_t)MIN(lroundf((cfg->tr_rows - 1) * 256.0f / tr_span), 32767),
	};

	BUILD_ASSERT(ZSDR_FPGA_REG_TR_GAIN - ZSDR_FPGA_REG_FFT_CFG == 11,
		     "the DSP registers are consecutive");
	ZSDR_RETURN_IF_ERROR(
		zsdr_fpga_reg_write(dev, ZSDR_FPGA_REG_FFT_CFG, regs, ARRAY_SIZE(regs)));
	return zsdr_fpga_dsp_run(dev, false, cfg);
}

int zsdr_fpga_dsp_run(const struct device *dev, bool running, const struct zsdr_fpga_dsp *cfg)
{
	const uint16_t reset = 1;
	uint16_t ctrl = (running ? BIT(0) : 0) | (cfg->alpha < 1.0f ? BIT(1) : 0) |
			(cfg->overlap ? BIT(2) : 0);
	int ret;

	ret = zsdr_fpga_reg_write(dev, ZSDR_FPGA_REG_AVG_RESET, &reset, 1);
	if (ret == 0) {
		ret = zsdr_fpga_reg_write(dev, ZSDR_FPGA_REG_DSP_CTRL, &ctrl, 1);
	}
	return ret;
}

int zsdr_fpga_samples(const struct device *dev, uint8_t format, bool resync, const void *data,
		      size_t len)
{
	const uint8_t head[2] = {
		ZSDR_FPGA_OP_SAMPLES, format | (resync ? ZSDR_FPGA_SAMPLES_RESYNC : 0),
	};

	return zsdr_fpga_write(dev, head, sizeof(head), data, len);
}

int zsdr_fpga_dsp_columns(const struct device *dev, int16_t *level_l, size_t column_count)
{
	return zsdr_fpga_reg_read(dev, ZSDR_FPGA_COLV, (uint16_t *)level_l, column_count);
}
