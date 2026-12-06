/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * NWK, APS and security frames: see include/zigbee/zb_frame.h.
 */
#include <errno.h>
#include <string.h>

#include <zigbee/mt.h>
#include <zigbee/zb_frame.h>

/* Security level 5: encryption and a 4 byte MIC. */
#define SEC_LEVEL      5U
#define SEC_CTL_EXT_NONCE 0x20U

int zb_nwk_parse(const uint8_t *frame, size_t frame_len, struct zb_nwk_hdr *hdr)
{
	size_t offset = 8;

	if (frame_len < 8U) {
		return -EINVAL;
	}
	memset(hdr, 0, sizeof(*hdr));
	hdr->type = frame[0] & 3U;
	hdr->proto_ver = (frame[0] >> 2) & 15U;
	hdr->discover = frame[0] >> 6;
	hdr->multicast = (frame[1] & 0x01U) != 0U;
	hdr->security = (frame[1] & 0x02U) != 0U;
	hdr->src_route = (frame[1] & 0x04U) != 0U;
	hdr->has_ext_dst = (frame[1] & 0x08U) != 0U;
	hdr->has_ext_src = (frame[1] & 0x10U) != 0U;
	hdr->dst = mt_get_u16(&frame[2]);
	hdr->src = mt_get_u16(&frame[4]);
	hdr->radius = frame[6];
	hdr->seq = frame[7];
	if (hdr->has_ext_dst) {
		if (frame_len < offset + 8U) {
			return -EINVAL;
		}
		memcpy(hdr->ext_dst, &frame[offset], 8);
		offset += 8;
	}
	if (hdr->has_ext_src) {
		if (frame_len < offset + 8U) {
			return -EINVAL;
		}
		memcpy(hdr->ext_src, &frame[offset], 8);
		offset += 8;
	}
	if (hdr->multicast) {
		if (frame_len < offset + 1U) {
			return -EINVAL;
		}
		offset += 1;
	}
	if (hdr->src_route) {
		/* relay count, relay index, relay list */
		if (frame_len < offset + 2U || frame_len < offset + 2U + 2U * frame[offset]) {
			return -EINVAL;
		}
		offset += 2U + 2U * frame[offset];
	}
	hdr->len = (uint8_t)offset;
	return 0;
}

size_t zb_nwk_build(const struct zb_nwk_hdr *hdr, uint8_t *out)
{
	size_t offset = 8;

	out[0] = (uint8_t)((hdr->type & 3U) | ((hdr->proto_ver & 15U) << 2) | ((hdr->discover & 3U) << 6));
	out[1] = (uint8_t)((hdr->multicast ? 0x01U : 0U) | (hdr->security ? 0x02U : 0U) |
			   (hdr->has_ext_dst ? 0x08U : 0U) | (hdr->has_ext_src ? 0x10U : 0U));
	mt_put_u16(&out[2], hdr->dst);
	mt_put_u16(&out[4], hdr->src);
	out[6] = hdr->radius;
	out[7] = hdr->seq;
	if (hdr->has_ext_dst) {
		memcpy(&out[offset], hdr->ext_dst, 8);
		offset += 8;
	}
	if (hdr->has_ext_src) {
		memcpy(&out[offset], hdr->ext_src, 8);
		offset += 8;
	}
	return offset;
}

int zb_aps_parse(const uint8_t *frame, size_t frame_len, struct zb_aps_hdr *hdr)
{
	size_t offset = 1;

	if (frame_len < 2U) {
		return -EINVAL;
	}
	memset(hdr, 0, sizeof(*hdr));
	hdr->type = frame[0] & 3U;
	hdr->delivery = (frame[0] >> 2) & 3U;
	hdr->ack_format = (frame[0] & 0x10U) != 0U;
	hdr->security = (frame[0] & 0x20U) != 0U;
	hdr->ack_req = (frame[0] & 0x40U) != 0U;
	hdr->ext_hdr = (frame[0] & 0x80U) != 0U;
	if (hdr->type == ZB_APS_DATA || (hdr->type == ZB_APS_ACK && !hdr->ack_format)) {
		bool dst = hdr->type == ZB_APS_ACK || hdr->delivery == ZB_APS_UNICAST ||
			   hdr->delivery == ZB_APS_BROADCAST;

		if (dst) {
			if (frame_len < offset + 1U) {
				return -EINVAL;
			}
			hdr->dst_ep = frame[offset++];
		}
		if (hdr->type == ZB_APS_DATA && hdr->delivery == ZB_APS_GROUP) {
			if (frame_len < offset + 2U) {
				return -EINVAL;
			}
			hdr->group = mt_get_u16(&frame[offset]);
			offset += 2;
		}
		if (frame_len < offset + 5U) {
			return -EINVAL;
		}
		hdr->cluster = mt_get_u16(&frame[offset]);
		hdr->profile = mt_get_u16(&frame[offset + 2]);
		hdr->src_ep = frame[offset + 4];
		offset += 5;
	}
	if (frame_len < offset + 1U) {
		return -EINVAL;
	}
	hdr->counter = frame[offset++];
	if (hdr->ext_hdr && (hdr->type == ZB_APS_DATA || hdr->type == ZB_APS_ACK)) {
		/* Fragmentation: not supported, the byte is skipped. */
		if (frame_len < offset + 1U) {
			return -EINVAL;
		}
		offset += 1;
	}
	hdr->len = (uint8_t)offset;
	return 0;
}

size_t zb_aps_build(const struct zb_aps_hdr *hdr, uint8_t *out)
{
	size_t offset = 1;

	out[0] = (uint8_t)((hdr->type & 3U) | ((hdr->delivery & 3U) << 2) | (hdr->ack_format ? 0x10U : 0U) |
			   (hdr->security ? 0x20U : 0U) | (hdr->ack_req ? 0x40U : 0U));
	if (hdr->type == ZB_APS_DATA || (hdr->type == ZB_APS_ACK && !hdr->ack_format)) {
		if (hdr->type == ZB_APS_ACK || hdr->delivery == ZB_APS_UNICAST ||
		    hdr->delivery == ZB_APS_BROADCAST) {
			out[offset++] = hdr->dst_ep;
		}
		if (hdr->type == ZB_APS_DATA && hdr->delivery == ZB_APS_GROUP) {
			mt_put_u16(&out[offset], hdr->group);
			offset += 2;
		}
		mt_put_u16(&out[offset], hdr->cluster);
		mt_put_u16(&out[offset + 2], hdr->profile);
		out[offset + 4] = hdr->src_ep;
		offset += 5;
	}
	out[offset++] = hdr->counter;
	return offset;
}

/* ------------------------------------------------------------------------------------------ */
/* Security */

/* Nonce: source address, frame counter, security control with the real level. */
static void make_nonce(uint8_t nonce[ZB_NONCE_LEN], const uint8_t src[8], uint32_t counter,
		       uint8_t ctl)
{
	memcpy(nonce, src, 8);
	mt_put_u32(&nonce[8], counter);
	nonce[12] = (uint8_t)(ctl | SEC_LEVEL);
}

size_t zb_sec_protect(uint8_t *buf, size_t cap, size_t hdr_len, size_t plen,
		      const uint8_t key[ZB_KEY_LEN], uint8_t key_id, uint8_t key_seq,
		      uint32_t counter, const uint8_t src[8])
{
	uint8_t ctl = (uint8_t)((key_id << 3) | SEC_CTL_EXT_NONCE);
	size_t alen = 1U + 4U + 8U + (key_id == ZB_KEYID_NETWORK ? 1U : 0U);
	uint8_t aad[64], nonce[ZB_NONCE_LEN], *aux = &buf[hdr_len];

	if (hdr_len + alen + plen + ZB_MIC_LEN > cap || hdr_len + alen > sizeof(aad)) {
		return 0;
	}
	memmove(&buf[hdr_len + alen], &buf[hdr_len], plen);
	aux[0] = ctl; /* level 0 on air */
	mt_put_u32(&aux[1], counter);
	memcpy(&aux[5], src, 8);
	if (key_id == ZB_KEYID_NETWORK) {
		aux[13] = key_seq;
	}
	make_nonce(nonce, src, counter, ctl);
	memcpy(aad, buf, hdr_len + alen);
	aad[hdr_len] = (uint8_t)(ctl | SEC_LEVEL);
	zb_ccm_encrypt(key, nonce, aad, hdr_len + alen, &buf[hdr_len + alen], plen,
		       &buf[hdr_len + alen + plen]);
	return hdr_len + alen + plen + ZB_MIC_LEN;
}

int zb_sec_parse(const uint8_t *frame, size_t frame_len, size_t hdr_len, struct zb_sec_hdr *sec_hdr)
{
	const uint8_t *aux_hdr = &frame[hdr_len];
	size_t alen;

	if (frame_len < hdr_len + 1U) {
		return -EINVAL;
	}
	memset(sec_hdr, 0, sizeof(*sec_hdr));
	if ((aux_hdr[0] & SEC_CTL_EXT_NONCE) == 0U) {
		return -EINVAL; /* every Zigbee PRO frame carries the sender's address */
	}
	sec_hdr->key_id = (aux_hdr[0] >> 3) & 3U;
	alen = 1U + 4U + 8U + (sec_hdr->key_id == ZB_KEYID_NETWORK ? 1U : 0U);
	if (frame_len < hdr_len + alen + ZB_MIC_LEN) {
		return -EINVAL;
	}
	sec_hdr->counter = mt_get_u32(&aux_hdr[1]);
	memcpy(sec_hdr->src, &aux_hdr[5], 8);
	sec_hdr->key_seq = sec_hdr->key_id == ZB_KEYID_NETWORK ? aux_hdr[13] : 0U;
	sec_hdr->len = (uint8_t)alen;
	return 0;
}

int zb_sec_open(uint8_t *buf, size_t frame_len, size_t hdr_len, const uint8_t key[ZB_KEY_LEN],
		const struct zb_sec_hdr *sec_hdr, size_t *plen)
{
	uint8_t ctl = (uint8_t)((sec_hdr->key_id << 3) | SEC_CTL_EXT_NONCE);
	size_t off = hdr_len + sec_hdr->len, len;
	uint8_t aad[64], nonce[ZB_NONCE_LEN];

	if (frame_len < off + ZB_MIC_LEN || off > sizeof(aad)) {
		return -EINVAL;
	}
	len = frame_len - off - ZB_MIC_LEN;
	make_nonce(nonce, sec_hdr->src, sec_hdr->counter, ctl);
	memcpy(aad, buf, off);
	aad[hdr_len] = (uint8_t)(ctl | SEC_LEVEL);
	if (zb_ccm_decrypt(key, nonce, aad, off, &buf[off], len, &buf[off + len]) != 0) {
		return -EBADMSG;
	}
	*plen = len;
	return 0;
}

size_t zb_aps_transport_key_payload(uint8_t *out, const uint8_t key[ZB_KEY_LEN], uint8_t key_seq,
				    const uint8_t dst[8], const uint8_t src[8])
{
	out[0] = ZB_APSC_TRANSPORT_KEY;
	out[1] = 0x01; /* standard network key */
	memcpy(&out[2], key, ZB_KEY_LEN);
	out[18] = key_seq;
	memcpy(&out[19], dst, 8);
	memcpy(&out[27], src, 8);
	return 35;
}
