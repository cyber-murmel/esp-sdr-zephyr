/*
 * Copyright (c) 2026 Giuseppe Fabiano <gfabiano40@gmail.com>
 * Copyright (c) 2026 Carlo Caione <ccaione@baylibre.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Driver for the Semtech SX1280 2.4 GHz transceiver, LoRa modem only. Adapted from the native
 * SX128x driver of Zephyr pull request #120893, with the glue of the native SX126x driver: no
 * common lora_radio layer, GFSK, CAD, duty-cycle receive or back-to-back queues. The chip stays
 * in STDBY_RC between operations.
 */

#define DT_DRV_COMPAT semtech_sx1280

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/lora.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/sys/byteorder.h>

#include <esp_sdr/lora_sx128x.h>

#include "sx128x_regs.h"

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(sx128x, CONFIG_LORA_LOG_LEVEL);

#define SX128X_BUSY_TIMEOUT_MS      1000
/* BUSY drops within some 100 us; spinning for less than a sleep costs saves nothing */
#define SX128X_BUSY_SPIN_US         1000U
#define SX128X_RESET_PULSE_MS       10
#define SX128X_RESET_WAIT_MS        10
/*
 * The radio abandons a transmission that takes twice its time on air plus this; the host waits
 * the same margin again before it assumes the interrupt was lost.
 */
#define SX128X_TX_TIMEOUT_MARGIN_MS 100
#define SX128X_RX_CONTINUOUS        0xFFFF

#define SX128X_IRQ_RX_END (SX128X_IRQ_RX_DONE | SX128X_IRQ_CRC_ERROR | SX128X_IRQ_HEADER_ERROR)
#define SX128X_IRQ_MASK   (SX128X_IRQ_TX_DONE | SX128X_IRQ_RX_TX_TIMEOUT | SX128X_IRQ_RX_END)

enum sx128x_state {
	SX128X_IDLE,
	SX128X_TX,
	SX128X_RX,
	SX128X_RX_ASYNC,
	SX128X_CW,
	SX128X_TX_CONT,
};

enum sx128x_rf {
	SX128X_RF_OFF,
	SX128X_RF_TX,
	SX128X_RF_RX,
};

struct sx128x_config {
	struct spi_dt_spec spi;
	struct gpio_dt_spec reset;
	struct gpio_dt_spec busy;
	struct gpio_dt_spec dio1;
	struct gpio_dt_spec tx_enable;
	struct gpio_dt_spec rx_enable;
	int8_t tx_power_max_dbm;
	bool regulator_ldo;
};

struct sx128x_data {
	const struct device *dev;
	/* One SPI transaction at a time; the chip takes a command only while BUSY is low */
	struct k_mutex bus_lock;
	/* The operation state below; held while setting up or finishing an operation */
	struct k_mutex lock;
	struct k_work irq_work;
	struct gpio_callback dio1_cb;
	/* Given when a blocking send or receive is over */
	struct k_sem done;

	enum sx128x_state state;
	/* A blocking call waits for done and resets the state itself */
	bool waiter;
	bool finished;
	int result;

	bool configured;
	/* The chip needs lora_config's registers again (extension options, after a CW) */
	bool dirty;
	struct lora_modem_config config;
	struct sx128x_ext ext;
	bool ext_set;

	struct k_poll_signal *tx_signal;
	lora_recv_cb rx_cb;
	void *rx_cb_user_data;

	uint8_t rx_buf[SX128X_MAX_PAYLOAD_LEN];
	int16_t rssi_dbm;
	int8_t snr_qdb;
	/* Receptions that ended in a CRC or a header error, since boot */
	uint32_t crc_errors;
	uint32_t header_errors;
};

static int bandwidth_info(enum lora_signal_bandwidth bandwidth, uint8_t *reg,
			  uint32_t *bandwidth_hz)
{
	/* The *_KHZ names are nominal; the real bandwidths are 203.125/406.25/812.5/1625 kHz */
	switch (bandwidth) {
	case BW_200_KHZ:
		*reg = SX128X_LORA_BW_203;
		*bandwidth_hz = 203125;
		return 0;
	case BW_400_KHZ:
		*reg = SX128X_LORA_BW_406;
		*bandwidth_hz = 406250;
		return 0;
	case BW_800_KHZ:
		*reg = SX128X_LORA_BW_812;
		*bandwidth_hz = 812500;
		return 0;
	case BW_1600_KHZ:
		*reg = SX128X_LORA_BW_1625;
		*bandwidth_hz = 1625000;
		return 0;
	default:
		return -EINVAL;
	}
}

/* 4/5LI, 4/6LI and 4/8LI are 5, 6 and 8 in sx128x_ext::li_cr */
static int li_cr_code(uint8_t li_cr)
{
	switch (li_cr) {
	case 5:
		return SX128X_LORA_CR_LI_4_5;
	case 6:
		return SX128X_LORA_CR_LI_4_6;
	case 8:
		return SX128X_LORA_CR_LI_4_8;
	default:
		return -EINVAL;
	}
}

static uint8_t encode_preamble_len(uint16_t symbols)
{
	uint8_t exponent = 0;
	uint32_t mant = symbols ? symbols : 1;

	while (mant > 15 && exponent < 15) {
		mant = (mant + 1) / 2;
		exponent++;
	}

	return (uint8_t)((exponent << 4) | MIN(mant, 15));
}

/* ---- SPI ---- */

static int sx128x_wait_busy(const struct device *dev)
{
	const struct sx128x_config *cfg = dev->config;
	uint32_t timeout_us = SX128X_BUSY_TIMEOUT_MS * USEC_PER_MSEC;

	if (WAIT_FOR(gpio_pin_get_dt(&cfg->busy) == 0, SX128X_BUSY_SPIN_US, NULL) ||
	    WAIT_FOR(gpio_pin_get_dt(&cfg->busy) == 0, timeout_us - SX128X_BUSY_SPIN_US,
		     k_msleep(1))) {
		return 0;
	}

	LOG_WRN("Busy timeout after %u ms", SX128X_BUSY_TIMEOUT_MS);
	return -ETIMEDOUT;
}

static int spi_transfer(const struct spi_dt_spec *spi, const uint8_t *hdr, size_t hdr_len,
			uint8_t *buf, size_t len, bool read)
{
	uint8_t rx_hdr[4];

	__ASSERT_NO_MSG(hdr_len <= sizeof(rx_hdr));

	struct spi_buf tx_bufs[] = {
		{.buf = (uint8_t *)hdr, .len = hdr_len},
		{.buf = read ? NULL : buf, .len = len},
	};
	struct spi_buf rx_bufs[] = {
		{.buf = rx_hdr, .len = hdr_len},
		{.buf = buf, .len = len},
	};
	int count = (len == 0) ? 1 : 2;
	struct spi_buf_set tx_set = {.buffers = tx_bufs, .count = count};
	struct spi_buf_set rx_set = {.buffers = rx_bufs, .count = count};

	return spi_transceive_dt(spi, &tx_set, read ? &rx_set : NULL);
}

/* One transaction: BUSY low, header and data, then BUSY low again after a write */
static int sx128x_xfer(const struct device *dev, const uint8_t *hdr, size_t hdr_len, uint8_t *buf,
		       size_t len, bool read)
{
	const struct sx128x_config *cfg = dev->config;
	struct sx128x_data *data = dev->data;
	int ret;

	k_mutex_lock(&data->bus_lock, K_FOREVER);

	ret = sx128x_wait_busy(dev);
	if (ret == 0) {
		ret = spi_transfer(&cfg->spi, hdr, hdr_len, buf, len, read);
		if (ret < 0) {
			LOG_ERR("SPI transfer failed: %d", ret);
		}
	}
	if (ret == 0 && !read) {
		ret = sx128x_wait_busy(dev);
	}

	k_mutex_unlock(&data->bus_lock);
	return ret;
}

static int sx128x_write_cmd(const struct device *dev, uint8_t opcode, const uint8_t *buf,
			    size_t len)
{
	return sx128x_xfer(dev, &opcode, 1, (uint8_t *)buf, len, false);
}

static int sx128x_read_cmd(const struct device *dev, uint8_t opcode, uint8_t *buf, size_t len)
{
	/* The byte after the opcode shifts out the status */
	uint8_t hdr[2] = {opcode, 0x00};

	return sx128x_xfer(dev, hdr, sizeof(hdr), buf, len, true);
}

static int sx128x_write_regs(const struct device *dev, uint16_t addr, const uint8_t *buf,
			     size_t len)
{
	uint8_t hdr[3] = {SX128X_CMD_WRITE_REGISTER};

	sys_put_be16(addr, &hdr[1]);
	return sx128x_xfer(dev, hdr, sizeof(hdr), (uint8_t *)buf, len, false);
}

static int sx128x_read_regs(const struct device *dev, uint16_t addr, uint8_t *buf, size_t len)
{
	uint8_t hdr[4] = {SX128X_CMD_READ_REGISTER, 0, 0, 0x00};

	sys_put_be16(addr, &hdr[1]);
	return sx128x_xfer(dev, hdr, sizeof(hdr), buf, len, true);
}

static int sx128x_write_buffer(const struct device *dev, uint8_t offset, const uint8_t *buf,
			       size_t len)
{
	uint8_t hdr[2] = {SX128X_CMD_WRITE_BUFFER, offset};

	return sx128x_xfer(dev, hdr, sizeof(hdr), (uint8_t *)buf, len, false);
}

static int sx128x_read_buffer(const struct device *dev, uint8_t offset, uint8_t *buf, size_t len)
{
	uint8_t hdr[3] = {SX128X_CMD_READ_BUFFER, offset, 0x00};

	return sx128x_xfer(dev, hdr, sizeof(hdr), buf, len, true);
}

/* ---- RF switch ---- */

static void sx128x_pin_set(const struct gpio_dt_spec *pin, int value)
{
	if (pin->port != NULL) {
		gpio_pin_set_dt(pin, value);
	}
}

/* Both lines are never high together, and both go low whenever the radio is not on air. */
static void sx128x_rf(const struct device *dev, enum sx128x_rf mode)
{
	const struct sx128x_config *cfg = dev->config;

	if (mode != SX128X_RF_RX) {
		sx128x_pin_set(&cfg->rx_enable, 0);
	}
	if (mode != SX128X_RF_TX) {
		sx128x_pin_set(&cfg->tx_enable, 0);
	}
	if (mode == SX128X_RF_TX) {
		sx128x_pin_set(&cfg->tx_enable, 1);
	} else if (mode == SX128X_RF_RX) {
		sx128x_pin_set(&cfg->rx_enable, 1);
	}
}

/* ---- Chip commands ---- */

static int sx128x_set_standby(const struct device *dev)
{
	uint8_t mode = SX128X_STDBY_RC;

	return sx128x_write_cmd(dev, SX128X_CMD_SET_STANDBY, &mode, 1);
}

static int sx128x_set_dio_irq_params(const struct device *dev, uint16_t mask)
{
	uint8_t buf[8] = {0};

	/* The global mask, then DIO1, DIO2 and DIO3: everything goes to DIO1 */
	sys_put_be16(mask, &buf[0]);
	sys_put_be16(mask, &buf[2]);
	return sx128x_write_cmd(dev, SX128X_CMD_SET_DIO_IRQ_PARAMS, buf, sizeof(buf));
}

static int sx128x_clear_irq_status(const struct device *dev, uint16_t mask)
{
	uint8_t buf[2];

	sys_put_be16(mask, buf);
	return sx128x_write_cmd(dev, SX128X_CMD_CLEAR_IRQ_STATUS, buf, sizeof(buf));
}

static int sx128x_get_irq_status(const struct device *dev, uint16_t *status)
{
	uint8_t buf[2];
	int ret = sx128x_read_cmd(dev, SX128X_CMD_GET_IRQ_STATUS, buf, sizeof(buf));

	if (ret == 0) {
		*status = sys_get_be16(buf);
	}
	return ret;
}

static int sx128x_set_rf_frequency(const struct device *dev, uint32_t freq_hz)
{
	uint32_t freq_reg =
		(uint32_t)(((uint64_t)freq_hz << SX128X_FREQ_STEP_SHIFT) / SX128X_XTAL_FREQ_HZ);
	uint8_t buf[3];

	sys_put_be24(freq_reg, buf);
	return sx128x_write_cmd(dev, SX128X_CMD_SET_RF_FREQUENCY, buf, sizeof(buf));
}

/*
 * The only function that issues SetTxParams: it clamps to the board's tx-power-max-dbm so that
 * no path can drive the external PA above its rated input.
 */
static int sx128x_set_tx_power(const struct device *dev, int8_t power_dbm)
{
	const struct sx128x_config *cfg = dev->config;
	int power = MIN((int)power_dbm, (int)cfg->tx_power_max_dbm);
	uint8_t buf[2];

	power = CLAMP(power, SX128X_TX_POWER_MIN_DBM, SX128X_TX_POWER_MAX_DBM);
	if (power != power_dbm) {
		LOG_WRN("TX power %d dBm limited to %d dBm", power_dbm, power);
	}

	buf[0] = (uint8_t)(power - SX128X_TX_POWER_MIN_DBM);
	buf[1] = SX128X_TX_RAMP_20_US;
	return sx128x_write_cmd(dev, SX128X_CMD_SET_TX_PARAMS, buf, sizeof(buf));
}

static int sx128x_config_carrier(const struct device *dev, uint32_t frequency, int8_t tx_power)
{
	int ret = sx128x_set_rf_frequency(dev, frequency);

	return ret < 0 ? ret : sx128x_set_tx_power(dev, tx_power);
}

/*
 * SetTx and SetRx take a 16 bit count of a period base: 1 ms steps while they reach, 4 ms steps
 * up to about 262 s and beyond that no timeout in the radio, so the host's wait ends the
 * operation. A count of 0 means no timeout; 0xFFFF would mean continuous receive, which
 * is never used (see sx128x_rx_arm()).
 */
static void sx128x_encode_timeout(uint32_t timeout_ms, uint8_t buf[3])
{
	uint32_t count;

	if (timeout_ms < SX128X_RX_CONTINUOUS) {
		buf[0] = SX128X_PERIOD_BASE_1MS;
		count = timeout_ms;
	} else if (DIV_ROUND_UP(timeout_ms, 4U) < SX128X_RX_CONTINUOUS) {
		buf[0] = SX128X_PERIOD_BASE_4MS;
		count = DIV_ROUND_UP(timeout_ms, 4U);
	} else {
		buf[0] = SX128X_PERIOD_BASE_1MS;
		count = 0;
	}

	sys_put_be16((uint16_t)count, &buf[1]);
}

static int sx128x_set_tx(const struct device *dev, uint32_t timeout_ms)
{
	uint8_t buf[3];

	sx128x_encode_timeout(timeout_ms, buf);
	return sx128x_write_cmd(dev, SX128X_CMD_SET_TX, buf, sizeof(buf));
}

/* Single receive: the radio stops at the first packet, or at the timeout if there is one. */
static int sx128x_set_rx(const struct device *dev, uint32_t timeout_ms)
{
	uint8_t buf[3];

	sx128x_encode_timeout(timeout_ms, buf);
	return sx128x_write_cmd(dev, SX128X_CMD_SET_RX, buf, sizeof(buf));
}

/* ---- Modem configuration ---- */

static int sx128x_validate_config(const struct lora_modem_config *config)
{
	uint8_t bw_reg;
	uint32_t bw_hz;

	if (config == NULL) {
		return -EINVAL;
	}
	if (bandwidth_info(config->bandwidth, &bw_reg, &bw_hz) < 0) {
		LOG_ERR("Unsupported bandwidth: %d", config->bandwidth);
		return -EINVAL;
	}
	if (config->datarate < SF_5 || config->datarate > SF_12 || config->coding_rate < CR_4_5 ||
	    config->coding_rate > CR_4_8 || config->preamble_len == 0 ||
	    config->frequency < SX128X_FREQ_MIN_HZ || config->frequency > SX128X_FREQ_MAX_HZ) {
		return -EINVAL;
	}
	if (config->cad.mode != LORA_CAD_MODE_NONE) {
		return -ENOTSUP;
	}

	return 0;
}

static int sx128x_set_sync_word(const struct device *dev)
{
	struct sx128x_data *data = dev->data;
	const struct lora_modem_config *config = &data->config;
	uint16_t sync_word;
	uint8_t buf[2];

	if (data->ext_set && data->ext.sync_word != 0) {
		sync_word = data->ext.sync_word;
	} else if (config->sync_word != 0) {
		/* Same nibble layout as the SX126x, and as the other backends */
		sync_word = 0x0404 | ((config->sync_word & 0xF0) << 8) |
			    ((config->sync_word & 0x0F) << 4);
	} else {
		sync_word = config->public_network ? SX128X_LORA_SYNC_WORD_PUBLIC
						   : SX128X_LORA_SYNC_WORD_PRIVATE;
	}

	sys_put_be16(sync_word, buf);
	return sx128x_write_regs(dev, SX128X_REG_LORA_SYNC_WORD, buf, sizeof(buf));
}

/* Write data->config and data->ext to the chip. Called with the lock held. */
static int sx128x_apply(const struct device *dev)
{
	struct sx128x_data *data = dev->data;
	const struct lora_modem_config *config = &data->config;
	uint8_t bw_reg = 0;
	uint32_t bw_hz;
	uint8_t coding_rate_code = config->coding_rate;
	uint8_t mod[3];
	uint8_t sf_config;
	uint8_t freq_error = SX128X_LORA_FREQ_ERROR_VAL;
	uint8_t type = SX128X_PACKET_TYPE_LORA;
	int ret;

	bandwidth_info(config->bandwidth, &bw_reg, &bw_hz);
	if (data->ext_set && data->ext.li_cr != 0) {
		coding_rate_code = li_cr_code(data->ext.li_cr);
	}

	mod[0] = (uint8_t)(config->datarate << 4);
	mod[1] = bw_reg;
	mod[2] = coding_rate_code;

	/* Per datasheet, SF dependent tuning goes in after SetModulationParams */
	sf_config = config->datarate <= SF_6 ? 0x1E : config->datarate <= SF_8 ? 0x37 : 0x32;

	ret = sx128x_write_cmd(dev, SX128X_CMD_SET_PACKET_TYPE, &type, 1);
	if (ret == 0) {
		ret = sx128x_config_carrier(dev, config->frequency, config->tx_power);
	}
	if (ret == 0) {
		ret = sx128x_write_cmd(dev, SX128X_CMD_SET_MODULATION_PARAMS, mod, sizeof(mod));
	}
	if (ret == 0) {
		ret = sx128x_write_regs(dev, SX128X_REG_LORA_SF_CONFIG, &sf_config, 1);
	}
	if (ret == 0) {
		ret = sx128x_write_regs(dev, SX128X_REG_LORA_FREQ_ERROR, &freq_error, 1);
	}
	if (ret == 0) {
		ret = sx128x_set_sync_word(dev);
	}
	data->dirty = ret != 0;

	return ret;
}

/* The packet parameters of the next operation; payload_len is used with an explicit header. */
static int sx128x_set_packet_params(const struct device *dev, uint8_t payload_len)
{
	struct sx128x_data *data = dev->data;
	const struct lora_modem_config *config = &data->config;
	bool implicit = data->ext_set && data->ext.implicit_header;
	bool crc = data->ext_set ? data->ext.crc : !config->packet_crc_disable;
	bool iq_inverted = data->ext_set ? data->ext.iq_inverted : config->iq_inverted;
	uint8_t buf[7] = {
		encode_preamble_len(config->preamble_len),
		implicit ? SX128X_LORA_HEADER_IMPLICIT : SX128X_LORA_HEADER_EXPLICIT,
		implicit ? data->ext.payload_len : payload_len,
		crc ? SX128X_LORA_CRC_ON : SX128X_LORA_CRC_OFF,
		iq_inverted ? SX128X_LORA_IQ_INVERTED : SX128X_LORA_IQ_STD,
		0x00,
		0x00,
	};

	return sx128x_write_cmd(dev, SX128X_CMD_SET_PACKET_PARAMS, buf, sizeof(buf));
}

/* Everything an operation needs before the radio is keyed. Called with the lock held. */
static int sx128x_prepare(const struct device *dev, uint8_t payload_len)
{
	struct sx128x_data *data = dev->data;
	uint8_t base[2] = {0, 0};
	int ret = 0;

	if (!data->configured) {
		return -EINVAL;
	}
	if (data->dirty) {
		ret = sx128x_apply(dev);
	}
	if (ret == 0) {
		ret = sx128x_set_dio_irq_params(dev, SX128X_IRQ_MASK);
	}
	if (ret == 0) {
		ret = sx128x_clear_irq_status(dev, SX128X_IRQ_ALL);
	}
	if (ret == 0) {
		ret = sx128x_write_cmd(dev, SX128X_CMD_SET_BUFFER_BASE_ADDRESS, base, sizeof(base));
	}
	if (ret == 0) {
		ret = sx128x_set_packet_params(dev, payload_len);
	}
	return ret;
}

static int sx128x_lora_config(const struct device *dev, const struct lora_modem_config *config)
{
	struct sx128x_data *data = dev->data;
	int ret = sx128x_validate_config(config);

	if (ret < 0) {
		return ret;
	}

	k_mutex_lock(&data->lock, K_FOREVER);
	if (data->state != SX128X_IDLE) {
		k_mutex_unlock(&data->lock);
		return -EBUSY;
	}

	data->config = *config;
	ret = sx128x_apply(dev);
	data->configured = ret == 0;
	k_mutex_unlock(&data->lock);

	return ret;
}

/* ---- Reception ---- */

/* Read a finished reception out of the chip: the length, or a negative errno */
static int sx128x_read_packet(const struct device *dev, uint16_t irq)
{
	struct sx128x_data *data = dev->data;
	uint8_t status[5];
	uint8_t buffer_status[2];
	uint8_t len;
	int ret;

	if ((irq & SX128X_IRQ_HEADER_ERROR) != 0) {
		data->header_errors++;
		return -EIO;
	}
	if ((irq & SX128X_IRQ_CRC_ERROR) != 0) {
		data->crc_errors++;
		/* The packet is dropped, but its signal quality is still of interest */
		if (sx128x_read_cmd(dev, SX128X_CMD_GET_PACKET_STATUS, status, sizeof(status)) == 0) {
			data->rssi_dbm = -((int16_t)status[0]) / 2;
			data->snr_qdb = (int8_t)status[1];
		}
		return -EIO;
	}

	ret = sx128x_read_cmd(dev, SX128X_CMD_GET_RX_BUFFER_STATUS, buffer_status,
			     sizeof(buffer_status));
	if (ret < 0) {
		return ret;
	}
	/* With an implicit header the chip does not know the length */
	len = (data->ext_set && data->ext.implicit_header) ? data->ext.payload_len :
									   buffer_status[0];
	len = MIN(len, sizeof(data->rx_buf));

	ret = sx128x_read_buffer(dev, buffer_status[1], data->rx_buf, len);
	if (ret < 0) {
		return ret;
	}

	ret = sx128x_read_cmd(dev, SX128X_CMD_GET_PACKET_STATUS, status, sizeof(status));
	if (ret < 0) {
		return ret;
	}
	/* LoRa: rssiSync is -value/2 dBm, then the SNR in quarter dB */
	data->rssi_dbm = -((int16_t)status[0]) / 2;
	data->snr_qdb = (int8_t)status[1];

	return len;
}

/*
 * Arm one single receive. Never continuous receive: under heavy co-channel traffic (above about
 * 220 packets per second) it can stop until the chip is reset (SX1280 datasheet errata 16.1),
 * and a corrupted header raises HeaderError without RxDone and leaves the receiver stuck
 * (errata 16.2). So each packet or error ends in standby and the next SetRx starts from there.
 */
static int sx128x_rx_arm(const struct device *dev, uint32_t timeout_ms)
{
	int ret = sx128x_set_standby(dev);

	if (ret == 0) {
		sx128x_rf(dev, SX128X_RF_RX);
		ret = sx128x_set_rx(dev, timeout_ms);
	}
	if (ret < 0) {
		sx128x_rf(dev, SX128X_RF_OFF);
	}
	return ret;
}

/* ---- Interrupt handling ---- */

static void sx128x_finish(const struct device *dev, int result)
{
	struct sx128x_data *data = dev->data;

	sx128x_rf(dev, SX128X_RF_OFF);
	data->finished = true;
	data->result = result;
	if (data->waiter) {
		k_sem_give(&data->done);
		return;
	}
	data->state = SX128X_IDLE;
	if (data->tx_signal != NULL) {
		struct k_poll_signal *signal = data->tx_signal;

		data->tx_signal = NULL;
		k_poll_signal_raise(signal, result);
	}
}

static void sx128x_irq_event(const struct device *dev, uint16_t irq)
{
	struct sx128x_data *data = dev->data;

	switch (data->state) {
	case SX128X_TX:
		if (data->finished) {
			break;
		}
		if ((irq & SX128X_IRQ_TX_DONE) != 0) {
			sx128x_finish(dev, 0);
		} else if ((irq & SX128X_IRQ_RX_TX_TIMEOUT) != 0) {
			LOG_ERR("TX timeout");
			sx128x_finish(dev, -ETIMEDOUT);
		}
		break;
	case SX128X_RX:
		if (data->finished) {
			break;
		}
		if ((irq & SX128X_IRQ_RX_END) != 0) {
			int ret = sx128x_read_packet(dev, irq);

			sx128x_set_standby(dev);
			sx128x_finish(dev, ret);
		} else if ((irq & SX128X_IRQ_RX_TX_TIMEOUT) != 0) {
			sx128x_finish(dev, -EAGAIN);
		}
		break;
	case SX128X_RX_ASYNC:
		if ((irq & SX128X_IRQ_RX_END) != 0) {
			int ret = sx128x_read_packet(dev, irq);

			sx128x_rf(dev, SX128X_RF_OFF);
			if (ret > 0 && data->rx_cb != NULL) {
				data->rx_cb(dev, data->rx_buf, ret, data->rssi_dbm,
					    data->snr_qdb / 4, data->rx_cb_user_data);
			}
		} else if ((irq & SX128X_IRQ_RX_TX_TIMEOUT) == 0) {
			break;
		}
		/* The callback may have stopped the reception */
		if (data->state == SX128X_RX_ASYNC && sx128x_rx_arm(dev, 0) < 0) {
			LOG_ERR("Re-arming receive failed, reception ended");
			data->rx_cb = NULL;
			data->state = SX128X_IDLE;
		}
		break;
	default:
		break;
	}
}

static void sx128x_irq_work_handler(struct k_work *work)
{
	struct sx128x_data *data = CONTAINER_OF(work, struct sx128x_data, irq_work);
	const struct device *dev = data->dev;
	const struct sx128x_config *cfg = dev->config;
	uint16_t irq = 0;

	k_mutex_lock(&data->lock, K_FOREVER);

	if (sx128x_get_irq_status(dev, &irq) < 0) {
		LOG_ERR("Failed to get IRQ status");
		goto out;
	}
	if (irq == 0) {
		goto out;
	}
	sx128x_clear_irq_status(dev, irq);
	LOG_DBG("IRQ status 0x%04x", irq);

	sx128x_irq_event(dev, irq);

	/* The interrupt is an edge: a flag raised while this ran holds the line without a new one */
	if (gpio_pin_get_dt(&cfg->dio1) > 0) {
		k_work_submit(&data->irq_work);
	}
out:
	k_mutex_unlock(&data->lock);
}

static void sx128x_dio1_isr(const struct device *gpio, struct gpio_callback *callback,
			    uint32_t pins)
{
	struct sx128x_data *data = CONTAINER_OF(callback, struct sx128x_data, dio1_cb);

	k_work_submit(&data->irq_work);
}

/* ---- Transmission ---- */

static uint32_t sx128x_airtime(const struct device *dev, uint32_t data_len)
{
	struct sx128x_data *data = dev->data;
	const struct lora_modem_config *config = &data->config;
	bool implicit = data->ext_set && data->ext.implicit_header;
	bool crc = data->ext_set ? data->ext.crc : !config->packet_crc_disable;
	uint32_t spreading_factor = config->datarate;
	uint32_t coding_rate_index = config->coding_rate;
	uint32_t preamble, bw_hz, payload_syms;
	uint64_t tsym_us, total_us;
	uint8_t bw_reg;
	int32_t bits;
	uint32_t low_rate_optimize;

	if (!data->configured || bandwidth_info(config->bandwidth, &bw_reg, &bw_hz) < 0) {
		return 0;
	}
	if (data->ext_set && data->ext.li_cr != 0) {
		coding_rate_index = data->ext.li_cr == 5 ? 1 : data->ext.li_cr == 6 ? 2 : 4;
	}

	/* The radio sends the preamble it can encode, which may be longer */
	preamble = encode_preamble_len(config->preamble_len);
	preamble = (preamble & 0x0F) << (preamble >> 4);

	/*
	 * LDRO is not settable on the SX128x; above SF10 the payload takes SF - 2 bits per symbol,
	 * as with the low data rate optimization of the sub-GHz parts (datasheet 7.4.4.1).
	 */
	low_rate_optimize = spreading_factor > SF_10 ? 1 : 0;
	bits = 8 * (int32_t)data_len - 4 * (int32_t)spreading_factor + 28 + (crc ? 16 : 0) -
	       (implicit ? 20 : 0);
	bits = MAX(bits, 0);
	payload_syms = 8 + DIV_ROUND_UP((uint32_t)bits,
					4 * (spreading_factor - 2 * low_rate_optimize)) *
				   (coding_rate_index + 4);

	tsym_us = ((uint64_t)1 << spreading_factor) * USEC_PER_SEC / bw_hz;
	/* The preamble takes 4.25 more symbols than it holds */
	total_us = ((4 * (uint64_t)preamble + 17) * tsym_us) / 4 + payload_syms * tsym_us;

	return (uint32_t)DIV_ROUND_UP(total_us, 1000);
}

static int sx128x_send_begin(const struct device *dev, const uint8_t *buf, uint32_t len,
			     struct k_poll_signal *signal, bool waiter)
{
	struct sx128x_data *data = dev->data;
	int ret;

	if (len == 0 || len > SX128X_MAX_PAYLOAD_LEN) {
		return -EINVAL;
	}

	k_mutex_lock(&data->lock, K_FOREVER);
	if (data->state != SX128X_IDLE) {
		ret = -EBUSY;
		goto out;
	}
	if (data->ext_set && data->ext.implicit_header && len != data->ext.payload_len) {
		ret = -EINVAL;
		goto out;
	}

	ret = sx128x_prepare(dev, (uint8_t)len);
	if (ret == 0) {
		ret = sx128x_write_buffer(dev, 0, buf, len);
	}
	if (ret == 0) {
		data->state = SX128X_TX;
		data->waiter = waiter;
		data->finished = false;
		data->tx_signal = signal;
		k_sem_reset(&data->done);

		sx128x_rf(dev, SX128X_RF_TX);
		ret = sx128x_set_tx(dev, 2 * sx128x_airtime(dev, len) + SX128X_TX_TIMEOUT_MARGIN_MS);
		if (ret < 0) {
			sx128x_rf(dev, SX128X_RF_OFF);
			sx128x_set_standby(dev);
			data->state = SX128X_IDLE;
			data->waiter = false;
			data->tx_signal = NULL;
		}
	}
out:
	k_mutex_unlock(&data->lock);
	return ret;
}

static int sx128x_lora_send_async(const struct device *dev, uint8_t *buf, uint32_t len,
				  struct k_poll_signal *async)
{
	return sx128x_send_begin(dev, buf, len, async, false);
}

static int sx128x_lora_send(const struct device *dev, uint8_t *buf, uint32_t len)
{
	struct sx128x_data *data = dev->data;
	int ret = sx128x_send_begin(dev, buf, len, NULL, true);

	if (ret < 0) {
		return ret;
	}

	ret = k_sem_take(&data->done,
			 K_MSEC(2 * sx128x_airtime(dev, len) + 2 * SX128X_TX_TIMEOUT_MARGIN_MS));

	k_mutex_lock(&data->lock, K_FOREVER);
	if (ret < 0 && k_sem_take(&data->done, K_NO_WAIT) < 0) {
		/* The interrupt was lost: stop the radio */
		LOG_ERR("TX wait timeout");
		sx128x_rf(dev, SX128X_RF_OFF);
		sx128x_set_standby(dev);
		data->result = -ETIMEDOUT;
	}
	ret = data->result;
	data->state = SX128X_IDLE;
	data->waiter = false;
	k_mutex_unlock(&data->lock);

	return ret;
}

/* ---- Receive API ---- */

static int sx128x_lora_recv(const struct device *dev, uint8_t *buf, uint8_t size,
			    k_timeout_t timeout, int16_t *rssi, int8_t *snr)
{
	struct sx128x_data *data = dev->data;
	uint32_t timeout_ms;
	int ret;

	if (K_TIMEOUT_EQ(timeout, K_NO_WAIT)) {
		return -EAGAIN;
	}
	timeout_ms = K_TIMEOUT_EQ(timeout, K_FOREVER) ? 0 : k_ticks_to_ms_ceil32(timeout.ticks);

	k_mutex_lock(&data->lock, K_FOREVER);
	if (data->state != SX128X_IDLE) {
		k_mutex_unlock(&data->lock);
		return -EBUSY;
	}

	ret = sx128x_prepare(dev, SX128X_MAX_PAYLOAD_LEN);
	if (ret == 0) {
		data->state = SX128X_RX;
		data->waiter = true;
		data->finished = false;
		k_sem_reset(&data->done);
		ret = sx128x_rx_arm(dev, timeout_ms);
		if (ret < 0) {
			data->state = SX128X_IDLE;
			data->waiter = false;
		}
	}
	k_mutex_unlock(&data->lock);
	if (ret < 0) {
		return ret;
	}

	ret = k_sem_take(&data->done, timeout_ms == 0 ? K_FOREVER
						       : K_MSEC(timeout_ms + SX128X_TX_TIMEOUT_MARGIN_MS));

	k_mutex_lock(&data->lock, K_FOREVER);
	if (ret < 0 && k_sem_take(&data->done, K_NO_WAIT) < 0) {
		/* Nothing came: stop the receiver */
		sx128x_rf(dev, SX128X_RF_OFF);
		sx128x_set_standby(dev);
		data->result = -EAGAIN;
	}
	ret = data->result;
	if (ret > 0) {
		ret = MIN(ret, size);
		memcpy(buf, data->rx_buf, ret);
		if (rssi != NULL) {
			*rssi = data->rssi_dbm;
		}
		if (snr != NULL) {
			*snr = data->snr_qdb / 4;
		}
	}
	data->state = SX128X_IDLE;
	data->waiter = false;
	k_mutex_unlock(&data->lock);

	return ret;
}

static int sx128x_lora_recv_async(const struct device *dev, lora_recv_cb callback, void *user_data)
{
	struct sx128x_data *data = dev->data;
	int ret = 0;

	k_mutex_lock(&data->lock, K_FOREVER);

	if (callback == NULL) {
		/* Also called from inside the callback, on the thread that holds the lock */
		if (data->state == SX128X_RX_ASYNC) {
			sx128x_rf(dev, SX128X_RF_OFF);
			sx128x_set_standby(dev);
			data->state = SX128X_IDLE;
		}
		data->rx_cb = NULL;
		data->rx_cb_user_data = NULL;
		goto out;
	}
	if (data->state != SX128X_IDLE) {
		ret = -EBUSY;
		goto out;
	}

	ret = sx128x_prepare(dev, SX128X_MAX_PAYLOAD_LEN);
	if (ret == 0) {
		data->rx_cb = callback;
		data->rx_cb_user_data = user_data;
		data->state = SX128X_RX_ASYNC;
		ret = sx128x_rx_arm(dev, 0);
		if (ret < 0) {
			data->rx_cb = NULL;
			data->state = SX128X_IDLE;
		}
	}
out:
	k_mutex_unlock(&data->lock);
	return ret;
}

static int sx128x_lora_rssi(const struct device *dev, int16_t *rssi)
{
	uint8_t raw;
	int ret = sx128x_read_cmd(dev, SX128X_CMD_GET_RSSI_INST, &raw, 1);

	if (ret == 0) {
		/* RSSI is -value/2 dBm */
		*rssi = -((int16_t)raw) / 2;
	}
	return ret;
}

static int sx128x_lora_test_cw(const struct device *dev, uint32_t frequency, int8_t tx_power,
			       uint16_t duration)
{
	struct sx128x_data *data = dev->data;
	uint8_t type = SX128X_PACKET_TYPE_LORA;
	int ret;

	if (frequency < SX128X_FREQ_MIN_HZ || frequency > SX128X_FREQ_MAX_HZ) {
		return -EINVAL;
	}

	k_mutex_lock(&data->lock, K_FOREVER);
	if (data->state != SX128X_IDLE) {
		k_mutex_unlock(&data->lock);
		return -EBUSY;
	}

	ret = sx128x_write_cmd(dev, SX128X_CMD_SET_PACKET_TYPE, &type, 1);
	if (ret == 0) {
		ret = sx128x_config_carrier(dev, frequency, tx_power);
	}
	if (ret == 0) {
		sx128x_rf(dev, SX128X_RF_TX);
		ret = sx128x_write_cmd(dev, SX128X_CMD_SET_TX_CONTINUOUS_WAVE, NULL, 0);
	}
	if (ret < 0) {
		sx128x_rf(dev, SX128X_RF_OFF);
		sx128x_set_standby(dev);
		data->dirty = true;
		k_mutex_unlock(&data->lock);
		return ret;
	}
	data->state = SX128X_CW;
	k_mutex_unlock(&data->lock);

	k_sleep(K_SECONDS(duration));

	k_mutex_lock(&data->lock, K_FOREVER);
	sx128x_rf(dev, SX128X_RF_OFF);
	ret = sx128x_set_standby(dev);
	/* The carrier is the test's, not lora_config's: write that back before the next use */
	data->dirty = true;
	data->state = SX128X_IDLE;
	k_mutex_unlock(&data->lock);

	return ret;
}

static DEVICE_API(lora, sx128x_lora_api) = {
	.config = sx128x_lora_config,
	.airtime = sx128x_airtime,
	.send = sx128x_lora_send,
	.send_async = sx128x_lora_send_async,
	.recv = sx128x_lora_recv,
	.recv_async = sx128x_lora_recv_async,
	.rssi = sx128x_lora_rssi,
	.test_cw = sx128x_lora_test_cw,
};

/* ---- Extensions (esp_sdr/lora_sx128x.h) ---- */

int sx128x_set_ext(const struct device *dev, const struct sx128x_ext *ext)
{
	struct sx128x_data *data = dev->data;

	if (ext->li_cr != 0 && li_cr_code(ext->li_cr) < 0) {
		return -EINVAL;
	}
	if (ext->implicit_header && ext->payload_len == 0) {
		return -EINVAL;
	}

	k_mutex_lock(&data->lock, K_FOREVER);
	if (data->state != SX128X_IDLE) {
		k_mutex_unlock(&data->lock);
		return -EBUSY;
	}
	data->ext = *ext;
	data->ext_set = true;
	data->dirty = true;
	k_mutex_unlock(&data->lock);

	return 0;
}

int sx128x_read_reg(const struct device *dev, uint16_t addr, uint8_t *val)
{
	return sx128x_read_regs(dev, addr, val, 1);
}

int sx128x_write_reg(const struct device *dev, uint16_t addr, uint8_t val)
{
	return sx128x_write_regs(dev, addr, &val, 1);
}

int sx128x_get_packet_status(const struct device *dev, int16_t *rssi_dbm, int8_t *snr_qdb)
{
	struct sx128x_data *data = dev->data;

	*rssi_dbm = data->rssi_dbm;
	*snr_qdb = data->snr_qdb;
	return 0;
}

int sx128x_get_rx_errors(const struct device *dev, uint32_t *crc_errors, uint32_t *header_errors)
{
	struct sx128x_data *data = dev->data;

	*crc_errors = data->crc_errors;
	*header_errors = data->header_errors;
	return 0;
}

int sx128x_get_fei_hz(const struct device *dev, uint32_t bw_hz, int32_t *frequency_error_hz)
{
	uint8_t buf[3];
	int32_t raw;
	int ret = sx128x_read_regs(dev, SX128X_REG_LORA_FEI, buf, sizeof(buf));

	if (ret < 0) {
		return ret;
	}

	raw = ((int32_t)(buf[0] & 0x0F) << 16) | ((int32_t)buf[1] << 8) | buf[2];
	if ((raw & BIT(19)) != 0) {
		raw -= BIT(20);
	}
	/* RadioLib: raw * 1.55 / (1600 / bw in kHz) */
	*frequency_error_hz = (int32_t)((int64_t)raw * bw_hz * 155 / 160000000);
	return 0;
}

int sx128x_tx_continuous_preamble(const struct device *dev)
{
	struct sx128x_data *data = dev->data;
	int ret;

	k_mutex_lock(&data->lock, K_FOREVER);
	if (data->state != SX128X_IDLE) {
		ret = -EBUSY;
		goto out;
	}

	ret = sx128x_prepare(dev, SX128X_MAX_PAYLOAD_LEN);
	if (ret == 0) {
		sx128x_rf(dev, SX128X_RF_TX);
		ret = sx128x_write_cmd(dev, SX128X_CMD_SET_TX_CONTINUOUS_PREAMBLE, NULL, 0);
		if (ret < 0) {
			sx128x_rf(dev, SX128X_RF_OFF);
			sx128x_set_standby(dev);
		} else {
			data->state = SX128X_TX_CONT;
		}
	}
out:
	k_mutex_unlock(&data->lock);
	return ret;
}

int sx128x_standby(const struct device *dev)
{
	struct sx128x_data *data = dev->data;
	int ret;

	k_mutex_lock(&data->lock, K_FOREVER);

	sx128x_rf(dev, SX128X_RF_OFF);
	ret = sx128x_set_standby(dev);

	switch (data->state) {
	case SX128X_TX:
	case SX128X_RX:
		if (!data->finished) {
			/* Wakes the blocked call, or raises the signal and ends the send */
			sx128x_finish(dev, -ECANCELED);
		}
		break;
	case SX128X_RX_ASYNC:
		data->rx_cb = NULL;
		data->state = SX128X_IDLE;
		break;
	case SX128X_TX_CONT:
		data->state = SX128X_IDLE;
		break;
	default:
		break;
	}

	k_mutex_unlock(&data->lock);
	return ret;
}

/* ---- Init ---- */

static int sx128x_gpio_out(const struct gpio_dt_spec *pin, gpio_flags_t flags, const char *name)
{
	int ret;

	if (pin->port == NULL) {
		return 0;
	}
	if (!gpio_is_ready_dt(pin)) {
		LOG_ERR("%s GPIO not ready", name);
		return -ENODEV;
	}
	ret = gpio_pin_configure_dt(pin, flags);
	if (ret < 0) {
		LOG_ERR("Failed to configure %s: %d", name, ret);
	}
	return ret;
}

static int sx128x_chip_init(const struct device *dev)
{
	const struct sx128x_config *cfg = dev->config;
	uint8_t type = SX128X_PACKET_TYPE_LORA;
	uint8_t regulator = cfg->regulator_ldo ? SX128X_REGULATOR_LDO : SX128X_REGULATOR_DCDC;
	int ret;

	if (cfg->reset.port != NULL) {
		gpio_pin_set_dt(&cfg->reset, 1);
		k_msleep(SX128X_RESET_PULSE_MS);
		gpio_pin_set_dt(&cfg->reset, 0);
	}
	/* Without a reset line the chip is as the power-on reset left it */
	k_msleep(SX128X_RESET_WAIT_MS);
	ret = sx128x_wait_busy(dev);
	if (ret < 0) {
		LOG_ERR("Reset failed: %d", ret);
		return ret;
	}

	ret = sx128x_set_standby(dev);
	if (ret == 0) {
		ret = sx128x_write_cmd(dev, SX128X_CMD_SET_REGULATOR_MODE, &regulator, 1);
	}
	if (ret == 0) {
		ret = sx128x_write_cmd(dev, SX128X_CMD_SET_PACKET_TYPE, &type, 1);
	}
	if (ret == 0) {
		ret = sx128x_clear_irq_status(dev, SX128X_IRQ_ALL);
	}
	if (ret < 0) {
		LOG_ERR("Chip setup failed: %d", ret);
		return ret;
	}

	/* Read the packet type back as a proof of SPI: a stuck MISO reads 0x00 or 0xFF */
	type = 0xFF;
	ret = sx128x_read_cmd(dev, SX128X_CMD_GET_PACKET_TYPE, &type, 1);
	if (ret < 0 || type != SX128X_PACKET_TYPE_LORA) {
		LOG_ERR("Packet type readback failed: ret=%d type=0x%02x", ret, type);
		return ret < 0 ? ret : -EIO;
	}

	return 0;
}

static int sx128x_init(const struct device *dev)
{
	const struct sx128x_config *cfg = dev->config;
	struct sx128x_data *data = dev->data;
	int ret;

	data->dev = dev;
	k_mutex_init(&data->bus_lock);
	k_mutex_init(&data->lock);
	k_sem_init(&data->done, 0, 1);
	k_work_init(&data->irq_work, sx128x_irq_work_handler);

	if (!spi_is_ready_dt(&cfg->spi)) {
		LOG_ERR("SPI bus not ready");
		return -ENODEV;
	}

	/* First, so the PA's switch lines are low from here on, also if the rest fails */
	ret = sx128x_gpio_out(&cfg->tx_enable, GPIO_OUTPUT_INACTIVE, "TX enable");
	if (ret < 0) {
		return ret;
	}
	ret = sx128x_gpio_out(&cfg->rx_enable, GPIO_OUTPUT_INACTIVE, "RX enable");
	if (ret < 0) {
		return ret;
	}
	ret = sx128x_gpio_out(&cfg->reset, GPIO_OUTPUT_INACTIVE, "reset");
	if (ret < 0) {
		return ret;
	}
	if (!gpio_is_ready_dt(&cfg->busy) || !gpio_is_ready_dt(&cfg->dio1)) {
		LOG_ERR("BUSY or DIO1 GPIO not ready");
		return -ENODEV;
	}
	ret = gpio_pin_configure_dt(&cfg->busy, GPIO_INPUT);
	if (ret == 0) {
		ret = gpio_pin_configure_dt(&cfg->dio1, GPIO_INPUT);
	}
	if (ret < 0) {
		LOG_ERR("Failed to configure BUSY or DIO1: %d", ret);
		return ret;
	}

	gpio_init_callback(&data->dio1_cb, sx128x_dio1_isr, BIT(cfg->dio1.pin));
	ret = gpio_add_callback(cfg->dio1.port, &data->dio1_cb);
	if (ret < 0) {
		LOG_ERR("Failed to add DIO1 callback: %d", ret);
		return ret;
	}

	ret = sx128x_chip_init(dev);
	if (ret < 0) {
		return ret;
	}

	ret = gpio_pin_interrupt_configure_dt(&cfg->dio1, GPIO_INT_EDGE_TO_ACTIVE);
	if (ret < 0) {
		LOG_ERR("Failed to enable the DIO1 interrupt: %d", ret);
		return ret;
	}

	LOG_INF("SX1280 initialized");
	return 0;
}

#define SX128X_TX_POWER_MAX(inst)                                                                  \
	DT_INST_PROP_OR(inst, tx_power_max_dbm, SX128X_TX_POWER_MAX_DBM)

#define SX128X_INIT(inst)                                                                          \
	BUILD_ASSERT(SX128X_TX_POWER_MAX(inst) >= SX128X_TX_POWER_MIN_DBM &&                       \
			     SX128X_TX_POWER_MAX(inst) <= SX128X_TX_POWER_MAX_DBM,                 \
		     "tx-power-max-dbm is outside the chip's -18 to 13 dBm range");                \
                                                                                                   \
	static struct sx128x_data sx128x_data_##inst;                                              \
                                                                                                   \
	static const struct sx128x_config sx128x_config_##inst = {                                 \
		.spi = SPI_DT_SPEC_INST_GET(inst, SPI_WORD_SET(8) | SPI_TRANSFER_MSB),             \
		.reset = GPIO_DT_SPEC_INST_GET_OR(inst, reset_gpios, {0}),                         \
		.busy = GPIO_DT_SPEC_INST_GET(inst, busy_gpios),                                   \
		.dio1 = GPIO_DT_SPEC_INST_GET(inst, dio1_gpios),                                   \
		.tx_enable = GPIO_DT_SPEC_INST_GET_OR(inst, tx_enable_gpios, {0}),                 \
		.rx_enable = GPIO_DT_SPEC_INST_GET_OR(inst, rx_enable_gpios, {0}),                 \
		.tx_power_max_dbm = SX128X_TX_POWER_MAX(inst),                                     \
		.regulator_ldo = DT_INST_PROP(inst, regulator_ldo),                                \
	};                                                                                         \
                                                                                                   \
	DEVICE_DT_INST_DEFINE(inst, sx128x_init, NULL, &sx128x_data_##inst,                        \
			      &sx128x_config_##inst, POST_KERNEL, CONFIG_LORA_INIT_PRIORITY,       \
			      &sx128x_lora_api);

DT_INST_FOREACH_STATUS_OKAY(SX128X_INIT)
