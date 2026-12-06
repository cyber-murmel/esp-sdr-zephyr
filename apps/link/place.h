/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The link's placement rules (zsdr_place.h), for its sources (ZSDR_PLACE_SCOPE link), ahead
 * of the SoC's: the modems' per-sample and per-symbol loops run from IRAM, frame setup from flash.
 * Pins marked "as before" keep code and data where it was, each a candidate for a measured change
 * (doc/dev/code-placement.md).
 */

#define ZSDR_PLACE_link_SAMPLE ZSDR_IRAM
#define ZSDR_PLACE_link_CHUNK  ZSDR_IRAM
#define ZSDR_PLACE_link_EVENT  ZSDR_FLASH

/* As before: the QAM frame builders, in IRAM. */
#define ZSDR_PIN_CODE_link_qam_tx_build      ZSDR_IRAM
#define ZSDR_PIN_CODE_link_qam_tx_build_pair ZSDR_IRAM

/* As before, flash by design: the 16- and 64-carrier OFDM paths and the BCH decoder. */
#define ZSDR_PIN_CODE_link_emit16         ZSDR_FLASH
#define ZSDR_PIN_CODE_link_tx_slot16      ZSDR_FLASH
#define ZSDR_PIN_CODE_link_sc_scan        ZSDR_FLASH
#define ZSDR_PIN_CODE_link_data_symbol_16 ZSDR_FLASH
#define ZSDR_PIN_CODE_link_data_symbol_64 ZSDR_FLASH
#define ZSDR_PIN_CODE_link_bch_decode     ZSDR_FLASH

/* As before: the decoders' state and the OFDM buffers in the DRAM image. */
#define ZSDR_PIN_DATA_link_qam_rx_ctx  ZSDR_DEFAULT
#define ZSDR_PIN_DATA_link_qam_rx2_ctx ZSDR_DEFAULT
#define ZSDR_PIN_DATA_link_bench_ram   ZSDR_DEFAULT
#define ZSDR_PIN_DATA_link_ofdm_tb     ZSDR_DEFAULT
#define ZSDR_PIN_DATA_link_ofdm_ack_tb ZSDR_DEFAULT
#define ZSDR_PIN_DATA_link_ofdm_wk2    ZSDR_DEFAULT
