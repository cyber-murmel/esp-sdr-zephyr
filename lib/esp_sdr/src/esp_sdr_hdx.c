/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Canaries of the half duplex layout (esp_sdr_hdx.h). Cold code, in flash.
 */

#include <stdbool.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr_hdx.h>

LOG_MODULE_DECLARE(esp_sdr, CONFIG_ESP_SDR_LOG_LEVEL);

BUILD_ASSERT(IS_ENABLED(CONFIG_ESP_SDR_S31_HDX), "esp_sdr_hdx.c is the half duplex layout's");

extern uint8_t __esp_sdr_hdx_start[], __esp_sdr_hdx_end[], __esp_sdr_hdx_max[];
extern uint8_t __esp_sdr_hdx_guard3[], __esp_sdr_hdx_guard3_end[];

#define MAX_SHOWN 3U

/* Group 0: the mode switch reads them when the receive mode's own data is gone. */
static uint32_t guard_seed, free_seed;
static bool guard_armed, free_armed;

static uint32_t pattern(uintptr_t address, uint32_t seed)
{
	return (uint32_t)address * 0x9E3779B1U ^ seed;
}

static void fill(uintptr_t address, uintptr_t end_address, uint32_t seed)
{
	for (; address < end_address; address += 4U) {
		*(volatile uint32_t *)address = pattern(address, seed);
	}
}

static unsigned int check(const char *what, uintptr_t start_address, uintptr_t end_address, uint32_t seed, const char *when)
{
	unsigned int bad = 0U;

	for (uintptr_t word_address = start_address; word_address < end_address; word_address += 4U) {
		const uint32_t got = *(volatile uint32_t *)word_address;

		if (got != pattern(word_address, seed) && bad++ < MAX_SHOWN) {
			LOG_ERR("canary %s 0x%08lx: 0x%08x, filled 0x%08x (%s)", what, (unsigned long)word_address, got,
				pattern(word_address, seed), when);
		}
	}
	if (bad != 0U) {
		LOG_ERR("canary %s: %u words changed (%s)", what, bad, when);
	}
	return bad;
}

void esp_sdr_hdx_guard_arm(void)
{
	guard_seed = k_cycle_get_32() | 1U;
	fill((uintptr_t)__esp_sdr_hdx_guard3, (uintptr_t)__esp_sdr_hdx_guard3_end, guard_seed);
	guard_armed = true;
}

unsigned int esp_sdr_hdx_guard_check(const char *when)
{
	if (!guard_armed) {
		return 0U;
	}
	return check("group 3 foot", (uintptr_t)__esp_sdr_hdx_guard3, (uintptr_t)__esp_sdr_hdx_guard3_end,
		     guard_seed, when);
}

void esp_sdr_hdx_free_arm(void)
{
	free_seed = k_cycle_get_32() | 1U;
	fill((uintptr_t)__esp_sdr_hdx_end, (uintptr_t)__esp_sdr_hdx_max, free_seed);
	free_armed = true;
}

unsigned int esp_sdr_hdx_free_check(const char *when)
{
	unsigned int bad;

	if (!free_armed) {
		return 0U;
	}
	bad = check("group 1 above the receive data", (uintptr_t)__esp_sdr_hdx_end,
		    (uintptr_t)__esp_sdr_hdx_max, free_seed, when);
	/* One check per arming: a transmit run overwrites the range, and a later check would count all of it */
	free_armed = false;
	return bad;
}

void esp_sdr_hdx_free_disarm(void)
{
	free_armed = false;
}

void esp_sdr_hdx_rx_range(uintptr_t *start, uintptr_t *end)
{
	*start = (uintptr_t)__esp_sdr_hdx_start;
	*end = (uintptr_t)__esp_sdr_hdx_end;
}
