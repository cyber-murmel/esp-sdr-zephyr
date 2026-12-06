/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief Scoped locks that cannot leak on an early return, break or goto.
 */

#ifndef ZSDR_UTIL_LOCK_H_
#define ZSDR_UTIL_LOCK_H_

#include <stdbool.h>

#include <zephyr/arch/cpu.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Zephyr's cleanup.h (guard, scoped_guard) exists, but it is behind CONFIG_SCOPE_CLEANUP_HELPERS
 * and defines no k_mutex or irq guard. These helpers use the same GCC cleanup attribute without
 * the Kconfig dependency, and name the two locks this code uses.
 */

/** @cond INTERNAL_HIDDEN */
static ALWAYS_INLINE struct k_mutex *zsdr_mutex_guard_acquire(struct k_mutex *mutex)
{
	(void)k_mutex_lock(mutex, K_FOREVER);
	return mutex;
}

static ALWAYS_INLINE void zsdr_mutex_guard_release(struct k_mutex **guard)
{
	(void)k_mutex_unlock(*guard);
}
/** @endcond */

/**
 * @brief Lock the k_mutex pointed to by @p mutex_ptr until the enclosing block ends.
 *
 * A declaration statement: `ZSDR_MUTEX_GUARD(&zsdr_lock);` then code. Every way out of the
 * block (return, break, goto, end) unlocks, so no `goto out` ladder is needed to reach an unlock.
 * Locks with K_FOREVER; the guard variable gets a name unique per use (__COUNTER__), so several
 * guards or one on the same line as another never collide. It is a declaration, not a scope:
 * it cannot follow a label or be the body of an unbraced `if`, and it unlocks at the end of the
 * enclosing block.
 */
#define ZSDR_MUTEX_GUARD(mutex_ptr)                                                             \
	struct k_mutex *UTIL_CAT(_zsdr_mutex_guard_, __COUNTER__)                                  \
		__attribute__((cleanup(zsdr_mutex_guard_release), unused)) =                    \
			zsdr_mutex_guard_acquire(mutex_ptr)

/** @cond INTERNAL_HIDDEN */
struct zsdr_irq_scope {
	unsigned int key;
	bool pending;
};

static ALWAYS_INLINE void zsdr_irq_scope_end(struct zsdr_irq_scope *scope)
{
	arch_irq_unlock(scope->key);
}

#define ZSDR_IRQ_LOCKED_SCOPE_NAMED(name)                                                       \
	for (struct zsdr_irq_scope name __attribute__((cleanup(zsdr_irq_scope_end))) = {     \
		     .key = arch_irq_lock(),                                                       \
		     .pending = true,                                                              \
	     };                                                                                    \
	     name.pending; name.pending = false)
/** @endcond */

/**
 * @brief Mask interrupts on this CPU for the block that follows; every way out restores them.
 *
 * Uses arch_irq_lock(), not irq_lock(): irq_lock() takes the global SMP lock, which would
 * hold off the other core for the whole run, and the ring loop needs a local mask only (see
 * zsdr_ring.c). Usage: `ZSDR_IRQ_LOCKED_SCOPE() { ... }`.
 *
 * The block is a one-pass `for`: `break` or `continue` inside it ends this scope, not an
 * enclosing loop, so check a converted block for them. `return` and `goto` out are safe.
 */
#define ZSDR_IRQ_LOCKED_SCOPE() ZSDR_IRQ_LOCKED_SCOPE_NAMED(UTIL_CAT(_zsdr_irq_, __COUNTER__))

#ifdef __cplusplus
}
#endif

#endif /* ZSDR_UTIL_LOCK_H_ */
