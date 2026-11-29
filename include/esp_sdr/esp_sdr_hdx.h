/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief Half duplex layout of the ESP32-S31 (CONFIG_ESP_SDR_S31_HDX): canaries for the mode switch.
 */

#ifndef ESP_SDR_HDX_H_
#define ESP_SDR_HDX_H_

#include <stdint.h>

/**
 * @addtogroup esp_sdr_hdx
 * @{
 *
 * The layout (lib/esp_sdr/esp_sdr_txmem_s31.ld): group 0 the image, group 1 the receive mode's data
 * (the category RXMODE of esp_sdr_place.h) and the DAC bank of the transmit stream, group 2 the diag16
 * ring and the other DAC bank, group 3 the stacks and pools. Memory that nothing may write is
 * filled with a pattern and checked at the mode switches; any word that changed is reported through
 * the log (the first three) and counted:
 *
 * - the guard at the foot of group 3, 64 bytes: where the dump engine would start writing if it ever
 *   owned group 3, or what runs over from below;
 * - the part of group 1 above the receive mode's data, up to the ring: the data's own overruns.
 *   Armed when the receive mode starts, checked once after it stopped (a transmit run overwrites it,
 *   so the check disarms).
 *
 * The free tail of group 3 (above the pools, below the ROM boot stack) and the stacks' watermarks are
 * the application's (apps/txstream_eth tx_boot.c): one owner of a range, one pattern.
 */

/** Fill the group 3 foot guard. Once at init, and again whenever a check found it changed. */
void esp_sdr_hdx_guard_arm(void);

/** Words of the group 3 foot guard that differ from what esp_sdr_hdx_guard_arm() wrote; 0 when not armed. */
unsigned int esp_sdr_hdx_guard_check(const char *when);

/** Fill group 1 above the receive mode's data: call when the receive mode starts. */
void esp_sdr_hdx_free_arm(void);

/**
 * Words of group 1 above the receive mode's data that changed since esp_sdr_hdx_free_arm(); 0 when not armed.
 * Disarms: a check after a transmit run, which overwrites the range, would report all of it. Check once the
 * receive mode has stopped, before the transmit run starts.
 */
unsigned int esp_sdr_hdx_free_check(const char *when);

/** Forget the arming without a check (a transmit run is about to overwrite the range). */
void esp_sdr_hdx_free_disarm(void);

/** Where the receive mode's data lies: [start, end) in group 1. */
void esp_sdr_hdx_rx_range(uintptr_t *start, uintptr_t *end);

/** @} */

#endif /* ESP_SDR_HDX_H_ */
