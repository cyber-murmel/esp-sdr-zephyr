/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * BLE packet finder on the symbol stream and the promiscuous mode helpers, see ubt_le.h.
 *
 * The finder keeps the last 32 symbols in a shift register, newest in bit 0, so the first
 * transmitted bit of the access address ends in bit 31 and the correlator target is the
 * bit reversed AA. After a hit the same register yields the bytes: the low 8 bits of it at a
 * byte boundary are the byte's bits in reverse (bit 0 of the byte is the oldest symbol).
 * The AA correlator keeps running while a packet is collected, so a packet that was started
 * by a false hit or whose length field is corrupted never hides the next one.
 *
 * The logic is ported from the Project Ubertooth firmware (bluetooth_rxtx.c, Copyright
 * 2010-2013 Michael Ossmann and 2011-2013 Dominic Spill; le_phy.c, Copyright 2017 Mike Ryan),
 * released under the GPL version 2 or later.
 */

#include <string.h>

#include "ubt_attr.h"
#include "ubt_le.h"
#include "bluetooth_le.h"

enum {
	ST_HUNT = 0,
	ST_COLLECT = 1,
};

/*
 * Symbols to shift in untested after a reset or gap: the register is valid from the 32nd
 * symbol on (the promiscuous scanner needs the 32 AA and 16 header symbols).
 */
#define WARM_AA      31U
#define WARM_PROMISC 47U

/* Gap scan: compare timestamps this many symbols apart first. */
#define GAP_STRIDE 16U

#define LE_BASECLK 12500U /* 1.25 ms in 100 ns units */

/* The whitening sequence (127 bits, upstream's whitening[]) twice, packed LSB first. */
static const uint8_t wseq[18] ESP_SDR_DATA(TABLE, wseq) = {
	0xaf, 0x42, 0x7b, 0x4e, 0xcd, 0x60, 0xeb, 0x62, 0x22,
	0x90, 0x2c, 0xef, 0xf0, 0xc7, 0x8d, 0xd2, 0x57, 0xa1,
};

/* Bit reversed bytes (Bit Twiddling Hacks). */
#define R2(n) n, n + 2 * 64, n + 1 * 64, n + 3 * 64
#define R4(n) R2(n), R2(n + 2 * 16), R2(n + 1 * 16), R2(n + 3 * 16)
#define R6(n) R4(n), R4(n + 2 * 4), R4(n + 1 * 4), R4(n + 3 * 4)
static const uint8_t rev8[256] ESP_SDR_DATA(TABLE, rev8) = {R6(0), R6(2), R6(1), R6(3)};

/* The 8 whitening bits starting at sequence position p (0..126), bit 0 first on air. */
static inline uint8_t wmask(unsigned int position)
{
	unsigned int q = position >> 3;

	return (uint8_t)(((wseq[q] | ((unsigned int)wseq[q + 1U] << 8)) >> (position & 7U)) & 0xffU);
}

static inline uint8_t wnext(unsigned int position)
{
	position += 8U;
	return (uint8_t)(position >= 127U ? position - 127U : position);
}

static int8_t default_rssi(uint8_t pwr)
{
	return (int8_t)((int)(pwr >> 1) - 46);
}

static uint32_t default_clk(void *ctx, uint32_t ticks)
{
	(void)ctx;
	return (uint32_t)(((uint64_t)ticks * 5U / 2U) % UBT_CLK100NS_WRAP);
}

static uint32_t le_clk(const struct ubt_le *ble, uint32_t ticks)
{
	return ble->clk != NULL ? ble->clk(ble->ctx, ticks) : default_clk(NULL, ticks);
}

static int8_t le_rssi(const struct ubt_le *ble, uint32_t pwr)
{
	return ble->rssi != NULL ? ble->rssi((uint8_t)pwr) : default_rssi((uint8_t)pwr);
}

/* ---- helpers and configuration ---- */

unsigned int ubt_le_chan_idx(unsigned int mhz)
{
	if (mhz < 2402U || mhz > 2480U || (mhz & 1U) != 0U) {
		return 40U;
	}
	return btle_channel_index((uint16_t)mhz);
}

bool ubt_le_aa_valid(uint32_t access_addr)
{
	uint32_t diff_bits = (access_addr ^ (access_addr >> 1)) & 0x7fffffffU; /* bit k set: symbols k and k + 1 differ */
	uint32_t low_byte = access_addr & 0xffU;
	unsigned int k;

	if (access_addr == UBT_LE_ADV_AA || ubt_popcount32(access_addr ^ UBT_LE_ADV_AA) == 1U) {
		return false;
	}
	if (low_byte == ((access_addr >> 8) & 0xffU) && low_byte == ((access_addr >> 16) & 0xffU) && low_byte == (access_addr >> 24)) {
		return false;
	}
	if (ubt_popcount32(diff_bits) > 24U || ubt_popcount32((diff_bits >> 26) & 0x1fU) < 2U) {
		return false;
	}
	for (k = 0; k + 6U <= 30U; k++) {
		if (((diff_bits >> k) & 0x3fU) == 0U) { /* seven equal symbols in a row */
			return false;
		}
	}
	return true;
}

void ubt_le_reset(struct ubt_le *ble)
{
	ble->state = ST_HUNT;
	ble->warm = WARM_AA;
	ble->nb = 0;
	ble->sr = 0;
	ble->have_t = false;
}

void ubt_le_set_aa(struct ubt_le *ble, uint32_t access_addr)
{
	ble->aa = access_addr;
	ble->aa_rev = ubt_rev32(access_addr);
	ubt_le_reset(ble);
}

void ubt_le_set_crc_init(struct ubt_le *ble, uint32_t crc_init)
{
	ble->crc_init = crc_init & 0xffffffU;
	ble->crc_state0 = ubt_rev24(crc_init);
}

void ubt_le_set_crc_verify(struct ubt_le *ble, bool enable)
{
	ble->crc_verify = enable;
}

int ubt_le_set_tolerance(struct ubt_le *ble, unsigned int errors)
{
	if (errors > UBT_LE_MAX_TOLERANCE) {
		return -1;
	}
	ble->tolerance = (uint8_t)errors;
	return 0;
}

void ubt_le_set_max_len(struct ubt_le *ble, uint8_t adv, uint8_t data)
{
	ble->max_len_adv = adv;
	ble->max_len_data = data;
}

void ubt_le_set_start_back(struct ubt_le *ble, int samples)
{
	ble->start_back = (int16_t)samples;
}

int ubt_le_set_target(struct ubt_le *ble, const uint8_t mac[6], unsigned int mask_bits)
{
	unsigned int i, left = mask_bits;

	if (mask_bits > 48U) {
		return -1;
	}
	memset(ble->target, 0, sizeof(ble->target));
	memset(ble->target_mask, 0, sizeof(ble->target_mask));
	ble->target_set = mask_bits != 0U;
	if (mask_bits == 0U) {
		return 0;
	}
	/* Sent most significant octet first, on air least significant first. */
	for (i = 0; i < 6U; i++) {
		unsigned int take = left >= 8U ? 8U : left;

		ble->target_mask[5U - i] = (uint8_t)(0xffU << (8U - take));
		ble->target[5U - i] = mac[i] & ble->target_mask[5U - i];
		left -= take;
	}
	return 0;
}

void ubt_le_set_target_raw(struct ubt_le *ble, bool set, const uint8_t addr[6],
			   const uint8_t mask[6])
{
	unsigned int i;

	ble->target_set = set;
	for (i = 0; i < 6U; i++) {
		ble->target_mask[i] = set ? mask[i] : 0U;
		ble->target[i] = set ? (uint8_t)(addr[i] & mask[i]) : 0U;
	}
}

int ubt_le_set_channel(struct ubt_le *ble, uint16_t mhz)
{
	unsigned int idx = ubt_le_chan_idx(mhz);

	if (idx >= 40U) {
		return -1;
	}
	ble->mhz = mhz;
	ble->chan_idx = (uint8_t)idx;
	ble->w0 = whitening_index[idx];
	ubt_le_reset(ble);
	return 0;
}

void ubt_le_init(struct ubt_le *ble, ubt_le_emit_fn emit, ubt_le_clk_fn clk, ubt_le_rssi_fn rssi,
		 void *ctx)
{
	memset(ble, 0, sizeof(*ble));
	ble->emit = emit;
	ble->clk = clk;
	ble->rssi = rssi;
	ble->ctx = ctx;
	ble->max_len_adv = UBT_LE_MAX_LEN_ADV;
	ble->max_len_data = UBT_LE_MAX_LEN_DATA;
	ble->start_back = UBT_LE_START_BACK;
	ubt_le_set_crc_init(ble, UBT_LE_ADV_CRC_INIT);
	ubt_le_set_channel(ble, 2402);
	ubt_le_set_aa(ble, UBT_LE_ADV_AA);
}

/* ---- hunting: the per-symbol hot loop ---- */

static inline __attribute__((always_inline)) bool near_aa(uint32_t diff, const unsigned int tol)
{
	uint32_t rest;

	if (tol == 0U) {
		return diff == 0U;
	}
	rest = diff & (diff - 1U); /* clears the lowest set bit */
	if (tol == 1U) {
		return rest == 0U;
	}
	return (rest & (rest - 1U)) == 0U;
}

/*
 * Shift symbols in until the register is within tol bit errors of the AA. Returns the index
 * of the symbol that completed the match, or n. The register is written back either way.
 */
static inline __attribute__((always_inline)) size_t hunt_t(struct ubt_le *ble,
							   const struct gfsk_sym *syms, size_t count,
							   const unsigned int tol)
{
	uint32_t shift_reg = ble->sr;
	const uint32_t tgt = ble->aa_rev;
	const struct gfsk_sym *cursor = syms, *end = syms + count;

	for (; cursor != end; cursor++) {
		shift_reg = (shift_reg << 1) + cursor->bit;
		if (near_aa(shift_reg ^ tgt, tol)) {
			break;
		}
	}
	ble->sr = shift_reg;
	return (size_t)(cursor - syms);
}

/* Only tolerance 0 is hot: the app never sets another (the unit tests do); 1 and 2 stay in flash. */
UBT_HOT(SAMPLE, hunt0)
static size_t hunt0(struct ubt_le *ble, const struct gfsk_sym *syms, size_t count)
{
	return hunt_t(ble, syms, count, 0U);
}

static size_t hunt1(struct ubt_le *ble, const struct gfsk_sym *syms, size_t count)
{
	return hunt_t(ble, syms, count, 1U);
}

static size_t hunt2(struct ubt_le *ble, const struct gfsk_sym *syms, size_t count)
{
	return hunt_t(ble, syms, count, 2U);
}

/* ---- collecting a packet ---- */

static void begin_packet(struct ubt_le *ble, uint32_t t_hit)
{
	usb_pkt_rx *p = &ble->pkt;

	ble->stats.hits++;
	ble->aa_rx = ubt_rev32(ble->sr);
	ble->t_hit = t_hit;
	memset(p, 0, sizeof(*p));
	p->pkt_type = LE_PACKET;
	p->channel = (uint8_t)(ble->mhz - 2402U);
	p->data[0] = (uint8_t)ble->aa;
	p->data[1] = (uint8_t)(ble->aa >> 8);
	p->data[2] = (uint8_t)(ble->aa >> 16);
	p->data[3] = (uint8_t)(ble->aa >> 24);
	ble->state = ST_COLLECT;
	ble->nb = 0;
	ble->bsum = 0;
	ble->idx = 0;
	ble->pdu_end = 2;
	ble->crc = ble->crc_state0;
	ble->crc_rx = 0;
	ble->wpos = ble->w0;
	ble->pmin = UINT32_MAX;
	ble->pmax = 0;
	ble->ptotal = 0;
	ble->nbytes = 0;
}

static bool addr_match(const struct ubt_le *ble, const uint8_t *addr)
{
	unsigned int i;

	for (i = 0; i < 6U; i++) {
		if ((addr[i] & ble->target_mask[i]) != ble->target[i]) {
			return false;
		}
	}
	return true;
}

/* filter_match() of le_phy.c: advertising PDUs by address, data channel packets always pass. */
static bool target_match(const struct ubt_le *ble, unsigned int pdu_len)
{
	const uint8_t *data = ble->pkt.data;

	if (!ble->target_set || ble->chan_idx < 37U) {
		return true;
	}
	switch (data[4] & 0x0fU) {
	case 0x00: /* ADV_IND */
	case 0x02: /* ADV_NONCONN_IND */
	case 0x04: /* SCAN_RSP */
	case 0x06: /* ADV_SCAN_IND */
		return pdu_len >= 2U + 6U && addr_match(ble, &data[6]);
	case 0x01: /* ADV_DIRECT_IND */
	case 0x03: /* SCAN_REQ */
	case 0x05: /* CONNECT_REQ */
		return pdu_len >= 2U + 6U + 6U && (addr_match(ble, &data[6]) || addr_match(ble, &data[12]));
	default:
		return false;
	}
}

static void finish_packet(struct ubt_le *ble)
{
	usb_pkt_rx *p = &ble->pkt;
	bool crc_ok = ble->crc_rx == ble->crc;
	unsigned int pdu_len = ble->pdu_end;

	ble->state = ST_HUNT;
	ble->stats.packets++;
	if (ble->pmax >= UBT_LE_PWR_LOUD) {
		ble->stats.loud++;
		if (ble->pmax >= UBT_LE_PWR_CLIP) {
			ble->stats.clipped++;
		}
	}
	if (!crc_ok) {
		ble->stats.crc_bad++;
		if (ble->crc_verify) {
			return;
		}
	}
	if (!target_match(ble, pdu_len)) {
		ble->stats.filtered++;
		return;
	}
	if (pdu_len + 3U > UBT_LE_USB_BODY) {
		ble->stats.truncated++;
	}
	ble->info.t_start = ble->t_hit - (uint32_t)(int32_t)ble->start_back;
	ble->info.t_hit = ble->t_hit;
	ble->info.aa_rx = ble->aa_rx;
	ble->info.pdu_len = (uint16_t)pdu_len;
	ble->info.crc_ok = crc_ok;
	p->clk100ns = le_clk(ble, ble->info.t_start);
	p->rssi_max = le_rssi(ble, ble->pmax);
	p->rssi_min = le_rssi(ble, ble->pmin);
	p->rssi_avg = le_rssi(ble, ble->ptotal / ble->nbytes);
	ble->stats.emitted++;
	if (ble->emit != NULL) {
		ble->emit(ble->ctx, p);
	}
}

/* One more byte (raw, as received) of the packet; true when the packet is over. */
UBT_HOT(SAMPLE, byte_done)
static bool byte_done(struct ubt_le *ble, uint8_t raw, uint32_t bsum)
{
	uint8_t byte = raw ^ wmask(ble->wpos);
	uint32_t idx = ble->idx;
	uint32_t avg_power = bsum >> 3;

	ble->wpos = wnext(ble->wpos);
	ble->ptotal += avg_power;
	ble->nbytes++;
	if (avg_power < ble->pmin) {
		ble->pmin = avg_power;
	}
	if (avg_power > ble->pmax) {
		ble->pmax = avg_power;
	}
	if (idx < ble->pdu_end) {
		/* one byte at a time: the CRC table is private to the upstream file */
		ble->crc = btle_crcgen_lut(ble->crc, &byte, 1);
		if (idx == 1U) {
			unsigned int limit =
				ble->chan_idx >= 37U ? ble->max_len_adv : ble->max_len_data;

			if (byte > limit) {
				ble->stats.len_rejected++;
				ble->state = ST_HUNT;
				return true;
			}
			ble->pdu_end = 2U + byte;
		}
	} else {
		ble->crc_rx |= (uint32_t)byte << (8U * (idx - ble->pdu_end));
	}
	if (idx < UBT_LE_USB_BODY) {
		ble->pkt.data[4U + idx] = byte;
	}
	ble->idx = (uint16_t)(idx + 1U);
	if (ble->idx == ble->pdu_end + 3U) {
		finish_packet(ble);
		return true;
	}
	return false;
}

/*
 * Shift eight symbols in, summing their power. Returns how many were taken up to and including a
 * correlator hit, or 0 if there was none.
 */
static inline __attribute__((always_inline)) unsigned int scan_eight(uint32_t *shift_reg, uint32_t *power_sum,
					     const struct gfsk_sym *syms, const uint32_t tgt,
					     const unsigned int tol)
{
	uint32_t sreg = *shift_reg;
	uint32_t sum = 0;
	unsigned int k;

	for (k = 0; k < 8U; k++) {
		sreg = (sreg << 1) + syms[k].bit;
		sum += syms[k].pwr;
		if (near_aa(sreg ^ tgt, tol)) {
			*shift_reg = sreg;
			return k + 1U;
		}
	}
	*shift_reg = sreg;
	*power_sum = sum;
	return 0;
}

/* The eighth single symbol of a byte is in: hand the byte on. Returns byte_done()'s answer. */
static inline __attribute__((always_inline)) bool bit_byte_done(struct ubt_le *ble, uint32_t shift_reg)
{
	uint32_t byte_power_sum = ble->bsum;

	ble->nb = 0;
	ble->bsum = 0;
	ble->sr = shift_reg;
	return byte_done(ble, rev8[shift_reg & 0xffU], byte_power_sum);
}

/*
 * Consume symbols of the packet in progress; returns how many. Eight symbols at a time when
 * aligned to a byte, one by one across chunk boundaries. A correlator hit inside the packet
 * starts a new one from that symbol.
 */
static inline __attribute__((always_inline)) size_t collect_t(struct ubt_le *ble,
							      const struct gfsk_sym *syms, size_t count,
							      const unsigned int tol)
{
	uint32_t shift_reg = ble->sr;
	const uint32_t tgt = ble->aa_rev;
	size_t i = 0;

	while (i < count) {
		if (ble->nb == 0U && count - i >= 8U) {
			uint32_t byte_power_sum = 0;
			unsigned int hit = scan_eight(&shift_reg, &byte_power_sum, syms + i, tgt, tol);

			if (hit != 0U) {
				i += hit;
				goto restart;
			}
			i += 8U;
			ble->sr = shift_reg;
			if (byte_done(ble, rev8[shift_reg & 0xffU], byte_power_sum)) {
				return i;
			}
		} else {
			shift_reg = (shift_reg << 1) + syms[i].bit;
			ble->bsum += syms[i].pwr;
			i++;
			if (near_aa(shift_reg ^ tgt, tol)) {
				goto restart;
			}
			if (++ble->nb == 8U && bit_byte_done(ble, shift_reg)) {
				return i;
			}
		}
		continue;
restart:
		ble->sr = shift_reg;
		ble->stats.restarts++;
		begin_packet(ble, syms[i - 1U].t);
	}
	ble->sr = shift_reg;
	return count;
}

UBT_HOT(SAMPLE, collect0)
static size_t collect0(struct ubt_le *ble, const struct gfsk_sym *syms, size_t count)
{
	return collect_t(ble, syms, count, 0U);
}

static size_t collect1(struct ubt_le *ble, const struct gfsk_sym *syms, size_t count)
{
	return collect_t(ble, syms, count, 1U);
}

static size_t collect2(struct ubt_le *ble, const struct gfsk_sym *syms, size_t count)
{
	return collect_t(ble, syms, count, 2U);
}

/* Shift in the symbols of the warm-up after a gap, which cannot start an AA yet; returns how many. */
static inline __attribute__((always_inline)) size_t warm_up(struct ubt_le *ble, const struct gfsk_sym *syms, size_t avail)
{
	size_t warm_count = avail < ble->warm ? avail : ble->warm;
	uint32_t shift_reg = ble->sr;
	size_t k;

	for (k = 0; k < warm_count; k++) {
		shift_reg = (shift_reg << 1) + syms[k].bit;
	}
	ble->sr = shift_reg;
	ble->warm = (uint8_t)(ble->warm - warm_count);
	return warm_count;
}

/* A segment of the stream without gaps. */
static void run(struct ubt_le *ble, const struct gfsk_sym *syms, size_t count)
{
	size_t i = 0;

	while (i < count) {
		if (ble->state == ST_HUNT) {
			size_t j;

			if (ble->warm != 0U) {
				i += warm_up(ble, syms + i, count - i);
				continue;
			}
			switch (ble->tolerance) {
			case 0:
				j = hunt0(ble, syms + i, count - i);
				break;
			case 1:
				j = hunt1(ble, syms + i, count - i);
				break;
			default:
				j = hunt2(ble, syms + i, count - i);
				break;
			}
			if (j == count - i) {
				return;
			}
			i += j + 1U;
			begin_packet(ble, syms[i - 1U].t);
		} else {
			switch (ble->tolerance) {
			case 0:
				i += collect0(ble, syms + i, count - i);
				break;
			case 1:
				i += collect1(ble, syms + i, count - i);
				break;
			default:
				i += collect2(ble, syms + i, count - i);
				break;
			}
		}
	}
}

/* Index of the first symbol after a gap within GAP_STRIDE symbols from syms[first], or 0. */
static inline __attribute__((always_inline)) size_t gap_in_stride(const struct gfsk_sym *syms, size_t first)
{
	size_t j;

	for (j = first; j < first + GAP_STRIDE; j++) {
		if ((uint32_t)(syms[j + 1U].t - syms[j].t) > UBT_LE_GAP_SAMPLES) {
			return j + 1U;
		}
	}
	return 0;
}

/* Index of the first symbol after a gap in syms[first..count), or count. */
ESP_SDR_CODE(CHUNK, find_gap)
static size_t find_gap(const struct gfsk_sym *syms, size_t i, size_t count)
{
	size_t k = i;

	while (k + GAP_STRIDE < count) {
		if ((uint32_t)(syms[k + GAP_STRIDE].t - syms[k].t) > (GAP_STRIDE - 1U) * 4U + 5U) {
			size_t after = gap_in_stride(syms, k);

			if (after != 0U) {
				return after;
			}
		}
		k += GAP_STRIDE;
	}
	for (; k + 1U < count; k++) {
		if ((uint32_t)(syms[k + 1U].t - syms[k].t) > UBT_LE_GAP_SAMPLES) {
			return k + 1U;
		}
	}
	return count;
}

static void gap_reset(struct ubt_le *ble)
{
	ble->stats.gaps++;
	if (ble->state != ST_HUNT) {
		ble->stats.aborted++;
	}
	ble->state = ST_HUNT;
	ble->warm = WARM_AA;
	ble->nb = 0;
	ble->sr = 0;
}

UBT_HOT(CHUNK, ubt_le_feed)
size_t ubt_le_feed(struct ubt_le *ble, const struct gfsk_sym *syms, size_t count)
{
	size_t i = 0;
	uint32_t before = ble->stats.emitted;

	if (count == 0U) {
		return 0;
	}
	if (ble->have_t && (uint32_t)(syms[0].t - ble->t_last) > UBT_LE_GAP_SAMPLES) {
		gap_reset(ble);
	}
	ble->have_t = true;
	while (i < count) {
		size_t end = find_gap(syms, i, count);

		run(ble, syms + i, end - i);
		i = end;
		if (i < count) {
			gap_reset(ble);
		}
	}
	ble->t_last = syms[count - 1U].t;
	return ble->stats.emitted - before;
}

/* ---- promiscuous mode ---- */

static void pm_message(struct ubt_promisc *promisc, uint8_t kind, uint32_t val, unsigned int nbytes)
{
	usb_pkt_rx m;
	unsigned int i;

	memset(&m, 0, sizeof(m));
	m.pkt_type = LE_PROMISC;
	m.channel = (uint8_t)(promisc->le->mhz - 2402U);
	m.data[0] = kind;
	for (i = 0; i < nbytes; i++) {
		m.data[1U + i] = (uint8_t)(val >> (8U * i));
	}
	promisc->nemit++;
	if (promisc->emit != NULL) {
		promisc->emit(promisc->emit_ctx, &m);
	}
}

static void pm_set_pattern(struct ubt_promisc *promisc)
{
	uint8_t whiten_pos = promisc->le->w0;
	uint8_t mask_first = 0x01U ^ wmask(whiten_pos);
	uint8_t mask_second = wmask(wnext(whiten_pos));

	/* NESN and SN (header bits 2 and 3, window bits 13 and 12) match either value */
	promisc->pat = (uint16_t)(((rev8[mask_first] << 8) | rev8[mask_second]) & 0xcfffU);
}

static void pm_scan_reset(struct ubt_promisc *promisc)
{
	promisc->h0 = 0;
	promisc->h1 = 0;
	promisc->warm = WARM_PROMISC;
	promisc->crc_left = 0;
	promisc->have_t = false;
}

void ubt_promisc_start(struct ubt_promisc *promisc, uint16_t mhz)
{
	memset(promisc->cache, 0, sizeof(promisc->cache));
	promisc->phase = UBT_PM_AA;
	promisc->scan_mhz = mhz;
	promisc->want_mhz = 0;
	ubt_le_set_channel(promisc->le, mhz);
	ubt_le_set_aa(promisc->le, UBT_LE_ADV_AA);
	ubt_le_set_crc_verify(promisc->le, false);
	pm_set_pattern(promisc);
	pm_scan_reset(promisc);
	promisc->activity_set = false;
	promisc->crc_agree = 0;
	promisc->prev_valid = false;
	promisc->smallest = UINT64_MAX;
	promisc->est_interval = 0;
	promisc->consec = 0;
	promisc->interval = 0;
	promisc->hop = 0;
}

/* see_aa(): count an AA in the 32 entry cache, evicting the least often seen. Returns its count. */
static uint32_t pm_see_aa(struct ubt_promisc *promisc, uint32_t access_addr)
{
	unsigned int i, kill = 0;
	uint32_t min = UINT32_MAX;

	for (i = 0; i < UBT_PROMISC_AA_SLOTS; i++) {
		if (promisc->cache[i].aa == access_addr && promisc->cache[i].count != 0U) {
			return ++promisc->cache[i].count;
		}
	}
	for (i = 0; i < UBT_PROMISC_AA_SLOTS; i++) {
		if (promisc->cache[i].count < min) {
			min = promisc->cache[i].count;
			kill = i;
		}
	}
	promisc->cache[kill].aa = access_addr;
	promisc->cache[kill].count = 1;
	return 1;
}

/* A candidate (AA, empty PDU header, CRC) is complete: report it and count its AA. */
static bool pm_candidate(struct ubt_promisc *promisc)
{
	struct ubt_le *ble = promisc->le;
	usb_pkt_rx p;
	uint8_t whiten_pos = ble->w0;
	uint32_t crc_bits = promisc->h0 & 0xffffffU;
	uint32_t t_start = promisc->cand_t - 16U * 4U - (uint32_t)(int32_t)ble->start_back;
	unsigned int i;
	uint32_t cnt;

	if (promisc->aa_validate != 0U && !ubt_le_aa_valid(promisc->cand_aa)) {
		return false;
	}
	memset(&p, 0, sizeof(p));
	p.pkt_type = LE_PACKET;
	p.channel = (uint8_t)(ble->mhz - 2402U);
	for (i = 0; i < 4U; i++) {
		p.data[i] = (uint8_t)(promisc->cand_aa >> (8U * i));
	}
	p.data[4] = rev8[promisc->cand_hdr >> 8] ^ wmask(whiten_pos);
	whiten_pos = wnext(whiten_pos);
	p.data[5] = rev8[promisc->cand_hdr & 0xffU] ^ wmask(whiten_pos);
	for (i = 0; i < 3U; i++) {
		whiten_pos = wnext(whiten_pos);
		p.data[6U + i] = rev8[(crc_bits >> (16U - 8U * i)) & 0xffU] ^ wmask(whiten_pos);
	}
	p.clk100ns = le_clk(ble, t_start);
	p.rssi_max = le_rssi(ble, promisc->pmax);
	p.rssi_min = le_rssi(ble, promisc->pmin);
	p.rssi_avg = le_rssi(ble, promisc->psum / 24U);
	promisc->nemit++;
	if (promisc->emit != NULL) {
		promisc->emit(promisc->emit_ctx, &p);
	}
	cnt = pm_see_aa(promisc, promisc->cand_aa);
	return cnt >= UBT_PROMISC_AA_ADOPT;
}

/*
 * A symbol of the candidate's CRC: track the power; with the last one the candidate is judged.
 * Returns true if its AA has been seen often enough to adopt.
 */
static inline __attribute__((always_inline)) bool pm_crc_symbol(struct ubt_promisc *promisc, uint32_t power, uint32_t hist_first,
					uint32_t hist_second)
{
	promisc->psum += power;
	if (power < promisc->pmin) {
		promisc->pmin = power;
	}
	if (power > promisc->pmax) {
		promisc->pmax = power;
	}
	if (--promisc->crc_left == 0U) {
		promisc->h0 = hist_first;
		if (pm_candidate(promisc)) {
			promisc->h1 = hist_second;
			return true;
		}
	}
	return false;
}

/*
 * Scan the raw stream for whitened empty data PDUs. Returns the symbols used: all of them, or
 * up to the one that completed a candidate whose AA has been seen often enough (*adopted).
 */
static size_t pm_scan(struct ubt_promisc *promisc, const struct gfsk_sym *syms, size_t count, bool *adopted)
{
	uint32_t hist_first = promisc->h0, hist_second = promisc->h1;
	size_t i;

	for (i = 0; i < count; i++) {
		hist_second = (hist_second << 1) | (hist_first >> 31);
		hist_first = (hist_first << 1) + syms[i].bit;
		if (promisc->warm != 0U) {
			promisc->warm--;
			continue;
		}
		if (promisc->crc_left != 0U) {
			if (pm_crc_symbol(promisc, syms[i].pwr, hist_first, hist_second)) {
				*adopted = true;
				return i + 1U;
			}
			continue;
		}
		if ((hist_first & 0xcfffU) == promisc->pat) {
			/* the 16 bits are a header; the 32 before them, oldest first, are the AA */
			promisc->cand_aa = ubt_rev32((hist_second << 16) | (hist_first >> 16));
			promisc->cand_hdr = (uint16_t)hist_first;
			promisc->cand_t = syms[i].t;
			promisc->crc_left = 24;
			promisc->psum = 0;
			promisc->pmin = UINT32_MAX;
			promisc->pmax = 0;
		}
	}
	promisc->h0 = hist_first;
	promisc->h1 = hist_second;
	return count;
}

ESP_SDR_CODE(EVENT, pm_adopt)
static void pm_adopt(struct ubt_promisc *promisc)
{
	promisc->aa = promisc->cand_aa;
	promisc->phase = UBT_PM_CRC;
	promisc->crc_agree = 0;
	ubt_le_set_channel(promisc->le, promisc->scan_mhz);
	ubt_le_set_aa(promisc->le, promisc->aa);
	ubt_le_set_crc_verify(promisc->le, false);
	pm_message(promisc, UBT_PM_MSG_AA, promisc->aa, 4);
}

void ubt_promisc_start_aa(struct ubt_promisc *promisc, uint16_t mhz, uint32_t access_addr)
{
	ubt_promisc_start(promisc, mhz);
	promisc->cand_aa = access_addr;
	pm_adopt(promisc);
}

ESP_SDR_CODE(EVENT, pm_le_emit)
static void pm_le_emit(void *ctx, const usb_pkt_rx *pkt)
{
	struct ubt_promisc *promisc = ctx;
	uint64_t t100 = promisc->time != NULL ? promisc->time(promisc->time_ctx, promisc->le->info.t_start)
					 : ubt_clk_unwrap(&promisc->unwrap, pkt->clk100ns);

	promisc->nemit++;
	if (promisc->emit != NULL) {
		promisc->emit(promisc->emit_ctx, pkt);
	}
	(void)ubt_promisc_packet(promisc, promisc->le->mhz, t100, pkt);
}

void ubt_promisc_init(struct ubt_promisc *promisc, struct ubt_le *ble, ubt_le_emit_fn emit, void *ctx)
{
	memset(promisc, 0, sizeof(*promisc));
	promisc->le = ble;
	promisc->emit = emit;
	promisc->emit_ctx = ctx;
	promisc->aa_validate = 1;
	ble->emit = pm_le_emit;
	ble->ctx = promisc;
}

void ubt_promisc_set_time(struct ubt_promisc *promisc, ubt_promisc_time_fn time, void *ctx)
{
	promisc->time = time;
	promisc->time_ctx = ctx;
}

ESP_SDR_CODE(CHUNK, ubt_promisc_feed)
size_t ubt_promisc_feed(struct ubt_promisc *promisc, const struct gfsk_sym *syms, size_t count)
{
	size_t i = 0;
	uint32_t before = promisc->nemit;

	if (count == 0U) {
		return 0;
	}
	if (promisc->phase != UBT_PM_AA) {
		if (promisc->phase != UBT_PM_IDLE && promisc->phase != UBT_PM_DONE) {
			(void)ubt_le_feed(promisc->le, syms, count);
		}
		return promisc->nemit - before;
	}
	if (promisc->have_t && (uint32_t)(syms[0].t - promisc->t_last) > UBT_LE_GAP_SAMPLES) {
		pm_scan_reset(promisc);
	}
	promisc->have_t = true;
	while (i < count) {
		size_t end = find_gap(syms, i, count);
		bool adopted = false;
		size_t used = pm_scan(promisc, syms + i, end - i, &adopted);

		if (adopted) { /* an AA was adopted: the rest goes to the finder */
			pm_adopt(promisc);
			i += used;
			(void)ubt_le_feed(promisc->le, syms + i, count - i);
			promisc->t_last = syms[count - 1U].t;
			return promisc->nemit - before;
		}
		i = end;
		if (i < count) {
			pm_scan_reset(promisc);
		}
	}
	promisc->t_last = syms[count - 1U].t;
	return promisc->nemit - before;
}

static uint64_t pm_interval_ticks(const struct ubt_promisc *promisc)
{
	return (uint64_t)promisc->interval * LE_BASECLK;
}

/* An empty data PDU (LLID 1, length 0): run the CRC backwards to CRCInit. */
static inline __attribute__((always_inline)) void pm_packet_crc(struct ubt_promisc *promisc,
								const usb_pkt_rx *pkt)
{
	uint8_t hdr[2] = {pkt->data[4], pkt->data[5]};
	uint32_t crc = ((uint32_t)pkt->data[8] << 16) | ((uint32_t)pkt->data[7] << 8) | pkt->data[6];
	uint32_t init = btle_reverse_crc(crc, hdr, 2);

	if (promisc->crc_agree != 0U && init == promisc->crc_cand) {
		promisc->crc_agree++;
	} else {
		promisc->crc_cand = init;
		promisc->crc_agree = 1;
	}
	if (promisc->crc_agree >= UBT_PROMISC_CRC_AGREE) {
		promisc->crc_init = init;
		ubt_le_set_crc_init(promisc->le, init);
		ubt_le_set_crc_verify(promisc->le, true);
		promisc->phase = UBT_PM_INTERVAL;
		promisc->prev_valid = false;
		promisc->smallest = UINT64_MAX;
		promisc->est_interval = 0;
		promisc->consec = 0;
		pm_message(promisc, UBT_PM_MSG_CRC_INIT, init, 3);
	}
}

/* The connection interval from the smallest gap between visits; returns the next channel or 0. */
static inline __attribute__((always_inline)) unsigned int pm_packet_interval(struct ubt_promisc *promisc,
									     uint64_t t100)
{
	unsigned int next = 0;

	if (!promisc->prev_valid) {
		promisc->prev_t = t100;
		promisc->prev_valid = true;
	} else if (t100 - promisc->prev_t >= 2U * LE_BASECLK) { /* a later visit */
		uint64_t diff = t100 - promisc->prev_t;
		uint64_t unit = 37U * (uint64_t)LE_BASECLK;
		uint64_t obs;

		if (diff < promisc->smallest) {
			promisc->smallest = diff;
		}
		obs = (promisc->smallest + unit / 2U) / unit;
		if (obs >= 6U && obs <= 3200U && obs == promisc->est_interval) {
			if (++promisc->consec >= UBT_PROMISC_INTERVALS) {
				promisc->interval = (uint16_t)obs;
				promisc->phase = UBT_PM_HOP_A;
				pm_message(promisc, UBT_PM_MSG_INTERVAL, promisc->interval, 2);
				next = 2404;
			}
		} else {
			promisc->est_interval = (obs >= 6U && obs <= 3200U) ? (uint16_t)obs : 0U;
			promisc->consec = 0;
		}
		promisc->prev_t = t100;
	}
	return next;
}

/* The hop increment from the time between channel 0 and channel 1; returns the next channel. */
static inline __attribute__((always_inline)) unsigned int pm_packet_hop_b(struct ubt_promisc *promisc,
									  unsigned int mhz, uint64_t t100)
{
	unsigned int next = 0;

	if (mhz == 2406U) {
		uint64_t ticks = pm_interval_ticks(promisc);
		uint64_t hops = (t100 - promisc->first_t + ticks / 2U) / ticks;

		if (hops >= 1U && hops <= 36U) {
			promisc->hop = hop_interval_lut[hops];
			promisc->last_idx = 1;
			promisc->t_last_pkt = t100;
			promisc->phase = UBT_PM_DONE;
			pm_message(promisc, UBT_PM_MSG_INCREMENT, promisc->hop, 1);
		} else {
			promisc->phase = UBT_PM_HOP_A;
			next = 2404;
		}
	} else if (mhz != 2404U) {
		/* A packet of channel 0 answers the event that started this round. */
		promisc->phase = UBT_PM_HOP_A;
		next = 2404;
	}
	return next;
}

unsigned int ubt_promisc_packet(struct ubt_promisc *promisc, unsigned int mhz, uint64_t t100,
				const usb_pkt_rx *pkt)
{
	unsigned int next = 0;

	promisc->activity_t = t100;
	promisc->activity_set = true;
	switch (promisc->phase) {
	case UBT_PM_CRC:
		if (pkt->data[5] == 0U && (pkt->data[4] & 0x03U) == 0x01U) {
			pm_packet_crc(promisc, pkt);
		}
		break;
	case UBT_PM_INTERVAL:
		next = pm_packet_interval(promisc, t100);
		break;
	case UBT_PM_HOP_A:
		/* A packet of channel 1 is the leftover of a previous round, ignore it. */
		if (mhz == 2404U) {
			promisc->first_t = t100;
			promisc->phase = UBT_PM_HOP_B;
			next = 2406;
		} else if (mhz != 2406U) {
			next = 2404;
		}
		break;
	case UBT_PM_HOP_B:
		next = pm_packet_hop_b(promisc, mhz, t100);
		break;
	default:
		break;
	}
	if (next != 0U) {
		promisc->want_mhz = (uint16_t)next;
	}
	return next;
}

unsigned int ubt_promisc_take_retune(struct ubt_promisc *promisc)
{
	unsigned int mhz = promisc->want_mhz;

	if (mhz != 0U) {
		promisc->want_mhz = 0;
		ubt_le_set_channel(promisc->le, (uint16_t)mhz);
	}
	return mhz;
}

unsigned int ubt_promisc_tick(struct ubt_promisc *promisc, uint64_t now100)
{
	/* a channel is visited every 37 intervals, up to 148 s apart for the slowest connections */
	uint64_t limit =
		promisc->interval != 0U ? 100000000ULL + 80U * pm_interval_ticks(promisc) : 1600000000ULL;

	if (promisc->phase < UBT_PM_CRC || promisc->phase == UBT_PM_DONE) {
		return 0;
	}
	if (!promisc->activity_set) {
		promisc->activity_t = now100;
		promisc->activity_set = true;
	}
	if (now100 - promisc->activity_t <= limit) {
		return 0;
	}
	ubt_promisc_start(promisc, promisc->scan_mhz);
	promisc->want_mhz = promisc->scan_mhz;
	return promisc->scan_mhz;
}
