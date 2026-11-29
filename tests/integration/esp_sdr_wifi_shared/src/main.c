/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Build-only: Wi-Fi and lib/esp_sdr in one image (ESP_SDR_WIFI_SHARED, ESP_SDR_ARB). Starts the SDR
 * beside Wi-Fi and takes one claim, so that the shared path and the arbiter are linked.
 */

#include <zephyr/kernel.h>

#include <esp_wifi.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_arb.h>
#include <esp_sdr/esp_sdr_rx.h>

int main(void)
{
	uint8_t primary = 0;
	wifi_second_chan_t second;
	int ret;

	/* Wi-Fi keeps its power save, mode and channel: the SDR only samples. */
	(void)esp_sdr_rx_set_passive(true);
	ret = esp_sdr_init();
	if (ret != 0) {
		printk("esp_sdr_init failed (%d)\n", ret);
		return 0;
	}
	if (esp_wifi_get_channel(&primary, &second) == ESP_OK) {
		/* The arbiter makes no driver call of its own (esp_sdr_arb.h). */
		esp_sdr_arb_wifi_set_channel(primary, (int)second);
	}
	if (esp_sdr_arb_claim(K_MSEC(2000), NULL) == 0) {
		esp_sdr_arb_release();
	}
	return 0;
}
