/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The protocol's crystal calibration requests (ZSDR_REQ_GET_CAL, ZSDR_REQ_SET_CAL) on the
 * library's correction (zsdr_cal.h), for an app with the radio on its chip.
 */

#ifndef APP_ZSDR_CAL_H_
#define APP_ZSDR_CAL_H_

#include <stddef.h>
#include <stdint.h>

/* ZSDR_REQ_GET_CAL: struct zsdr_req_cal into buf; its size (at most max). */
int zsdr_cal_get(uint8_t *buf, size_t max);

/*
 * ZSDR_REQ_SET_CAL with wValue @p opcode and its data: 0 once applied (what storing it gave is
 * struct zsdr_req_cal last_store), -EINVAL for a bad request or a correction out of range.
 * It retunes: call it while the radio is idle.
 */
int zsdr_cal_set(uint16_t opcode, const uint8_t *data, size_t len);

#endif /* APP_ZSDR_CAL_H_ */
