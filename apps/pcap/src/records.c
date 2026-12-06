/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The packet records of records.h: the LINKTYPE_BLUETOOTH_LE_LL_WITH_PHDR header before a
 * Bluetooth LE packet, the LINKTYPE_IEEE802_15_4_TAP header before an 802.15.4 frame, the
 * burst record of pcap_proto.h, and the metadata comment. Little endian byte streams built with
 * byte stores; the comment with integer arithmetic. Plain C, no Zephyr.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "records.h"

/* The burst record is the packed header as it lies in memory on the little-endian targets. */
_Static_assert(sizeof(struct pcap_burst_hdr) == 52U, "pcap_burst_hdr layout");

static void put_u16(uint8_t *dest, uint16_t value)
{
	dest[0] = (uint8_t)value;
	dest[1] = (uint8_t)(value >> 8);
}

static void put_u32(uint8_t *dest, uint32_t value)
{
	dest[0] = (uint8_t)value;
	dest[1] = (uint8_t)(value >> 8);
	dest[2] = (uint8_t)(value >> 16);
	dest[3] = (uint8_t)(value >> 24);
}

/* ---- Bluetooth LE ---- */

int rec_ble(uint8_t *buf, size_t cap, const struct dec_ble_pkt *pkt, int rf_channel)
{
	size_t size;
	uint16_t flags;

	if (pkt == NULL || pkt->len > sizeof(pkt->air) || rf_channel < 0 ||
	    rf_channel > REC_BLE_RF_CHANNEL_MAX) {
		return -EINVAL;
	}
	size = REC_BLE_HDR + pkt->len;
	if (size > cap) {
		return -ENOSPC;
	}
	if (buf == NULL) {
		return -EINVAL;
	}

	flags = REC_BLE_F_DEWHITENED | REC_BLE_F_REF_AA_VALID | REC_BLE_F_OFFENSES_VALID;
	if (pkt->crc_checked) {
		flags |= REC_BLE_F_CRC_CHECKED;
	}
	if (pkt->crc_ok) {
		flags |= REC_BLE_F_CRC_VALID;
	}
	if (pkt->phy == DEC_BLE_PHY_2M) {
		flags |= REC_BLE_PHY_2M << REC_BLE_F_PHY_SHIFT;
	}
	buf[0] = (uint8_t)rf_channel;
	/* Signal and noise power, dBm: unknown, flagged invalid. */
	buf[1] = 0U;
	buf[2] = 0U;
	buf[3] = pkt->aa_errors;
	put_u32(buf + 4, pkt->aa);
	put_u16(buf + 8, flags);
	memcpy(buf + REC_BLE_HDR, pkt->air, pkt->len);
	return (int)size;
}

/* ---- IEEE 802.15.4 ---- */

/* One TLV: @p len value bytes from @p val, zero padded to 4. Returns the next position. */
static uint8_t *tlv_put(uint8_t *cursor, uint16_t type, const void *val, size_t len)
{
	size_t padded = (len + 3U) & ~(size_t)3U;

	put_u16(cursor, type);
	put_u16(cursor + 2, (uint16_t)len);
	memcpy(cursor + 4, val, len);
	memset(cursor + 4 + len, 0, padded - len);
	return cursor + 4 + padded;
}

static uint8_t *tlv_u8(uint8_t *cursor, uint16_t type, uint8_t value)
{
	return tlv_put(cursor, type, &value, 1U);
}

static uint8_t *tlv_u32(uint8_t *cursor, uint16_t type, uint32_t value)
{
	uint8_t value_le[4];

	put_u32(value_le, value);
	return tlv_put(cursor, type, value_le, sizeof(value_le));
}

int rec_wpan(uint8_t *buf, size_t cap, const struct dec_wpan_pkt *pkt, uint64_t freq_hz)
{
	size_t hdr, size;
	uint8_t *cursor;
	uint32_t khz_bits;
	float khz;

	if (pkt == NULL || pkt->len > sizeof(pkt->psdu)) {
		return -EINVAL;
	}
	hdr = REC_TAP_HDR_MAX - (pkt->channel != 0U ? 0U : 8U);
	size = hdr + pkt->len;
	if (size > cap) {
		return -ENOSPC;
	}
	if (buf == NULL) {
		return -EINVAL;
	}

	buf[0] = REC_TAP_VERSION;
	buf[1] = 0U;
	put_u16(buf + 2, (uint16_t)hdr);
	cursor = buf + 4;
	cursor = tlv_u8(cursor, REC_TAP_TLV_FCS_TYPE, REC_TAP_FCS_CRC16);
	cursor = tlv_u32(cursor, REC_TAP_TLV_BIT_RATE, REC_TAP_BIT_RATE_OQPSK);
	if (pkt->channel != 0U) {
		uint8_t chan[3];

		/* u16 channel number, u8 channel page 0. */
		put_u16(chan, pkt->channel);
		chan[2] = 0U;
		cursor = tlv_put(cursor, REC_TAP_TLV_CHANNEL_ASSIGNMENT, chan, sizeof(chan));
	}
	cursor = tlv_u8(cursor, REC_TAP_TLV_LQI, pkt->lqi);
	/* kHz as a float: the whole kilohertz exact, the remainder rounded by the addition. */
	khz = (float)(freq_hz / 1000U) + (float)(freq_hz % 1000U) / 1000.0f;
	memcpy(&khz_bits, &khz, sizeof(khz_bits));
	cursor = tlv_u32(cursor, REC_TAP_TLV_CHANNEL_FREQUENCY, khz_bits);
	memcpy(cursor, pkt->psdu, pkt->len);
	return (int)size;
}

/* ---- the burst record ---- */

int rec_burst(uint8_t *buf, size_t cap, const struct pcap_burst_hdr *hdr, const uint8_t *bits)
{
	size_t nbytes, size;

	if (hdr == NULL || hdr->nbits > PCAP_BURST_BITS_MAX || (bits == NULL && hdr->nbits != 0U)) {
		return -EINVAL;
	}
	nbytes = (hdr->nbits + 7U) / 8U;
	size = sizeof(*hdr) + nbytes;
	if (size > cap) {
		return -ENOSPC;
	}
	if (buf == NULL) {
		return -EINVAL;
	}

	memcpy(buf, hdr, sizeof(*hdr));
	buf[0] = PCAP_BURST_VERSION;
	buf[1] = (uint8_t)sizeof(*hdr);
	if (nbytes != 0U) {
		memcpy(buf + sizeof(*hdr), bits, nbytes);
	}
	return (int)size;
}

/* ---- the comment ---- */

/* The text being built: what fits is written, everything is counted. */
struct cur {
	char *s;
	size_t cap, len;
};

static void cur_putc(struct cur *cursor, char character)
{
	/* The last byte stays for the NUL. */
	if (cursor->len + 1U < cursor->cap) {
		cursor->s[cursor->len] = character;
	}
	cursor->len++;
}

static void cur_str(struct cur *cursor, const char *str)
{
	while (*str != '\0') {
		cur_putc(cursor, *str++);
	}
}

/* @p value in decimal, zero padded to at least @p digits. */
static void cur_uint(struct cur *cursor, uint64_t value, unsigned int digits)
{
	char tmp[24];
	unsigned int digit_count = 0U;

	do {
		tmp[digit_count++] = (char)('0' + (unsigned int)(value % 10U));
		value /= 10U;
	} while (value != 0U);
	while (digit_count < digits && digit_count < sizeof(tmp)) {
		tmp[digit_count++] = '0';
	}
	while (digit_count > 0U) {
		cur_putc(cursor, tmp[--digit_count]);
	}
}

/* @p value / @p divisor rounded half up. */
static uint64_t round_div(uint64_t value, uint64_t divisor)
{
	return value / divisor + (value % divisor >= (divisor + 1U) / 2U ? 1U : 0U);
}

/* @p value in units of the last printed digit, with @p decimals digits after the point. */
static void cur_ufixed(struct cur *cursor, uint64_t value, unsigned int decimals)
{
	uint64_t scale = 1U;

	for (unsigned int i = 0U; i < decimals; i++) {
		scale *= 10U;
	}
	cur_uint(cursor, value / scale, 1U);
	if (decimals != 0U) {
		cur_putc(cursor, '.');
		cur_uint(cursor, value % scale, decimals);
	}
}

/*
 * @p value in units of @p lsb, rounded half away from zero, with @p decimals digits after the
 * point: value -421, lsb 1, decimals 1 is "-42.1"; a "+" before zero and positive values when
 * @p plus is set.
 */
static void cur_fixed(struct cur *cursor, int64_t value, uint64_t lsb, unsigned int decimals,
		      int plus)
{
	uint64_t mag = value < 0 ? 0U - (uint64_t)value : (uint64_t)value;
	uint64_t rounded = round_div(mag, lsb);

	if (value < 0 && rounded != 0U) {
		cur_putc(cursor, '-');
	} else if (plus) {
		cur_putc(cursor, '+');
	}
	cur_ufixed(cursor, rounded, decimals);
}

int rec_comment(char *text, size_t cap, const struct rec_meta *meta)
{
	struct cur cursor = {.s = text, .cap = cap, .len = 0U};

	if (meta == NULL || (text == NULL && cap != 0U)) {
		return -EINVAL;
	}

	cur_str(&cursor, "esdr: ");
	cur_ufixed(&cursor, round_div(meta->freq_hz, 1000U), 3U);
	cur_str(&cursor, " MHz, ch ");
	cur_uint(&cursor, meta->channel, 1U);
	cur_putc(&cursor, '/');
	cur_uint(&cursor, meta->channels, 1U);
	cur_str(&cursor, " at ");
	cur_ufixed(&cursor, round_div(meta->rate_hz, 1000U), 3U);
	cur_str(&cursor, " MS/s");
	if (meta->phy != NULL) {
		cur_str(&cursor, ", ");
		cur_str(&cursor, meta->phy);
	}
	cur_str(&cursor, ", offset ");
	cur_fixed(&cursor, meta->offset_hz, 100U, 1U, 1);
	cur_str(&cursor, " kHz, power ");
	cur_fixed(&cursor, meta->power_dbfs_x10, 1U, 1U, 0);
	cur_str(&cursor, " dBFS, floor ");
	cur_fixed(&cursor, meta->floor_dbfs_x10, 1U, 1U, 0);
	cur_str(&cursor, " dBFS, snr ");
	cur_fixed(&cursor, (int64_t)meta->power_dbfs_x10 - meta->floor_dbfs_x10, 1U, 1U, 0);
	cur_str(&cursor, " dB, gain ");
	if (meta->gain == REC_GAIN_AUTO) {
		cur_str(&cursor, "auto");
	} else {
		cur_uint(&cursor, meta->gain, 1U);
	}
	cur_str(&cursor, ", ");
	cur_uint(&cursor, meta->duration_us, 1U);
	cur_str(&cursor, " us");

	if (cursor.len >= cap) {
		if (cap != 0U) {
			text[cap - 1U] = '\0';
		}
		return -ENOSPC;
	}
	text[cursor.len] = '\0';
	return (int)cursor.len;
}
