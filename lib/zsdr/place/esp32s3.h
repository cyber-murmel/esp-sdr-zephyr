/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ESP32-S3 placement rules (zsdr_place.h): the categories as the code was placed before them.
 * An app's rules come first (<app>/place.h); pins marked "as before" keep a function or buffer
 * where it was although its category says otherwise, each a candidate for a measured change
 * (doc/dev/code-placement.md).
 */

/* Paced code: IRAM, the receive ring and its sinks run there with interrupts masked. */
#ifndef ZSDR_PLACE_PACED_SAMPLE
#define ZSDR_PLACE_PACED_SAMPLE ZSDR_IRAM
#endif
#ifndef ZSDR_PLACE_PACED_CHUNK
#define ZSDR_PLACE_PACED_CHUNK ZSDR_IRAM
#endif
#ifndef ZSDR_PLACE_PACED_EVENT
#define ZSDR_PLACE_PACED_EVENT ZSDR_FLASH
#endif

/* As before: the ring calls these once a unit, from flash. */
#ifndef ZSDR_PIN_CODE_zsdr_rx_gain_refresh_after
#define ZSDR_PIN_CODE_zsdr_rx_gain_refresh_after ZSDR_FLASH
#endif
#ifndef ZSDR_PIN_CODE_zsdr_rx_gain_refresh
#define ZSDR_PIN_CODE_zsdr_rx_gain_refresh ZSDR_FLASH
#endif
/* As before: once a transmit session, from IRAM. */
#ifndef ZSDR_PIN_CODE_zsdr_dac_halt
#define ZSDR_PIN_CODE_zsdr_dac_halt ZSDR_IRAM
#endif

/* As before: the transmit DAC's player and filler run once a block from flash. */
#ifndef ZSDR_PIN_CODE_tx_dac_timed_fill
#define ZSDR_PIN_CODE_tx_dac_timed_fill ZSDR_FLASH
#endif
#ifndef ZSDR_PIN_CODE_tx_dac_fill_block
#define ZSDR_PIN_CODE_tx_dac_fill_block ZSDR_FLASH
#endif
#ifndef ZSDR_PIN_CODE_tx_dac_wait_until_locked
#define ZSDR_PIN_CODE_tx_dac_wait_until_locked ZSDR_FLASH
#endif
#ifndef ZSDR_PIN_CODE_tx_dac_loop_start
#define ZSDR_PIN_CODE_tx_dac_loop_start ZSDR_FLASH
#endif
#ifndef ZSDR_PIN_CODE_tx_dac_filler
#define ZSDR_PIN_CODE_tx_dac_filler ZSDR_FLASH
#endif
#ifndef ZSDR_PIN_CODE_tx_dac_player
#define ZSDR_PIN_CODE_tx_dac_player ZSDR_FLASH
#endif
/*
 * As before: the transmit DAC's stage and stacks above the banks only with
 * CONFIG_ZSDR_TX_DAC_HIGH_RAM, else in the DRAM image.
 */
#if !defined(CONFIG_ZSDR_TX_DAC_HIGH_RAM)
#ifndef ZSDR_PIN_DATA_tx_dac_stage
#define ZSDR_PIN_DATA_tx_dac_stage ZSDR_DEFAULT
#endif
#ifndef ZSDR_PIN_DATA_tx_dac_player_stack
#define ZSDR_PIN_DATA_tx_dac_player_stack ZSDR_NOINIT
#endif
#ifndef ZSDR_PIN_DATA_tx_dac_filler_stacks
#define ZSDR_PIN_DATA_tx_dac_filler_stacks ZSDR_NOINIT
#endif
#endif

/* As before: chancap's filter kernels, written once at setup, read per block above the banks. */
#ifndef ZSDR_PIN_DATA_chancap_ddck
#define ZSDR_PIN_DATA_chancap_ddck ZSDR_HIGH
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

/* Data: working state and stacks above the banks, bulk in PSRAM, tables where const goes. */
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
