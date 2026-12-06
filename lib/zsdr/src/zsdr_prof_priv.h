/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The profiler's tick (zsdr_prof.h), inlined into the ring's poll loop and sink calls. Without
 * CONFIG_ZSDR_CPU_PROF it is empty, so the ring compiles as before.
 */

#ifndef ZSDR_PROF_PRIV_H_
#define ZSDR_PROF_PRIV_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/toolchain.h>

#if defined(CONFIG_ZSDR_CPU_PROF)

#include <zsdr/zsdr_xtensa.h>

struct zsdr_prof_state {
	/* Set by zsdr_prof_start() on any CPU, read by the ring's CPU. */
	volatile bool on;
	/* The ring's CPU takes its first sample at once: next is in its own cycle count. */
	volatile bool fresh;
	uint32_t next;
	uint32_t period;
	volatile uint32_t n;
	uint32_t missed;
	uint8_t cpu;
};

extern struct zsdr_prof_state zsdr_prof_st;

void zsdr_prof_sample(uint32_t now);

static ALWAYS_INLINE void cpu_prof_tick(void)
{
	if (zsdr_prof_st.on) {
		uint32_t now = zsdr_ccount();

		if (zsdr_prof_st.fresh || (int32_t)(now - zsdr_prof_st.next) >= 0) {
			zsdr_prof_sample(now);
		}
	}
}

#else

static ALWAYS_INLINE void cpu_prof_tick(void)
{
}

#endif

#endif /* ZSDR_PROF_PRIV_H_ */
