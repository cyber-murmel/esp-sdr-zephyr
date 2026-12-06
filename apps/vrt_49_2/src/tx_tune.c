/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "tx_tune.h"

void tx_tune_set(struct tx_tune *t, uint32_t mhz, int32_t khz)
{
	t->mhz = mhz;
	t->khz = khz;
	t->valid = true;
}

void tx_tune_clear(struct tx_tune *t)
{
	t->valid = false;
	t->mhz = 0U;
	t->khz = 0;
}

int tx_tune_apply(const struct tx_tune *t, uint32_t cur_mhz, int32_t cur_khz, int (*set_lo)(uint32_t mhz, int32_t khz))
{
	if (!t->valid || (cur_mhz == t->mhz && cur_khz == t->khz)) {
		return 0;
	}
	return set_lo(t->mhz, t->khz);
}
