/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The ESP32-C6 behind a P4 (the WHY2025 badge, the ESP32-P4-Function-EV-Board): restart it into
 * its image, whatever state it was left in. zephyr,user may name its enable (c6-enable-gpios) and
 * the P4 pin on its boot strap (c6-download-gpios, active: the ROM's download mode). The strap is
 * held inactive for good before the reset, since the C6 samples it as it comes out of reset: left
 * floating, a reset can stop the C6 in its ROM bootloader (doc/apps/why2025.md). esptool still
 * reaches the C6 over its USB-Serial-JTAG, whose reset sequence does not use the strap.
 */

#ifndef ESDR_C6_PINS_H_
#define ESDR_C6_PINS_H_

#include <errno.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>

#define ESDR_C6_USER_NODE DT_PATH(zephyr_user)

/* 0, or a negative errno when a named pin is not ready. Sleeps 10 ms with an enable pin. */
static inline int esdr_c6_restart(void)
{
	int ret = 0;

#if DT_NODE_HAS_PROP(ESDR_C6_USER_NODE, c6_download_gpios)
	const struct gpio_dt_spec boot = GPIO_DT_SPEC_GET(ESDR_C6_USER_NODE, c6_download_gpios);

	ret = gpio_is_ready_dt(&boot) ? gpio_pin_configure_dt(&boot, GPIO_OUTPUT_INACTIVE) : -ENODEV;
	if (ret != 0) {
		return ret;
	}
#endif
#if DT_NODE_HAS_PROP(ESDR_C6_USER_NODE, c6_enable_gpios)
	const struct gpio_dt_spec en = GPIO_DT_SPEC_GET(ESDR_C6_USER_NODE, c6_enable_gpios);

	ret = gpio_is_ready_dt(&en) ? gpio_pin_configure_dt(&en, GPIO_OUTPUT_INACTIVE) : -ENODEV;
	if (ret != 0) {
		return ret;
	}
	k_msleep(10);
	ret = gpio_pin_set_dt(&en, 1);
#endif
	return ret;
}

#endif /* ESDR_C6_PINS_H_ */
