/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ESP32-C6 placement rules (zsdr_place.h): the categories as the code was placed before them.
 * An app's rules come first (<app>/place.h); pins marked "as before" keep a function or buffer
 * where it was although its category says otherwise, each a candidate for a measured change
 * (doc/dev/code-placement.md).
 *
 * IRAM is HP SRAM, as is all internal RAM; no PSRAM: ZSDR_PSRAM is the DRAM image.
 */

/* Paced code: SRAM, the gapless run and the paced streams run there. */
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

/* As before: the paced polls, called once a sample or write, from flash. */
#ifndef ZSDR_PIN_CODE_zsdr_tx_paced_poll
#define ZSDR_PIN_CODE_zsdr_tx_paced_poll ZSDR_FLASH
#endif
#ifndef ZSDR_PIN_CODE_zsdr_rx_paced_poll
#define ZSDR_PIN_CODE_zsdr_rx_paced_poll ZSDR_FLASH
#endif

/*
 * As before: the gapless run's statistics read, in SRAM; its state in the DRAM image; its
 * fraction table in DRAM.
 */
#ifndef ZSDR_PIN_CODE_zsdr_gapless_peek
#define ZSDR_PIN_CODE_zsdr_gapless_peek ZSDR_IRAM
#endif
#ifndef ZSDR_PIN_DATA_gapless_rs
#define ZSDR_PIN_DATA_gapless_rs ZSDR_DEFAULT
#endif
#ifndef ZSDR_PIN_DATA_gapless_frac
#define ZSDR_PIN_DATA_gapless_frac ZSDR_DRAM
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

/* Data: working state and stacks in block 3 above the bank (the high region). */
#ifndef ZSDR_PLACE_STATE
#define ZSDR_PLACE_STATE ZSDR_HIGH
#endif
#ifndef ZSDR_PLACE_SCRATCH
#define ZSDR_PLACE_SCRATCH ZSDR_HIGH
#endif
#ifndef ZSDR_PLACE_STACK
#define ZSDR_PLACE_STACK ZSDR_HIGH
#endif
#ifndef ZSDR_PLACE_BULK
#define ZSDR_PLACE_BULK ZSDR_PSRAM
#endif
#ifndef ZSDR_PLACE_TABLE
#define ZSDR_PLACE_TABLE ZSDR_DEFAULT
#endif
