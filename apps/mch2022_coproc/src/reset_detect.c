/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <esp_sdr/mch2022_coproc.h>

#include "reset_detect.h"

void reset_detect_init(struct reset_detect *detector, uint8_t mode)
{
	*detector = (struct reset_detect){.mode = mode};
}

void reset_detect_clear(struct reset_detect *detector)
{
	detector->download_state = 0;
	detector->app_state = 0;
}

enum reset_action reset_detect_stock(struct reset_detect *detector, bool dtr, bool rts,
				     bool reset_active)
{
	const bool dtr2 = dtr || detector->prev_dtr;
	const bool rts2 = rts || detector->prev_rts;
	enum reset_action action = RESET_ACTION_NONE;

	if (!reset_active) {
		if (detector->download_state == 0U && dtr2 && rts2) {
			detector->download_state = 1;
		}
		if (detector->download_state == 1U && dtr2 && !rts2) {
			detector->download_state = 2;
		}
		if (detector->download_state == 2U && !dtr2 && rts2) {
			detector->download_state = 3;
		}
		if (detector->download_state == 3U && dtr2 && rts2) {
			action = RESET_ACTION_DOWNLOAD;
		}
		if (detector->app_state == 0U && !dtr2 && rts2) {
			detector->app_state = 1;
		}
		if (detector->app_state == 1U && !dtr2 && !rts2) {
			action = RESET_ACTION_APP;
		}
	}
	detector->prev_dtr = dtr;
	detector->prev_rts = rts;
	if (action != RESET_ACTION_NONE) {
		reset_detect_clear(detector);
	}
	return action;
}

struct reset_lines reset_detect_circuit(bool dtr, bool rts)
{
	return (struct reset_lines){.en_low = rts && !dtr, .io0_low = dtr && !rts};
}
