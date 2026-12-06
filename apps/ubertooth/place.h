/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Ubertooth's placement rules (zsdr_place.h), for its sources (ZSDR_PLACE_SCOPE ubertooth),
 * ahead of the SoC's: the demodulator and the LE decoder run per sample from IRAM; the rest of the
 * receive path runs from flash, its hottest part in the hot block (hot_text_s3.ld). Pins marked
 * "as before" keep code and data where it was, each a candidate for a measured change
 * (doc/dev/code-placement.md).
 */

#define ZSDR_PLACE_ubertooth_SAMPLE ZSDR_IRAM
#define ZSDR_PLACE_ubertooth_CHUNK  ZSDR_FLASH
#define ZSDR_PLACE_ubertooth_EVENT  ZSDR_FLASH

/* As before: the per-poll chain on CPU 0 that was put in IRAM by hand. */
#define ZSDR_PIN_CODE_ubertooth_gfsk_demod_push    ZSDR_IRAM
#define ZSDR_PIN_CODE_ubertooth_ubt_le_feed        ZSDR_IRAM
#define ZSDR_PIN_CODE_ubertooth_ubt_rx_sess_poll   ZSDR_IRAM
#define ZSDR_PIN_CODE_ubertooth_ubt_radio_rx_read8 ZSDR_IRAM
#define ZSDR_PIN_CODE_ubertooth_rd_begin           ZSDR_IRAM
#define ZSDR_PIN_CODE_ubertooth_rd_commit          ZSDR_IRAM
#define ZSDR_PIN_CODE_ubertooth_ubt_pie_copy       ZSDR_IRAM
#define ZSDR_PIN_CODE_ubertooth_ubt_specan_frame   ZSDR_IRAM
#define ZSDR_PIN_CODE_ubertooth_plat_cycles        ZSDR_IRAM

/* As before: per symbol, from flash (the hot block). */
#define ZSDR_PIN_CODE_ubertooth_ubt_floor_hist_add ZSDR_FLASH

/* As before: the modulator's per-block and per-symbol parts that run from flash. */
#define ZSDR_PIN_CODE_ubertooth_gen_range       ZSDR_FLASH
#define ZSDR_PIN_CODE_ubertooth_sym_sum         ZSDR_FLASH
#define ZSDR_PIN_CODE_ubertooth_sym_edge        ZSDR_FLASH
#define ZSDR_PIN_CODE_ubertooth_gfsk_mod_gen_cb ZSDR_FLASH

/* As before: the BLE modes' per-packet state in the DRAM image (le_run() clears it). */
#define ZSDR_PIN_DATA_ubertooth_run ZSDR_DEFAULT

/* As before: the tables and the flag the hot loops read, in DRAM rather than flash. */
#define ZSDR_PIN_DATA_ubertooth_gfsk_log2_lut ZSDR_DRAM
#define ZSDR_PIN_DATA_ubertooth_wseq          ZSDR_DRAM
#define ZSDR_PIN_DATA_ubertooth_rev8          ZSDR_DRAM
#define ZSDR_PIN_DATA_ubertooth_pack_k        ZSDR_DRAM
#define ZSDR_PIN_DATA_ubertooth_pack_vec      ZSDR_DRAM
