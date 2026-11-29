/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The USB function of the stream: one vendor interface with one bulk IN endpoint. After
 * apps/chancap/src/usb_cc.c, which a real app should read for what this leaves out (its shell,
 * DFU and error paths).
 */

#ifndef USB_IQ_H_
#define USB_IQ_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bytes of one bulk transfer. */
#define USB_IQ_BLOCK 4096U

/* Whether the host has configured the interface. */
bool usb_iq_enabled(void);

/*
 * Queue @p len bytes at @p data (internal RAM, untouched until done) on bulk IN. Completions
 * call usb_iq_in_done() from the USB thread, in order.
 */
int usb_iq_submit(uint8_t *data, size_t len);

/* Provided by the app. */
void usb_iq_in_done(uint8_t *data, size_t len, int err);
/* The host configured the interface, or it is gone. */
void usb_iq_link(bool up);

#endif /* USB_IQ_H_ */
