/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <string.h>

#include "netframe.h"

#define BE_HOST (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)

static inline void put16(uint8_t *bytes, uint16_t value)
{
	bytes[0] = (uint8_t)(value >> 8);
	bytes[1] = (uint8_t)value;
}

/*
 * Words are loaded as the CPU has them. On a little endian CPU that sums the bytes swapped, which
 * one's complement arithmetic carries through to the end: nf_fold() swaps back.
 */
uint64_t nf_sum(const void *data, size_t len, uint64_t acc)
{
	const uint8_t *bytes = data;

	if (((uintptr_t)bytes & 3U) == 0U) {
		const uint32_t *word = (const uint32_t *)__builtin_assume_aligned(bytes, 4);
		size_t count = len / 4U;

		for (size_t k = 0; k < count; k++) {
			acc += word[k];
		}
		bytes += count * 4U;
		len -= count * 4U;
	}
	while (len >= 2U) {
		uint16_t hash;

		memcpy(&hash, bytes, 2);
		acc += hash;
		bytes += 2;
		len -= 2U;
	}
	if (len != 0U) {
		uint16_t hash = 0;

		memcpy(&hash, bytes, 1);
		acc += hash;
	}
	return acc;
}

uint16_t nf_fold(uint64_t acc)
{
	uint32_t sum;

	acc = (acc & 0xffffffffULL) + (acc >> 32);
	acc = (acc & 0xffffffffULL) + (acc >> 32);
	sum = (uint32_t)acc;
	sum = (sum & 0xffffU) + (sum >> 16);
	sum = (sum & 0xffffU) + (sum >> 16);
	if (!BE_HOST) {
		sum = ((sum & 0xffU) << 8) | (sum >> 8);
	}
	return (uint16_t)~sum;
}

void nf_tmpl_init(struct nf_tmpl *tmpl, bool ipv6, const uint8_t dmac[6], const uint8_t smac[6],
		  const uint8_t *saddr, const uint8_t *daddr, uint16_t sport, uint16_t dport)
{
	uint8_t *ip_header, *udp;
	size_t address_bytes = ipv6 ? 16U : 4U;

	memset(tmpl, 0, sizeof(*tmpl));
	tmpl->v6 = ipv6;
	memcpy(tmpl->b, dmac, 6);
	memcpy(tmpl->b + 6, smac, 6);
	put16(tmpl->b + 12, ipv6 ? 0x86ddU : 0x0800U);
	ip_header = tmpl->b + NF_ETH_LEN;
	if (ipv6) {
		ip_header[0] = 0x60;
		ip_header[6] = 17; /* next header: UDP */
		ip_header[7] = 64; /* hop limit */
		memcpy(ip_header + 8, saddr, 16);
		memcpy(ip_header + 24, daddr, 16);
		udp = ip_header + 40;
		tmpl->psum = nf_sum(saddr, 16, 0);
		tmpl->psum = nf_sum(daddr, 16, tmpl->psum);
	} else {
		ip_header[0] = 0x45;
		put16(ip_header + 6, 0x4000); /* don't fragment: the packets fit the MTU */
		ip_header[8] = 64;
		ip_header[9] = 17;
		memcpy(ip_header + 12, saddr, 4);
		memcpy(ip_header + 16, daddr, 4);
		udp = ip_header + 20;
	}
	(void)address_bytes;
	put16(udp, sport);
	put16(udp + 2, dport);
	tmpl->len = (uint8_t)(udp + NF_UDP_LEN - tmpl->b);
}

void nf_seal(struct nf_tmpl *tmpl, uint8_t *hdr, size_t vrt_hdr, const uint8_t *body,
	     size_t body_len)
{
	nf_seal2(tmpl, hdr, vrt_hdr, body, body_len, 0, 0);
}

void nf_seal2(struct nf_tmpl *tmpl, uint8_t *hdr, size_t vrt_hdr, const uint8_t *body,
	      size_t body_len, uint64_t pre_sum, size_t pre_len)
{
	uint8_t *ip_header = hdr + NF_ETH_LEN;
	size_t udp_len = NF_UDP_LEN + vrt_hdr + body_len;

	if (tmpl->v6 && tmpl->zero_csum) {
		uint8_t *udp = ip_header + 40;

		put16(ip_header + 4, (uint16_t)udp_len);
		put16(udp + 4, (uint16_t)udp_len);
		put16(udp + 6, 0);
	} else if (tmpl->v6) {
		uint8_t *udp = ip_header + 40;
		uint64_t acc;
		uint8_t pseudo[8];
		uint16_t carry;

		put16(ip_header + 4, (uint16_t)udp_len);
		put16(udp + 4, (uint16_t)udp_len);
		put16(udp + 6, 0);
		/* length (32 bit) and next header, as the pseudo header has them */
		pseudo[0] = 0;
		pseudo[1] = 0;
		put16(pseudo + 2, (uint16_t)udp_len);
		pseudo[4] = 0;
		pseudo[5] = 0;
		pseudo[6] = 0;
		pseudo[7] = 17;
		acc = nf_sum(pseudo, 8, tmpl->psum);
		acc = nf_sum(udp, NF_UDP_LEN + vrt_hdr, acc);
		acc += pre_sum;
		acc = nf_sum(body + pre_len, body_len - pre_len, acc);
		carry = nf_fold(acc);
		put16(udp + 6, carry == 0U ? 0xffffU : carry);
	} else {
		uint8_t *udp = ip_header + 20;

		put16(ip_header + 2, (uint16_t)(20U + udp_len));
		tmpl->id++;
		put16(ip_header + 4, tmpl->id);
		put16(ip_header + 10, 0);
		put16(ip_header + 10, nf_fold(nf_sum(ip_header, 20, 0)));
		put16(udp + 4, (uint16_t)udp_len);
		put16(udp + 6, 0);
	}
}
