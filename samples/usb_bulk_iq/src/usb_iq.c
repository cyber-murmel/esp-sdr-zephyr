/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Vendor USB function with one bulk IN endpoint (usb_iq.h). Transfers point at the app's own
 * blocks (net_buf_alloc_with_data), so nothing is copied here.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/usb/udc.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/usb/usbd.h>

#include "usb_iq.h"

/* Bulk transfers in flight at most. */
#define XFERS 16

UDC_BUF_POOL_DEFINE(iq_ep_pool, XFERS, 0, sizeof(struct udc_buf_info), NULL);

/* The full-speed packet size; the endpoint is 0x81, endpoint 1 IN. */
#define PACKET 64U
#define EP_IN  0x81

struct iq_desc {
	struct usb_if_descriptor if0;
	struct usb_ep_descriptor in_ep;
	struct usb_desc_header nil_desc;
};

static struct iq_desc iq_desc = {
	.if0 = {
		.bLength = sizeof(struct usb_if_descriptor),
		.bDescriptorType = USB_DESC_INTERFACE,
		.bInterfaceNumber = 0,
		.bNumEndpoints = 1,
		.bInterfaceClass = USB_BCC_VENDOR,
	},
	.in_ep = {
		.bLength = sizeof(struct usb_ep_descriptor),
		.bDescriptorType = USB_DESC_ENDPOINT,
		.bEndpointAddress = EP_IN,
		.bmAttributes = USB_EP_TYPE_BULK,
		.wMaxPacketSize = sys_cpu_to_le16(PACKET),
	},
	.nil_desc = {
		.bLength = 0,
		.bDescriptorType = 0,
	},
};

static const struct usb_desc_header *const iq_fs_desc[] = {
	(struct usb_desc_header *)&iq_desc.if0,
	(struct usb_desc_header *)&iq_desc.in_ep,
	(struct usb_desc_header *)&iq_desc.nil_desc,
};

static struct usbd_class_data *iq_c_data;
static atomic_t iq_up;

bool usb_iq_enabled(void)
{
	return atomic_get(&iq_up) != 0;
}

int usb_iq_submit(uint8_t *data, size_t len)
{
	struct net_buf *buf;
	struct udc_buf_info *bi;
	int err;

	if (!usb_iq_enabled()) {
		return -ENOTCONN;
	}
	buf = net_buf_alloc_with_data(&iq_ep_pool, data, len, K_NO_WAIT);
	if (buf == NULL) {
		return -ENOMEM;
	}
	bi = udc_get_buf_info(buf);
	memset(bi, 0, sizeof(*bi));
	bi->ep = EP_IN;
	/* A whole number of packets: end the transfer with a zero-length packet. */
	bi->zlp = (len % PACKET) == 0U;
	err = usbd_ep_enqueue(iq_c_data, buf);
	if (err != 0) {
		net_buf_unref(buf);
	}
	return err;
}

/* A transfer ended (or was cancelled): the block is the app's again. */
static int iq_request(struct usbd_class_data *const c_data, struct net_buf *buf, int err)
{
	uint8_t *data = buf->__buf;
	size_t len = buf->len;

	ARG_UNUSED(c_data);
	net_buf_unref(buf);
	usb_iq_in_done(data, len, err);
	return 0;
}

static const void *iq_get_desc(struct usbd_class_data *const c_data, const enum usbd_speed speed)
{
	ARG_UNUSED(c_data);
	ARG_UNUSED(speed);
	return iq_fs_desc;
}

static void iq_enable(struct usbd_class_data *const c_data)
{
	iq_c_data = c_data;
	atomic_set(&iq_up, 1);
	usb_iq_link(true);
}

static void iq_disable(struct usbd_class_data *const c_data)
{
	atomic_set(&iq_up, 0);
	/* Give the blocks back: the queued transfers complete (cancelled) through iq_request(). */
	(void)usbd_ep_dequeue(usbd_class_get_ctx(c_data), EP_IN);
	usb_iq_link(false);
}

static int iq_init(struct usbd_class_data *c_data)
{
	iq_c_data = c_data;
	return 0;
}

static const struct usbd_class_api iq_api = {
	.request = iq_request,
	.get_desc = iq_get_desc,
	.enable = iq_enable,
	.disable = iq_disable,
	.init = iq_init,
};

/* The name sample_usbd_init_device() registers the class under (usbd_register_all_classes()). */
USBD_DEFINE_CLASS(esp_sdr_iq, &iq_api, NULL, NULL);
