/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * USB on a P4 (esdr_usb.h): the REPL and DFU on its OTG port. On the WHY2025 badge, a
 * multiplexer (zephyr,user usb-mux-gpios, GPIO2) selects what USB-C port J8 reaches: this
 * chip's OTG controller (inactive) or the ESP32-C6's USB-Serial-JTAG (active, also where the
 * multiplexer rests while nothing drives it). At boot the ESP32-C6 restarts into its image
 * (esdr_c6_restart(): its enable and boot strap, where the board names them). Plain Zephyr
 * code, built as an app source.
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>

#include "app_usb.h"
#include <esp_sdr/esdr_c6_flash.h>
#include <esp_sdr/esdr_c6_pins.h>
#include "esdr_usb.h"

#define USER_NODE DT_PATH(zephyr_user)

static bool started;

#if ESDR_USB_TO_C6
/* The host sees the device leave before the port switches. */
#define LEAVE_MS 200

static const struct gpio_dt_spec mux = GPIO_DT_SPEC_GET(USER_NODE, usb_mux_gpios);
static atomic_t handed_over;

static void back_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	(void)gpio_pin_set_dt(&mux, 0);
	app_usb_attach();
	atomic_clear(&handed_over);
}
static K_WORK_DELAYABLE_DEFINE(back_work, back_handler);

static void away_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(away_work, away_handler);
static uint32_t away_s;

static void away_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	(void)gpio_pin_set_dt(&mux, 1);
	k_work_schedule(&back_work, K_SECONDS(away_s));
}

int esdr_usb_to_c6(uint32_t seconds)
{
	if (!atomic_cas(&handed_over, 0, 1)) {
		return -EBUSY;
	}
	away_s = seconds;
	app_usb_detach();
	k_work_schedule(&away_work, K_MSEC(LEAVE_MS));
	return 0;
}
#endif /* ESDR_USB_TO_C6 */

int esdr_usb_c6_update(bool force)
{
#if ESDR_USB_TO_C6
	if (atomic_get(&handed_over) != 0) {
		return -EBUSY;
	}
#endif
	return esdr_c6_update(force);
}

/* The port's main() calls this at every soft reset; the USB device starts once. */
int mp_usbd_init(void)
{
	if (started) {
		return 0;
	}
	started = true;
	return app_usb_init();
}

/*
 * The port to this chip and the C6 running, before USB starts. POST_KERNEL 0: the C6's enable
 * also resets the WHY2025 badge's keyboard controller, so the restart comes before the input
 * drivers set it up.
 */
static int esdr_usb_pins_init(void)
{
	int ret = 0;

#if ESDR_USB_TO_C6
	if (!gpio_is_ready_dt(&mux)) {
		return -ENODEV;
	}
	ret = gpio_pin_configure_dt(&mux, GPIO_OUTPUT_INACTIVE);
#endif
	if (ret == 0) {
		/* On the image this one carries (CONFIG_ESDR_C6_IMAGE), else a restart. */
		ret = esdr_c6_update(false);
	}
	return ret < 0 ? ret : 0;
}
#if defined(CONFIG_INPUT_INIT_PRIORITY)
BUILD_ASSERT(CONFIG_INPUT_INIT_PRIORITY > 0, "C6 restart must run before the input drivers");
#endif
SYS_INIT(esdr_usb_pins_init, POST_KERNEL, 0);
