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

static uint16_t rx_max(const struct esdr_req_ctx *r)
{
	return r->ops->rx_gain_max != NULL ? r->ops->rx_gain_max(r->ctx) : r->caps->rx_gain_max;
}

static uint16_t tx_max(const struct esdr_req_ctx *r)
{
	return r->ops->tx_gain_max != NULL ? r->ops->tx_gain_max(r->ctx) : r->caps->tx_gain_max;
}

int esdr_req_out(const struct esdr_req_ctx *r, uint8_t req, uint16_t value, const uint8_t *data,
		 uint16_t len)
{
	const struct esdr_req_caps *c = r->caps;
	const struct esdr_req_ops *o = r->ops;

	switch (req) {
	case ESDR_REQ_RESET:
		return o->reset != NULL ? o->reset(r->ctx) : -ENOTSUP;
	case ESDR_REQ_SET_MODE:
		if (c->mode_drain && value == (ESDR_MODE_OFF | ESDR_MODE_F_DRAIN)) {
			value = ESDR_MODE_OFF;
		}
		if (value >= 32U || (c->modes & BIT(value)) == 0U) {
			return -ENOTSUP;
		}
		return o->set_mode != NULL ? o->set_mode(r->ctx, value) : -ENOTSUP;
	case ESDR_REQ_SET_FREQ:
		if (len != 8U || !esdr_freq_ok(sys_get_le64(data))) {
			return -EINVAL;
		}
		return o->set_freq != NULL ? o->set_freq(r->ctx, sys_get_le64(data)) : -ENOTSUP;
	case ESDR_REQ_SET_SAMPLE_RATE: {
		uint32_t hz;

		if (len != 4U) {
			return -EINVAL;
		}
		hz = c->rate_list != NULL ?
			     esdr_rate_round_list(c->rate_list, c->rate_list_n, sys_get_le32(data)) :
			     esdr_rate_round(c->rate_max_hz, c->rate_count, sys_get_le32(data));
		return o->set_rate != NULL ? o->set_rate(r->ctx, hz) : -ENOTSUP;
	}
	case ESDR_REQ_SET_RX_GAIN:
		if (value != ESDR_GAIN_AUTO && value > rx_max(r)) {
			return -EINVAL;
		}
		return o->set_rx_gain != NULL ? o->set_rx_gain(r->ctx, value) : -ENOTSUP;
	case ESDR_REQ_SET_TX_GAIN:
		if (o->set_tx_gain == NULL) {
			return value == 0U ? 0 : -ENOTSUP;
		}
		if (value > tx_max(r)) {
			return -EINVAL;
		}
		return o->set_tx_gain(r->ctx, value);
	case ESDR_REQ_SET_BANDWIDTH:
		if (len != 4U) {
			return -EINVAL;
		}
		return o->set_bandwidth != NULL ? o->set_bandwidth(r->ctx, sys_get_le32(data)) :
						  -ENOTSUP;
	case ESDR_REQ_SET_FORMAT:
		if (!format_ok(c->formats, value)) {
			return -EINVAL;
		}
		return o->set_format != NULL ? o->set_format(r->ctx, (uint8_t)value) : 0;
	case ESDR_REQ_SET_FREQ_CORR: {
		int32_t ppb;

		if (len != 4U) {
			return -EINVAL;
		}
		ppb = (int32_t)sys_get_le32(data);
		if (c->freq_corr_max_ppb != 0 && !IN_RANGE(ppb, -c->freq_corr_max_ppb,
							   c->freq_corr_max_ppb)) {
			return -EINVAL;
		}
		return o->set_freq_corr != NULL ? o->set_freq_corr(r->ctx, ppb) : -ENOTSUP;
	}
	case ESDR_REQ_SET_OPTIONS:
		return o->set_options != NULL ? o->set_options(r->ctx, value & c->options_mask) : 0;
	case ESDR_REQ_SET_DIGITAL_GAIN:
		if (o->set_dgain == NULL) {
			return value == ESDR_DGAIN_DEFAULT || value == 0U ? 0 : -ENOTSUP;
		}
		if (!esdr_dgain_ok(value)) {
			return -EINVAL;
		}
		return o->set_dgain(r->ctx, value);
	case ESDR_REQ_SET_CAL: {
		int ret;

		if (o->cal_begin == NULL) {
			return -ENOTSUP;
		}
		ret = o->cal_begin(r->ctx);
		return ret != 0 ? ret : esdr_cal_set(value, data, len);
	}
	default:
		return o->out_other != NULL ? o->out_other(r->ctx, req, value, data, len) :
					      -ENOTSUP;
	}
}

int esdr_req_in(const struct esdr_req_ctx *r, uint8_t req, uint16_t value, uint8_t *buf,
		uint16_t max)
{
	const struct esdr_req_caps *c = r->caps;
	const struct esdr_req_ops *o = r->ops;

	switch (req) {
	case ESDR_REQ_GET_INFO: {
		struct esdr_info info;

		esdr_info_init(&info, c->rate_max_hz, c->rate_count, rx_max(r), tx_max(r),
			       c->firmware);
		if (c->info_freq_min_hz != 0U) {
			info.freq_min_hz = c->info_freq_min_hz;
		}
		if (c->info_freq_max_hz != 0U) {
			info.freq_max_hz = c->info_freq_max_hz;
		}
		info.caps = (uint16_t)(c->info_caps | (c->rate_list != NULL ? ESDR_CAP_RATE_LIST : 0U));
		memcpy(buf, &info, MIN((size_t)max, sizeof(info)));
		return (int)MIN((size_t)max, sizeof(info));
	}
	case ESDR_REQ_GET_RATES: {
		size_t n;

		if (c->rate_list == NULL) {
			return -ENOTSUP;
		}
		n = MIN((size_t)max / 4U, (size_t)c->rate_list_n);
		for (size_t k = 0; k < n; k++) {
			sys_put_le32(c->rate_list[k], buf + 4U * k);
		}
		return (int)(4U * n);
	}
	case ESDR_REQ_GET_STATE: {
		struct esdr_state st = {0};

		if (o->get_state == NULL) {
			return -ENOTSUP;
		}
		o->get_state(r->ctx, &st);
		memcpy(buf, &st, MIN((size_t)max, sizeof(st)));
		return (int)MIN((size_t)max, sizeof(st));
	}
	case ESDR_REQ_GET_STATS: {
		const struct esdr_stats *st;

		if (o->get_stats == NULL) {
			return -ENOTSUP;
		}
		st = o->get_stats(r->ctx);
		memcpy(buf, st, MIN((size_t)max, sizeof(*st)));
		return (int)MIN((size_t)max, sizeof(*st));
	}
	case ESDR_REQ_GET_TEMP: {
		int16_t dc;
		int ret = esp_sdr_get_temp_dc(&dc);

		if (ret != 0) {
			return ret;
		}
		if (max < 2U) {
			return -EINVAL;
		}
		sys_put_le16((uint16_t)dc, buf);
		return 2;
	}
	case ESDR_REQ_GET_CAL:
		return esdr_cal_get(buf, max);
	default:
		return o->in_other != NULL ? o->in_other(r->ctx, req, value, buf, max) : -ENOTSUP;
	}
}

void esdr_lo_split(uint64_t hz, int32_t ppb, struct esdr_lo_split *out)
{
	int64_t corr = (int64_t)hz * ppb / 1000000000LL;
	int64_t lo = (int64_t)hz - corr;
	int32_t rest;

	out->corr_hz = corr;
	out->mhz = (uint32_t)((lo + 500000) / 1000000);
	rest = (int32_t)(lo - (int64_t)out->mhz * 1000000);
	out->khz = (rest + (rest < 0 ? -500 : 500)) / 1000;
}
