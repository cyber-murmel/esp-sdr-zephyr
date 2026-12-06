/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "tx_tune.h"

void tx_tune_clear(struct tx_tune *t)
{
	t->valid = false;
	t->lo_ok = false;
	t->mhz = 0U;
	t->khz = 0;
}

int tx_tune_init(struct tx_tune *t, uint32_t mhz, tx_tune_set_lo_t set_lo)
{
	int ret;

	tx_tune_clear(t);
	ret = set_lo(mhz, 0);
	if (ret == 0) {
		t->valid = true;
		t->lo_ok = true;
		t->mhz = mhz;
	}
	return ret;
}

int tx_tune_apply(struct tx_tune *t, uint32_t cur_mhz, int32_t cur_khz, tx_tune_set_lo_t set_lo)
{
	int ret;

	if (!t->valid || (t->lo_ok && cur_mhz == t->mhz && cur_khz == t->khz)) {
		return 0;
	}
	ret = set_lo(t->mhz, t->khz);
	t->lo_ok = ret == 0;
	return ret;
}

bool tx_tune_rf_ok(const struct tx_tune *t, bool (*ok)(uint32_t mhz, int32_t khz, uint32_t k, uint32_t msps), uint32_t k,
		   uint32_t msps)
{
	return t->valid && ok(t->mhz, t->khz, k, msps);
}
