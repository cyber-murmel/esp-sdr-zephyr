/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * osmosdr's placement rules (zsdr_place.h), ahead of the SoC's. Pins marked "as before" keep
 * code where it was, each a candidate for a measured change (doc/dev/code-placement.md).
 */

/* As before: the ring's sink and what it calls run on the ring's CPU from flash. */
#define ZSDR_PIN_CODE_osmosdr_block_close ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_block_open  ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_put_items   ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_sink_pack   ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_sink_nco    ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_sink        ZSDR_FLASH

/* The serial variant (src/serial/, ZSDR_PLACE_FILE osmosdr_serial). */
/* As before: the paced loops themselves run from flash. */
#define ZSDR_PIN_CODE_osmosdr_serial_sdio_out ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_out_until ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_in_until ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_run_gapless ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_out_commit ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_rx_emit ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_diag_iq_sink ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_run_rx_fast ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_run_rx ZSDR_FLASH

#if !defined(CONFIG_ZSDR_GAPLESS)
/*
 * As before: without the gapless receiver, what the paced runs call runs from flash and the
 * buffers sit in the DRAM image (with it, in SRAM and block 3).
 */
#define ZSDR_PIN_CODE_osmosdr_serial_req_feed ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_link_byte ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_in_service ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_gl_finish ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_gl_reserve ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_gl_commit ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_gl_service ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_gl_add ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_gl_answer_stats ZSDR_FLASH
#define ZSDR_PIN_CODE_osmosdr_serial_gl_stop ZSDR_FLASH
#define ZSDR_PIN_DATA_osmosdr_serial_out ZSDR_DEFAULT
#define ZSDR_PIN_DATA_osmosdr_serial_bounce ZSDR_DEFAULT
#define ZSDR_PIN_DATA_osmosdr_serial_fr ZSDR_DEFAULT
#define ZSDR_PIN_DATA_osmosdr_serial_fast_tx ZSDR_DEFAULT
#endif
