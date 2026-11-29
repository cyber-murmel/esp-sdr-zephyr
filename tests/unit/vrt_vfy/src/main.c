/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The check of an 80 MS/s run (apps/vrt_49_2/src/rx_verify.c): a verdict counts only if the sink is still waiting for it. The
 * library's check is a stub that the test lets answer when it likes, with what it likes.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/ztest.h>

#include "vrt_app.h"

LOG_MODULE_REGISTER(vrt, LOG_LEVEL_INF);

/* what the stubbed check does: wait for the test's go, then answer with this */
static K_SEM_DEFINE(stub_go, 0, 1);
static K_SEM_DEFINE(stub_in, 0, 1);
static int stub_ret;
static struct esp_sdr_diag16_verify stub_v;
static unsigned int holds;

int esp_sdr_diag16_ring_verify(void *scratch, size_t size, int (*hold)(bool on, void *user), void *user,
			       struct esp_sdr_diag16_verify *result)
{
	ARG_UNUSED(scratch);
	ARG_UNUSED(size);
	if (hold != NULL) {
		(void)hold(true, user);
		(void)hold(false, user);
	}
	k_sem_give(&stub_in);
	(void)k_sem_take(&stub_go, K_FOREVER);
	*result = stub_v;
	return stub_ret;
}

bool esp_sdr_diag16_mode_get(struct esp_sdr_diag16_mode *mode)
{
	*mode = (struct esp_sdr_diag16_mode){.sync_edge = ESP_SDR_DIAG16_SYNC_NEG, .lsb = 5U};
	return true;
}

int rxs_hold(bool on)
{
	holds += on;
	return 0;
}

static void answer(int ret, bool verified, uint32_t bad)
{
	stub_ret = ret;
	stub_v = (struct esp_sdr_diag16_verify){.verified = verified, .bad = bad, .tried = verified || bad != 0U ? 1U : 0U};
	k_sem_give(&stub_go);
}

static bool until_step(enum vfy_step want, int ms)
{
	for (int k = 0; k < ms; k++) {
		if (vfy_step() == want) {
			return true;
		}
		k_msleep(1);
	}
	return false;
}

static void *setup(void)
{
	zassert_ok(vfy_init());
	return NULL;
}

static void before(void *f)
{
	ARG_UNUSED(f);
	k_sem_reset(&stub_go);
	k_sem_reset(&stub_in);
}

ZTEST_SUITE(vrt_vfy, NULL, setup, before, NULL, NULL);

/* An answer that is the engine's: the sink waits, then takes the run; the totals count it. */
ZTEST(vrt_vfy, test_verified_run_goes)
{
	struct radio_vfy v, w;
	unsigned int edge;

	vfy_get(&w);
	vfy_arm(true);
	zassert_equal(vfy_step(), VFY_WAIT, "the first node asks and waits");
	zassert_ok(k_sem_take(&stub_in, K_SECONDS(1)));
	zassert_equal(vfy_step(), VFY_WAIT, "no answer yet");
	answer(0, true, 0U);
	zassert_true(until_step(VFY_GO, 1000), "the answer did not come");
	vfy_settle();
	vfy_get(&v);
	zassert_equal(v.verdict, VFY_YES);
	zassert_false(vfy_take_wrong(&edge));
	zassert_equal(v.late, w.late);
	zassert_equal(v.checked, w.checked + 1U);
	zassert_equal(v.wrong, w.wrong);
}

/* A run that is not the engine's: the sink stops it, once and again, and the run's edge is told. */
ZTEST(vrt_vfy, test_wrong_run_stops)
{
	struct radio_vfy v, w;
	unsigned int edge = 0U;

	vfy_get(&w);
	vfy_arm(true);
	zassert_equal(vfy_step(), VFY_WAIT);
	zassert_ok(k_sem_take(&stub_in, K_SECONDS(1)));
	answer(-EIO, false, 313U);
	zassert_true(until_step(VFY_STOP, 1000));
	zassert_equal(vfy_step(), VFY_STOP, "the next nodes of the run too");
	vfy_settle();
	vfy_get(&v);
	zassert_equal(v.verdict, VFY_WRONG);
	zassert_equal(v.bad, 313U);
	zassert_true(vfy_take_wrong(&edge));
	zassert_equal(edge, ESP_SDR_DIAG16_SYNC_NEG);
	zassert_equal(v.checked, w.checked + 1U, "counted once, not at every node");
	zassert_equal(v.wrong, w.wrong + 1U);
}

/* The sink gave up waiting (its timeout): a verdict that comes after is discarded, however wrong it says the run is. */
ZTEST(vrt_vfy, test_a_late_wrong_answer_does_not_refuse_a_running_run)
{
	struct radio_vfy v, w;
	unsigned int edge;

	vfy_get(&w);
	vfy_arm(true);
	zassert_equal(vfy_step(), VFY_WAIT);
	zassert_ok(k_sem_take(&stub_in, K_SECONDS(1)));
	/* the timeout: the worst case of the library's tries, 1110 ms */
	zassert_true(until_step(VFY_GO, 1500), "the sink did not give up");
	vfy_get(&v);
	zassert_equal(v.verdict, VFY_SKIPPED);
	zassert_equal(v.unverified, w.unverified + 1U);
	/* the run streams; the thread now answers: wrong */
	answer(-EIO, false, 500U);
	vfy_settle();
	vfy_get(&v);
	zassert_equal(v.verdict, VFY_SKIPPED, "the late answer changed the verdict");
	zassert_equal(v.late, w.late + 1U, "and is counted as late");
	zassert_equal(v.wrong, w.wrong, "not as a wrong run");
	zassert_false(vfy_take_wrong(&edge));
	zassert_equal(vfy_step(), VFY_GO);
}

/* The run was stopped (a setting) while the check was out: its answer is of no use, whatever it says. */
ZTEST(vrt_vfy, test_the_answer_of_a_run_that_ended_is_discarded)
{
	struct radio_vfy v, w;
	unsigned int edge;

	vfy_get(&w);
	vfy_arm(true);
	zassert_equal(vfy_step(), VFY_WAIT);
	zassert_ok(k_sem_take(&stub_in, K_SECONDS(1)));
	/* the answer comes while the radio thread settles the ended run */
	stub_ret = -EIO;
	stub_v = (struct esp_sdr_diag16_verify){.bad = 768U, .tried = 3U};
	k_sem_give(&stub_go);
	vfy_settle();
	vfy_get(&v);
	zassert_not_equal(v.verdict, VFY_WRONG, "a verdict of a run that ended");
	zassert_equal(v.wrong, w.wrong);
	zassert_equal(v.checked, w.checked);
	zassert_equal(v.late, w.late + 1U);
	zassert_false(vfy_take_wrong(&edge));
}

/* An answer that came, but that the sink never took before the run ended, is no verdict on a start either. */
ZTEST(vrt_vfy, test_an_answer_that_was_never_taken_is_dropped_at_the_settle)
{
	struct radio_vfy v, w;
	unsigned int edge;

	vfy_get(&w);
	vfy_arm(true);
	zassert_equal(vfy_step(), VFY_WAIT);
	zassert_ok(k_sem_take(&stub_in, K_SECONDS(1)));
	answer(-EIO, false, 400U);
	/* the thread has published; the run ends before the next node */
	k_msleep(50);
	vfy_settle();
	vfy_get(&v);
	zassert_not_equal(v.verdict, VFY_WRONG);
	zassert_equal(v.wrong, w.wrong);
	zassert_equal(v.late, w.late + 1U);
	zassert_false(vfy_take_wrong(&edge));
}

/* A run whose check the thread is still on at the next start goes on unchecked, said and counted. */
ZTEST(vrt_vfy, test_a_start_while_the_thread_is_busy_is_skipped_and_counted)
{
	struct radio_vfy v, w;

	vfy_get(&w);
	vfy_arm(true);
	zassert_equal(vfy_step(), VFY_WAIT);
	zassert_ok(k_sem_take(&stub_in, K_SECONDS(1)));
	/* no settle: the next run is armed with the thread still in its check */
	vfy_arm(true);
	vfy_get(&v);
	zassert_equal(v.verdict, VFY_SKIPPED);
	zassert_equal(v.unverified, w.unverified + 1U);
	zassert_equal(vfy_step(), VFY_GO, "it goes on");
	answer(0, true, 0U);
	vfy_settle();
	vfy_get(&v);
	zassert_equal(v.verdict, VFY_SKIPPED, "the answer of the earlier run is not this run's");
	zassert_equal(v.late, w.late + 1U);
}

/* An 8+8 run is not checked at all. */
ZTEST(vrt_vfy, test_no_check_below_80_ms_s)
{
	vfy_arm(false);
	zassert_equal(vfy_step(), VFY_GO);
}
