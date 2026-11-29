/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * multiapp's placement rules (esp_sdr_place.h), ahead of the SoC's: the host's (ESP_SDR_PLACE_SCOPE
 * multiapp) and those of the apps it builds as extensions, whose scope is the extension's name.
 * Pins marked "as before" keep data where it was, each a candidate for a measured change
 * (doc/dev/code-placement.md).
 */

#include "../../samples/capture/place.h"
#include "../link/place.h"
#include "../micropython/place.h"
#include "../osmosdr/place.h"

/* Not zeroed at boot, llext zeroes what it needs: zeroing them would slow every boot. */
#define ESP_SDR_PIN_DATA_multiapp_instr_heap ESP_SDR_PSRAM_NOINIT
#define ESP_SDR_PIN_DATA_multiapp_data_heap  ESP_SDR_PSRAM_NOINIT
/* One heap for both where code runs at the address it is written at (ESP32-S31). */
#define ESP_SDR_PIN_DATA_multiapp_ext_heap   ESP_SDR_PSRAM_NOINIT

/* The hot-swap kernel's file as it arrives (src/stage_shell.c): PSRAM, llext copies from it. */
#define ESP_SDR_PIN_DATA_multiapp_kernel_buf ESP_SDR_PSRAM_NOINIT

/* As before: the standalone modules' heap in the DRAM image. */
#define ESP_SDR_PIN_DATA_multiapp_module_heap_mem ESP_SDR_NOINIT

/* The app's stack in PSRAM like its data on the S3, internal RAM kept for the dump banks. On the
 * S31 this attribute places nothing in PSRAM (EXT_RAM_BSS_ATTR is empty there): the stack stays in
 * internal bss, where the stream runs on it; multiapp_lpram_s31.ld asserts it. */
#define ESP_SDR_PIN_DATA_multiapp_app_stack ESP_SDR_PSRAM

/* coex's ring sink runs on the ring's CPU from PSRAM, as osmosdr's. */
#define ESP_SDR_PIN_CODE_coex_ring_sink ESP_SDR_FLASH

/* A non-AREA extension must not use the area (exports.py): its stack in PSRAM. */
#define ESP_SDR_PIN_DATA_coex_sdr_stack ESP_SDR_PSRAM
