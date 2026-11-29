/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * apps/vrt_49_2/src/vrt_mode.c: the mode machine fed with the events of the control code and the owner's
 * results.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "vrt_mode.h"

static struct vrt_mode m;

static void before(void *unused)
{
	ARG_UNUSED(unused);
	vrt_mode_init(&m);
}

ZTEST_SUITE(vrt_mode, NULL, NULL, before, NULL, NULL);

/* Run the owner's loop: every action succeeds unless `fail` names it; returns the actions in order as letters. */
struct pump_cfg {
	enum vrt_mode_act fail_act;
	int fail_ret;
};

static const struct pump_cfg ok;

static const char *pump(const struct pump_cfg *cfg)
{
	static char log[16];
	size_t n = 0;

	for (int i = 0; i < 8; i++) {
		const enum vrt_mode_act a = vrt_mode_next(&m);
		int ret = 0;

		if (a == VRT_ACT_NONE) {
			break;
		}
		if (cfg->fail_act == a) {
			ret = cfg->fail_ret;
		}
		log[n++] = "-RrTF"[a];
		vrt_mode_done(&m, a, ret);
	}
	zassert_true(n < sizeof(log) - 1U, "the owner must not loop");
	log[n] = '\0';
	return log;
}

ZTEST(vrt_mode, test_idle_without_subscriber)
{
	zassert_equal(m.state, VRT_MODE_IDLE);
	zassert_equal(vrt_mode_next(&m), VRT_ACT_NONE);
	zassert_str_equal(vrt_mode_name(m.state), "idle");
}

ZTEST(vrt_mode, test_subscriber_starts_and_ends_the_receive_mode)
{
	vrt_mode_event(&m, VRT_EV_SUB);
	zassert_str_equal(pump(&ok), "R");
	zassert_equal(m.state, VRT_MODE_RX);
	/* a renewal or a takeover is the same fact again: nothing to do */
	vrt_mode_event(&m, VRT_EV_SUB);
	zassert_str_equal(pump(&ok), "");
	vrt_mode_event(&m, VRT_EV_UNSUB);
	zassert_str_equal(pump(&ok), "r");
	zassert_equal(m.state, VRT_MODE_IDLE);
	zassert_equal(m.rx_starts, 1U);
	zassert_equal(m.rx_stops, 1U);
}

ZTEST(vrt_mode, test_levels_not_edges)
{
	/* a subscriber that comes and goes before the owner looks: nothing happens */
	vrt_mode_event(&m, VRT_EV_SUB);
	vrt_mode_event(&m, VRT_EV_UNSUB);
	zassert_str_equal(pump(&ok), "");
	zassert_equal(m.rx_starts, 0U);
	/* and the other way in the receive mode */
	vrt_mode_event(&m, VRT_EV_SUB);
	zassert_str_equal(pump(&ok), "R");
	vrt_mode_event(&m, VRT_EV_UNSUB);
	vrt_mode_event(&m, VRT_EV_SUB);
	zassert_str_equal(pump(&ok), "");
	zassert_equal(m.state, VRT_MODE_RX);
}

ZTEST(vrt_mode, test_rx_disabled_by_the_shell)
{
	vrt_mode_event(&m, VRT_EV_RX_DISABLE);
	vrt_mode_event(&m, VRT_EV_SUB);
	zassert_str_equal(pump(&ok), "", "a subscriber alone does not start a disabled receive mode");
	vrt_mode_event(&m, VRT_EV_RX_ENABLE);
	zassert_str_equal(pump(&ok), "R");
	vrt_mode_event(&m, VRT_EV_RX_DISABLE);
	zassert_str_equal(pump(&ok), "r");
	zassert_true(m.sub, "the subscriber stays, a transmit run is still possible");
}

ZTEST(vrt_mode, test_rx_tx_rx_by_one_subscriber)
{
	vrt_mode_event(&m, VRT_EV_SUB);
	zassert_str_equal(pump(&ok), "R");
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), 0);
	zassert_str_equal(pump(&ok), "rT", "the receive mode stops, then the run starts");
	zassert_equal(m.state, VRT_MODE_TX);
	zassert_equal(m.tx_ret, 0);
	zassert_false(m.tx_req);
	zassert_str_equal(pump(&ok), "", "nothing while the run goes on");
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_DONE), 0);
	/* the subscriber is still there: groups 1 and 2 given back, the receive mode again */
	zassert_str_equal(pump(&ok), "FR");
	zassert_equal(m.state, VRT_MODE_RX);
	zassert_equal(m.tx_starts, 1U);
	zassert_equal(m.tx_ends, 1U);
	zassert_equal(m.rx_starts, 2U);
}

ZTEST(vrt_mode, test_tx_end_without_subscriber_is_idle)
{
	vrt_mode_event(&m, VRT_EV_SUB);
	(void)pump(&ok);
	vrt_mode_event(&m, VRT_EV_TX_REQ);
	(void)pump(&ok);
	/* VRTX, silence or a takeover meanwhile: the run drains, then nothing runs */
	vrt_mode_event(&m, VRT_EV_UNSUB);
	zassert_str_equal(pump(&ok), "", "the run is the stream's to end");
	vrt_mode_event(&m, VRT_EV_TX_DONE);
	zassert_str_equal(pump(&ok), "F");
	zassert_equal(m.state, VRT_MODE_IDLE);
}

ZTEST(vrt_mode, test_tx_without_subscriber_the_shell_injector)
{
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), 0);
	zassert_str_equal(pump(&ok), "T");
	vrt_mode_event(&m, VRT_EV_TX_DONE);
	zassert_str_equal(pump(&ok), "F");
	zassert_equal(m.state, VRT_MODE_IDLE);
}

ZTEST(vrt_mode, test_tx_request_while_busy)
{
	vrt_mode_event(&m, VRT_EV_SUB);
	(void)pump(&ok);
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), 0);
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), -EBUSY, "asked, not yet done");
	(void)pump(&ok);
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), -EBUSY, "a run goes on");
	/* a run that ended and is not cleaned up is busy too: the host retries */
	vrt_mode_event(&m, VRT_EV_TX_DONE);
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), -EBUSY);
	(void)pump(&ok);
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), 0);
}

ZTEST(vrt_mode, test_stray_end)
{
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_DONE), -EINVAL);
	zassert_equal(m.stray, 1U);
	vrt_mode_event(&m, VRT_EV_SUB);
	(void)pump(&ok);
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_DONE), -EINVAL, "no run in the receive mode");
	zassert_equal(m.state, VRT_MODE_RX);
}

ZTEST(vrt_mode, test_failed_transmit_start_goes_back_to_receive)
{
	const struct pump_cfg f = {.fail_act = VRT_ACT_TX_START, .fail_ret = -EAGAIN};

	vrt_mode_event(&m, VRT_EV_SUB);
	(void)pump(&ok);
	vrt_mode_event(&m, VRT_EV_TX_REQ);
	zassert_str_equal(pump(&f), "rTR", "the failed run leaves the board in the receive mode again");
	zassert_equal(m.tx_ret, -EAGAIN);
	zassert_equal(m.tx_fails, 1U);
	zassert_equal(m.state, VRT_MODE_RX);
}

ZTEST(vrt_mode, test_failed_receive_start_waits_for_a_reason)
{
	const struct pump_cfg f = {.fail_act = VRT_ACT_RX_START, .fail_ret = -EAGAIN};

	vrt_mode_event(&m, VRT_EV_SUB);
	zassert_str_equal(pump(&f), "R", "tried once");
	zassert_equal(m.state, VRT_MODE_IDLE);
	zassert_equal(m.rx_fails, 1U);
	zassert_str_equal(pump(&ok), "", "not in a loop");
	/* a new subscriber, an enable or the owner's retry is a reason */
	vrt_mode_event(&m, VRT_EV_RETRY);
	zassert_str_equal(pump(&ok), "R");
	zassert_equal(m.state, VRT_MODE_RX);
}

ZTEST(vrt_mode, test_failed_receive_stop_refuses_the_transmit_run)
{
	const struct pump_cfg f = {.fail_act = VRT_ACT_RX_STOP, .fail_ret = -EBUSY};

	vrt_mode_event(&m, VRT_EV_SUB);
	(void)pump(&ok);
	vrt_mode_event(&m, VRT_EV_TX_REQ);
	zassert_str_equal(pump(&f), "r");
	zassert_equal(m.tx_ret, -EBUSY, "groups 1 and 2 are not ours: the run is refused with the reason");
	zassert_equal(m.state, VRT_MODE_RX);
	zassert_false(m.tx_req);
	zassert_str_equal(pump(&ok), "", "not in a loop either");
	/* the next request tries the stop again, and now it works */
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), 0);
	zassert_str_equal(pump(&ok), "rT");
}

ZTEST(vrt_mode, test_takeover_in_a_run_goes_to_the_new_subscribers_receive_mode)
{
	vrt_mode_event(&m, VRT_EV_SUB);
	(void)pump(&ok);
	vrt_mode_event(&m, VRT_EV_TX_REQ);
	(void)pump(&ok);
	/* the takeover: the run drains (the dispatcher's sub_event), the new subscriber is there at once */
	vrt_mode_event(&m, VRT_EV_SUB);
	zassert_str_equal(pump(&ok), "");
	vrt_mode_event(&m, VRT_EV_TX_DONE);
	zassert_str_equal(pump(&ok), "FR");
}

ZTEST(vrt_mode, test_a_dead_receive_mode_is_stopped_again_and_restarted_when_wanted)
{
	const struct pump_cfg f = {.fail_act = VRT_ACT_RX_STOP, .fail_ret = -EBUSY};

	vrt_mode_event(&m, VRT_EV_SUB);
	(void)pump(&ok);
	/* the subscriber leaves, the stop fails: shown as rx, flagged, not retried in a loop */
	vrt_mode_event(&m, VRT_EV_UNSUB);
	zassert_str_equal(pump(&f), "r");
	zassert_equal(m.state, VRT_MODE_RX);
	zassert_true(m.rx_dead);
	zassert_str_equal(pump(&ok), "");
	/* and a subscriber comes back meanwhile: the dead receive mode is stopped first, then started afresh */
	vrt_mode_event(&m, VRT_EV_SUB);
	zassert_str_equal(pump(&ok), "", "waits for the retry");
	vrt_mode_event(&m, VRT_EV_RETRY);
	zassert_str_equal(pump(&ok), "rR");
	zassert_equal(m.state, VRT_MODE_RX);
	zassert_false(m.rx_dead);
	zassert_equal(m.rx_stops, 1U);
	zassert_equal(m.rx_starts, 2U);
	/* with nobody wanting it: stopped and left idle */
	vrt_mode_event(&m, VRT_EV_UNSUB);
	(void)pump(&f);
	vrt_mode_event(&m, VRT_EV_RETRY);
	zassert_str_equal(pump(&ok), "r");
	zassert_equal(m.state, VRT_MODE_IDLE);
}

ZTEST(vrt_mode, test_a_start_that_cannot_be_undone_is_a_dead_receive_mode)
{
	const struct pump_cfg f = {.fail_act = VRT_ACT_RX_START, .fail_ret = VRT_ERR_PARTIAL};

	vrt_mode_event(&m, VRT_EV_SUB);
	zassert_str_equal(pump(&f), "R");
	zassert_equal(m.state, VRT_MODE_RX, "a thread is up: not idle");
	zassert_true(m.rx_dead && m.stop_failed);
	zassert_str_equal(pump(&ok), "");
	vrt_mode_event(&m, VRT_EV_RETRY);
	zassert_str_equal(pump(&ok), "rR");
	zassert_equal(m.state, VRT_MODE_RX);
	zassert_false(m.rx_dead);
}

ZTEST(vrt_mode, test_a_run_that_cannot_be_cleaned_up_keeps_the_banks)
{
	const struct pump_cfg f = {.fail_act = VRT_ACT_TX_FINISH, .fail_ret = -EBUSY};

	vrt_mode_event(&m, VRT_EV_SUB);
	(void)pump(&ok);
	vrt_mode_event(&m, VRT_EV_TX_REQ);
	(void)pump(&ok);
	vrt_mode_event(&m, VRT_EV_TX_DONE);
	/* the stream is not idle after its wait: still the tx state, groups 1 and 2 untouched, no loop */
	zassert_str_equal(pump(&f), "F");
	zassert_equal(m.state, VRT_MODE_TX);
	zassert_true(m.fin_failed);
	zassert_str_equal(pump(&ok), "");
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), -EBUSY, "no run on top of it");
	vrt_mode_event(&m, VRT_EV_RETRY);
	zassert_str_equal(pump(&ok), "FR");
	zassert_equal(m.state, VRT_MODE_RX);
}

ZTEST(vrt_mode, test_a_request_nobody_took_is_cancelled)
{
	vrt_mode_event(&m, VRT_EV_SUB);
	(void)pump(&ok);
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), 0);
	zassert_true(vrt_mode_cancel_tx(&m));
	zassert_equal(m.tx_ret, -ETIMEDOUT);
	zassert_false(m.tx_req);
	zassert_str_equal(pump(&ok), "", "the receive mode goes on, no run starts for the host that was told no");
	zassert_equal(m.state, VRT_MODE_RX);
	/* nothing to cancel once taken */
	zassert_equal(vrt_mode_event(&m, VRT_EV_TX_REQ), 0);
	(void)pump(&ok);
	zassert_false(vrt_mode_cancel_tx(&m));
	zassert_equal(m.state, VRT_MODE_TX);
}
