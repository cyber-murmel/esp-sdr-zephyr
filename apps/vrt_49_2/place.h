/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The placement rules of the half duplex image (esp_sdr_place.h), ahead of the SoC's: the transmit mode's, then
 * the receive mode's and the mode owner's. What runs on CPU 1 in a transmit run's window, the deadman's
 * interrupt and the receive hook stay out of the flash cache. What the receive mode has in group 0 is the least
 * that must be: the sender's and the control frames' completions and the ring's interrupt, and little else
 * (the receive mode's data is group 1's, RXMODE in the sources).
 */

/* The ESP32-S31 variant's; the ESP32-S3 variant (src/s3/) has no rules of its own. */
#if defined(CONFIG_VRT_49_2_S31)
#define ESP_SDR_PIN_CODE_tx_deadman ESP_SDR_IRAM
#define ESP_SDR_PIN_CODE_tx_hook ESP_SDR_IRAM
/* what the hook calls per packet, and the completion of a frame the MAC sent (interrupt); the rest of
 * net.c (control thread, dispatcher, status thread, shell) is flash */
#define ESP_SDR_PIN_CODE_tx_stream_put ESP_SDR_IRAM
#define ESP_SDR_PIN_CODE_tx_stream_inflight_add ESP_SDR_IRAM
#define ESP_SDR_PIN_CODE_slot_done ESP_SDR_IRAM

/* flash (the receive-only image's CONFIG_APP_VRT_RAMFUNC, the sender in IRAM, is gone): there is no room in group 0 for the sender */
#define ESP_SDR_PIN_CODE_ctl_done ESP_SDR_FLASH
#define ESP_SDR_PIN_CODE_data_done ESP_SDR_FLASH
#define ESP_SDR_PIN_CODE_build_frame ESP_SDR_FLASH
#define ESP_SDR_PIN_CODE_send_data ESP_SDR_FLASH
#define ESP_SDR_PIN_CODE_vrt_sum_pie ESP_SDR_FLASH
#define ESP_SDR_PIN_CODE_vrt_sum_pie_enable ESP_SDR_FLASH
#define ESP_SDR_PIN_CODE_vrt_sum_pie_bytes ESP_SDR_FLASH
#if !defined(CONFIG_APP_VRT_RX_IRAM)
/* the consumer's copy of a node into the cells: 1 KB of group 0 otherwise */
#define ESP_SDR_PIN_CODE_vrt_cells_push ESP_SDR_FLASH
#define ESP_SDR_PIN_CODE_copy_sum ESP_SDR_FLASH
#endif

/* Tables and scratch the code fills itself: group 3, where the buffers are (group 0 is full) */
#define ESP_SDR_PIN_DATA_tbl_w ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_tbl_8 ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_cal_src ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_fin ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_pub_stats ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_ctl_wake ESP_SDR_NOINIT
/* The flip thread's state (2 KB, zeroed by a SYS_INIT in tx_stream.c) and its thread object: group 0 holds
 * the image and the PSRAM driver's code, group 3 has the room since the stacks went to PSRAM */
#define ESP_SDR_PIN_DATA_st ESP_SDR_NOINIT
/* The library's gain table (1.9 KB), read only where its valid flags say it was written */
#define ESP_SDR_PIN_DATA_gain_words ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_tx_thread ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_ctl_ack ESP_SDR_NOINIT
/* The network side (net.c): kernel objects, threads and tables the code initializes itself */
#define ESP_SDR_PIN_DATA_net ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_plk ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_st_wake ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_ctl_q ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_ctl_thread ESP_SDR_NOINIT
#define ESP_SDR_PIN_DATA_st_thread ESP_SDR_NOINIT
/* The injector's thread object (injector.conf): tx_inject_start() zeroes it before each k_thread_create() */
#define ESP_SDR_PIN_DATA_inj_thread ESP_SDR_NOINIT
/* The 80 MS/s check's thread object (rx_verify.c): kernel objects are not in PSRAM */
#define ESP_SDR_PIN_DATA_vfy_thread ESP_SDR_NOINIT

/*
 * PSRAM and LP RAM (CONFIG_ESP_SPIRAM, the S31's 16 MB octal PSRAM at 250 MHz, and its LP RAM). Only what no
 * interrupt, no DMA and no CPU 1 loop touches, and what is not on a timing a stream depends on:
 * - the stacks of the control thread (vrt_ctl: a message at a time) and of the mode owner (it sleeps);
 * - the control path's cold data (the dispatcher's state `cold`, the queue's buffer, the VITA command packets
 *   rx_ctl.c parses and writes), all of them CPU 0 and written by one thread at a time.
 * Stays in internal RAM: the status thread's stack (it wakes every 100 us and its delay budget at 40 MS/s is 0.42
 * ms; a stack line missing the cache costs about a microsecond, but the margin is not worth 1.3 KB), the flip
 * thread's stack and state, the receive buffers and descriptors, the interrupt and idle stacks, the status slots
 * (the MAC reads them), the system heap, and the receive mode's ring consumer and sender (group 1). The Zephyr
 * threads' stacks are moved by esp_sdr_txmem_s31.ld.
 */
#if defined(CONFIG_ESP_SPIRAM)
#define ESP_SDR_PIN_DATA_ctl_stack ESP_SDR_PSRAM_NOINIT
#define ESP_SDR_PIN_DATA_owner_stack ESP_SDR_PSRAM_NOINIT
/* the check of an 80 MS/s run (rx_verify.c): its thread runs on CPU 0, and the stack and the 36 KB of scratch are touched by it alone */
#define ESP_SDR_PIN_DATA_vfy_stack ESP_SDR_PSRAM_NOINIT
#endif

#endif /* CONFIG_VRT_49_2_S31 */
