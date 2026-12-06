/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief Read-modify-write helpers for 32-bit memory-mapped registers.
 */

#ifndef ESP_SDR_UTIL_REG_H_
#define ESP_SDR_UTIL_REG_H_

#include <stdint.h>

#include <zephyr/sys/__assert.h>
#include <zephyr/toolchain.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Return @p old_value with the bits of @p mask replaced by those of @p value.
 *
 * Pure (no register access), so a caller that must read or write through a special accessor
 * can still share the merge. That is the case for DPORT registers of the classic ESP32: they
 * need DPORT_REG_READ() while the other CPU runs (see DUMP_USAGE_READ in esp_sdr_priv.h), so
 * such a site writes DPORT_REG_WRITE(reg, esp_sdr_bits_update(DPORT_REG_READ(reg), m, v)) and
 * the plain helpers below are for every other register.
 */
static ALWAYS_INLINE uint32_t esp_sdr_bits_update(uint32_t old_value, uint32_t mask, uint32_t value)
{
	return (old_value & ~mask) | (value & mask);
}

/** @brief Replace the bits of @p mask in @p reg by those of @p value, keep the others. */
static ALWAYS_INLINE void esp_sdr_reg_update_bits(volatile uint32_t *reg, uint32_t mask,
						  uint32_t value)
{
	*reg = esp_sdr_bits_update(*reg, mask, value);
}

/**
 * @brief Write @p field_value (unshifted) into the field @p mask of @p reg, keep the other bits.
 *
 * Like FIELD_PREP() but the mask is a runtime value, so the shift is the position of its lowest
 * set bit. Excess bits of @p field_value are cut off by the mask, not spilled into neighbours. With an empty mask it does nothing (and asserts).
 */
static ALWAYS_INLINE void esp_sdr_reg_set_field(volatile uint32_t *reg, uint32_t mask,
						uint32_t field_value)
{
	__ASSERT_NO_MSG(mask != 0U);
	/*
	 * An empty mask must not touch the register at all: the read-back of a write-1-to-clear
	 * register would write its pending bits back and clear them.
	 */
	if (mask == 0U) {
		return;
	}
	esp_sdr_reg_update_bits(reg, mask, field_value << __builtin_ctz(mask));
}

#ifdef __cplusplus
}
#endif

#endif /* ESP_SDR_UTIL_REG_H_ */
