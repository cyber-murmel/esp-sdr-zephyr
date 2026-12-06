/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "tx_tune.h"

void tx_tune_clear(struct tx_tune *tune)
{
	tune->valid = false;
	tune->lo_ok = false;
	tune->mhz = 0U;
	tune->khz = 0;
}

int tx_tune_init(struct tx_tune *tune, uint32_t mhz, tx_tune_set_lo_t set_lo)
{
	int ret;

	tx_tune_clear(tune);
	ret = set_lo(mhz, 0);
	if (ret == 0) {
		tune->valid = true;
		tune->lo_ok = true;
		tune->mhz = mhz;
	}
	return ret;
}

int tx_tune_apply(struct tx_tune *tune, uint32_t cur_mhz, int32_t cur_khz, tx_tune_set_lo_t set_lo)
{
	int ret;

	if (!tune->valid || (tune->lo_ok && cur_mhz == tune->mhz && cur_khz == tune->khz)) {
		return 0;
	}
	ret = set_lo(tune->mhz, tune->khz);
	tune->lo_ok = ret == 0;
	return ret;
}

bool tx_tune_rf_ok(const struct tx_tune *tune, bool (*ok)(uint32_t mhz, int32_t khz, uint32_t k, uint32_t msps), uint32_t k,
		   uint32_t msps)
{
	return tune->valid && ok(tune->mhz, tune->khz, k, msps);
}
