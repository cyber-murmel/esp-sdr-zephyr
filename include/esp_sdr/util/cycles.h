/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief The CPU cycle counter, wrap-safe comparison and a scope that records a maximum.
 */

#ifndef ESP_SDR_UTIL_CYCLES_H_
#define ESP_SDR_UTIL_CYCLES_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief This CPU's 32-bit cycle counter, inlined into IRAM loops.
 *
 * One instruction per architecture, the same as esp_sdr_ccount() (Xtensa),
 * esp_sdr_paced_cycles() (RISC-V) had. The C6 counts in its machine performance counter (mpccr,
 * enabled by esp_sdr_cycles_enable(): on the C6 it counts only after that call), the other RISC-V cores in the cycle CSR. Hosts have
 * no such counter and use the kernel's.
 */
static ALWAYS_INLINE uint32_t esp_sdr_cycles(void)
{
#if defined(__XTENSA__)
	uint32_t count;

	__asm__ volatile("rsr.ccount %0" : "=r"(count));
	return count;
#elif defined(__riscv) && defined(CONFIG_SOC_SERIES_ESP32C6)
	uint32_t count;

	__asm__ volatile("csrr %0, 0x7e2" : "=r"(count));
	return count;
#elif defined(__riscv)
	uint32_t count;

	__asm__ volatile("csrr %0, cycle" : "=r"(count));
	return count;
#else
	return k_cycle_get_32();
#endif
}

/**
 * @brief Make esp_sdr_cycles() count CPU cycles; a no-op except on the C6.
 *
 * Same instructions as esp_sdr_paced_cycles_enable(): the C6's machine performance counter
 * (mpccr) is off until its control and mode CSRs are written.
 */
static ALWAYS_INLINE void esp_sdr_cycles_enable(void)
{
#if defined(__riscv) && defined(CONFIG_SOC_SERIES_ESP32C6)
	__asm__ volatile("csrw 0x7e0, %0" ::"r"(1));
	__asm__ volatile("csrw 0x7e1, %0" ::"r"(1));
#endif
}

/**
 * @brief True when cycle stamp @p later is after @p earlier, correct across the 32-bit wrap.
 *
 * Valid while the two stamps are less than 2^31 cycles apart; a plain `<` breaks at the wrap.
 */
static ALWAYS_INLINE bool esp_sdr_cycles_after(uint32_t later, uint32_t earlier)
{
	return (int32_t)(later - earlier) > 0;
}

/** @brief Cycles elapsed since @p start_cycles, correct across the 32-bit wrap. */
static ALWAYS_INLINE uint32_t esp_sdr_cycles_since(uint32_t start_cycles)
{
	return esp_sdr_cycles() - start_cycles;
}

/** @cond INTERNAL_HIDDEN */
struct esp_sdr_cycles_scope {
	uint32_t start_cycles;
	uint32_t *max_cycles;
	bool pending;
};

/* Runs on every way out of the scope (break and return too), so a timing is never lost. */
static ALWAYS_INLINE void esp_sdr_cycles_scope_end(struct esp_sdr_cycles_scope *scope)
{
	uint32_t elapsed_cycles = esp_sdr_cycles_since(scope->start_cycles);

	if (elapsed_cycles > *scope->max_cycles) {
		*scope->max_cycles = elapsed_cycles;
	}
}
/** @endcond */

/**
 * @brief Time the block that follows and raise @p max_var (a uint32_t lvalue) if it took longer.
 *
 * Usage: `ESP_SDR_CYCLES_MAX_SCOPE(stats.block_max) { work(); }`. It replaces the
 * `t = ccount(); ...; max = MAX(max, ccount() - t);` triple. The scope is a one-pass `for`
 * like K_SPINLOCK, with a cleanup attribute so that `break` and `return` still record.
 *
 * `break` or `continue` inside the block ends this scope, not an enclosing loop, so check a
 * converted block for them. The counter is per core (SMP): time a thread pinned to one core,
 * or a migration shows up as a bogus maximum.
 */
#define ESP_SDR_CYCLES_MAX_SCOPE_NAMED(max_var, name)                                              \
	for (struct esp_sdr_cycles_scope name __attribute__((cleanup(esp_sdr_cycles_scope_end))) = \
		     {                                                                             \
			     .start_cycles = esp_sdr_cycles(),                                     \
			     .max_cycles = &(max_var),                                             \
			     .pending = true,                                                      \
		     };                                                                            \
	     name.pending; name.pending = false)

#define ESP_SDR_CYCLES_MAX_SCOPE(max_var)                                                          \
	ESP_SDR_CYCLES_MAX_SCOPE_NAMED(max_var, UTIL_CAT(_esp_sdr_cycles_, __COUNTER__))

#ifdef __cplusplus
}
#endif

#endif /* ESP_SDR_UTIL_CYCLES_H_ */
