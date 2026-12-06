/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Build-only: Wi-Fi and lib/zsdr in one image (ZSDR_WIFI_SHARED, ZSDR_ARB). Starts the SDR
 * beside Wi-Fi and takes one claim, so that the shared path and the arbiter are linked.
 */

#include <zephyr/kernel.h>

#include <esp_wifi.h>

#include <zsdr/zsdr.h>
#include <zsdr/zsdr_arb.h>
#include <zsdr/zsdr_rx.h>

int main(void)
{
	uint8_t primary = 0;
	wifi_second_chan_t second;
	int ret;

	/* Wi-Fi keeps its power save, mode and channel: the SDR only samples. */
	(void)zsdr_rx_set_passive(true);
	ret = zsdr_init();
	if (ret != 0) {
		printk("zsdr_init failed (%d)\n", ret);
		return 0;
	}
	if (esp_wifi_get_channel(&primary, &second) == ESP_OK) {
		/* The arbiter makes no driver call of its own (zsdr_arb.h). */
		zsdr_arb_wifi_set_channel(primary, (int)second);
	}
	if (zsdr_arb_claim(K_MSEC(2000), NULL) == 0) {
		zsdr_arb_release();
	}
	return 0;
}
