/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The mode owner of the half duplex image (mode.h), from apps/hdx_spike's hdx.c (phase 0) made one thread
 * that owns every transition: the control code posts facts and requests, this thread performs what the
 * machine of vrt_mode.c says, one action at a time, and answers a waiting transmit request.
 *
 * Canaries: the guard at the foot of group 3 (the dump engine would write there if it ever owned group 3, or
 * the stacks ran over) and the part of group 1 above the receive mode's data (esp_sdr_hdx.h), checked at each
 * switch. Group 2 is the ring through and through: its integrity is the stream's (counters) and the
 * transmit run's own read back.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <soc/hp_system_reg.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_diag16.h>
#include <esp_sdr/esp_sdr_hdx.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_rx.h>

#include "mode.h"
#include "vrt_app.h"
#if defined(CONFIG_APP_VRT_TX)
#include "tx_shell.h"
#include "tx_stream.h"
#endif

LOG_MODULE_DECLARE(vrt, LOG_LEVEL_INF);

extern bool esp_sdr_ready;
extern char __esp_sdr_hdx_start[], __esp_sdr_hdx_end[];
extern char __esp_sdr_grp3_end[];

#define G3_MAX  0x2F07AFB0UL
#define BOOT_MHZ 2437U
#define OWNER_PRIO 5
#define RETRY_MS 1000

atomic_t vrt_rx_quit;

static struct vrt_mode owner_state;
/* the action the owner is on (VRT_ACT_NONE between them), under mlock: a request that waits for it is not cancelled */
static enum vrt_mode_act cur_act;
/* the machine's state: written by the control code and the owner under it, read by the status commands */
static struct k_spinlock mlock;
static K_SEM_DEFINE(wake, 0, K_SEM_MAX_LIMIT);
/* held by the owner across each action and by the receive mode's command handling: the mode does not change under it */
static K_MUTEX_DEFINE(rx_lock);

#if defined(CONFIG_APP_VRT_TX)
static K_MUTEX_DEFINE(req_lock);
static K_SEM_DEFINE(tx_ack, 0, 1);
static struct tx_cfg txc;
static void (*tx_user_done)(const struct tx_stats *s);
/* a TXGO's thread waits for the answer; under mlock */
static bool tx_waiting;
/* the stream says its run ended: applied by the owner in its own order (after the start that began it returned) */
static atomic_t tx_end;
#endif

static struct k_spinlock ev_lock;
static struct {
	uint64_t ev[MODE_T_N];
	bool rx_was_streaming;
	uint64_t tx_end_at;
	uint32_t guard_checks, guard_bad;
	/* the last receive start's parts, us: the canary fill, the ring consumer, the sender, the ring's enable */
	uint32_t rx_us[4];
} hx;

/* ---- the stamps of a switch ---- */

static uint32_t us_between(enum mode_stamp from, enum mode_stamp to_stamp)
{
	return hx.ev[to_stamp] >= hx.ev[from] && hx.ev[from] != 0U && hx.ev[to_stamp] != 0U ?
		       k_cyc_to_us_floor32((uint32_t)(hx.ev[to_stamp] - hx.ev[from])) : 0U;
}

void mode_stamp(enum mode_stamp stamp)
{
	const uint64_t now = k_cycle_get_64();
	k_spinlock_key_t key = k_spin_lock(&ev_lock);

	if (stamp == MODE_T_RX_REQ) {
		hx.ev[MODE_T_RX_REQ] = hx.ev[MODE_T_RX_THREADS] = hx.ev[MODE_T_RX_NODE] = hx.ev[MODE_T_RX_FRAME] = 0U;
	} else if (stamp == MODE_T_TX_REQ) {
		hx.ev[MODE_T_TX_REQ] = hx.ev[MODE_T_TX_QUIET] = hx.ev[MODE_T_TX_READY] = hx.ev[MODE_T_TX_FLIP] = 0U;
		hx.ev[MODE_T_TX_END] = 0U;
	}
	if (hx.ev[stamp] == 0U) {
		hx.ev[stamp] = now;
	} else {
		stamp = MODE_T_N;
	}
	k_spin_unlock(&ev_lock, key);
	if (stamp == MODE_T_RX_FRAME) {
		LOG_INF("rx up: threads %u us, first node %u us, first frame %u us after the request (%u ms after the last tx end)",
			us_between(MODE_T_RX_REQ, MODE_T_RX_THREADS), us_between(MODE_T_RX_REQ, MODE_T_RX_NODE),
			us_between(MODE_T_RX_REQ, MODE_T_RX_FRAME),
			hx.tx_end_at != 0U ? k_cyc_to_ms_floor32((uint32_t)(hx.ev[MODE_T_RX_FRAME] - hx.tx_end_at)) : 0U);
	} else if (stamp == MODE_T_TX_FLIP) {
		LOG_INF("tx up: rx quiet %u us (ring was %s), engine %u us, first flip %u us after the request",
			us_between(MODE_T_TX_REQ, MODE_T_TX_QUIET), hx.rx_was_streaming ? "running" : "stopped",
			us_between(MODE_T_TX_REQ, MODE_T_TX_READY), us_between(MODE_T_TX_REQ, MODE_T_TX_FLIP));
	} else if (stamp == MODE_T_TX_END) {
		hx.tx_end_at = now;
		LOG_INF("tx ended, %u ms after the request", us_between(MODE_T_TX_REQ, MODE_T_TX_END) / 1000U);
	}
}

#if defined(CONFIG_APP_VRT_TX)
void mode_tx_poll(void)
{
	if (hx.ev[MODE_T_TX_READY] == 0U && tx_stream_ready()) {
		mode_stamp(MODE_T_TX_READY);
	}
	if (hx.ev[MODE_T_TX_FLIP] == 0U && tx_stream_flips() != 0U) {
		mode_stamp(MODE_T_TX_FLIP);
	}
}
#endif

/* ---- canaries ---- */

unsigned int mode_check(const char *when)
{
	unsigned int bad;

	/* no switch meanwhile */
	k_mutex_lock(&rx_lock, K_FOREVER);
	bad = esp_sdr_hdx_guard_check(when);
	hx.guard_checks++;
	if (mode_state() == VRT_MODE_RX) {
		/* the check disarms: the range above the receive data is nobody's, arm it again */
		bad += esp_sdr_hdx_free_check(when);
		esp_sdr_hdx_free_arm();
		hx.guard_checks++;
	}
	hx.guard_bad += bad;
	k_mutex_unlock(&rx_lock);
	return bad;
}

/* ---- the machine, from the control code ---- */

static int event(enum vrt_mode_ev mode_event)
{
	k_spinlock_key_t key = k_spin_lock(&mlock);
	int ret = vrt_mode_event(&owner_state, mode_event);

	k_spin_unlock(&mlock, key);
	k_sem_give(&wake);
	return ret;
}

void mode_sub(bool live)
{
	(void)event(live ? VRT_EV_SUB : VRT_EV_UNSUB);
}

void mode_rx_enable(bool enabled)
{
	(void)event(enabled ? VRT_EV_RX_ENABLE : VRT_EV_RX_DISABLE);
}

enum vrt_mode_state mode_state(void)
{
	k_spinlock_key_t key = k_spin_lock(&mlock);
	const enum vrt_mode_state current = owner_state.state;

	k_spin_unlock(&mlock, key);
	return current;
}

enum vrt_mode_state mode_hold(void)
{
	k_mutex_lock(&rx_lock, K_FOREVER);
	return mode_state();
}

void mode_release(void)
{
	k_mutex_unlock(&rx_lock);
}

bool mode_rx_enter(void)
{
	k_mutex_lock(&rx_lock, K_FOREVER);
	if (mode_state() != VRT_MODE_RX) {
		k_mutex_unlock(&rx_lock);
		return false;
	}
	return true;
}

void mode_rx_leave(void)
{
	k_mutex_unlock(&rx_lock);
}

#if defined(CONFIG_APP_VRT_TX)
bool mode_tx_pending(void)
{
	k_spinlock_key_t key = k_spin_lock(&mlock);
	const bool pending = owner_state.tx_req;

	k_spin_unlock(&mlock, key);
	return pending;
}

static void tx_done_cb(const struct tx_stats *stats)
{
	if (tx_user_done != NULL) {
		tx_user_done(stats);
	}
	atomic_set(&tx_end, 1);
	k_sem_give(&wake);
}

int mode_tx_start(const struct tx_cfg *cfg, void (*done)(const struct tx_stats *s))
{
	k_spinlock_key_t key;
	int ret;

	/* one request at a time: the shell's and the network's */
	k_mutex_lock(&req_lock, K_FOREVER);
	k_sem_reset(&tx_ack);
	key = k_spin_lock(&mlock);
	ret = vrt_mode_event(&owner_state, VRT_EV_TX_REQ);
	if (ret == 0) {
		txc = *cfg;
		tx_user_done = done;
		tx_waiting = true;
	}
	k_spin_unlock(&mlock, key);
	if (ret != 0) {
		k_mutex_unlock(&req_lock);
		return ret;
	}
	mode_stamp(MODE_T_TX_REQ);
	k_sem_give(&wake);
	if (k_sem_take(&tx_ack, K_SECONDS(15)) != 0) {
		bool started;

		/* The owner is stuck in an action. A request it has not taken is cancelled, so that no run starts for a
		 * host that was told it did not; one it is starting right now is waited for (a few ms). */
		key = k_spin_lock(&mlock);
		started = cur_act == VRT_ACT_TX_START;
		if (!started && vrt_mode_cancel_tx(&owner_state)) {
			tx_waiting = false;
			ret = -ETIMEDOUT;
		} else {
			started = true;
		}
		k_spin_unlock(&mlock, key);
		if (!started) {
			LOG_ERR("the mode owner did not answer a transmit request: cancelled");
			k_mutex_unlock(&req_lock);
			return ret;
		}
		(void)k_sem_take(&tx_ack, K_SECONDS(10));
	}
	key = k_spin_lock(&mlock);
	ret = owner_state.tx_ret;
	k_spin_unlock(&mlock, key);
	k_mutex_unlock(&req_lock);
	return ret;
}
#endif

/* ---- the modes, on the owner's thread ---- */

static int rx_start(void)
{
	uint32_t stamps[5];
	int ret;

	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
#if defined(CONFIG_APP_VRT_TX)
	if (tx_stream_active()) {
		return -EBUSY;
	}
#endif
	if (esp_sdr_diag16_active()) {
		return -EBUSY;
	}
	mode_stamp(MODE_T_RX_REQ);
	stamps[0] = k_cycle_get_32();
	esp_sdr_hdx_free_arm();
	stamps[1] = k_cycle_get_32();
	atomic_set(&vrt_rx_quit, 0);
	ret = radio_threads_start();
	stamps[2] = k_cycle_get_32();
	if (ret == 0) {
		ret = rxs_threads_start();
	}
	stamps[3] = k_cycle_get_32();
	if (ret != 0) {
		LOG_WRN("the receive mode cannot start: %d", ret);
		/* what started goes again: no receive thread outlives a failed start (an idle board has none) */
		atomic_set(&vrt_rx_quit, 1);
		if (radio_threads_stop() != 0) {
			LOG_ERR("the ring consumer did not end");
			return VRT_ERR_PARTIAL;
		}
		return ret;
	}
	radio_enable(true);
	stamps[4] = k_cycle_get_32();
	for (int k = 0; k < 4; k++) {
		hx.rx_us[k] = k_cyc_to_us_floor32(stamps[k + 1] - stamps[k]);
	}
	mode_stamp(MODE_T_RX_THREADS);
	return 0;
}

/* The ring stops, the receive threads end, the MAC has sent what it held and the ring is not active. */
static int rx_stop(void)
{
	int ret = 0;

	atomic_set(&vrt_rx_quit, 1);
	/* the radio off: the ring ends, the consumer sees the quit at the top of its loop */
	radio_enable(false);
	if (radio_threads_stop() != 0) {
		ret = -EBUSY;
	}
	if (rxs_threads_stop() != 0) {
		ret = -EBUSY;
	}
	if (esp_sdr_diag16_active()) {
		ret = -EBUSY;
	}
	if (ret != 0) {
		LOG_ERR("the receive mode did not stop: %d", ret);
		return ret;
	}
	/* the context frames in the MAC are group 1 memory too: until it has sent them groups 1 and 2 are not handed over */
	for (int k = 0; k < 200 && rxs_slots_busy() != 0U; k++) {
		k_msleep(1);
	}
	if (rxs_slots_busy() != 0U) {
		LOG_ERR("a control frame never completed: the receive mode is not stopped");
		return -EBUSY;
	}
	hx.guard_checks += 2U;
	hx.guard_bad += esp_sdr_hdx_free_check("receive mode stopped");
	hx.guard_bad += esp_sdr_hdx_guard_check("receive mode stopped");
	return 0;
}

#if defined(CONFIG_APP_VRT_TX)
static int tx_start(void)
{
	int ret;

	/* groups 1 and 2 are the DAC's from here: the ring must not be active */
	if (esp_sdr_diag16_active()) {
		return -EBUSY;
	}
	mode_stamp(MODE_T_TX_QUIET);
	/* The gate was asked when the run was asked; a `tx init` may have changed the carrier since (it is held off while the
	 * owner acts, not while a request waits): ask again, under rx_lock, before the LO moves. */
	if (txc.rf && !tx_shell_rf_ok(txc.rf_k, txc.msps)) {
		LOG_ERR("transmit: the carrier changed, RF refused: no run");
		rxs_slots_reset();
		return -EACCES;
	}
	/* the LO is where the last receive start put it: the carrier is the one `tx init` set */
	ret = tx_shell_retune();
	if (ret != 0) {
		LOG_ERR("transmit: retune to the tx init frequency: %d, no run", ret);
		rxs_slots_reset();
		return ret;
	}
	atomic_set(&tx_end, 0);
	ret = tx_stream_start(&txc, tx_done_cb);
	if (ret != 0) {
		/* the run did not start: both groups may be zero, the receive mode makes its data afresh */
		rxs_slots_reset();
	}
	return ret;
}

/* The run ended: wait for the stream to be idle, give groups 1 and 2 back. */
static int tx_finish(void)
{
	for (int k = 0; k < 2000 && tx_stream_active(); k++) {
		k_msleep(1);
	}
	if (tx_stream_active()) {
		/* groups 1 and 2 are still the DAC's: nothing is written there, the cleanup is tried again */
		LOG_ERR("the stream did not end");
		return -EBUSY;
	}
	rxs_slots_reset();
	mode_stamp(MODE_T_TX_END);
	hx.guard_checks++;
	hx.guard_bad += esp_sdr_hdx_guard_check("transmit run ended");
	return 0;
}
#endif

static int perform(enum vrt_mode_act act)
{
	switch (act) {
	case VRT_ACT_RX_START:
		return rx_start();
	case VRT_ACT_RX_STOP:
		hx.rx_was_streaming = esp_sdr_diag16_active();
		return rx_stop();
#if defined(CONFIG_APP_VRT_TX)
	case VRT_ACT_TX_START:
		return tx_start();
	case VRT_ACT_TX_FINISH:
		return tx_finish();
#endif
	default:
		return -ENOTSUP;
	}
}

ESP_SDR_STACK_DEFINE(owner_stack, 4096);
static struct k_thread owner_thread;

static void owner_loop(void)
{
	int64_t last_retry = 0;

	for (;;) {
		const int tmo = k_sem_take(&wake, K_MSEC(RETRY_MS));

		for (int i = 0; i < 16; i++) {
			enum vrt_mode_act act;
			k_spinlock_key_t key;
#if defined(CONFIG_APP_VRT_TX)
			bool answer;
#endif
			int ret;

#if defined(CONFIG_APP_VRT_TX)
			if (atomic_cas(&tx_end, 1, 0)) {
				(void)event(VRT_EV_TX_DONE);
			}
#endif
			key = k_spin_lock(&mlock);
			act = vrt_mode_next(&owner_state);
			cur_act = act;
			k_spin_unlock(&mlock, key);
			if (act == VRT_ACT_NONE) {
				break;
			}
			k_mutex_lock(&rx_lock, K_FOREVER);
			ret = perform(act);
			key = k_spin_lock(&mlock);
			vrt_mode_done(&owner_state, act, ret);
			cur_act = VRT_ACT_NONE;
#if defined(CONFIG_APP_VRT_TX)
			answer = tx_waiting && !owner_state.tx_req;
			tx_waiting = tx_waiting && owner_state.tx_req;
#endif
			k_spin_unlock(&mlock, key);
			k_mutex_unlock(&rx_lock);
#if defined(CONFIG_APP_VRT_TX)
			if (answer) {
				k_sem_give(&tx_ack);
			}
#endif
		}
		/* what failed is tried again now and then */
		if (tmo != 0 && k_uptime_get() - last_retry >= RETRY_MS) {
			bool failed;
			k_spinlock_key_t key = k_spin_lock(&mlock);

			failed = owner_state.rx_failed || owner_state.stop_failed || owner_state.fin_failed;
			k_spin_unlock(&mlock, key);
			last_retry = k_uptime_get();
			if (failed) {
				(void)event(VRT_EV_RETRY);
			}
		}
	}
}

static void owner_entry(void *p1, void *p2, void *p3)
{
	int ret;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	/* the library, then the first tune as `tx init` does it: the dump engine's setup runs once, before any mode */
	ret = esp_sdr_init();
	if (ret == 0) {
		ret = esp_sdr_set_freq(BOOT_MHZ);
		LOG_INF("radio up, first tune %u MHz: %d, gain 0 to %d", BOOT_MHZ, ret, esp_sdr_rx_gain_max());
	} else {
		LOG_ERR("radio: %d (no receive, no transmit)", ret);
	}
	esp_sdr_hdx_guard_arm();
	k_sem_give(&wake);
	owner_loop();
}

void mode_init(struct net_if *iface)
{
	ARG_UNUSED(iface);
	vrt_mode_init(&owner_state);
	k_thread_create(&owner_thread, owner_stack, K_THREAD_STACK_SIZEOF(owner_stack), owner_entry, NULL, NULL,
			NULL, OWNER_PRIO, 0, K_FOREVER);
	k_thread_name_set(&owner_thread, "vrt_mode");
	VRT_PIN(&owner_thread, 0);
	k_thread_start(&owner_thread);
	LOG_INF("mode owner: group 1 receive data %p..%p (%u B), ring group 2, guard group 3 foot %u B tail %u B",
		(void *)__esp_sdr_hdx_start, (void *)__esp_sdr_hdx_end,
		(unsigned int)(__esp_sdr_hdx_end - __esp_sdr_hdx_start), 64U,
		(unsigned int)(G3_MAX - ROUND_UP((uintptr_t)__esp_sdr_grp3_end, 16U)));
}

void mode_print(const struct shell *sh)
{
	struct vrt_mode mode;
	k_spinlock_key_t key = k_spin_lock(&mlock);

	mode = owner_state;
	k_spin_unlock(&mlock, key);
	shell_print(sh, "mode: %s, subscriber %s, receive %s, ring %s; rx starts %u (failed %u), stops %u, tx starts %u "
		    "(failed %u), ends %u, stray ends %u%s%s%s%s", vrt_mode_name(mode.state), mode.sub ? "yes" : "no",
		    mode.rx_enabled ? "enabled" : "disabled (vrt rx start)", esp_sdr_diag16_active() ? "running" : "stopped",
		    mode.rx_starts, mode.rx_fails, mode.rx_stops, mode.tx_starts, mode.tx_fails, mode.tx_ends, mode.stray,
		    mode.rx_failed ? ", the last receive start failed" : "", mode.stop_failed ? ", the last stop failed" : "",
		    mode.rx_dead ? ", the receive mode does not run (being stopped)" : "",
		    mode.fin_failed ? ", the end of the run is not cleaned up" : "");
	shell_print(sh, "mode: ownership register 0x%08x; canary checks %u, words changed %u",
		    (unsigned int)sys_read32(HP_SYSTEM_TCM_DATA_DUMP_CTRL_REG), hx.guard_checks, hx.guard_bad);
	shell_print(sh, "mode: last rx request: threads %u us, first node %u us, first frame %u us; last tx request: "
		    "quiet %u us, engine %u us, first flip %u us, end %u ms", us_between(MODE_T_RX_REQ, MODE_T_RX_THREADS),
		    us_between(MODE_T_RX_REQ, MODE_T_RX_NODE), us_between(MODE_T_RX_REQ, MODE_T_RX_FRAME),
		    us_between(MODE_T_TX_REQ, MODE_T_TX_QUIET), us_between(MODE_T_TX_REQ, MODE_T_TX_READY),
		    us_between(MODE_T_TX_REQ, MODE_T_TX_FLIP), us_between(MODE_T_TX_REQ, MODE_T_TX_END) / 1000U);
	shell_print(sh, "mode: group 1 receive data %p..%p, canary above it to 0x2f040000; the last receive start: "
		    "canary fill %u us, ring consumer %u us, sender %u us, ring enable %u us", (void *)__esp_sdr_hdx_start,
		    (void *)__esp_sdr_hdx_end, hx.rx_us[0], hx.rx_us[1], hx.rx_us[2], hx.rx_us[3]);
}
