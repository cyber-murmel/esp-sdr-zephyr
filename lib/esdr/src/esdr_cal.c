/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The protocol's crystal calibration requests on the library (esdr_cal.h).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_cal.h>

#include <esp_sdr/esdr_cal.h>
#include <esp_sdr/esdr_proto.h>

BUILD_ASSERT(ESDR_CAL_POINTS == ESP_SDR_CAL_POINTS);
BUILD_ASSERT(ESDR_TEMP_UNKNOWN == ESP_SDR_CAL_TEMP_UNKNOWN);

/* What storing the last ESDR_REQ_SET_CAL gave. */
static int16_t last_store;

static void rec_out(const struct esp_sdr_cal_record *rec, struct esdr_cal_rec *out)
{
	*out = (struct esdr_cal_rec){
		.ppb = rec->ppb,
		.spread_ppb = rec->spread_ppb,
		.carrier_khz = rec->carrier_khz,
		.cell_id = rec->cell_id,
		.estimates = rec->estimates,
		.temp_dc = rec->temp_dc,
		.points = MIN(rec->points, (uint8_t)ESDR_CAL_POINTS),
	};
	for (uint8_t i = 0; i < out->points; i++) {
		out->point[i].temp_dc = rec->point[i].temp_dc;
		out->point[i].ppb = rec->point[i].ppb;
	}
}

static void rec_in(const struct esdr_cal_rec *wire_rec, struct esp_sdr_cal_record *rec)
{
	*rec = (struct esp_sdr_cal_record){
		.ppb = wire_rec->ppb,
		.spread_ppb = wire_rec->spread_ppb,
		.carrier_khz = wire_rec->carrier_khz,
		.cell_id = wire_rec->cell_id,
		.estimates = wire_rec->estimates,
		.temp_dc = wire_rec->temp_dc,
		.points = MIN(wire_rec->points, (uint8_t)ESP_SDR_CAL_POINTS),
	};
	for (uint8_t i = 0; i < rec->points; i++) {
		rec->point[i].temp_dc = wire_rec->point[i].temp_dc;
		rec->point[i].ppb = wire_rec->point[i].ppb;
	}
}

int esdr_cal_get(uint8_t *buf, size_t max)
{
	struct esp_sdr_cal_record rec, stored;
	struct esdr_cal cal = {0};
	int16_t temp_dc_reading;

	esp_sdr_get_freq_corr_model(&rec);
	cal.corr_ppb = esp_sdr_get_freq_corr_ppb();
	cal.lo_residual_hz = esp_sdr_get_lo_residual_hz();
	cal.temp_dc = esp_sdr_get_temp_dc(&temp_dc_reading) == 0 ? temp_dc_reading : ESDR_TEMP_UNKNOWN;
	cal.stored = (int16_t)esp_sdr_cal_load(&stored);
	cal.last_store = last_store;
	rec_out(&rec, &cal.rec);
	memcpy(buf, &cal, MIN(max, sizeof(cal)));
	return (int)MIN(max, sizeof(cal));
}

/* -ERANGE from the library is applied, the VCO outside its window (esp_sdr_set_freq()). */
static int applied(int ret)
{
	return ret == -ERANGE ? 0 : ret;
}

int esdr_cal_set(uint16_t opcode, const uint8_t *data, size_t len)
{
	struct esp_sdr_cal_record rec = {.cell_id = -1, .temp_dc = ESP_SDR_CAL_TEMP_UNKNOWN};
	int ret;

	switch (opcode) {
	case ESDR_CAL_ADD: {
		struct esdr_cal_meas meas;

		if (len != sizeof(meas)) {
			return -EINVAL;
		}
		memcpy(&meas, data, sizeof(meas));
		rec.ppb = meas.ppb;
		rec.spread_ppb = meas.spread_ppb;
		rec.carrier_khz = meas.carrier_khz;
		rec.cell_id = meas.cell_id;
		rec.estimates = meas.estimates;
		rec.temp_dc = meas.temp_dc;
		break;
	}
	case ESDR_CAL_SET:
		if (len != 4U) {
			return -EINVAL;
		}
		rec.ppb = (int32_t)sys_get_le32(data);
		break;
	case ESDR_CAL_CLEAR:
		if (len != 0U) {
			return -EINVAL;
		}
		ret = esp_sdr_set_freq_corr_ppb(0);
		last_store = (int16_t)esp_sdr_cal_clear();
		return applied(ret);
	case ESDR_CAL_LOAD: {
		struct esdr_cal_rec wire_rec;

		if (len != sizeof(wire_rec)) {
			return -EINVAL;
		}
		memcpy(&wire_rec, data, sizeof(wire_rec));
		if (wire_rec.ppb < -ESP_SDR_FREQ_CORR_MAX_PPB || wire_rec.ppb > ESP_SDR_FREQ_CORR_MAX_PPB) {
			return -EINVAL;
		}
		rec_in(&wire_rec, &rec);
		ret = esp_sdr_set_freq_corr_model(&rec);
		if (ret != 0 && ret != -ERANGE) {
			return ret;
		}
		last_store = (int16_t)esp_sdr_cal_save(&rec);
		return 0;
	}
	default:
		return -EINVAL;
	}
	ret = esp_sdr_cal_update(&rec, NULL);
	if (ret == -EINVAL) {
		return ret;
	}
	last_store = (int16_t)ret;
	return 0;
}
