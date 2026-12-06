/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * MAC frame codec: see include/zigbee/zb_mac_frame.h.
 */
#include <errno.h>
#include <string.h>

#include <zigbee/mt.h>
#include <zigbee/zb_mac_frame.h>

/* Frame control bits (bit 0 = LSB of the first byte on air). */
#define FCF_TYPE(f)  ((f) & 7U)
#define FCF_SEC      BIT(3)
#define FCF_PEND     BIT(4)
#define FCF_AR       BIT(5)
#define FCF_COMP     BIT(6)
#define FCF_DST(f)   (((f) >> 10) & 3U)
#define FCF_VER(f)   (((f) >> 12) & 3U)
#define FCF_SRC(f)   (((f) >> 14) & 3U)

/* Beacon superframe specification (open: permit set, PAN coordinator set, no beacon order). */
#define SF_BASE      0x0FFFU
#define SF_PAN_COORD BIT(14)
#define SF_PERMIT    BIT(15)

/* Zigbee beacon payload: protocol id 0, profile 2 (PRO), nwkcProtocolVersion 2. */
#define ZB_BEACON_PAYLOAD 15

static uint16_t get16(const uint8_t *bytes)
{
	return mt_get_u16(bytes);
}

static uint8_t *put16(uint8_t *cursor, uint16_t value)
{
	mt_put_u16(cursor, value);
	return cursor + 2;
}

static uint8_t *put_fcf(uint8_t *cursor, unsigned int type, bool pend, bool ack_request, bool comp,
			unsigned int dst, unsigned int src)
{
	uint16_t fcf = type | (pend ? FCF_PEND : 0U) | (ack_request ? FCF_AR : 0U) | (comp ? FCF_COMP : 0U) |
		     (dst << 10) | (src << 14);

	return put16(cursor, fcf);
}

int zb_mac_parse(const uint8_t *frame, size_t frame_len, struct zb_mac_hdr *hdr)
{
	size_t offset = 3;
	uint16_t fcf;

	if (frame_len < 3U) {
		return -EINVAL;
	}
	memset(hdr, 0, sizeof(*hdr));
	fcf = get16(frame);
	hdr->type = FCF_TYPE(fcf);
	hdr->seq = frame[2];
	hdr->ver = FCF_VER(fcf);
	hdr->sec = (fcf & FCF_SEC) != 0U;
	hdr->pend = (fcf & FCF_PEND) != 0U;
	hdr->ar = (fcf & FCF_AR) != 0U;
	hdr->comp = (fcf & FCF_COMP) != 0U;
	hdr->dst_mode = FCF_DST(fcf);
	hdr->src_mode = FCF_SRC(fcf);

	if (hdr->ver >= 2U || hdr->sec) {
		return -ENOTSUP;
	}
	if (hdr->dst_mode == 1U || hdr->src_mode == 1U || hdr->type > ZB_FT_CMD) {
		return -EINVAL;
	}
	if (hdr->comp && hdr->dst_mode == 0U) {
		return -EINVAL;
	}

	if (hdr->dst_mode != 0U) {
		size_t need = 2U + (hdr->dst_mode == ZB_ADDR_EXT ? 8U : 2U);

		if (frame_len < offset + need) {
			return -EINVAL;
		}
		hdr->dst_pan = get16(&frame[offset]);
		if (hdr->dst_mode == ZB_ADDR_SHORT) {
			hdr->dst_short = get16(&frame[offset + 2]);
		} else {
			memcpy(hdr->dst_ext, &frame[offset + 2], 8);
		}
		offset += need;
	}
	if (hdr->src_mode != 0U) {
		bool pan_present = !(hdr->comp && hdr->dst_mode != 0U);
		size_t need = (pan_present ? 2U : 0U) + (hdr->src_mode == ZB_ADDR_EXT ? 8U : 2U);

		if (frame_len < offset + need) {
			return -EINVAL;
		}
		hdr->src_pan = pan_present ? get16(&frame[offset]) : hdr->dst_pan;
		offset += pan_present ? 2U : 0U;
		if (hdr->src_mode == ZB_ADDR_SHORT) {
			hdr->src_short = get16(&frame[offset]);
		} else {
			memcpy(hdr->src_ext, &frame[offset], 8);
		}
		offset += hdr->src_mode == ZB_ADDR_EXT ? 8U : 2U;
	}
	hdr->len = (uint8_t)offset;
	return 0;
}

int zb_mac_parse_beacon(const struct zb_mac_hdr *hdr, const uint8_t *payload, size_t payload_len,
			struct zb_beacon_info *beacon)
{
	uint16_t superframe;
	size_t offset = 0;
	uint8_t capacity_byte;

	if (hdr->type != ZB_FT_BEACON || hdr->src_mode != ZB_ADDR_SHORT || payload_len < 4U) {
		return -EINVAL;
	}
	memset(beacon, 0, sizeof(*beacon));
	superframe = get16(payload);
	/* GTS specification (count in bits 0-2; a direction byte and 3 bytes per descriptor). */
	offset = 3;
	if ((payload[2] & 7U) != 0U) {
		offset += 1U + 3U * (payload[2] & 7U);
	}
	if (payload_len < offset + 1U) {
		return -EINVAL;
	}
	/* Pending address specification: short count bits 0-2, extended count bits 4-6. */
	offset += 1U + 2U * (payload[offset] & 7U) + 8U * ((payload[offset] >> 4) & 7U);
	if (payload_len < offset + ZB_BEACON_PAYLOAD || payload[offset] != 0U) {
		return -EINVAL;
	}
	payload += offset;
	beacon->pan = hdr->src_pan;
	beacon->src_short = hdr->src_short;
	beacon->permit = (superframe & SF_PERMIT) != 0U;
	beacon->pan_coord = (superframe & SF_PAN_COORD) != 0U;
	beacon->stack_profile = payload[1] & 15U;
	beacon->proto_ver = payload[1] >> 4;
	capacity_byte = payload[2];
	beacon->router_cap = (capacity_byte & BIT(2)) != 0U;
	beacon->depth = (capacity_byte >> 3) & 15U;
	beacon->ed_cap = (capacity_byte & BIT(7)) != 0U;
	memcpy(beacon->epid, &payload[3], 8);
	beacon->upd = payload[14];
	return 0;
}

size_t zb_mac_build_beacon_req(uint8_t *out, uint8_t seq)
{
	uint8_t *cursor = put_fcf(out, ZB_FT_CMD, false, false, false, ZB_ADDR_SHORT, ZB_ADDR_NONE);

	*cursor++ = seq;
	cursor = put16(cursor, ZB_PAN_BROADCAST);
	cursor = put16(cursor, ZB_SHORT_BROADCAST);
	*cursor++ = ZB_CMD_BEACON_REQ;
	return (size_t)(cursor - out);
}

size_t zb_mac_build_beacon(uint8_t *out, uint8_t bsn, const struct zb_beacon_info *beacon)
{
	uint8_t *cursor = put_fcf(out, ZB_FT_BEACON, false, false, false, ZB_ADDR_NONE, ZB_ADDR_SHORT);
	uint16_t superframe = SF_BASE | (beacon->pan_coord ? SF_PAN_COORD : 0U) | (beacon->permit ? SF_PERMIT : 0U);

	*cursor++ = bsn;
	cursor = put16(cursor, beacon->pan);
	cursor = put16(cursor, beacon->src_short);
	cursor = put16(cursor, superframe);
	*cursor++ = 0; /* GTS specification: no GTS */
	*cursor++ = 0; /* pending address specification: none */
	*cursor++ = 0; /* protocol id */
	*cursor++ = (uint8_t)((beacon->proto_ver << 4) | (beacon->stack_profile & 15U));
	*cursor++ = (uint8_t)((beacon->router_cap ? BIT(2) : 0U) | ((beacon->depth & 15U) << 3) |
			 (beacon->ed_cap ? BIT(7) : 0U));
	memcpy(cursor, beacon->epid, 8);
	cursor += 8;
	*cursor++ = 0xFF; /* tx offset: not supported */
	*cursor++ = 0xFF;
	*cursor++ = 0xFF;
	*cursor++ = beacon->upd;
	return (size_t)(cursor - out);
}

size_t zb_mac_build_assoc_req(uint8_t *out, uint8_t seq, uint16_t pan, uint16_t dst_short,
			      const uint8_t src_ext[8], uint8_t cap)
{
	uint8_t *cursor = put_fcf(out, ZB_FT_CMD, false, true, false, ZB_ADDR_SHORT, ZB_ADDR_EXT);

	*cursor++ = seq;
	cursor = put16(cursor, pan);
	cursor = put16(cursor, dst_short);
	cursor = put16(cursor, ZB_PAN_BROADCAST);
	memcpy(cursor, src_ext, 8);
	cursor += 8;
	*cursor++ = ZB_CMD_ASSOC_REQ;
	*cursor++ = cap;
	return (size_t)(cursor - out);
}

size_t zb_mac_build_assoc_rsp(uint8_t *out, uint8_t seq, uint16_t pan, const uint8_t dst_ext[8],
			      const uint8_t src_ext[8], uint16_t short_addr, uint8_t status)
{
	uint8_t *cursor = put_fcf(out, ZB_FT_CMD, false, true, true, ZB_ADDR_EXT, ZB_ADDR_EXT);

	*cursor++ = seq;
	cursor = put16(cursor, pan);
	memcpy(cursor, dst_ext, 8);
	cursor += 8;
	memcpy(cursor, src_ext, 8);
	cursor += 8;
	*cursor++ = ZB_CMD_ASSOC_RSP;
	cursor = put16(cursor, short_addr);
	*cursor++ = status;
	return (size_t)(cursor - out);
}

size_t zb_mac_build_data_req(uint8_t *out, uint8_t seq, uint16_t pan, uint16_t dst_short,
			     const uint8_t *src_ext, const uint16_t *src_short)
{
	uint8_t *cursor = put_fcf(out, ZB_FT_CMD, false, true, true, ZB_ADDR_SHORT,
			     src_short != NULL ? ZB_ADDR_SHORT : ZB_ADDR_EXT);

	*cursor++ = seq;
	cursor = put16(cursor, pan);
	cursor = put16(cursor, dst_short);
	if (src_short != NULL) {
		cursor = put16(cursor, *src_short);
	} else {
		memcpy(cursor, src_ext, 8);
		cursor += 8;
	}
	*cursor++ = ZB_CMD_DATA_REQ;
	return (size_t)(cursor - out);
}

size_t zb_mac_build_data(uint8_t *out, uint8_t seq, uint16_t pan, uint16_t dst_short,
			 uint16_t src_short, bool ack_request, const uint8_t *payload, size_t plen)
{
	uint8_t *cursor = put_fcf(out, ZB_FT_DATA, false, ack_request, true, ZB_ADDR_SHORT, ZB_ADDR_SHORT);

	*cursor++ = seq;
	cursor = put16(cursor, pan);
	cursor = put16(cursor, dst_short);
	cursor = put16(cursor, src_short);
	memcpy(cursor, payload, plen);
	return (size_t)(cursor - out) + plen;
}

size_t zb_mac_build_empty_data(uint8_t *out, uint8_t seq, uint16_t pan, const uint16_t *dst_short,
			       const uint8_t *dst_ext, uint16_t src_short)
{
	uint8_t *cursor = put_fcf(out, ZB_FT_DATA, false, true, true,
			     dst_short != NULL ? ZB_ADDR_SHORT : ZB_ADDR_EXT, ZB_ADDR_SHORT);

	*cursor++ = seq;
	cursor = put16(cursor, pan);
	if (dst_short != NULL) {
		cursor = put16(cursor, *dst_short);
	} else {
		memcpy(cursor, dst_ext, 8);
		cursor += 8;
	}
	cursor = put16(cursor, src_short);
	return (size_t)(cursor - out);
}
