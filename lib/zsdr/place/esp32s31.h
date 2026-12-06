/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ESP32-S31 placement rules (zsdr_place.h): the categories as the code was placed before them.
 * An app's rules come first (<app>/place.h); pins marked "as before" keep a function or buffer
 * where it was although its category says otherwise, each a candidate for a measured change
 * (doc/dev/code-placement.md).
 *
 * IRAM is the TCM, as is all internal RAM; no high region; PSRAM through the raw .ext_ram.bss
 * section (EXT_RAM_BSS_ATTR places nothing in it here).
 */

/* Paced code: TCM, below group 2 (the dump ring turns groups 2 and 3). */
#ifndef ZSDR_PLACE_PACED_SAMPLE
#define ZSDR_PLACE_PACED_SAMPLE ZSDR_IRAM
#endif
#ifndef ZSDR_PLACE_PACED_CHUNK
#define ZSDR_PLACE_PACED_CHUNK ZSDR_IRAM
#endif
#ifndef ZSDR_PLACE_PACED_EVENT
#define ZSDR_PLACE_PACED_EVENT ZSDR_FLASH
#endif

/* As before: the receiver's gain refresh, called once a unit or run, from flash. */
#ifndef ZSDR_PIN_CODE_zsdr_rx_gain_refresh_after
#define ZSDR_PIN_CODE_zsdr_rx_gain_refresh_after ZSDR_FLASH
#endif
#ifndef ZSDR_PIN_CODE_zsdr_rx_gain_refresh
#define ZSDR_PIN_CODE_zsdr_rx_gain_refresh ZSDR_FLASH
#endif

/* As before: the paced receive poll, once a sample, from flash; the dump burst in TCM. */
#ifndef ZSDR_PIN_CODE_zsdr_rx_paced_poll
#define ZSDR_PIN_CODE_zsdr_rx_paced_poll ZSDR_FLASH
#endif
#ifndef ZSDR_PIN_CODE_dump_run
#define ZSDR_PIN_CODE_dump_run ZSDR_IRAM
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

/* Data: TCM by default, bulk in PSRAM. */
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
