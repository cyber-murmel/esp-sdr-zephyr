/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The osmosdr request core, see esdr_req.h.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esdr_cal.h>
#include <esp_sdr/esdr_dev.h>
#include <esp_sdr/esdr_req.h>
#include <esp_sdr/esp_sdr.h>

static bool format_ok(uint32_t formats, uint16_t bits)
{
	return bits < 32U && (formats & BIT(bits)) != 0U;
}

static uint16_t rx_max(const struct esdr_req_ctx *req_ctx)
{
	return req_ctx->ops->rx_gain_max != NULL ? req_ctx->ops->rx_gain_max(req_ctx->ctx) :
						   req_ctx->caps->rx_gain_max;
}

static uint16_t tx_max(const struct esdr_req_ctx *req_ctx)
{
	return req_ctx->ops->tx_gain_max != NULL ? req_ctx->ops->tx_gain_max(req_ctx->ctx) :
						   req_ctx->caps->tx_gain_max;
}

static int out_set_mode(const struct esdr_req_ctx *req_ctx, uint16_t value)
{
	const struct esdr_req_caps *caps = req_ctx->caps;
	const struct esdr_req_ops *ops = req_ctx->ops;

	if (caps->mode_drain && value == (ESDR_MODE_OFF | ESDR_MODE_F_DRAIN)) {
		value = ESDR_MODE_OFF;
	}
	if (value >= 32U || (caps->modes & BIT(value)) == 0U) {
		return -ENOTSUP;
	}
	return ops->set_mode != NULL ? ops->set_mode(req_ctx->ctx, value) : -ENOTSUP;
}

static int out_set_freq(const struct esdr_req_ctx *req_ctx, const uint8_t *data, uint16_t len)
{
	const struct esdr_req_ops *ops = req_ctx->ops;

	if (len != 8U || !esdr_freq_ok(sys_get_le64(data))) {
		return -EINVAL;
	}
	return ops->set_freq != NULL ? ops->set_freq(req_ctx->ctx, sys_get_le64(data)) : -ENOTSUP;
}

static int out_set_sample_rate(const struct esdr_req_ctx *req_ctx, const uint8_t *data,
			       uint16_t len)
{
	const struct esdr_req_caps *caps = req_ctx->caps;
	const struct esdr_req_ops *ops = req_ctx->ops;
	uint32_t rate_hz;

	if (len != 4U) {
		return -EINVAL;
	}
	rate_hz = caps->rate_list != NULL ?
			  esdr_rate_round_list(caps->rate_list, caps->rate_list_n,
					       sys_get_le32(data)) :
			  esdr_rate_round(caps->rate_max_hz, caps->rate_count, sys_get_le32(data));
	return ops->set_rate != NULL ? ops->set_rate(req_ctx->ctx, rate_hz) : -ENOTSUP;
}

static int out_set_tx_gain(const struct esdr_req_ctx *req_ctx, uint16_t value)
{
	const struct esdr_req_ops *ops = req_ctx->ops;

	if (ops->set_tx_gain == NULL) {
		return value == 0U ? 0 : -ENOTSUP;
	}
	if (value > tx_max(req_ctx)) {
		return -EINVAL;
	}
	return ops->set_tx_gain(req_ctx->ctx, value);
}

static int out_set_freq_corr(const struct esdr_req_ctx *req_ctx, const uint8_t *data,
			     uint16_t len)
{
	const struct esdr_req_caps *caps = req_ctx->caps;
	const struct esdr_req_ops *ops = req_ctx->ops;
	int32_t ppb;

	if (len != 4U) {
		return -EINVAL;
	}
	ppb = (int32_t)sys_get_le32(data);
	if (caps->freq_corr_max_ppb != 0 &&
	    !IN_RANGE(ppb, -caps->freq_corr_max_ppb, caps->freq_corr_max_ppb)) {
		return -EINVAL;
	}
	return ops->set_freq_corr != NULL ? ops->set_freq_corr(req_ctx->ctx, ppb) : -ENOTSUP;
}

static int out_set_dgain(const struct esdr_req_ctx *req_ctx, uint16_t value)
{
	const struct esdr_req_ops *ops = req_ctx->ops;

	if (ops->set_dgain == NULL) {
		return value == ESDR_DGAIN_DEFAULT || value == 0U ? 0 : -ENOTSUP;
	}
	if (!esdr_dgain_ok(value)) {
		return -EINVAL;
	}
	return ops->set_dgain(req_ctx->ctx, value);
}

static int out_set_cal(const struct esdr_req_ctx *req_ctx, uint16_t value, const uint8_t *data,
		       uint16_t len)
{
	const struct esdr_req_ops *ops = req_ctx->ops;
	int ret;

	if (ops->cal_begin == NULL) {
		return -ENOTSUP;
	}
	ret = ops->cal_begin(req_ctx->ctx);
	return ret != 0 ? ret : esdr_cal_set(value, data, len);
}

int esdr_req_out(const struct esdr_req_ctx *req_ctx, uint8_t req, uint16_t value,
		 const uint8_t *data, uint16_t len)
{
	const struct esdr_req_caps *caps = req_ctx->caps;
	const struct esdr_req_ops *ops = req_ctx->ops;

	switch (req) {
	case ESDR_REQ_RESET:
		return ops->reset != NULL ? ops->reset(req_ctx->ctx) : -ENOTSUP;
	case ESDR_REQ_SET_MODE:
		return out_set_mode(req_ctx, value);
	case ESDR_REQ_SET_FREQ:
		return out_set_freq(req_ctx, data, len);
	case ESDR_REQ_SET_SAMPLE_RATE:
		return out_set_sample_rate(req_ctx, data, len);
	case ESDR_REQ_SET_RX_GAIN:
		if (value != ESDR_GAIN_AUTO && value > rx_max(req_ctx)) {
			return -EINVAL;
		}
		return ops->set_rx_gain != NULL ? ops->set_rx_gain(req_ctx->ctx, value) : -ENOTSUP;
	case ESDR_REQ_SET_TX_GAIN:
		return out_set_tx_gain(req_ctx, value);
	case ESDR_REQ_SET_BANDWIDTH:
		if (len != 4U) {
			return -EINVAL;
		}
		return ops->set_bandwidth != NULL ?
			       ops->set_bandwidth(req_ctx->ctx, sys_get_le32(data)) :
			       -ENOTSUP;
	case ESDR_REQ_SET_FORMAT:
		if (!format_ok(caps->formats, value)) {
			return -EINVAL;
		}
		return ops->set_format != NULL ? ops->set_format(req_ctx->ctx, (uint8_t)value) : 0;
	case ESDR_REQ_SET_FREQ_CORR:
		return out_set_freq_corr(req_ctx, data, len);
	case ESDR_REQ_SET_OPTIONS:
		return ops->set_options != NULL ?
			       ops->set_options(req_ctx->ctx, value & caps->options_mask) :
			       0;
	case ESDR_REQ_SET_DIGITAL_GAIN:
		return out_set_dgain(req_ctx, value);
	case ESDR_REQ_SET_CAL:
		return out_set_cal(req_ctx, value, data, len);
	default:
		return ops->out_other != NULL ?
			       ops->out_other(req_ctx->ctx, req, value, data, len) :
			       -ENOTSUP;
	}
}

int esdr_req_in(const struct esdr_req_ctx *req_ctx, uint8_t req, uint16_t value, uint8_t *buf,
		uint16_t max)
{
	const struct esdr_req_caps *caps = req_ctx->caps;
	const struct esdr_req_ops *ops = req_ctx->ops;

	switch (req) {
	case ESDR_REQ_GET_INFO: {
		struct esdr_info info;

		esdr_info_init(&info, caps->rate_max_hz, caps->rate_count, rx_max(req_ctx), tx_max(req_ctx),
			       caps->firmware);
		if (caps->info_freq_min_hz != 0U) {
			info.freq_min_hz = caps->info_freq_min_hz;
		}
		if (caps->info_freq_max_hz != 0U) {
			info.freq_max_hz = caps->info_freq_max_hz;
		}
		info.caps = (uint16_t)(caps->info_caps | (caps->rate_list != NULL ? ESDR_CAP_RATE_LIST : 0U));
		memcpy(buf, &info, MIN((size_t)max, sizeof(info)));
		return (int)MIN((size_t)max, sizeof(info));
	}
	case ESDR_REQ_GET_RATES: {
		size_t rates_returned;

		if (caps->rate_list == NULL) {
			return -ENOTSUP;
		}
		rates_returned = MIN((size_t)max / 4U, (size_t)caps->rate_list_n);
		for (size_t k = 0; k < rates_returned; k++) {
			sys_put_le32(caps->rate_list[k], buf + 4U * k);
		}
		return (int)(4U * rates_returned);
	}
	case ESDR_REQ_GET_STATE: {
		struct esdr_state state = {0};

		if (ops->get_state == NULL) {
			return -ENOTSUP;
		}
		ops->get_state(req_ctx->ctx, &state);
		memcpy(buf, &state, MIN((size_t)max, sizeof(state)));
		return (int)MIN((size_t)max, sizeof(state));
	}
	case ESDR_REQ_GET_STATS: {
		const struct esdr_stats *stats;

		if (ops->get_stats == NULL) {
			return -ENOTSUP;
		}
		stats = ops->get_stats(req_ctx->ctx);
		memcpy(buf, stats, MIN((size_t)max, sizeof(*stats)));
		return (int)MIN((size_t)max, sizeof(*stats));
	}
	case ESDR_REQ_GET_TEMP: {
		int16_t temp_dc_reading;
		int ret = esp_sdr_get_temp_dc(&temp_dc_reading);

		if (ret != 0) {
			return ret;
		}
		if (max < 2U) {
			return -EINVAL;
		}
		sys_put_le16((uint16_t)temp_dc_reading, buf);
		return 2;
	}
	case ESDR_REQ_GET_CAL:
		return esdr_cal_get(buf, max);
	default:
		return ops->in_other != NULL ? ops->in_other(req_ctx->ctx, req, value, buf, max) : -ENOTSUP;
	}
}

void esdr_lo_split(uint64_t freq_hz, int32_t ppb, struct esdr_lo_split *out)
{
	int64_t corr = (int64_t)freq_hz * ppb / 1000000000LL;
	int64_t lo_hz = (int64_t)freq_hz - corr;
	int32_t rest;

	out->corr_hz = corr;
	out->mhz = (uint32_t)((lo_hz + 500000) / 1000000);
	rest = (int32_t)(lo_hz - (int64_t)out->mhz * 1000000);
	out->khz = (rest + (rest < 0 ? -500 : 500)) / 1000;
}
