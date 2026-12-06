/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See runguard.h.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include "runguard.h"

static void handler(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct runguard *guard = CONTAINER_OF(dwork, struct runguard, work);
	k_spinlock_key_t key = k_spin_lock(&guard->lock);
	bool fire = guard->armed;

	guard->armed = false;
	k_spin_unlock(&guard->lock, key);
	if (fire) {
		guard->mark();
	}
}

void runguard_init(struct runguard *guard, void (*mark)(void))
{
	guard->mark = mark;
	guard->armed = false;
	k_work_init_delayable(&guard->work, handler);
}

void runguard_arm(struct runguard *guard, uint32_t delay_ms)
{
	k_spinlock_key_t key = k_spin_lock(&guard->lock);

	guard->armed = true;
	k_spin_unlock(&guard->lock, key);
	(void)k_work_reschedule(&guard->work, K_MSEC(delay_ms));
}

void runguard_cancel(struct runguard *guard)
{
	struct k_work_sync sync;
	k_spinlock_key_t key = k_spin_lock(&guard->lock);

	guard->armed = false;
	k_spin_unlock(&guard->lock, key);
	(void)k_work_cancel_delayable_sync(&guard->work, &sync);
}
