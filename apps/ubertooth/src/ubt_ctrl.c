/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See ubt_ctrl.h. Request semantics follow upstream's vendor_request_handler();
 * deviations are marked "upstream bug fixed" or "not supported".
 */

#include <errno.h>
#include <limits.h>
#include <string.h>

#include <zephyr/toolchain.h>

#include <esp_sdr/esp_sdr_place.h>

#include "ubt_ctrl.h"

/* BTLE_SET_TARGET mask length limit (bits of the 48 bit address). */
#define TARGET_BITS_MAX 48U

bool ubt_ctrl_known(uint8_t request)
{
	return request <= UBT_REQ_MAX && request != 64U;
}

static uint64_t now(const struct ubt_dev *dev)
{
	return dev->plat->cycles();
}

static void kick(const struct ubt_dev *dev)
{
	if (dev->plat->kick != NULL) {
		dev->plat->kick();
	}
}

static int need(size_t len, size_t count)
{
	return len >= count ? 0 : -EINVAL;
}

/* Ask for @p mode if the radio code has it. */
static int start_mode(struct ubt_dev *dev, uint8_t mode)
{
	if ((dev->supported_modes & UBT_MODE_BIT(mode)) == 0U) {
		return -ENOTSUP;
	}
	dev->requested_mode = mode;
	kick(dev);
	return 0;
}

static int reply_byte(uint8_t *data, size_t len, uint8_t value)
{
	if (len < 1U) {
		return -EINVAL;
	}
	data[0] = value;
	return 1;
}

static int reply_u32(uint8_t *data, size_t len, uint32_t value)
{
	if (len < 4U) {
		return -EINVAL;
	}
	for (unsigned int i = 0; i < 4U; i++) {
		data[i] = (uint8_t)(value >> (8U * i));
	}
	return 4;
}

static int set_led(struct ubt_dev *dev, unsigned int led, uint16_t value)
{
	dev->leds[led] = value != 0U;
	if (dev->plat->led != NULL) {
		dev->plat->led(led, dev->leds[led]);
	}
	return 0;
}

static int get_led(const struct ubt_dev *dev, unsigned int led, uint8_t *data, size_t len)
{
	return reply_byte(data, len, dev->leds[led] ? 1U : 0U);
}

static int set_channel(struct ubt_dev *dev, uint16_t value)
{
	uint16_t channel = value;

	if (channel > UBT_MAX_FREQ) {
		/* The host sends 9999 for the band sweep. */
		dev->hop_mode = HOP_SWEEP;
		channel = 2402;
	} else {
		dev->hop_mode = HOP_NONE;
		channel = channel < UBT_MIN_FREQ ? UBT_MIN_FREQ : channel;
		channel = channel > UBT_MAX_FREQ ? UBT_MAX_FREQ : channel;
	}
	dev->requested_channel = channel;
	dev->le_adv_channel = channel;
	if (dev->mode != MODE_BT_FOLLOW_LE) {
		dev->channel = channel;
		dev->requested_channel = 0;
	}
	dev->cfg_gen++;
	kick(dev);
	return 0;
}

static int set_target(struct ubt_dev *dev, const uint8_t *data, size_t len)
{
	struct ubt_le_target *target = &dev->le.target;
	unsigned int bits;
	unsigned int i;
	unsigned int last;

	if (need(len, 7U) != 0) {
		return -EINVAL;
	}
	bits = data[6];
	if (bits > TARGET_BITS_MAX) {
		return -EINVAL;
	}
	memset(target, 0, sizeof(*target));
	if (bits == 0U) {
		return 0;
	}
	/* Addresses appear in packets in reverse octet order; store them that way. */
	for (i = 0; i < 6U; i++) {
		target->addr[i] = data[5U - i];
	}
	for (i = 5; bits > 8U; i--, bits -= 8U) {
		target->mask[i] = 0xff;
	}
	last = i;
	target->mask[last] = (uint8_t)(0xffU << (8U - bits));
	/* Upstream clears only the first five octets here, leaving stray bits in the sixth (fixed). */
	for (i = 0; i < 6U; i++) {
		target->addr[i] &= target->mask[i];
	}
	target->set = true;
	return 0;
}

static int reply_string(uint8_t *data, size_t len, const char *text, size_t lead)
{
	size_t count = strlen(text);

	if (len < lead + 1U) {
		return -EINVAL;
	}
	if (count > len - lead - 1U) {
		count = len - lead - 1U;
	}
	if (count > 255U) {
		count = 255U;
	}
	memset(data, 0, lead);
	data[lead] = (uint8_t)count;
	memcpy(&data[lead + 1U], text, count);
	return (int)(lead + 1U + count);
}

#define CTRL_NOT_MINE INT_MIN

/* Identity, LEDs and the small replies. Returns CTRL_NOT_MINE for a request of another group. */
static ALWAYS_INLINE int ctrl_info(struct ubt_dev *dev, const struct ubt_req *req, uint8_t *data, size_t len)
{
	const struct ubt_platform *plat = dev->plat;
	uint16_t value = req->value;

	switch (req->request) {
	case UBERTOOTH_GET_USRLED:
		return get_led(dev, 0, data, len);
	case UBERTOOTH_SET_USRLED:
		return set_led(dev, 0, value);
	case UBERTOOTH_GET_RXLED:
		return get_led(dev, 1, data, len);
	case UBERTOOTH_SET_RXLED:
		return set_led(dev, 1, value);
	case UBERTOOTH_GET_TXLED:
		return get_led(dev, 2, data, len);
	case UBERTOOTH_SET_TXLED:
		return set_led(dev, 2, value);
	case UBERTOOTH_GET_1V8:
		return reply_byte(data, len, dev->cc1v8 ? 1U : 0U);
	case UBERTOOTH_SET_1V8:
		dev->cc1v8 = value != 0U;
		return 0;
	case UBERTOOTH_GET_SERIAL:
		if (len < 17U) {
			return -EINVAL;
		}
		memset(data, 0, 17U);
		if (plat->serial != NULL) {
			plat->serial(&data[1]);
		}
		return 17;
	case UBERTOOTH_GET_PARTNUM:
		if (len < 5U) {
			return -EINVAL;
		}
		data[0] = 0;
		(void)reply_u32(&data[1], len - 1U, plat->part_num);
		return 5;
	case UBERTOOTH_SET_ISP:
		/* The LPC ISP loader does not exist here. */
		return -ENOTSUP;
	case UBERTOOTH_GET_REV_NUM:
		return reply_string(data, len, plat->rev, 2U);
	case UBERTOOTH_GET_COMPILE_INFO:
		return reply_string(data, len, plat->compile_info, 0U);
	case UBERTOOTH_GET_BOARD_ID:
		return reply_byte(data, len, UBT_BOARD_ID);
	case UBERTOOTH_DO_SOMETHING:
		return 0;
	case UBERTOOTH_DO_SOMETHING_REPLY:
		if (len < 2U) {
			return -EINVAL;
		}
		data[0] = 0x13;
		data[1] = 0x37;
		return 2;
	case UBERTOOTH_POLL: {
		usb_pkt_rx pkt;

		if (len >= sizeof(pkt) && ubt_queue_take(&dev->queue, &pkt)) {
			memcpy(data, &pkt, sizeof(pkt));
			return (int)sizeof(pkt);
		}
		return reply_byte(data, len, 0);
	}
	case UBERTOOTH_RFCAT_SUBCMD:
		return -ENOTSUP;

	default:
		return CTRL_NOT_MINE;
	}
}

/* Channel and radio settings. Returns CTRL_NOT_MINE for a request of another group. */
static ALWAYS_INLINE int ctrl_radio(struct ubt_dev *dev, const struct ubt_req *req, uint8_t *data, size_t len)
{
	uint16_t value = req->value;

	switch (req->request) {
	case UBERTOOTH_GET_CHANNEL:
		if (len < 2U) {
			return -EINVAL;
		}
		data[0] = (uint8_t)dev->channel;
		data[1] = (uint8_t)(dev->channel >> 8);
		return 2;
	case UBERTOOTH_SET_CHANNEL:
		return set_channel(dev, value);
	case UBERTOOTH_GET_PAEN:
		return reply_byte(data, len, dev->paen ? 1U : 0U);
	case UBERTOOTH_SET_PAEN:
		dev->paen = value != 0U;
		dev->cfg_gen++;
		return 0;
	case UBERTOOTH_GET_HGM:
		return reply_byte(data, len, dev->hgm ? 1U : 0U);
	case UBERTOOTH_SET_HGM:
		dev->hgm = value != 0U;
		dev->cfg_gen++;
		return 0;
	case UBERTOOTH_GET_PALEVEL:
		return reply_byte(data, len, dev->pa_level & 7U);
	case UBERTOOTH_SET_PALEVEL:
		if (value >= 8U) {
			return -EINVAL;
		}
		dev->pa_level = (uint8_t)value;
		dev->cfg_gen++;
		return 0;
	case UBERTOOTH_GET_MOD:
		return reply_byte(data, len, dev->modulation);
	case UBERTOOTH_SET_MOD:
		dev->modulation = (uint8_t)value;
		dev->cfg_gen++;
		return 0;
	case UBERTOOTH_SET_SQUELCH:
		dev->cs_threshold_req = (int8_t)value;
		dev->cfg_gen++;
		return 0;
	case UBERTOOTH_GET_SQUELCH:
		return reply_byte(data, len, (uint8_t)dev->cs_threshold_req);

	default:
		return CTRL_NOT_MINE;
	}
}

/* Start a mode. Returns CTRL_NOT_MINE for a request of another group. */
static ALWAYS_INLINE int ctrl_modes(struct ubt_dev *dev, const struct ubt_req *req, uint8_t *data, size_t len)
{
	uint16_t value = req->value;
	int ret;

	switch (req->request) {
	case UBERTOOTH_RX_SYMBOLS:
		return start_mode(dev, MODE_RX_SYMBOLS);
	case UBERTOOTH_TX_SYMBOLS:
		/* Upstream also forces Bluetooth hopping for this mode. */
		ret = start_mode(dev, MODE_TX_SYMBOLS);
		if (ret == 0) {
			dev->hop_mode = HOP_BLUETOOTH;
		}
		return ret;
	case UBERTOOTH_TX_TEST:
		return start_mode(dev, MODE_TX_TEST);
	case UBERTOOTH_RANGE_TEST:
		return start_mode(dev, MODE_RANGE_TEST);
	case UBERTOOTH_REPEATER:
		return start_mode(dev, MODE_REPEATER);
	case UBERTOOTH_SPECAN:
		if (value < UBT_SPECAN_MIN || value > UBT_SPECAN_MAX || req->index < UBT_SPECAN_MIN ||
		    req->index > UBT_SPECAN_MAX || req->index < value) {
			return -EINVAL;
		}
		ret = start_mode(dev, MODE_SPECAN);
		if (ret == 0) {
			dev->low_freq = value;
			dev->high_freq = req->index;
			dev->cfg_gen++;
		}
		return ret;
	case UBERTOOTH_RX_GENERIC:
		return start_mode(dev, MODE_RX_GENERIC);
	case UBERTOOTH_LED_SPECAN:
		if (value > 256U) {
			return -EINVAL;
		}
		ret = start_mode(dev, MODE_LED_SPECAN);
		if (ret == 0) {
			dev->rssi_threshold = (int8_t)(UBT_RSSI_OFFSET - (int)value);
		}
		return ret;
	case UBERTOOTH_TX_GENERIC_PACKET:
		/*
		 * Upstream copies 7 + length bytes, which loses the last data byte and the pa_level
		 * field's neighbour; take everything the host sent (fixed).
		 */
		if (need(len, 8U) != 0 || len > sizeof(dev->tx_pkt)) {
			return -EINVAL;
		}
		ret = start_mode(dev, MODE_TX_GENERIC);
		if (ret == 0) {
			memcpy(&dev->tx_pkt, data, len);
		}
		return ret;

	default:
		return CTRL_NOT_MINE;
	}
}

/* Stop, reset, cancel and the mode settings. Returns CTRL_NOT_MINE for a request of another group. */
static ALWAYS_INLINE int ctrl_mode_control(struct ubt_dev *dev, const struct ubt_req *req, uint8_t *data, size_t len)
{
	const struct ubt_platform *plat = dev->plat;
	uint16_t value = req->value;

	switch (req->request) {
	case UBERTOOTH_PING:
		return 0;
	case UBERTOOTH_RESET:
		dev->reset_dfu = false;
		dev->requested_mode = MODE_RESET;
		kick(dev);
		return 0;
	case UBERTOOTH_RANGE_CHECK:
		if (len < 5U) {
			return -EINVAL;
		}
		data[0] = dev->rr.valid;
		data[1] = dev->rr.request_pa;
		data[2] = dev->rr.request_num;
		data[3] = dev->rr.reply_pa;
		data[4] = dev->rr.reply_num;
		return 5;
	case UBERTOOTH_STOP:
		dev->requested_mode = MODE_IDLE;
		kick(dev);
		return 0;
	case UBERTOOTH_FLASH:
		if (plat->reset == NULL) {
			return -ENOTSUP;
		}
		dev->reset_dfu = true;
		dev->requested_mode = MODE_RESET;
		kick(dev);
		return 0;
	case UBERTOOTH_CANCEL_FOLLOW:
		dev->cancel_follow = true;
		kick(dev);
		return 0;
	case UBERTOOTH_JAM_MODE:
		/* Jamming needs a reaction inside the packet: not supported, so the tool says so. */
		if (value != JAM_NONE) {
			return -ENOTSUP;
		}
		dev->jam_mode = JAM_NONE;
		return 0;
	case UBERTOOTH_EGO:
		dev->ego_mode = (uint8_t)value;
		return start_mode(dev, MODE_EGO);
	case UBERTOOTH_XMAS:
		return start_mode(dev, MODE_XMAS);

	default:
		return CTRL_NOT_MINE;
	}
}

/* Bluetooth clock, hopping, address. Returns CTRL_NOT_MINE for a request of another group. */
static ALWAYS_INLINE int ctrl_bt(struct ubt_dev *dev, const struct ubt_req *req, uint8_t *data, size_t len)
{
	int ret;

	switch (req->request) {
	case UBERTOOTH_SET_BDADDR:
		if (need(len, 16U) != 0) {
			return -EINVAL;
		}
		dev->target.address = 0;
		dev->target.syncword = 0;
		for (unsigned int i = 0; i < 8U; i++) {
			dev->target.address |= (uint64_t)data[i] << (8U * i);
			dev->target.syncword |= (uint64_t)data[i + 8U] << (8U * i);
		}
		dev->cfg_gen++;
		return 0;
	case UBERTOOTH_START_HOPPING:
		if (need(len, 6U) != 0) {
			return -EINVAL;
		}
		ret = start_mode(dev, MODE_BT_FOLLOW);
		if (ret == 0) {
			uint32_t clkn_offset = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
					       ((uint32_t)data[2] << 8) | data[3];

			ubt_clock_skew(&dev->clock, now(dev), clkn_offset,
				       (uint16_t)(((uint16_t)data[4] << 8) | data[5]));
			dev->hop_mode = HOP_BLUETOOTH;
		}
		return ret;
	case UBERTOOTH_AFH:
		ret = start_mode(dev, MODE_AFH);
		if (ret == 0) {
			dev->hop_mode = HOP_AFH;
			memset(dev->afh_map, 0, sizeof(dev->afh_map));
			dev->afh_enabled = true;
		}
		return ret;
	case UBERTOOTH_HOP:
		dev->do_hop = 1;
		kick(dev);
		return 0;
	case UBERTOOTH_SET_CLOCK:
		if (need(len, 4U) != 0) {
			return -EINVAL;
		}
		ubt_clock_set_clkn(&dev->clock, now(dev),
				   (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
					   ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24));
		dev->cfg_gen++;
		return 0;
	case UBERTOOTH_GET_CLOCK:
		return reply_u32(data, len, ubt_clock_clkn(&dev->clock, now(dev)));
	case UBERTOOTH_SET_AFHMAP:
		if (need(len, 10U) != 0) {
			return -EINVAL;
		}
		memcpy(dev->afh_map, data, 10U);
		dev->afh_enabled = true;
		return 0;
	case UBERTOOTH_CLEAR_AFHMAP:
		memset(dev->afh_map, 0, sizeof(dev->afh_map));
		dev->afh_enabled = false;
		return 0;
	case UBERTOOTH_TRIM_CLOCK:
		if (need(len, 2U) != 0) {
			return -EINVAL;
		}
		ubt_clock_trim(&dev->clock, now(dev), (uint16_t)(((uint16_t)data[0] << 8) | data[1]));
		return 0;
	case UBERTOOTH_FIX_CLOCK_DRIFT:
		if (need(len, 2U) != 0) {
			return -EINVAL;
		}
		ubt_clock_fix_drift(&dev->clock, now(dev), (int16_t)(((uint16_t)data[0] << 8) | data[1]));
		return 0;

	default:
		return CTRL_NOT_MINE;
	}
}

/* Low Energy sniffing and its filters. Returns CTRL_NOT_MINE for a request of another group. */
static ALWAYS_INLINE int ctrl_le(struct ubt_dev *dev, const struct ubt_req *req, uint8_t *data, size_t len)
{
	uint16_t value = req->value;
	int ret;

	switch (req->request) {
	case UBERTOOTH_BTLE_SNIFFING:
		ret = start_mode(dev, MODE_BT_FOLLOW_LE);
		if (ret == 0) {
			dev->le.follow = value != 0U;
			dev->do_hop = 0;
			dev->hop_mode = HOP_BTLE;
			dev->cfg_gen++;
		}
		return ret;
	case UBERTOOTH_GET_ACCESS_ADDRESS:
		return reply_u32(data, len, dev->le.access_address);
	case UBERTOOTH_SET_ACCESS_ADDRESS:
		if (need(len, 4U) != 0) {
			return -EINVAL;
		}
		dev->le.access_address = (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
				       ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
		/*
		 * Upstream sets le.target_set here, the flag of the BTLE_SET_TARGET address filter too:
		 * an address set before came back as a filter, and every later promiscuous mode skipped
		 * the search. A flag of its own, used by the next promiscuous mode (fixed).
		 */
		dev->le.aa_set = true;
		dev->cfg_gen++;
		return 0;
	case UBERTOOTH_GET_CRC_VERIFY:
		return reply_byte(data, len, dev->le.crc_verify ? 1U : 0U);
	case UBERTOOTH_SET_CRC_VERIFY:
		dev->le.crc_verify = value != 0U;
		dev->cfg_gen++;
		return 0;
	case UBERTOOTH_BTLE_PROMISC:
		ret = start_mode(dev, MODE_BT_PROMISC_LE);
		if (ret == 0) {
			dev->hop_mode = HOP_NONE;
			dev->cfg_gen++;
		}
		return ret;
	case UBERTOOTH_BTLE_SLAVE:
		if (need(len, 6U) != 0) {
			return -EINVAL;
		}
		ret = start_mode(dev, MODE_BT_SLAVE_LE);
		if (ret == 0) {
			memcpy(dev->slave_mac, data, 6U);
		}
		return ret;
	case UBERTOOTH_LE_SET_ADV_DATA:
		if (len > LE_ADV_MAX_LEN) {
			return -EINVAL;
		}
		dev->adv_len = (uint16_t)len;
		memcpy(dev->adv_data, data, len);
		return 0;
	case UBERTOOTH_BTLE_SET_TARGET:
		return set_target(dev, data, len);

	default:
		return CTRL_NOT_MINE;
	}
}

/* Register access. Returns CTRL_NOT_MINE for a request of another group. */
static ALWAYS_INLINE int ctrl_regs(struct ubt_dev *dev, const struct ubt_req *req, uint8_t *data, size_t len)
{
	uint16_t value = req->value;

	switch (req->request) {
	case UBERTOOTH_READ_REGISTER: {
		uint16_t reg_value = ubt_regs_read(&dev->regs, (uint8_t)value);

		if (len < 2U) {
			return -EINVAL;
		}
		data[0] = (uint8_t)(reg_value >> 8);
		data[1] = (uint8_t)reg_value;
		return 2;
	}
	case UBERTOOTH_WRITE_REGISTER:
		ubt_regs_write(&dev->regs, (uint8_t)(value & 0xffU), req->index);
		return 0;
	case UBERTOOTH_WRITE_REGISTERS:
		if (need(len, 3U * (size_t)value) != 0) {
			return -EINVAL;
		}
		for (unsigned int i = 0; i < value; i++) {
			ubt_regs_write(&dev->regs, data[3U * i],
				       (uint16_t)(((uint16_t)data[3U * i + 1U] << 8) | data[3U * i + 2U]));
		}
		return 0;
	case UBERTOOTH_READ_ALL_REGISTERS:
		return (int)ubt_regs_dump(&dev->regs, data, len);

	default:
		return CTRL_NOT_MINE;
	}
}

ESP_SDR_CODE(EVENT, ubt_ctrl)
int ubt_ctrl(struct ubt_dev *dev, const struct ubt_req *req, uint8_t *data, size_t len)
{
	/* Direct calls, not a function-pointer table: the groups must inline so their bodies stay in
	 * the EVENT region with ubt_ctrl.
	 */
	int ret = ctrl_info(dev, req, data, len);

	if (ret == CTRL_NOT_MINE) {
		ret = ctrl_radio(dev, req, data, len);
	}
	if (ret == CTRL_NOT_MINE) {
		ret = ctrl_modes(dev, req, data, len);
	}
	if (ret == CTRL_NOT_MINE) {
		ret = ctrl_mode_control(dev, req, data, len);
	}
	if (ret == CTRL_NOT_MINE) {
		ret = ctrl_bt(dev, req, data, len);
	}
	if (ret == CTRL_NOT_MINE) {
		ret = ctrl_le(dev, req, data, len);
	}
	if (ret == CTRL_NOT_MINE) {
		ret = ctrl_regs(dev, req, data, len);
	}
	/* BOOTLOADER_FLASH, BTLE_PHY and the numbers upstream leaves unhandled. */
	return ret == CTRL_NOT_MINE ? -ENOTSUP : ret;
}
