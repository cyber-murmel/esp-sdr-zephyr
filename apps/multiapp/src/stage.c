/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The stages of the running app (include/multiapp/stage.h) and the swap protocol
 * (doc/apps/multiapp-internals.md, "Hot-swapping a stage"):
 *
 * - an app registers each stage as it loads, with its function type's spelling; the host hashes it
 *   and a kernel must carry the same;
 * - a swap sets the new function where the app's thread installs it at its next sync or idle
 *   call, or, while the app is idle, installs it at once. All of it is under one spinlock per stage,
 *   so no CPU reads the pointer half way and the old function is never in a call when the swap
 *   returns: the thread that runs the stage is the one that makes the stage quiescent. One thread
 *   is inside at a time (the owner, whose sync found the stage idle, until its idle call): another
 *   thread's idle changes nothing, and another thread's sync while the owner is inside makes the
 *   stage "shared", which refuses every swap (the host cannot know when the second thread leaves);
 * - the caller waits for the ack and, if the app never gets there, takes the request back
 *   (under the lock, so that an install that just happened is told from one that did not) and
 *   unloads the kernel;
 * - after the ack the previous kernel is unloaded; "revert" swaps to the app's own function and
 *   unloads; an app's unload drops every kernel first, as they hold its use count. A stage can be a
 *   module's (the 802.15.4 driver's tx_gen), whose threads outlive the app: the drop closes the stage
 *   (a sync returns the built-in function and takes no ownership, so nobody new enters a kernel that
 *   is going), waits a bounded time for the owner to leave and, if it does not, leaves the kernel
 *   loaded and fails (-EBUSY: the switch falls back to a reboot);
 * - a stage that asked for internal RAM (MULTIAPP_STAGE_DEFINE_INTERNAL()) takes no kernel whose
 *   function is not in the internal region it was loaded into.
 *
 * The shell side (one swap or load at a time) holds stage_lock; the app's calls only the stage's
 * spinlock. This file does not know llext: apps.c loads and unloads, tests/host compiles this
 * file against stubs of those.
 */

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <esp_sdr/esp_sdr_place.h>

#include <multiapp/stage.h>

#include "apps.h"

LOG_MODULE_DECLARE(multiapp, LOG_LEVEL_INF);

#define STAGES_MAX 4

/* How long a drop waits for a thread that is still inside a stage to leave it. */
#ifndef MULTIAPP_STAGE_QUIET_MS
#define MULTIAPP_STAGE_QUIET_MS CONFIG_MULTIAPP_STAGE_TIMEOUT_MS
#endif
/* A thread that ended inside the stage (the app's threads are aborted before the drop) is not inside. */
#ifndef MULTIAPP_STAGE_OWNER_DEAD
#define MULTIAPP_STAGE_OWNER_DEAD(t) (((t)->base.thread_state & _THREAD_DEAD) != 0U)
#endif

struct slot {
	struct multiapp_stage *st;
	/* FNV-1a of the type spelling, from the app's side. */
	uint32_t sig;
	struct k_spinlock lock;
	struct k_sem ack;
	/* Under lock: */
	void *pending;
	/* The thread inside the stage, NULL when it is idle. */
	k_tid_t owner;
	/* A second thread synced while the owner was inside: no swap is safe. */
	bool shared;
	/* A drop of the stage's kernel is under way: sync returns the built-in function. */
	bool closed;
	uint32_t applied_cyc;
	uint32_t swaps;
	/* Under stage_lock: a kernel runs this stage (kernels[], same index). */
	bool has_kernel;
};

/* Kernel objects: internal RAM, where a spinlock and a semaphore must be (it is scarce on the S31). */
static struct slot slots[STAGES_MAX];
/*
 * The kernels' bookkeeping, and the kernel being installed and the one it replaces, which the
 * shell's small stack has no room for: PSRAM, cold.
 */
static ESP_SDR_DATA(BULK, kernels) struct multiapp_kernel kernels[STAGES_MAX];
static ESP_SDR_DATA(BULK, newk) struct multiapp_kernel newk;
static ESP_SDR_DATA(BULK, oldk) struct multiapp_kernel oldk;

#define KERNEL(s) (&kernels[(s) - slots])
/* The shell's side: one load, swap or listing at a time; the registry changes under it too. */
static K_MUTEX_DEFINE(stage_lock);

static uint32_t sig_hash(const char *text)
{
	uint32_t hash = 2166136261U;

	for (; *text != '\0'; text++) {
		hash = (hash ^ (uint8_t)*text) * 16777619U;
	}
	return hash;
}

static struct slot *slot_find(const char *name)
{
	for (size_t i = 0; i < STAGES_MAX; i++) {
		if (slots[i].st != NULL && strcmp(slots[i].st->name, name) == 0) {
			return &slots[i];
		}
	}
	return NULL;
}

void multiapp_stage_register(struct multiapp_stage *stage)
{
	struct slot *slot = NULL;

	k_mutex_lock(&stage_lock, K_FOREVER);
	stage->host = NULL;
	if (slot_find(stage->name) != NULL) {
		LOG_ERR("stage %s: the name is taken, it stays on its default", stage->name);
	} else {
		for (size_t i = 0; slot == NULL && i < STAGES_MAX; i++) {
			slot = slots[i].st == NULL ? &slots[i] : NULL;
		}
		if (slot == NULL) {
			LOG_ERR("stage %s: more than %d stages, it stays on its default", stage->name,
				STAGES_MAX);
		}
	}
	if (slot != NULL) {
		memset(slot, 0, sizeof(*slot));
		slot->st = stage;
		slot->sig = sig_hash(stage->sig_text);
		/* Nothing is inside a stage until the app's first sync (owner NULL). */
		k_sem_init(&slot->ack, 0, 1);
		stage->host = slot;
	}
	k_mutex_unlock(&stage_lock);
}

void multiapp_stage_unregister(struct multiapp_stage *stage)
{
	struct slot *slot = stage->host;

	if (slot == NULL) {
		return;
	}
	k_mutex_lock(&stage_lock, K_FOREVER);
	stage->cur = stage->dflt;
	if (slot->has_kernel) {
		/* Not reached when apps.c drops the kernels first (a kernel that imports from the app
		 * keeps its use count): the app is going, nothing runs the stage, so it goes too. */
		int ret = multiapp_kernel_unload(KERNEL(slot));

		LOG_WRN("stage %s: unregistered with kernel %s loaded, %s", stage->name,
			KERNEL(slot)->name, ret == 0 ? "unloaded" : "it stays loaded, unused");
	}
	stage->host = NULL;
	memset(slot, 0, sizeof(*slot));
	k_mutex_unlock(&stage_lock);
}

/* With the lock held: install @p function and note when. */
static void apply(struct slot *slot, void *function)
{
	slot->st->cur = function;
	slot->applied_cyc = k_cycle_get_32();
	slot->swaps++;
}

void *multiapp_stage_sync(struct multiapp_stage *stage)
{
	struct slot *slot = stage->host;
	k_tid_t current_thread = k_current_get();
	k_spinlock_key_t key;
	bool ack = false, breach = false;
	void *function;

	if (slot == NULL) {
		return stage->cur;
	}
	key = k_spin_lock(&slot->lock);
	if (slot->closed) {
		/*
		 * The kernel is being dropped: the built-in function, which never unloads, and no
		 * ownership, so that the drop is not kept waiting for a call that is not in the kernel.
		 */
		function = stage->dflt;
		k_spin_unlock(&slot->lock, key);
		return function;
	}
	if (slot->owner != NULL && slot->owner != current_thread) {
		/* Two threads inside: whatever the host swaps, one of them may still run the old one. */
		breach = !slot->shared;
		slot->shared = true;
	} else {
		if (slot->pending != NULL) {
			apply(slot, slot->pending);
			slot->pending = NULL;
			ack = true;
		}
		slot->owner = current_thread;
	}
	function = stage->cur;
	k_spin_unlock(&slot->lock, key);
	if (ack) {
		k_sem_give(&slot->ack);
	}
	if (breach) {
		LOG_ERR("stage %s: a second thread synced while another is inside, swaps are refused",
			stage->name);
	}
	return function;
}

void multiapp_stage_idle(struct multiapp_stage *stage)
{
	struct slot *slot = stage->host;
	k_tid_t current_thread = k_current_get();
	k_spinlock_key_t key;
	bool ack = false, ignored = false;

	if (slot == NULL) {
		return;
	}
	key = k_spin_lock(&slot->lock);
	if (slot->owner == current_thread) {
		slot->owner = NULL;
		/* Nobody is inside now: a swap asked for in the meantime can happen here. */
		if (slot->pending != NULL) {
			apply(slot, slot->pending);
			slot->pending = NULL;
			ack = true;
		}
	} else if (slot->owner != NULL) {
		/* Not the thread that is inside: it does not make the stage quiescent (a sync that a
		 * closed stage answered with the built-in function leaves no owner, and no warning). */
		ignored = !slot->closed;
	}
	k_spin_unlock(&slot->lock, key);
	if (ack) {
		k_sem_give(&slot->ack);
	}
	if (ignored) {
		LOG_WRN("stage %s: idle from a thread that is not inside, ignored", stage->name);
	}
}

/*
 * Make the stage run @p function. Idle: installed here. Busy: left for the owner's next sync or idle
 * call, and waited for. -ETIMEDOUT with the request taken back if the app does not get there in
 * time; -EBUSY for a stage that two threads were inside at once.
 */
static int stage_request(struct slot *slot, void *function, uint32_t timeout_ms,
			 struct multiapp_stage_result *res)
{
	uint32_t start_cycles = k_cycle_get_32();
	k_spinlock_key_t key;
	bool immediate = false;

	/* Nothing else gives it: the caller has stage_lock, and a taken-back request leaves none. */
	k_sem_reset(&slot->ack);
	key = k_spin_lock(&slot->lock);
	if (slot->shared) {
		k_spin_unlock(&slot->lock, key);
		LOG_ERR("stage %s: two threads were inside it at once, swaps are refused",
			slot->st->name);
		return -EBUSY;
	}
	if (slot->owner == NULL) {
		apply(slot, function);
		immediate = true;
	} else {
		slot->pending = function;
	}
	k_spin_unlock(&slot->lock, key);
	if (!immediate && k_sem_take(&slot->ack, K_MSEC(timeout_ms)) != 0) {
		bool undone = false;

		key = k_spin_lock(&slot->lock);
		if (slot->pending == function) {
			slot->pending = NULL;
			undone = true;
		}
		k_spin_unlock(&slot->lock, key);
		if (undone) {
			return -ETIMEDOUT;
		}
		/* The app installed it as the wait ended; its ack is on its way. */
		(void)k_sem_take(&slot->ack, K_MSEC(100));
	}
	key = k_spin_lock(&slot->lock);
	res->latency_us = k_cyc_to_us_floor32(slot->applied_cyc - start_cycles);
	k_spin_unlock(&slot->lock, key);
	res->immediate = immediate;
	return 0;
}

static bool stage_shared(struct slot *slot)
{
	k_spinlock_key_t key = k_spin_lock(&slot->lock);
	bool shared = slot->shared;

	k_spin_unlock(&slot->lock, key);
	return shared;
}

/*
 * Whether the kernel's function runs from internal RAM: the loader put the kernel's fast code
 * (.module_fast) in the internal region heap when its trailer said INTERNAL, and the function lies
 * in it. Code left in .text is in PSRAM whatever the trailer says.
 */
static bool kernel_in_internal_ram(const struct multiapp_kernel *k)
{
	const uintptr_t function_address = (uintptr_t)k->fn, fast_start = (uintptr_t)k->fast;

	return k->place != MULTIAPP_PLACE_PSRAM && k->fast_size != 0U &&
	       function_address >= fast_start &&
	       function_address - fast_start < k->fast_size;
}

int multiapp_stage_install(const char *stage, const char *name, const uint8_t *file, size_t len,
			   const char *source, uint32_t timeout_ms, struct multiapp_stage_result *res)
{
	struct multiapp_kernel *k = &newk;
	struct slot *slot;
	int ret;

	memset(res, 0, sizeof(*res));
	k_mutex_lock(&stage_lock, K_FOREVER);
	slot = slot_find(stage);
	if (slot == NULL) {
		ret = -ENOENT;
		goto out;
	}
	(void)strncpy(res->stage, slot->st->name, sizeof(res->stage) - 1);
	if (stage_shared(slot)) {
		LOG_ERR("stage %s: two threads were inside it at once, swaps are refused", slot->st->name);
		ret = -EBUSY;
		goto out;
	}
	ret = multiapp_kernel_load(name, file, len, source, k);
	if (ret != 0) {
		goto out;
	}
	/* The checks the build cannot make for a file that comes from anywhere. */
	if (strcmp(k->desc->stage, slot->st->name) != 0) {
		LOG_ERR("%s is a kernel for stage %s, not %s", k->name, k->desc->stage,
			slot->st->name);
		ret = -ENOEXEC;
	} else if (k->desc->abi != slot->st->abi) {
		LOG_ERR("%s: built against ABI %08x of stage %s, the app has %08x: the headers the "
			"stage shares changed since one of them was built, rebuild the kernel",
			k->name, k->desc->abi, slot->st->name, slot->st->abi);
		ret = -ENOEXEC;
	} else if (sig_hash(k->desc->sig_text) != slot->sig) {
		LOG_ERR("%s: built for \"%s\" (%08x), stage %s has \"%s\" (%08x)", k->name,
			k->desc->sig_text, sig_hash(k->desc->sig_text), slot->st->name,
			slot->st->sig_text, slot->sig);
		ret = -ENOEXEC;
	} else if (slot->st->internal && !kernel_in_internal_ram(k)) {
		LOG_ERR("%s: stage %s runs from internal RAM (interrupts off, or at a ring's rate) and "
			"this kernel's function is not: build it INTERNAL, with its code placed by "
			"ESP_SDR_CODE() (multiapp_kernel(... INTERNAL))", k->name, slot->st->name);
		ret = -ENOEXEC;
	} else {
		ret = stage_request(slot, k->fn, timeout_ms, res);
		if (ret == -ETIMEDOUT) {
			LOG_ERR("stage %s: the app did not reach its sync point in %u ms, "
				"the kernel is unloaded", slot->st->name, timeout_ms);
		}
	}
	if (ret != 0) {
		(void)multiapp_kernel_unload(k);
		goto out;
	}
	oldk = *KERNEL(slot);
	res->replaced = slot->has_kernel;
	*KERNEL(slot) = *k;
	slot->has_kernel = true;
	res->kernel = *k;
	/* Nobody is inside the old function: the app made the stage quiescent before the ack. */
	if (res->replaced) {
		res->old_ret = multiapp_kernel_unload(&oldk);
		if (res->old_ret != 0) {
			LOG_ERR("%s did not unload (%d): it stays loaded, unused", oldk.name,
				res->old_ret);
		}
	}
out:
	k_mutex_unlock(&stage_lock);
	return ret;
}

int multiapp_stage_revert(const char *stage, uint32_t timeout_ms, struct multiapp_stage_result *res)
{
	struct slot *slot;
	int ret;

	memset(res, 0, sizeof(*res));
	k_mutex_lock(&stage_lock, K_FOREVER);
	slot = slot_find(stage);
	if (slot == NULL) {
		ret = -ENOENT;
		goto out;
	}
	(void)strncpy(res->stage, slot->st->name, sizeof(res->stage) - 1);
	if (!slot->has_kernel) {
		ret = -EALREADY;
		goto out;
	}
	ret = stage_request(slot, slot->st->dflt, timeout_ms, res);
	if (ret != 0) {
		goto out;
	}
	res->reverted = true;
	res->kernel = *KERNEL(slot);
	res->old_ret = multiapp_kernel_unload(KERNEL(slot));
	if (res->old_ret == 0) {
		slot->has_kernel = false;
	} else {
		LOG_ERR("%s did not unload (%d): it stays loaded, unused", KERNEL(slot)->name,
			res->old_ret);
	}
out:
	k_mutex_unlock(&stage_lock);
	return ret;
}

/*
 * With the stage closed (sync answers with the built-in function and takes no ownership): wait for
 * the thread that is inside to leave. 0 when nobody is, -EBUSY after MULTIAPP_STAGE_QUIET_MS, and for
 * a stage that two threads were inside at once, whose second thread nobody can follow.
 */
static int stage_wait_quiet(struct slot *slot)
{
	for (uint32_t waited_ms = 0;; waited_ms++) {
		k_spinlock_key_t key = k_spin_lock(&slot->lock);
		k_tid_t owner = slot->owner;
		bool shared = slot->shared;

		/* A thread that ended inside (the app's are aborted before the drop) is out of it. */
		if (owner != NULL && MULTIAPP_STAGE_OWNER_DEAD(owner)) {
			slot->owner = NULL;
			owner = NULL;
		}
		k_spin_unlock(&slot->lock, key);
		if (shared) {
			return -EBUSY;
		}
		if (owner == NULL) {
			return 0;
		}
		if (waited_ms >= MULTIAPP_STAGE_QUIET_MS) {
			return -EBUSY;
		}
		k_msleep(1);
	}
}

int multiapp_stage_drop_kernels(void)
{
	int worst = 0;

	k_mutex_lock(&stage_lock, K_FOREVER);
	for (size_t i = 0; i < STAGES_MAX; i++) {
		struct slot *slot = &slots[i];
		k_spinlock_key_t key;
		int ret;

		if (slot->st == NULL || !slot->has_kernel) {
			continue;
		}
		/*
		 * The built-in function from now on, and no new caller of the kernel: a thread of a
		 * module's stage (the driver's transmit path) may sync at any time, and the app's
		 * unload is no quiescent point for it.
		 */
		key = k_spin_lock(&slot->lock);
		slot->closed = true;
		slot->st->cur = slot->st->dflt;
		slot->pending = NULL;
		k_spin_unlock(&slot->lock, key);
		ret = stage_wait_quiet(slot);
		if (ret == 0) {
			ret = multiapp_kernel_unload(KERNEL(slot));
			if (ret == 0) {
				slot->has_kernel = false;
			} else {
				LOG_ERR("stage %s: kernel %s did not unload (%d)", slot->st->name,
					KERNEL(slot)->name, ret);
			}
		} else {
			LOG_ERR("stage %s: a thread is still inside kernel %s after %u ms (or two were "
				"inside at once): it stays loaded, unused", slot->st->name,
				KERNEL(slot)->name, (unsigned int)MULTIAPP_STAGE_QUIET_MS);
		}
		if (ret != 0) {
			worst = ret;
		}
		/* Open again: with the built-in function, whatever became of the kernel. */
		key = k_spin_lock(&slot->lock);
		slot->closed = false;
		k_spin_unlock(&slot->lock, key);
	}
	k_mutex_unlock(&stage_lock);
	return worst != 0 ? -EBUSY : 0;
}

bool multiapp_stage_has_kernels(void)
{
	bool any = false;

	k_mutex_lock(&stage_lock, K_FOREVER);
	for (size_t i = 0; i < STAGES_MAX; i++) {
		any = any || (slots[i].st != NULL && slots[i].has_kernel);
	}
	k_mutex_unlock(&stage_lock);
	return any;
}

void multiapp_stage_forget(bool (*in)(const void *obj, void *ctx), void *ctx)
{
	k_mutex_lock(&stage_lock, K_FOREVER);
	for (size_t i = 0; i < STAGES_MAX; i++) {
		if (slots[i].st != NULL && in(slots[i].st, ctx)) {
			LOG_WRN("stage %s: still registered as its extension unloads, forgotten",
				slots[i].st->name);
			memset(&slots[i], 0, sizeof(slots[i]));
		}
	}
	k_mutex_unlock(&stage_lock);
}

bool multiapp_stage_owned_by(const char *name, const struct llext *ext,
			     bool (*holds)(const struct llext *ext, uintptr_t addr))
{
	struct slot *slot;
	bool owned;

	/* The mutex is recursive: the shell's thread holds it while it loads a kernel. */
	k_mutex_lock(&stage_lock, K_FOREVER);
	slot = slot_find(name);
	owned = slot != NULL && holds(ext, (uintptr_t)slot->st);
	k_mutex_unlock(&stage_lock);
	return owned;
}

size_t multiapp_stage_count(void)
{
	size_t count = 0;

	for (size_t i = 0; i < STAGES_MAX; i++) {
		count += slots[i].st != NULL;
	}
	return count;
}

bool multiapp_stage_view(size_t i, struct multiapp_stage_view *view)
{
	bool found = false;

	k_mutex_lock(&stage_lock, K_FOREVER);
	for (size_t slot_index = 0; slot_index < STAGES_MAX; slot_index++) {
		struct slot *slot = &slots[slot_index];
		k_spinlock_key_t key;

		if (slot->st == NULL || i-- != 0) {
			continue;
		}
		memset(view, 0, sizeof(*view));
		(void)strncpy(view->name, slot->st->name, sizeof(view->name) - 1);
		view->sig_text = slot->st->sig_text;
		view->sig = slot->sig;
		view->dflt = slot->st->dflt;
		key = k_spin_lock(&slot->lock);
		view->cur = slot->st->cur;
		view->idle = slot->owner == NULL;
		view->shared = slot->shared;
		view->abi = slot->st->abi;
		view->pending = slot->pending != NULL;
		view->swaps = slot->swaps;
		k_spin_unlock(&slot->lock, key);
		view->has_kernel = slot->has_kernel;
		view->kernel = *KERNEL(slot);
		found = true;
		break;
	}
	k_mutex_unlock(&stage_lock);
	return found;
}
