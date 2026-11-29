/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The USB device start shared by the USB_HS and BRIDGE variants (usb_start.h). It logs in the
 * module of the variant's main, so the lines read as they did there. In the S31 multiapp
 * extension the two usbd calls are the host's (ext/usbd_prelude.h).
 */

#include <errno.h>

#include <zephyr/logging/log.h>
#include <zephyr/usb/usbd.h>

#include <sample_usbd.h>

#include "usb_start.h"

#if defined(CONFIG_OSMOSDR_BRIDGE)
LOG_MODULE_DECLARE(bridge, LOG_LEVEL_INF);
#else
LOG_MODULE_DECLARE(osmosdr_hs, LOG_LEVEL_INF);
#endif

static usbd_msg_cb_t variant_hook;

static void msg_cb(struct usbd_context *const ctx, const struct usbd_msg *const msg)
{
	if (usbd_can_detect_vbus(ctx)) {
		if (msg->type == USBD_MSG_VBUS_READY) {
			(void)usbd_enable(ctx);
		}
		if (msg->type == USBD_MSG_VBUS_REMOVED) {
			(void)usbd_disable(ctx);
		}
	}
	if (variant_hook != NULL) {
		variant_hook(ctx, msg);
	}
}

int usb_start(usbd_msg_cb_t hook, struct usbd_context **ctxp)
{
	struct usbd_context *ctx;
	int ret;

	variant_hook = hook;
	ctx = sample_usbd_init_device(msg_cb);
	if (ctx == NULL) {
		LOG_ERR("USB device init failed");
		return -ENODEV;
	}
	if (ctxp != NULL) {
		*ctxp = ctx;
	}
	if (!usbd_can_detect_vbus(ctx)) {
		ret = usbd_enable(ctx);
		if (ret != 0) {
			LOG_ERR("USB enable: %d", ret);
			return ret;
		}
	}
	LOG_INF("USB up");
	return 0;
}
