/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The check of an 80 MS/s run against a burst of the engine (CONFIG_APP_VRT_RX80_VERIFY).
 *
 * The library's start takes the GPIO synchroniser's clean edge by its windows, and where there is a capture bank checks the run
 * itself against a burst once more (esp_sdr_diag16_mode.verified). This image has none: the engine's only free group is group 1,
 * the receive mode's data, so the check is esp_sdr_diag16_ring_verify(), which needs a thread whose stack is not there. The radio
 * thread's is (its stack is in group 1, with the cells), so a thread of this file does it: stack and scratch (36 KB, the stream's
 * nodes beside the burst) in PSRAM, on CPU 0 (CPU 1 never touches PSRAM). The radio thread's sink asks at the first node of a run
 * and drops every node until the answer comes (nothing of the run reaches the cells or the host before it), then takes the run
 * (verified, or no verdict: the timing spoilt every try) or ends it (wrong): the thread of the radio calls that a refused start,
 * tries the other edge first (esp_sdr_diag16_edge_first()) and, after APP_VRT_RX80_TRIES, gives up as for any refusal.
 *
 * Whose answer counts: only one that the sink is still waiting for. The state goes ARMED, BUSY (asked for), then the thread
 * takes BUSY to PUB with a compare-and-swap before it writes anything and DONE after; the sink's timeout and the end of the
 * run (vfy_settle()) take BUSY to OFF the same way, so an answer that comes after either finds the state gone, is counted as
 * late and discarded: a run that streams is never refused by a verdict that came after it began, and a run that was stopped
 * by a setting is not given the verdict of the check it interrupted. The totals count what the sink took.
 *
 * While the engine has group 1 (some 20 us a burst) nothing may read or write it: no CPU (the other one is stopped, interrupts
 * are off), and no MAC DMA, which reads the frames' headers and the cells from it: rxs_hold() keeps the sender and the control
 * frames still, and waits for the frames in the MAC.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <esp_sdr/esp_sdr_diag16.h>
#include <esp_sdr/esp_sdr_place.h>

#include "vrt_app.h"

LOG_MODULE_DECLARE(vrt, LOG_LEVEL_INF);

/* the helper's stack: interrupt frames land on it too (a test thread of 1 KiB lost the ring in half the boots) */
#define VFY_STACK 4096
/*
 * How long the sink waits for the answer before it takes the run unchecked (and how long vfy_settle() waits for the thread
 * to be done): the worst case of esp_sdr_diag16_ring_verify(), which makes ESP_SDR_DIAG16_VERIFY_ATTEMPTS tries and compares in
 * at most ESP_SDR_DIAG16_VERIFY_TRIES of them. A try that compares takes the copy of the nodes into PSRAM and the search:
 * 27 to 37 ms with a clean edge and the AGC, 213 ms at the most measured (a wrong edge, 3 tries 640 ms), 300 ms taken. A try that
 * the timing spoils takes the MAC's hold at the most (RXS_HOLD_MAX_MS) and a few ms. So 3 * 300 + 7 * 30 = 1110 ms: a wrong
 * edge, which compares 3 times, is answered inside it with room to spare, and so is every try that is spoilt (a ring that stalls
 * ends the run, which settles the check, long before the 100 ms the library waits for a node).
 */
#define VFY_COMPARE_MS 300U
#define VFY_SPOILT_MS  (RXS_HOLD_MAX_MS + 10U)
#define VFY_WAIT_MS                                                                                                    \
	(ESP_SDR_DIAG16_VERIFY_TRIES * VFY_COMPARE_MS +                                                                \
	 (ESP_SDR_DIAG16_VERIFY_ATTEMPTS - ESP_SDR_DIAG16_VERIFY_TRIES) * VFY_SPOILT_MS)

ESP_SDR_STACK_DEFINE(vfy_stack, VFY_STACK);
static struct k_thread vfy_thread ESP_SDR_DATA_F(STATE, vfy_thread, NOINIT);
static uint8_t vfy_scratch[ESP_SDR_DIAG16_VERIFY_SCRATCH] __aligned(4) ESP_SDR_DATA_F(BULK, vfy_scratch, NOINIT);
static K_SEM_DEFINE(vfy_req, 0, 1);

/*
 * The run's check: not asked for (OFF), asked for at its first node (ARMED, then BUSY), the thread publishing (PUB), answered (DONE,
 * until the sink has taken it). Moves out of BUSY are compare-and-swaps: the thread's (to PUB), the sink's timeout and the end of the
 * run (to OFF), and one of them wins.
 */
enum { V_OFF, V_ARMED, V_BUSY, V_PUB, V_DONE };
static atomic_t vstate;
/* a request is with the thread: set by the sink before it gives the semaphore, cleared by the thread */
static atomic_t helper_active;
static struct k_spinlock vlock;
static struct radio_vfy res;
/* the sink has taken the answer (and counted it) */
static bool consumed;
static int64_t t_req;
static uint32_t c_req;
static uint8_t run_edge, run_lsb;
static bool wrong_run;

static int vfy_hold(bool enabled, void *user)
{
	ARG_UNUSED(user);
	return rxs_hold(enabled);
}

static void vfy_main(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		struct esp_sdr_diag16_verify verify;
		enum vfy_verdict verdict;
		uint32_t microseconds, wake_us;
		int ret;

		(void)k_sem_take(&vfy_req, K_FOREVER);
		wake_us = k_cyc_to_us_floor32(k_cycle_get_32() - c_req);
		ret = esp_sdr_diag16_ring_verify(vfy_scratch, sizeof(vfy_scratch), vfy_hold, NULL, &verify);
		microseconds = k_cyc_to_us_floor32(k_cycle_get_32() - c_req);
		if (ret == -EIO) {
			verdict = VFY_WRONG;
		} else if (ret == 0 && verify.verified) {
			verdict = VFY_YES;
		} else {
			verdict = VFY_SKIPPED;
		}
		if (!atomic_cas(&vstate, V_BUSY, V_PUB)) {
			/* the sink gave up on this answer (timeout) or its run ended: it is of no use, and nothing of it is kept */
			k_spinlock_key_t key = k_spin_lock(&vlock);

			res.late++;
			k_spin_unlock(&vlock, key);
			LOG_WRN("ring: the check of an 80 MS/s run answered after its run had ended or the wait was over (verdict %d, "
				"result %d, %u us): discarded", (int)verdict, ret, microseconds);
			atomic_clear(&helper_active);
			continue;
		}
		{
			k_spinlock_key_t key = k_spin_lock(&vlock);

			res.verdict = verdict;
			res.ret = ret;
			res.bad = verify.bad;
			res.tried = verify.tried;
			res.skipped = verify.skipped;
			res.burst_err = verify.burst_err;
			res.us = microseconds;
			res.wake_us = wake_us;
			k_spin_unlock(&vlock, key);
		}
		if (verdict == VFY_YES) {
			LOG_INF("ring: 80 MS/s run verified against the engine (edge %u, lsb %u, %u try, %u skipped, %u us, %u of them "
				"before the thread ran)", run_edge, run_lsb, verify.tried, verify.skipped, microseconds, wake_us);
		} else if (verdict == VFY_WRONG) {
			LOG_WRN("ring: 80 MS/s run on edge %u is NOT the engine's (%u of %u samples wrong at best, %u tries "
				"compared, %u skipped, %u us)", run_edge, verify.bad, ESP_SDR_DIAG16_VERIFY_REF, verify.tried, verify.skipped, microseconds);
		} else {
			LOG_WRN("ring: 80 MS/s run not verified (%d, %u tries compared, %u skipped, burst error %d): it goes on", ret,
				verify.tried, verify.skipped, verify.burst_err);
		}
		atomic_set(&vstate, V_DONE);
		atomic_clear(&helper_active);
	}
}

int vfy_init(void)
{
	static bool created;

	if (created) {
		return 0;
	}
	memset(&vfy_thread, 0, sizeof(vfy_thread));
	/* a step below the radio thread (K_PRIO_PREEMPT(0)): the ring's consumer keeps up with the nodes it drops while the check goes */
	k_thread_create(&vfy_thread, vfy_stack, K_THREAD_STACK_SIZEOF(vfy_stack), vfy_main, NULL, NULL, NULL,
			K_PRIO_PREEMPT(1), 0, K_FOREVER);
	k_thread_name_set(&vfy_thread, "vrt_vfy");
	/* PSRAM: CPU 0 only (VRT_PIN is nothing without SMP and the CPU mask) */
	VRT_PIN(&vfy_thread, 0);
	k_thread_start(&vfy_thread);
	res.enabled = true;
	created = true;
	return 0;
}

void vfy_arm(bool wide)
{
	/* a request of the last run that the thread is still on (vfy_settle() gave up on it) cannot be shared: this run goes on unchecked */
	const bool busy = wide && atomic_get(&helper_active) != 0;
	k_spinlock_key_t key = k_spin_lock(&vlock);

	res.enabled = true;
	res.verdict = busy ? VFY_SKIPPED : VFY_NONE;
	res.ret = busy ? -EBUSY : 0;
	res.bad = 0U;
	res.tried = res.skipped = 0U;
	res.burst_err = 0;
	res.us = res.wake_us = 0U;
	res.unverified += busy;
	wrong_run = false;
	consumed = busy;
	k_spin_unlock(&vlock, key);
	if (busy) {
		LOG_WRN("ring: the check of the last 80 MS/s run is still going: this run goes on unchecked");
	}
	atomic_set(&vstate, wide && !busy ? V_ARMED : V_OFF);
}

enum vfy_step vfy_step(void)
{
	switch (atomic_get(&vstate)) {
	case V_ARMED: {
		struct esp_sdr_diag16_mode mode;
		k_spinlock_key_t key;

		(void)esp_sdr_diag16_mode_get(&mode);
		run_edge = mode.sync_edge;
		run_lsb = mode.lsb;
		t_req = k_uptime_get();
		c_req = k_cycle_get_32();
		key = k_spin_lock(&vlock);
		res.verdict = VFY_PENDING;
		k_spin_unlock(&vlock, key);
		atomic_set(&helper_active, 1);
		atomic_set(&vstate, V_BUSY);
		k_sem_give(&vfy_req);
		return VFY_WAIT;
	}
	case V_BUSY:
		if (k_uptime_get() - t_req > (int64_t)VFY_WAIT_MS && atomic_cas(&vstate, V_BUSY, V_OFF)) {
			k_spinlock_key_t key = k_spin_lock(&vlock);

			res.verdict = VFY_SKIPPED;
			res.ret = -ETIMEDOUT;
			res.unverified++;
			consumed = true;
			k_spin_unlock(&vlock, key);
			LOG_WRN("ring: the check of the 80 MS/s run did not answer in %u ms: the run goes on unchecked", VFY_WAIT_MS);
			return VFY_GO;
		}
		return VFY_WAIT;
	case V_PUB:
		return VFY_WAIT;
	case V_DONE: {
		k_spinlock_key_t key = k_spin_lock(&vlock);
		const enum vfy_verdict verdict = res.verdict;

		if (!consumed) {
			/* the totals count the answers that were taken */
			consumed = true;
			if (verdict == VFY_SKIPPED) {
				res.unverified++;
			} else {
				res.checked++;
				res.wrong += verdict == VFY_WRONG;
			}
		}
		if (verdict == VFY_WRONG) {
			wrong_run = true;
		}
		k_spin_unlock(&vlock, key);
		if (verdict == VFY_WRONG) {
			return VFY_STOP;
		}
		atomic_set(&vstate, V_OFF);
		return VFY_GO;
	}
	default:
		return VFY_GO;
	}
}

bool vfy_take_wrong(unsigned int *edge)
{
	k_spinlock_key_t key = k_spin_lock(&vlock);
	const bool wrong = wrong_run;

	wrong_run = false;
	k_spin_unlock(&vlock, key);
	*edge = run_edge;
	return wrong;
}

void vfy_settle(void)
{
	/* the run is over: an answer that has not come is of no use now (the thread's publish fails, and it counts it as late) */
	if (atomic_cas(&vstate, V_BUSY, V_OFF)) {
		k_spinlock_key_t key = k_spin_lock(&vlock);

		res.verdict = VFY_NONE;
		consumed = true;
		k_spin_unlock(&vlock, key);
	}
	for (unsigned int k = 0; k < VFY_WAIT_MS && atomic_get(&helper_active) != 0; k++) {
		k_msleep(1);
	}
	if (atomic_get(&helper_active) != 0) {
		LOG_WRN("ring: the check of the 80 MS/s run is still going %u ms after the run", VFY_WAIT_MS);
	}
	{
		/* an answer that came after the sink's last node of the run: nothing was done with it, it is not a verdict on a start */
		k_spinlock_key_t key = k_spin_lock(&vlock);

		if (atomic_get(&vstate) == V_DONE && !consumed) {
			consumed = true;
			res.verdict = VFY_NONE;
			res.late++;
			atomic_set(&vstate, V_OFF);
		}
		k_spin_unlock(&vlock, key);
	}
}

void vfy_get(struct radio_vfy *verify)
{
	k_spinlock_key_t key = k_spin_lock(&vlock);

	*verify = res;
	k_spin_unlock(&vlock, key);
}
