/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The transmit carrier (tx_tune.c) against a fake radio, the parts of the retune logic that are plain C: what `tx init`
 * records, what a run does to the LO after a receive start moved it, a retune that failed, and the gate on the record.
 * Hardware only (apps/vrt_49_2 on the board): that mode.c calls the retune before each run and asks the gate again, that
 * `tx init` is refused while a run is asked, that the receive start tunes the LO back, and what the retune costs.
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

/* like esp_sdr_set_lo(): the frequency is stored also when the return value is -ERANGE */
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

static int tx_run(struct tx_tune *t)
{
	return tx_tune_apply(t, radio.mhz, radio.khz, fake_set_lo);
}

ZTEST_SUITE(vrt_tune, NULL, NULL, before, NULL, NULL);

ZTEST(vrt_tune, test_rx_then_tx_then_rx)
{
	struct tx_tune t;

	/* the radio still has the offset of a receive tuning: tx init must not keep it */
	radio.khz = 300;
	zassert_equal(tx_tune_init(&t, 2450U, fake_set_lo), 0);
	zassert_equal(radio.khz, 0, "tx init tunes exactly its MHz");
	/* a receive start at 2412.3 moves the LO (radio_apply() does this with esp_sdr_set_lo()) */
	zassert_equal(fake_set_lo(2412U, 300), 0);
	radio.calls = 0U;
	zassert_equal(tx_run(&t), 0);
	zassert_equal(radio.calls, 1U);
	zassert_equal(radio.mhz, 2450U);
	zassert_equal(radio.khz, 0, "exactly the tx init MHz, not the offset of the receive tuning");
	/* a second run on the same carrier costs no retune */
	zassert_equal(tx_run(&t), 0);
	zassert_equal(radio.calls, 1U);
}

ZTEST(vrt_tune, test_init_records_only_a_good_tune)
{
	struct tx_tune t;

	zassert_equal(tx_tune_init(&t, 2450U, fake_set_lo), 0);
	zassert_true(t.valid);
	radio.ret = -ERANGE;
	zassert_equal(tx_tune_init(&t, 2900U, fake_set_lo), -ERANGE);
	zassert_false(t.valid, "a failed tx init leaves no carrier (the gate refuses)");
	radio.calls = 0U;
	zassert_equal(tx_run(&t), 0);
	zassert_equal(radio.calls, 0U, "nothing to retune to");
}

ZTEST(vrt_tune, test_a_failed_retune_is_tried_again_by_the_next_run)
{
	struct tx_tune t;

	zassert_equal(tx_tune_init(&t, 2450U, fake_set_lo), 0);
	zassert_equal(fake_set_lo(2412U, 0), 0);
	radio.ret = -ERANGE;
	zassert_equal(tx_run(&t), -ERANGE);
	/* the library stored 2450 although it said -ERANGE: the radio "is there" and must not be trusted */
	zassert_equal(radio.mhz, 2450U);
	radio.calls = 0U;
	radio.ret = 0;
	zassert_equal(tx_run(&t), 0);
	zassert_equal(radio.calls, 1U, "the follow-up run tunes again, it does not run on the suspect LO");
	zassert_equal(tx_run(&t), 0);
	zassert_equal(radio.calls, 1U, "and after a good tune it is known good");
}

static unsigned int gate_calls;
static uint32_t gate_mhz;

static bool fake_gate(uint32_t mhz, int32_t khz, uint32_t k, uint32_t msps)
{
	ARG_UNUSED(khz);
	ARG_UNUSED(k);
	ARG_UNUSED(msps);
	gate_calls++;
	gate_mhz = mhz;
	return mhz >= 2400U && mhz <= 2480U;
}

ZTEST(vrt_tune, test_the_gate_judges_the_record_not_the_radio)
{
	struct tx_tune t;

	gate_calls = 0U;
	tx_tune_clear(&t);
	zassert_false(tx_tune_rf_ok(&t, fake_gate, 175U, 20U), "no tx init, no RF");
	zassert_equal(gate_calls, 0U);
	zassert_equal(tx_tune_init(&t, 2450U, fake_set_lo), 0);
	radio.mhz = 2300U;
	zassert_true(tx_tune_rf_ok(&t, fake_gate, 175U, 20U));
	zassert_equal(gate_mhz, 2450U);
	/* a tx init to another carrier between the first ask and the start: the second ask says no */
	zassert_equal(tx_tune_init(&t, 2600U, fake_set_lo), 0);
	zassert_false(tx_tune_rf_ok(&t, fake_gate, 175U, 20U));
}
