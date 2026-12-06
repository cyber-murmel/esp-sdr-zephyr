/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ESP32-P4 placement rules (zsdr_place.h): the categories as the code was placed before them.
 * An app's rules come first (<app>/place.h); pins marked "as before" keep a function or buffer
 * where it was although its category says otherwise, each a candidate for a measured change
 * (doc/dev/code-placement.md).
 *
 * lib/zsdr does not build here; the apps' code and data follow these. IRAM is L2MEM; no high
 * region; PSRAM through the raw .ext_ram.bss section (EXT_RAM_BSS_ATTR places nothing in it here).
 */

/* Paced code: L2MEM. */
#ifndef ZSDR_PLACE_PACED_SAMPLE
#define ZSDR_PLACE_PACED_SAMPLE ZSDR_IRAM
#endif
#ifndef ZSDR_PLACE_PACED_CHUNK
#define ZSDR_PLACE_PACED_CHUNK ZSDR_IRAM
#endif
#ifndef ZSDR_PLACE_PACED_EVENT
#define ZSDR_PLACE_PACED_EVENT ZSDR_FLASH
#endif

/* Buffered code: flash, unless an app's rules say otherwise. */
#ifndef ZSDR_PLACE_SAMPLE
#define ZSDR_PLACE_SAMPLE ZSDR_FLASH
#endif
#ifndef ZSDR_PLACE_CHUNK
#define ZSDR_PLACE_CHUNK ZSDR_FLASH
#endif
#ifndef ZSDR_PLACE_EVENT
#define ZSDR_PLACE_EVENT ZSDR_FLASH
#endif

/* Data: the DRAM image by default, bulk in PSRAM. */
#ifndef ZSDR_PLACE_STATE
#define ZSDR_PLACE_STATE ZSDR_DEFAULT
#endif
#ifndef ZSDR_PLACE_SCRATCH
#define ZSDR_PLACE_SCRATCH ZSDR_DEFAULT
#endif
#ifndef ZSDR_PLACE_STACK
#define ZSDR_PLACE_STACK ZSDR_DEFAULT
#endif
#ifndef ZSDR_PLACE_BULK
#define ZSDR_PLACE_BULK ZSDR_PSRAM_FILE
#endif
#ifndef ZSDR_PLACE_TABLE
#define ZSDR_PLACE_TABLE ZSDR_DEFAULT
#endif
