/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit test of apps/lora/src/cal_math.c: mean and spread of the carrier offsets and the new
 * crystal correction, with the sign of the derivation in cal.c.
 */
#include <errno.h>
#include <math.h>

#include <zephyr/ztest.h>

#include "cal_math.h"

ZTEST(lora_cal, test_stats)
{
	const float cfo[] = {-17010.0f, -16990.0f, -17000.0f, -17020.0f, -16980.0f};
	struct lora_cal_stats st;

	lora_cal_stats(cfo, ARRAY_SIZE(cfo), &st);
	zassert_equal(st.n, 5U);
	zassert_within(st.mean_hz, -17000.0, 1e-6);
	zassert_within(st.sd_hz, sqrt(250.0), 1e-3, "%f", st.sd_hz);
	zassert_within(st.min_hz, -17020.0, 1e-6);
	zassert_within(st.max_hz, -16980.0, 1e-6);
}

ZTEST(lora_cal, test_stats_edges)
{
	const float one[] = {123.0f};
	struct lora_cal_stats st;

	lora_cal_stats(one, 0, &st);
	zassert_equal(st.n, 0U);
	zassert_equal(st.mean_hz, 0.0);
	lora_cal_stats(one, 1, &st);
	zassert_within(st.mean_hz, 123.0, 1e-6);
	zassert_equal(st.sd_hz, 0.0);
}

/* A transmitter below the LO (negative offset): the LO runs high, the correction rises. */
ZTEST(lora_cal, test_sign)
{
	int32_t ppb;

	zassert_equal(lora_cal_new_ppb(0, -17000.0, 2450000000U, 50000, &ppb), 0);
	zassert_equal(ppb, 6939);
	zassert_equal(lora_cal_new_ppb(0, -53500.0, 2475000000U, 50000, &ppb), 0);
	zassert_equal(ppb, 21616);
	zassert_equal(lora_cal_new_ppb(0, 10000.0, 2450000000U, 50000, &ppb), 0);
	zassert_equal(ppb, -4082);
}

/* The offset left after a correction is the part still to apply: the update is cumulative. */
ZTEST(lora_cal, test_cumulative)
{
	const double lo = 2450e6, crystal_ppb = 7000.0;
	int32_t applied = 6000, ppb;
	/* tx - LO with the LO at lo (1 + e - applied) and the transmitter on lo */
	double mean = -lo * (crystal_ppb - applied) * 1e-9;

	zassert_equal(lora_cal_new_ppb(applied, mean, (uint32_t)lo, 50000, &ppb), 0);
	zassert_equal(ppb, 7000);
}

ZTEST(lora_cal, test_limits)
{
	int32_t ppb = 77;

	zassert_equal(lora_cal_new_ppb(0, -1e6, 2450000000U, 50000, &ppb), -ERANGE);
	zassert_equal(ppb, 77);
	zassert_equal(lora_cal_new_ppb(40000, -1e6, 2450000000U, 50000, &ppb), -ERANGE);
	zassert_equal(lora_cal_new_ppb(0, 1.0, 0U, 50000, &ppb), -EINVAL);
}

ZTEST(lora_cal, test_spread)
{
	struct lora_cal_stats st = {.n = 8, .sd_hz = 2400.0};

	zassert_true(lora_cal_spread_ok(&st, 2450000000U));
	st.sd_hz = 2500.0;
	zassert_false(lora_cal_spread_ok(&st, 2450000000U));
	zassert_false(lora_cal_spread_ok(&st, 0U));
}

ZTEST_SUITE(lora_cal, NULL, NULL, NULL, NULL, NULL);
