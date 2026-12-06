/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * esdr_c6_flash.h: the I/O of the C6's ROM loader over the P4's UART.
 *
 * Polling I/O: the replies are short (the longest, the MD5, is 44 bytes against the P4 UART's
 * 128 byte receive FIFO), a request is answered before the next goes out, and between a reply's
 * bytes the loop spins instead of sleeping; while it waits for a reply to start (a flash erase
 * takes seconds) it sleeps 1 ms at a time, with nothing arriving to overrun the FIFO. No
 * interrupt-driven API, so no ring buffer and no dependency on UART_INTERRUPT_DRIVEN.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <esp_sdr/esdr_c6_flash.h>
#include <esp_sdr/esdr_c6_pins.h>
#include <esp_sdr/esdr_c6_rom.h>
#include <esp_sdr/util/check.h>

LOG_MODULE_REGISTER(esdr_c6_flash, LOG_LEVEL_INF);

#if defined(CONFIG_ESDR_C6_IMAGE_EMBEDDED) && defined(ESDR_C6_IMAGE_SIZE) &&                       \
	DT_NODE_HAS_PROP(ESDR_C6_USER_NODE, c6_rom_uart) &&                                         \
	DT_NODE_HAS_PROP(ESDR_C6_USER_NODE, c6_enable_gpios) &&                                     \
	DT_NODE_HAS_PROP(ESDR_C6_USER_NODE, c6_download_gpios)
#define C6_UPDATE 1
#else
#define C6_UPDATE 0
#endif

#if C6_UPDATE

#define ROM_UART_NODE DT_PHANDLE(ESDR_C6_USER_NODE, c6_rom_uart)
#define ROM_BAUD 115200U
/* ESP32-C6 boards of this project carry 8 MB flash. */
#define FLASH_SIZE (8U * 1024U * 1024U)
#define BOOT_MS 150
#define SYNC_TRIES 30
#define SYNC_TIMEOUT_MS 100
#define CMD_TIMEOUT_MS 3000
#define BLOCK_TRIES 3
/* A byte inside a reply that does not come within this ends it. */
#define GAP_US 20000

static const uint8_t image[] = {
#include "esdr_c6_image.inc"
};
BUILD_ASSERT(sizeof(image) == ESDR_C6_IMAGE_SIZE, "embedded C6 image size differs from CMake's");

static const struct device *const uart = DEVICE_DT_GET(ROM_UART_NODE);
static const struct gpio_dt_spec en = GPIO_DT_SPEC_GET(ESDR_C6_USER_NODE, c6_enable_gpios);
static const struct gpio_dt_spec strap = GPIO_DT_SPEC_GET(ESDR_C6_USER_NODE, c6_download_gpios);

static uint8_t rx_buf[ESDR_C6_MD5_HEX + 16];
static uint8_t tx_buf[ESDR_C6_FRAME_MAX(ESDR_C6_FLASH_DATA_HDR + ESDR_C6_BLOCK)];
static uint8_t blk_buf[ESDR_C6_FLASH_DATA_HDR + ESDR_C6_BLOCK];

static int set_uart(uint32_t baud, uint8_t flow)
{
	const struct uart_config cfg = {
		.baudrate = baud,
		.parity = UART_CFG_PARITY_NONE,
		.stop_bits = UART_CFG_STOP_BITS_1,
		.data_bits = UART_CFG_DATA_BITS_8,
		.flow_ctrl = flow,
	};

	return uart_configure(uart, &cfg);
}

static void drain(uint32_t quiet_ms)
{
	uint8_t byte;
	int64_t now = k_uptime_get();
	int64_t until = now + quiet_ms;
	/* A chattering C6 must not hold the boot up: at most 10 quiet periods in all. */
	const int64_t limit = now + 10 * (int64_t)quiet_ms;

	while ((now = k_uptime_get()) < until && now < limit) {
		if (uart_poll_in(uart, &byte) == 0) {
			until = now + quiet_ms;
		} else {
			k_msleep(1);
		}
	}
}

/* The next response frame within timeout_ms: 0, -ETIMEDOUT, or a framing error. */
static int read_frame(struct esdr_c6_rx *rx_state, int32_t timeout_ms)
{
	int64_t deadline = k_uptime_get() + timeout_ms;
	uint32_t gap_us = 0;
	uint8_t byte;

	rx_state->in_frame = false;
	rx_state->len = 0;
	for (;;) {
		if (uart_poll_in(uart, &byte) == 0) {
			int ret = esdr_c6_rx_feed(rx_state, byte);

			if (ret == ESDR_C6_RX_FRAME) {
				return 0;
			}
			if (ret < 0) {
				return ret;
			}
			gap_us = 0;
		} else if (rx_state->in_frame) {
			/* In a reply: spin, the FIFO fills at a byte per 5 to 90 us. */
			k_busy_wait(10);
			gap_us += 10;
			if (gap_us > GAP_US) {
				return -EIO;
			}
		} else if (k_uptime_get() >= deadline) {
			return -ETIMEDOUT;
		} else {
			k_msleep(1);
		}
	}
}

/* One request and its reply with data_len bytes of data before the status. */
static int command(uint8_t cmd, const uint8_t *payload, size_t pl_len, uint32_t chk,
		   int32_t timeout_ms, size_t data_len, struct esdr_c6_resp *out)
{
	struct esdr_c6_rx rx_state = {.buf = rx_buf, .size = sizeof(rx_buf)};
	struct esdr_c6_resp resp;
	int64_t deadline = k_uptime_get() + timeout_ms;
	size_t frame_len = esdr_c6_req_frame(tx_buf, sizeof(tx_buf), cmd, chk, payload, pl_len);
	int ret;

	if (frame_len == 0) {
		return -EMSGSIZE;
	}
	drain(2);
	for (size_t i = 0; i < frame_len; i++) {
		uart_poll_out(uart, tx_buf[i]);
	}
	for (;;) {
		int64_t left = deadline - k_uptime_get();

		if (left <= 0) {
			return -ETIMEDOUT;
		}
		ret = read_frame(&rx_state, (int32_t)left);
		if (ret == -ETIMEDOUT) {
			return ret;
		}
		if (ret != 0 || esdr_c6_resp_parse(rx_state.buf, rx_state.len, &resp) != 0 ||
		    resp.cmd != cmd) {
			/* Noise or the tail of an earlier reply (SYNC answers eight times). */
			continue;
		}
		if (cmd == ESDR_C6_CMD_SYNC) {
			/* Its reply carries no status worth a failure (esptool reads only the value). */
			*out = resp;
			return 0;
		}
		uint8_t err;

		ret = esdr_c6_resp_status(&resp, data_len, &err);
		if (ret != 0) {
			LOG_ERR("ROM command 0x%02x failed: status error 0x%02x", cmd, err);
			return ret;
		}
		*out = resp;
		return 0;
	}
}

static int cmd_simple(uint8_t cmd, const uint8_t *payload, size_t len, int32_t timeout_ms)
{
	struct esdr_c6_resp resp;

	return command(cmd, payload, len, 0, timeout_ms, 0, &resp);
}

static void c6_reset(bool rom)
{
	/* The strap is sampled as EN rises. */
	(void)gpio_pin_configure_dt(&strap, rom ? GPIO_OUTPUT_ACTIVE : GPIO_OUTPUT_INACTIVE);
	(void)gpio_pin_configure_dt(&en, GPIO_OUTPUT_INACTIVE);
	k_msleep(10);
	(void)gpio_pin_set_dt(&en, 1);
}

static int sync_rom(void)
{
	uint8_t payload[ESDR_C6_SYNC_LEN];
	struct esdr_c6_resp resp;
	size_t payload_len = esdr_c6_pl_sync(payload);

	for (int i = 0; i < SYNC_TRIES; i++) {
		if (command(ESDR_C6_CMD_SYNC, payload, payload_len, 0, SYNC_TIMEOUT_MS, 0, &resp) == 0) {
			/* The other seven answers. */
			drain(30);
			return 0;
		}
	}
	return -ETIMEDOUT;
}

static int rom_md5(uint8_t md5[16])
{
	uint8_t payload[16];
	struct esdr_c6_resp resp;
	/* esptool: 8 s per MB for the ROM, at least its 3 s. */
	int32_t timeout = MAX(CMD_TIMEOUT_MS, (int32_t)(8000ULL * sizeof(image) / 1000000ULL) + 2000);
	int ret = command(ESDR_C6_CMD_SPI_FLASH_MD5, payload, esdr_c6_pl_md5(payload, 0, sizeof(image)), 0,
			  timeout, ESDR_C6_MD5_HEX, &resp);

	return ret != 0 ? ret : esdr_c6_md5_parse(resp.data, resp.len, md5);
}

static int rom_write(void)
{
	uint8_t payload[ESDR_C6_FLASH_BEGIN_LEN];
	/* The ROM erases what it is told, up to the 4 bytes it programs at a time. */
	uint32_t size = ROUND_UP(sizeof(image), 4U);
	uint32_t blocks = esdr_c6_blocks(size);
	/* esptool: 40 s per MB of erase, at least its 3 s. */
	int32_t timeout = MAX(CMD_TIMEOUT_MS, (int32_t)(40000ULL * size / 1000000ULL) + 2000);
	int ret = cmd_simple(ESDR_C6_CMD_FLASH_BEGIN, payload, esdr_c6_pl_flash_begin(payload, size, 0),
			     timeout);

	if (ret != 0) {
		return ret;
	}
	for (uint32_t seq = 0; seq < blocks; seq++) {
		size_t off = (size_t)seq * ESDR_C6_BLOCK;
		size_t len = MIN((size_t)ESDR_C6_BLOCK, sizeof(image) - off);
		uint32_t chk;
		struct esdr_c6_resp resp;
		size_t block_len = esdr_c6_pl_flash_data(blk_buf, &image[off], len, seq, &chk);

		for (int attempt = 0; attempt < BLOCK_TRIES; attempt++) {
			ret = command(ESDR_C6_CMD_FLASH_DATA, blk_buf, block_len, chk, CMD_TIMEOUT_MS, 0,
				      &resp);
			if (ret == 0) {
				break;
			}
		}
		if (ret != 0) {
			LOG_ERR("block %u of %u failed (%d)", seq, blocks, ret);
			return ret;
		}
	}
	/*
	 * No FLASH_END: its value 1 makes the ROM run the new image (esptool skips it on the ROM
	 * loader for that reason), and the MD5 check follows in the loader. The ROM acks each
	 * block after writing it.
	 */
	return 0;
}

static void md5_str(const uint8_t md5[16], char out[33])
{
	for (int i = 0; i < 16; i++) {
		snprintk(&out[2 * i], 3, "%02x", md5[i]);
	}
}

static int rom_session(bool force, bool *written)
{
	uint8_t want[16];
	uint8_t have[16];
	uint8_t payload[ESDR_C6_SPI_PARAMS_LEN];
	char have_str[33];
	char want_str[33];
	int ret;

	ESP_SDR_RETURN_IF_ERROR(
		esdr_c6_md5_parse((const uint8_t *)ESDR_C6_IMAGE_MD5, strlen(ESDR_C6_IMAGE_MD5), want));
	ret = sync_rom();
	if (ret != 0) {
		LOG_ERR("the C6's ROM loader does not answer (%d)", ret);
		return ret;
	}
	/* The strap has done its job. */
	(void)gpio_pin_set_dt(&strap, 0);
	if (CONFIG_ESDR_C6_ROM_BAUDRATE != ROM_BAUD) {
		/* The reply comes at the old rate. */
		ret = cmd_simple(ESDR_C6_CMD_CHANGE_BAUDRATE, payload,
				 esdr_c6_pl_baud(payload, CONFIG_ESDR_C6_ROM_BAUDRATE), CMD_TIMEOUT_MS);
		if (ret == 0) {
			ret = set_uart(CONFIG_ESDR_C6_ROM_BAUDRATE, UART_CFG_FLOW_CTRL_NONE);
			k_msleep(50);
			drain(10);
		}
	}
	if (ret == 0) {
		ret = cmd_simple(ESDR_C6_CMD_SPI_ATTACH, payload, esdr_c6_pl_spi_attach(payload),
				 CMD_TIMEOUT_MS);
	}
	if (ret == 0) {
		ret = cmd_simple(ESDR_C6_CMD_SPI_SET_PARAMS, payload,
				 esdr_c6_pl_spi_params(payload, FLASH_SIZE), CMD_TIMEOUT_MS);
	}
	if (ret != 0) {
		LOG_ERR("C6 ROM setup failed (%d)", ret);
		return ret;
	}
	ret = rom_md5(have);
	if (ret != 0) {
		LOG_ERR("C6 MD5 failed (%d)", ret);
		return ret;
	}
	md5_str(have, have_str);
	md5_str(want, want_str);
	if (memcmp(have, want, sizeof(have)) == 0 && !force) {
		LOG_INF("C6 image matches (MD5 %s, %u bytes)", have_str, (unsigned int)sizeof(image));
		return 0;
	}
	LOG_INF("C6 image %s: flash MD5 %s, image %s: writing %u bytes", force ? "forced" : "differs",
		have_str, want_str, (unsigned int)sizeof(image));
	ESP_SDR_RETURN_IF_ERROR(rom_write());
	ret = rom_md5(have);
	if (ret != 0) {
		LOG_ERR("C6 MD5 after the write failed (%d)", ret);
		return ret;
	}
	if (memcmp(have, want, sizeof(have)) != 0) {
		md5_str(have, have_str);
		LOG_ERR("C6 flash MD5 after the write is %s, not %s", have_str, want_str);
		return -EIO;
	}
	*written = true;
	return 0;
}

/* The UART as the device tree says (its speed does not hold on the P4 after the init). */
static void restore_uart(void)
{
	uint8_t flow = DT_PROP_OR(ROM_UART_NODE, hw_flow_control, false) ? UART_CFG_FLOW_CTRL_RTS_CTS
									 : UART_CFG_FLOW_CTRL_NONE;

	(void)set_uart(DT_PROP(ROM_UART_NODE, current_speed), flow);
}

int esdr_c6_update(bool force)
{
	int64_t start_ms = k_uptime_get();
	bool written = false;
	int ret;

	if (!IS_ENABLED(CONFIG_ESDR_C6_UPDATE_AT_BOOT) && !force) {
		return esdr_c6_restart();
	}
	if (!device_is_ready(uart) || !gpio_is_ready_dt(&en) || !gpio_is_ready_dt(&strap)) {
		return esdr_c6_restart() ?: -ENODEV;
	}
	/* No flow control in the ROM loader: nothing drives CTS. */
	ret = set_uart(ROM_BAUD, UART_CFG_FLOW_CTRL_NONE);
	if (ret == 0) {
		c6_reset(true);
		k_msleep(BOOT_MS);
		ret = rom_session(force, &written);
	}
	restore_uart();
	/* The strap back to inactive for the reset into the app. */
	(void)esdr_c6_restart();
	if (ret != 0) {
		LOG_ERR("C6 update failed (%d) after %d ms", ret, (int)(k_uptime_get() - start_ms));
		return ret;
	}
	LOG_INF("C6 %s in %d ms", written ? "written, MD5 verified" : "checked",
		(int)(k_uptime_get() - start_ms));
	return written ? ESDR_C6_UPDATE_WRITTEN : ESDR_C6_UPDATE_MATCHED;
}

#else /* !C6_UPDATE */

int esdr_c6_update(bool force)
{
	ARG_UNUSED(force);
	return esdr_c6_restart();
}

#endif
