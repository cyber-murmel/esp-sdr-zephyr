/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The monitor of the radios behind zsdr_remote.h (zsdr_remote.c on the P4, zsdr_local.c on the
 * ESP32): the newest ZSDR_MON_SAMPLES pairs that came in (int16 I in the low half, Q in the
 * high), and how many came in all, for zsdr_rx_latest() (zsdr_mp_rx.h). The backend's receive
 * thread writes, displays read. Plain Zephyr code, built as an app source.
 */

#ifndef ZSDR_MON_H_
#define ZSDR_MON_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#include "zsdr_mp_rx.h"

extern uint32_t zsdr_mon[ZSDR_MON_SAMPLES];
extern volatile uint64_t zsdr_mon_total;
/* Set by every zsdr_rx_latest(): a display read the monitor, this many pairs. */
extern volatile bool zsdr_mon_read;
extern volatile uint32_t zsdr_mon_want;
/*
 * With a panel on LCD-CAM (the S31): a burst with a multiple of the PSRAM's bus clock in or near its
 * band, or in its image, waits for the panel's vertical blanking, which has none of the panel's
 * reads from the PSRAM (panel_blank() in zsdr_local.c). zsdr_panel_quiet false: never, until the
 * next app (zsdr_remote_reset()).
 */
#define ZSDR_PANEL_BLANK                                                                           \
	(DT_HAS_COMPAT_STATUS_OKAY(espressif_esp32_lcd_cam_rgb) &&                                 \
	 IS_ENABLED(CONFIG_DISPLAY_ESP32_LCD_RGB))
extern volatile bool zsdr_panel_quiet;

/* The place of the pair @p k after the newest; zsdr_mon_advance() makes them the newest. */
static inline uint32_t *zsdr_mon_slot(uint32_t k)
{
	return &zsdr_mon[(zsdr_mon_total + k) % ZSDR_MON_SAMPLES];
}

static inline void zsdr_mon_advance(uint32_t sample_count)
{
	zsdr_mon_total += sample_count;
}

/* 8-bit pairs to 16-bit ones. */
static inline void zsdr_widen(int16_t *dst, const int8_t *src, uint32_t sample_count)
{
	for (uint32_t k = 0; k < 2U * sample_count; k++) {
		dst[k] = src[k];
	}
}

/* @p n pairs, int16 (I, Q) or (zsdr_mon_put_s8()) int8: the newest of them into the monitor. */
void zsdr_mon_put_s16(const int16_t *iq, uint32_t n);
void zsdr_mon_put_s8(const int8_t *iq, uint32_t n);

#endif /* ZSDR_MON_H_ */
