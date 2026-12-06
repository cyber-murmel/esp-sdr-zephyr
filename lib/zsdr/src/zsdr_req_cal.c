/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The protocol's crystal calibration requests on the library (zsdr_req_cal.h).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <zsdr/zsdr.h>
#include <zsdr/zsdr_cal.h>

#include <zsdr/zsdr_req_cal.h>
#include <zsdr/zsdr_proto.h>

BUILD_ASSERT(ZSDR_REQ_CAL_POINTS == ZSDR_CAL_POINTS);
BUILD_ASSERT(ZSDR_TEMP_UNKNOWN == ZSDR_CAL_TEMP_UNKNOWN);

/* What storing the last ZSDR_REQ_SET_CAL gave. */
static int16_t last_store;

static void rec_out(const struct zsdr_cal_record *rec, struct zsdr_cal_rec *out)
{
	*out = (struct zsdr_cal_rec){
		.ppb = rec->ppb,
		.spread_ppb = rec->spread_ppb,
		.carrier_khz = rec->carrier_khz,
		.cell_id = rec->cell_id,
		.estimates = rec->estimates,
		.temp_dc = rec->temp_dc,
		.points = MIN(rec->points, (uint8_t)ZSDR_REQ_CAL_POINTS),
	};
	for (uint8_t i = 0; i < out->points; i++) {
		out->point[i].temp_dc = rec->point[i].temp_dc;
		out->point[i].ppb = rec->point[i].ppb;
	}
}

static void rec_in(const struct zsdr_cal_rec *wire_rec, struct zsdr_cal_record *rec)
{
	*rec = (struct zsdr_cal_record){
		.ppb = wire_rec->ppb,
		.spread_ppb = wire_rec->spread_ppb,
		.carrier_khz = wire_rec->carrier_khz,
		.cell_id = wire_rec->cell_id,
		.estimates = wire_rec->estimates,
		.temp_dc = wire_rec->temp_dc,
		.points = MIN(wire_rec->points, (uint8_t)ZSDR_CAL_POINTS),
	};
	for (uint8_t i = 0; i < rec->points; i++) {
		rec->point[i].temp_dc = wire_rec->point[i].temp_dc;
		rec->point[i].ppb = wire_rec->point[i].ppb;
	}
}

int zsdr_cal_get(uint8_t *buf, size_t max)
{
	struct zsdr_cal_record rec, stored;
	struct zsdr_req_cal cal = {0};
	int16_t temp_dc_reading;

	zsdr_get_freq_corr_model(&rec);
	cal.corr_ppb = zsdr_get_freq_corr_ppb();
	cal.lo_residual_hz = zsdr_get_lo_residual_hz();
	cal.temp_dc = zsdr_get_temp_dc(&temp_dc_reading) == 0 ? temp_dc_reading : ZSDR_TEMP_UNKNOWN;
	cal.stored = (int16_t)zsdr_cal_load(&stored);
	cal.last_store = last_store;
	rec_out(&rec, &cal.rec);
	memcpy(buf, &cal, MIN(max, sizeof(cal)));
	return (int)MIN(max, sizeof(cal));
}

/* -ERANGE from the library is applied, the VCO outside its window (zsdr_set_freq()). */
static int applied(int ret)
{
	return ret == -ERANGE ? 0 : ret;
}

int zsdr_cal_set(uint16_t opcode, const uint8_t *data, size_t len)
{
	struct zsdr_cal_record rec = {.cell_id = -1, .temp_dc = ZSDR_CAL_TEMP_UNKNOWN};
	int ret;

	switch (opcode) {
	case ZSDR_CAL_ADD: {
		struct zsdr_cal_meas meas;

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
	case ZSDR_CAL_SET:
		if (len != 4U) {
			return -EINVAL;
		}
		rec.ppb = (int32_t)sys_get_le32(data);
		break;
	case ZSDR_CAL_CLEAR:
		if (len != 0U) {
			return -EINVAL;
		}
		ret = zsdr_set_freq_corr_ppb(0);
		last_store = (int16_t)zsdr_cal_clear();
		return applied(ret);
	case ZSDR_CAL_LOAD: {
		struct zsdr_cal_rec wire_rec;

		if (len != sizeof(wire_rec)) {
			return -EINVAL;
		}
		memcpy(&wire_rec, data, sizeof(wire_rec));
		if (wire_rec.ppb < -ZSDR_FREQ_CORR_MAX_PPB || wire_rec.ppb > ZSDR_FREQ_CORR_MAX_PPB) {
			return -EINVAL;
		}
		rec_in(&wire_rec, &rec);
		ret = zsdr_set_freq_corr_model(&rec);
		if (ret != 0 && ret != -ERANGE) {
			return ret;
		}
		last_store = (int16_t)zsdr_cal_save(&rec);
		return 0;
	}
	default:
		return -EINVAL;
	}
	ret = zsdr_cal_update(&rec, NULL);
	if (ret == -EINVAL) {
		return ret;
	}
	last_store = (int16_t)ret;
	return 0;
}
