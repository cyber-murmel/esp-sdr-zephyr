/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The device's claim on the FAT volume against the PC's USB drive: see drive_proxy.h. Compiled on
 * the host by tests/host/test_multiapp_drive.py as it is.
 */

#include <errno.h>

#include "drive_proxy.h"

void drive_proxy_init(struct drive_proxy *proxy, const struct drive_proxy_hooks *hooks)
{
	proxy->draining = false;
	proxy->claimed = false;
	proxy->hides = false;
	proxy->io = 0;
	/* No access has ended yet: a claim need not wait for a quiet period. */
	proxy->last_io = -(int64_t)DRIVE_QUIET_MS;
	proxy->hidden_at = 0;
	proxy->hold_until = 0;
	atomic_set(&proxy->hold, 0);
	atomic_set(&proxy->on_bus, 0);
	atomic_ptr_set(&proxy->busy, NULL);
	atomic_set(&proxy->busy_calls, 0);
	k_mutex_init(&proxy->vol);
	proxy->depth = 0;
	proxy->held = false;
	proxy->outer_write = false;
	proxy->hooks = *hooks;
}

void drive_proxy_on_bus(struct drive_proxy *proxy, bool attached)
{
	atomic_set(&proxy->on_bus, attached ? 1 : 0);
}

bool drive_proxy_is_on_bus(struct drive_proxy *proxy)
{
	return atomic_get(&proxy->on_bus) != 0;
}

void drive_proxy_set_busy(struct drive_proxy *proxy, bool (*busy)(void))
{
	atomic_ptr_set(&proxy->busy, (void *)busy);
	/* Taken back: the module's code may go as soon as no call of it is left. */
	for (int i = 0; busy == NULL && atomic_get(&proxy->busy_calls) != 0 && i < 1000; i++) {
		k_msleep(1);
	}
}

/* A call of the radio module's, counted in before the pointer is read. */
bool drive_proxy_ring_busy(struct drive_proxy *proxy)
{
	bool (*busy)(void);
	bool ret = false;

	atomic_inc(&proxy->busy_calls);
	busy = (bool (*)(void))atomic_ptr_get(&proxy->busy);
	if (busy != NULL) {
		ret = busy();
	}
	atomic_dec(&proxy->busy_calls);
	return ret;
}

/*
 * Whether the hold of a write is over, ending it when it is due: the 3 s have passed and no ring
 * runs. The ring is asked outside the lock (module code).
 */
static bool hold_over(struct drive_proxy *proxy)
{
	bool busy, over;
	k_spinlock_key_t key;

	if (atomic_get(&proxy->hold) == 0) {
		return true;
	}
	busy = drive_proxy_ring_busy(proxy);
	key = k_spin_lock(&proxy->lock);
	if (k_uptime_get() >= proxy->hold_until && !busy) {
		atomic_set(&proxy->hold, 0);
	}
	over = atomic_get(&proxy->hold) == 0;
	k_spin_unlock(&proxy->lock, key);
	return over;
}

bool drive_proxy_visible(struct drive_proxy *proxy)
{
	bool over = hold_over(proxy);
	k_spinlock_key_t key = k_spin_lock(&proxy->lock);
	bool visible = over && !(proxy->hides && (proxy->draining || proxy->claimed));

	k_spin_unlock(&proxy->lock, key);
	return visible;
}

bool drive_proxy_io_begin(struct drive_proxy *proxy)
{
	int64_t start = k_uptime_get();

	for (;;) {
		bool over = hold_over(proxy);
		k_spinlock_key_t key = k_spin_lock(&proxy->lock);
		bool wait = false, admitted = false;

		if (proxy->claimed) {
			/* A write has the volume: fail. A read has it: wait for its end. */
			wait = !proxy->hides;
		} else if (proxy->draining || over) {
			/* The command in flight may finish while a claim waits for its end. */
			admitted = true;
			proxy->io++;
		}
		k_spin_unlock(&proxy->lock, key);
		if (admitted) {
			return true;
		}
		if (!wait || k_uptime_get() - start >= DRIVE_GATE_MAX_MS) {
			return false;
		}
		k_msleep(DRIVE_POLL_MS);
	}
}

void drive_proxy_io_end(struct drive_proxy *proxy)
{
	k_spinlock_key_t key = k_spin_lock(&proxy->lock);

	proxy->io--;
	proxy->last_io = k_uptime_get();
	k_spin_unlock(&proxy->lock, key);
}

/* Wait for the PC's command to end (a write hides the medium meanwhile): 0, or -EBUSY with the state as it was. */
static int claim(struct drive_proxy *proxy, k_timepoint_t end, bool write)
{
	k_spinlock_key_t key = k_spin_lock(&proxy->lock);
	int64_t now = k_uptime_get();

	/* In a hold the period goes on, so that it counts from when the medium first went. */
	if (write && atomic_get(&proxy->hold) == 0) {
		proxy->hidden_at = now;
	}
	proxy->hides = write;
	proxy->draining = true;
	k_spin_unlock(&proxy->lock, key);

	for (;;) {
		key = k_spin_lock(&proxy->lock);
		now = k_uptime_get();
		if (proxy->io == 0U && now - proxy->last_io >= DRIVE_QUIET_MS) {
			proxy->draining = false;
			proxy->claimed = true;
			k_spin_unlock(&proxy->lock, key);
			return 0;
		}
		if (sys_timepoint_expired(end)) {
			proxy->draining = false;
			proxy->hides = false;
			k_spin_unlock(&proxy->lock, key);
			return -EBUSY;
		}
		k_spin_unlock(&proxy->lock, key);
		k_msleep(DRIVE_POLL_MS);
	}
}

/* The device is done: after a write the medium stays away until the period has lasted long enough. */
static void release(struct drive_proxy *proxy, bool write)
{
	k_spinlock_key_t key = k_spin_lock(&proxy->lock);
	int64_t until = proxy->hidden_at + DRIVE_HIDE_MIN_MS;

	proxy->claimed = false;
	proxy->hides = false;
	if (write) {
		if (until > proxy->hold_until) {
			proxy->hold_until = until;
		}
		atomic_set(&proxy->hold, 1);
	}
	k_spin_unlock(&proxy->lock, key);
}

/* The claim, then the remount hook: a failed remount gives the claim back. */
static int claim_remounted(struct drive_proxy *proxy, k_timepoint_t end, bool write)
{
	int ret = claim(proxy, end, write);

	if (ret == 0 && proxy->hooks.remount != NULL) {
		ret = proxy->hooks.remount();
		if (ret != 0) {
			/* The volume may be in any state: a writer's PC reads it again. */
			release(proxy, write);
		}
	}
	return ret;
}

int drive_take(struct drive_proxy *proxy, k_timeout_t timeout, bool write)
{
	k_timepoint_t end = sys_timepoint_calc(timeout);
	int ret = 0;

	if (proxy->hooks.in_usb_thread != NULL && proxy->hooks.in_usb_thread()) {
		return -EDEADLK;
	}
	if (k_mutex_lock(&proxy->vol, timeout) != 0) {
		return -EAGAIN;
	}
	if (proxy->depth > 0 && write && !proxy->outer_write) {
		/* A read cannot become a write: it did not hide the medium. */
		k_mutex_unlock(&proxy->vol);
		return -EDEADLK;
	}
	if (proxy->depth == 0) {
		proxy->outer_write = write;
		if (drive_proxy_is_on_bus(proxy)) {
			ret = claim_remounted(proxy, end, write);
			if (ret != 0) {
				k_mutex_unlock(&proxy->vol);
				return ret;
			}
			proxy->held = true;
		}
	}
	proxy->depth++;
	return 0;
}

void drive_give(struct drive_proxy *proxy)
{
	if (--proxy->depth == 0 && proxy->held) {
		bool write = proxy->outer_write;

		proxy->held = false;
		if (write && proxy->hooks.sync != NULL) {
			proxy->hooks.sync();
		}
		release(proxy, write);
	}
	k_mutex_unlock(&proxy->vol);
}
