/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The USB device start of the variants that bring the controller up themselves (the S31's
 * USB_HS and the P4's BRIDGE); the S3's goes through lib/app_common (app_usb_init()).
 */

#ifndef USB_START_H_
#define USB_START_H_

#include <zephyr/usb/usbd.h>

/*
 * Bring the USB device up: init, enable unless the controller detects VBUS (the message callback
 * then enables and disables with it), the log lines. @p hook, if not NULL, sees every message
 * after that VBUS handling, in the USB thread. @p ctxp, if not NULL, gets the device context.
 * Returns 0, or the error (already logged).
 */
int usb_start(usbd_msg_cb_t hook, struct usbd_context **ctxp);

#endif /* USB_START_H_ */
