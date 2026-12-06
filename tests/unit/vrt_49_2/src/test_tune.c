/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The transmit carrier (tx_tune.c) against a fake radio: a receive start tunes the LO to the receive frequency (as
 * rx_radio.c's radio_apply() does with esp_sdr_set_lo()), a transmit run must be back on the `tx init` frequency, and the
 * next receive start tunes to the receive frequency again.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "tx_tune.h"

static struct {
	uint32_t mhz;
	int32_t khz;
	unsigned int calls;
	int ret;
} radio;

static int fake_set_lo(uint32_t mhz, int32_t khz)
{
	radio.calls++;
	radio.mhz = mhz;
	radio.khz = khz;
	return radio.ret;
}

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(&radio, 0, sizeof(radio));
	radio.mhz = 2412U;
}

static int tx_run(const struct tx_tune *t)
{
	return tx_tune_apply(t, radio.mhz, radio.khz, fake_set_lo);
}

ZTEST_SUITE(vrt_tune, NULL, NULL, before, NULL, NULL);

ZTEST(vrt_tune, test_rx_then_tx_then_rx)
{
	struct tx_tune t = {0};

	tx_tune_set(&t, 2450U, 0);
	/* the receive start, at 2412 (the radio is there after boot, and after every receive start) */
	zassert_equal(fake_set_lo(2412U, 0), 0);
	radio.calls = 0U;
	/* TXGO */
	zassert_equal(tx_run(&t), 0);
	zassert_equal(radio.mhz, 2450U, "the run's carrier is the tx init frequency, not the receive one");
	zassert_equal(radio.calls, 1U);
	/* the next receive start tunes to the receive frequency again (radio_apply() sees have.valid false) */
	zassert_equal(fake_set_lo(2412U, 0), 0);
	zassert_equal(radio.mhz, 2412U);
}

ZTEST(vrt_tune, test_no_retune_when_already_there)
{
	struct tx_tune t = {0};

	tx_tune_set(&t, 2450U, 250);
	radio.mhz = 2450U;
	radio.khz = 250;
	zassert_equal(tx_run(&t), 0);
	zassert_equal(radio.calls, 0U, "a second run on the same carrier costs no retune");
}

ZTEST(vrt_tune, test_offset_is_part_of_the_carrier)
{
	struct tx_tune t = {0};

	tx_tune_set(&t, 2450U, 250);
	radio.mhz = 2450U;
	radio.khz = 0;
	zassert_equal(tx_run(&t), 0);
	zassert_equal(radio.khz, 250);
}

ZTEST(vrt_tune, test_no_record_leaves_the_radio)
{
	struct tx_tune t = {0};

	zassert_equal(tx_run(&t), 0);
	zassert_equal(radio.calls, 0U);
	tx_tune_set(&t, 2450U, 0);
	tx_tune_clear(&t);
	zassert_equal(tx_run(&t), 0);
	zassert_equal(radio.calls, 0U);
}

ZTEST(vrt_tune, test_a_failed_retune_is_reported)
{
	struct tx_tune t = {0};

	tx_tune_set(&t, 2450U, 0);
	radio.ret = -ERANGE;
	zassert_equal(tx_run(&t), -ERANGE);
}
