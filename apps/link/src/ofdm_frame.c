/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Link frames on the OFDM PHY, see ofdm_frame.h. The payload capacity (whole
 * bytes of the payload symbols) is split into the fewest units (RS) or blocks
 * (BCH) the code allows, all the same length: shortened codes. RS: the missing
 * data bytes are virtual zeros in front, frame byte j belongs to unit
 * j % units. BCH: block u is bytes u len .. (u + 1) len - 1, its data bytes
 * first; the user data and its CRC-32 run through the blocks' data bytes in
 * order.
 */

#include <string.h>

#include "ofdm_frame.h"
#include "qam.h"
#include "rs.h"

#define HDR_VERSION 0xa5U

/* The codes by id: BCH parameters (m 0: not a BCH code). */
static const struct {
	uint8_t m, t;
	char name[9];
} fec_tab[OFDM_FECS] = {
	[OFDM_FEC_RS] = {0, 0, "rs"},       [OFDM_FEC_NONE] = {0, 0, "none"},
	{9, 1, "bch1-64"},   {9, 2, "bch2-64"},   {9, 3, "bch3-64"},   {9, 4, "bch4-64"},
	{10, 1, "bch1-128"}, {10, 2, "bch2-128"}, {10, 3, "bch3-128"}, {10, 4, "bch4-128"},
	{11, 1, "bch1-256"}, {11, 2, "bch2-256"}, {11, 3, "bch3-256"}, {11, 4, "bch4-256"},
	{6, 1, "bch1-8"},
};

const char *ofdm_fec_name(unsigned int fec)
{
	return fec < OFDM_FECS ? fec_tab[fec].name : NULL;
}

int ofdm_fec_parse(const char *name)
{
	for (unsigned int fec_index = 0; fec_index < OFDM_FECS; fec_index++) {
		if (strcmp(name, fec_tab[fec_index].name) == 0) {
			return (int)fec_index;
		}
	}
	return -1;
}

struct layout {
	unsigned int fec, units, len, k;
	size_t cap, user;
};

static bool layout_of(const struct ofdm_ctx *ctx, enum ofdm_mod mod, unsigned int fec,
		      struct layout *frame_layout)
{
	unsigned int nmax, parity;

	if (mod >= OFDM_MODS || fec >= OFDM_FECS) {
		return false;
	}
	frame_layout->fec = fec;
	frame_layout->cap = ofdm_frame_bits(ctx, mod) / 8U;
	/* The work buffer holds the payload bits rounded up to bytes. */
	if (frame_layout->cap >= OFDM_FRAME_CAP_MAX) {
		return false;
	}
	if (fec == OFDM_FEC_RS) {
		nmax = RS_N;
		parity = RS_NROOTS;
	} else if (fec == OFDM_FEC_NONE) {
		nmax = (unsigned int)frame_layout->cap;
		parity = 0;
	} else {
		unsigned int parity_bits, kmax;

		if (!bch_params(fec_tab[fec].m, fec_tab[fec].t, &parity_bits, &parity, &kmax)) {
			return false;
		}
		nmax = kmax + parity;
	}
	if (nmax == 0U) {
		return false;
	}
	/* The fewest units, all shortened alike so that they fill the frame. */
	frame_layout->units = (unsigned int)((frame_layout->cap + nmax - 1U) / nmax);
	if (frame_layout->units == 0U) {
		return false;
	}
	frame_layout->len = (unsigned int)(frame_layout->cap / frame_layout->units);
	/* A BCH code may do better with whole blocks and a few bytes unused (short blocks). */
	if (fec != OFDM_FEC_RS && fec != OFDM_FEC_NONE && frame_layout->cap / nmax > 0U &&
	    (frame_layout->cap / nmax) * (nmax - parity) > frame_layout->units * (frame_layout->len - parity)) {
		frame_layout->units = (unsigned int)(frame_layout->cap / nmax);
		frame_layout->len = nmax;
	}
	/* A unit needs its parity and some data (RS: 8 bytes); the user data its CRC. */
	if (frame_layout->len < parity + (fec == OFDM_FEC_RS ? 8U : 1U) ||
	    (size_t)frame_layout->units * (frame_layout->len - parity) < 5U) {
		return false;
	}
	frame_layout->k = frame_layout->len - parity;
	frame_layout->user = (size_t)frame_layout->units * frame_layout->k - 4U;
	return true;
}

size_t ofdm_frame_user_bytes(const struct ofdm_ctx *ctx, enum ofdm_mod mod, unsigned int fec)
{
	struct layout frame_layout;

	return layout_of(ctx, mod, fec, &frame_layout) ? frame_layout.user : 0U;
}

/* The work memory's BCH code set up for @p fec. */
static const struct bch_code *code_for(struct ofdm_fwork *work, unsigned int fec)
{
	uint32_t key = 0xbc000000U | ((uint32_t)fec_tab[fec].m << 8) | fec_tab[fec].t;

	if (work->bch_key != key) {
		if (bch_init(&work->bch, fec_tab[fec].m, fec_tab[fec].t) != 0) {
			return NULL;
		}
		work->bch_key = key;
	}
	return &work->bch;
}

/* The user data and its CRC-32 (little endian) into the blocks' data bytes. */
static void blocks_put(const struct layout *frame_layout, uint8_t *bytes, const uint8_t *data, uint32_t crc)
{
	const uint8_t tail[4] = {(uint8_t)crc, (uint8_t)(crc >> 8), (uint8_t)(crc >> 16),
				 (uint8_t)(crc >> 24)};
	size_t data_index = 0;

	for (unsigned int unit = 0; unit < frame_layout->units; unit++, data_index += frame_layout->k) {
		uint8_t *dst = &bytes[(size_t)unit * frame_layout->len];
		size_t unit_data_bytes = data_index < frame_layout->user ? frame_layout->user - data_index : 0U;

		unit_data_bytes = unit_data_bytes > frame_layout->k ? frame_layout->k : unit_data_bytes;
		memcpy(dst, &data[data_index], unit_data_bytes);
		for (size_t i = unit_data_bytes; i < frame_layout->k; i++) {
			dst[i] = tail[data_index + i - frame_layout->user];
		}
	}
}

/* The user data out of the blocks and its CRC-32 checked: 0, or -3 on a mismatch. */
static int blocks_get(const struct layout *frame_layout, const uint8_t *bytes, uint8_t *data)
{
	uint8_t tail[4];
	uint32_t crc = 0;
	size_t data_index = 0;

	for (unsigned int unit = 0; unit < frame_layout->units; unit++, data_index += frame_layout->k) {
		const uint8_t *src = &bytes[(size_t)unit * frame_layout->len];
		size_t unit_data_bytes = data_index < frame_layout->user ? frame_layout->user - data_index : 0U;

		unit_data_bytes = unit_data_bytes > frame_layout->k ? frame_layout->k : unit_data_bytes;
		memcpy(&data[data_index], src, unit_data_bytes);
		crc = qam_crc32_cont(crc, src, unit_data_bytes);
		for (size_t i = unit_data_bytes; i < frame_layout->k; i++) {
			tail[data_index + i - frame_layout->user] = src[i];
		}
	}
	return crc == ((uint32_t)tail[0] | ((uint32_t)tail[1] << 8) | ((uint32_t)tail[2] << 16) |
		       ((uint32_t)tail[3] << 24))
		       ? 0
		       : -3;
}

static void hdr_pack(const struct ofdm_fhdr *header, uint8_t bytes[8])
{
	uint16_t crc;

	bytes[0] = (uint8_t)(((header->type & 1U) << 7) | ((unsigned int)header->mod << 4) | (header->fec & 0x0fU));
	bytes[1] = header->dst;
	bytes[2] = header->src;
	bytes[3] = (uint8_t)header->seq;
	bytes[4] = (uint8_t)(header->seq >> 8);
	bytes[5] = HDR_VERSION;
	crc = qam_crc16(bytes, 6);
	bytes[6] = (uint8_t)crc;
	bytes[7] = (uint8_t)(crc >> 8);
}

static bool hdr_unpack(const uint8_t bytes[8], struct ofdm_fhdr *header)
{
	if (bytes[5] != HDR_VERSION || qam_crc16(bytes, 6) != (uint16_t)(bytes[6] | (bytes[7] << 8)) ||
	    (bytes[0] & 0x0fU) >= OFDM_FECS || ((bytes[0] >> 4) & 7U) >= OFDM_MODS) {
		return false;
	}
	header->type = bytes[0] >> 7;
	header->mod = (enum ofdm_mod)((bytes[0] >> 4) & 7U);
	header->fec = bytes[0] & 0x0fU;
	header->dst = bytes[1];
	header->src = bytes[2];
	header->seq = (uint16_t)(bytes[3] | (bytes[4] << 8));
	return true;
}

/* Unit u's byte p as sent (data, then parity), inside its 255 byte buffer. */
static inline uint8_t *unit_byte(struct ofdm_fwork *work, const struct layout *frame_layout, unsigned int unit,
				 unsigned int position)
{
	return &work->units[unit][RS_N - frame_layout->len + position];
}

/* The coded payload's symbols, the time of both stages into tb->prof. */
static size_t symbols(const struct ofdm_ctx *ctx, struct ofdm_txbuf *txbuf, const struct ofdm_fhdr *header,
		      const uint8_t *header_bytes, struct ofdm_fwork *work, uint32_t *out, uint32_t start_clock)
{
	uint32_t coded_clock = ofdm_clock != NULL ? ofdm_clock() : 0U;
	size_t len = ofdm_tx_build(ctx, txbuf, header->mod, header_bytes, work->bytes, out);

	txbuf->prof[0] = coded_clock - start_clock;
	txbuf->prof[1] = (ofdm_clock != NULL ? ofdm_clock() : 0U) - coded_clock;
	return len;
}

size_t ofdm_frame_build(const struct ofdm_ctx *ctx, struct ofdm_txbuf *txbuf, struct ofdm_fwork *work,
			const struct ofdm_fhdr *header, const uint8_t *data, uint32_t *out)
{
	struct layout frame_layout;
	uint8_t header_bytes[8];
	uint32_t crc, start_clock = ofdm_clock != NULL ? ofdm_clock() : 0U;
	size_t j;

	if (!layout_of(ctx, header->mod, header->fec, &frame_layout)) {
		return 0;
	}
	crc = qam_crc32(data, frame_layout.user);
	if (header->fec != OFDM_FEC_RS) {
		/* Blocks in place, each followed by its parity. */
		const struct bch_code *code = header->fec == OFDM_FEC_NONE ? NULL : code_for(work, header->fec);

		if (header->fec != OFDM_FEC_NONE && code == NULL) {
			return 0;
		}
		blocks_put(&frame_layout, work->bytes, data, crc);
		for (unsigned int unit = 0; code != NULL && unit < frame_layout.units; unit++) {
			uint8_t *blk = &work->bytes[(size_t)unit * frame_layout.len];

			bch_encode(code, blk, frame_layout.k, &blk[frame_layout.k]);
		}
		j = (size_t)frame_layout.units * frame_layout.len;
		memset(&work->bytes[j], 0, frame_layout.cap - j + 1U);
		hdr_pack(header, header_bytes);
		return symbols(ctx, txbuf, header, header_bytes, work, out, start_clock);
	}
	/* User data, then its CRC (little endian), over the units' data bytes. */
	for (unsigned int unit = 0; unit < frame_layout.units; unit++) {
		memset(work->units[unit], 0, RS_N);
	}
	/* Unit by unit (a division per byte is 15 cycles or more with a divisor that varies). */
	for (unsigned int unit = 0, data_index = 0; unit < frame_layout.units && data_index < frame_layout.user + 4U; unit++) {
		uint8_t *dst = unit_byte(work, &frame_layout, unit, 0);

		for (unsigned int pos = 0; pos < frame_layout.k && data_index < frame_layout.user + 4U; pos++, data_index++) {
			dst[pos] = data_index < frame_layout.user ? data[data_index] : (uint8_t)(crc >> (8U * (data_index - frame_layout.user)));
		}
	}
	for (unsigned int unit = 0; unit < frame_layout.units; unit++) {
		rs_encode(work->units[unit]);
	}
	/* Interleaved: byte p of every unit, then byte p + 1. */
	for (unsigned int pos = 0; pos < frame_layout.len; pos++) {
		uint8_t *out_p = &work->bytes[(size_t)pos * frame_layout.units];

		for (unsigned int unit = 0; unit < frame_layout.units; unit++) {
			out_p[unit] = *unit_byte(work, &frame_layout, unit, pos);
		}
	}
	j = (size_t)frame_layout.units * frame_layout.len;
	memset(&work->bytes[j], 0, frame_layout.cap - j + 1U);
	hdr_pack(header, header_bytes);
	return symbols(ctx, txbuf, header, header_bytes, work, out, start_clock);
}

size_t ofdm_frame_build_hdr(const struct ofdm_ctx *ctx, struct ofdm_txbuf *txbuf,
			    const struct ofdm_fhdr *header, uint32_t *out)
{
	uint8_t header_bytes[8];

	hdr_pack(header, header_bytes);
	return ofdm_tx_build(ctx, txbuf, OFDM_BPSK, header_bytes, NULL, out);
}

int ofdm_frame_begin_hdr(struct ofdm_ctx *ctx, const uint32_t *words, size_t word_count,
			 struct ofdm_fhdr *header, struct ofdm_rx_info *info)
{
	uint8_t header_bytes[8];

	if (ofdm_rx_begin_period(ctx, words, word_count, ofdm_hdr_rsamples(ctx), header_bytes, info) != 0) {
		return -1;
	}
	return hdr_unpack(header_bytes, header) ? 0 : -2;
}

int ofdm_frame_begin(struct ofdm_ctx *ctx, const uint32_t *words, size_t word_count, struct ofdm_fhdr *header,
		     struct ofdm_rx_info *info)
{
	uint8_t header_bytes[8];

	if (ofdm_rx_begin(ctx, words, word_count, header_bytes, info) != 0) {
		return -1;
	}
	return hdr_unpack(header_bytes, header) ? 0 : -2;
}

int ofdm_frame_finish(struct ofdm_ctx *ctx, const uint32_t *words, const struct ofdm_fhdr *header,
		      struct ofdm_fwork *work, uint8_t *data, int *corrected,
		      struct ofdm_rx_info *info)
{
	struct layout frame_layout;

	if (!layout_of(ctx, header->mod, header->fec, &frame_layout)) {
		*corrected = 0;
		return -3;
	}
	ofdm_rx_finish(ctx, words, header->mod, work->bytes, info);
	return ofdm_frame_fec(ctx, header, work, data, corrected);
}

int ofdm_frame_fec_units(const struct ofdm_ctx *ctx, const struct ofdm_fhdr *header,
			 struct ofdm_fwork *work, unsigned int first_unit, unsigned int end_unit, int *corrected)
{
	struct layout frame_layout;

	*corrected = 0;
	if (header->fec != OFDM_FEC_RS || !layout_of(ctx, header->mod, header->fec, &frame_layout)) {
		return -3;
	}
	end_unit = end_unit > frame_layout.units ? frame_layout.units : end_unit;
	for (unsigned int unit = first_unit; unit < end_unit; unit++) {
		/* Decoded on the stack: the work memory may be PSRAM. */
		uint8_t codeword[RS_N];
		int errors;

		memset(codeword, 0, RS_N - frame_layout.len);
		for (unsigned int position = 0; position < frame_layout.len; position++) {
			codeword[RS_N - frame_layout.len + position] = work->bytes[(size_t)position * frame_layout.units + unit];
		}
		errors = rs_decode(codeword);
		if (errors < 0) {
			return -3;
		}
		/* A miscorrection may land in the virtual zeros. */
		for (unsigned int i = 0; i < RS_N - frame_layout.len; i++) {
			if (codeword[i] != 0U) {
				return -3;
			}
		}
		memcpy(work->units[unit], codeword, RS_N);
		*corrected += errors;
	}
	return 0;
}

unsigned int ofdm_frame_units(const struct ofdm_ctx *ctx, enum ofdm_mod mod)
{
	struct layout frame_layout;

	return layout_of(ctx, mod, OFDM_FEC_RS, &frame_layout) ? frame_layout.units : 0U;
}

int ofdm_frame_check(const struct ofdm_ctx *ctx, const struct ofdm_fhdr *header, struct ofdm_fwork *work,
		     uint8_t *data)
{
	struct layout frame_layout;
	uint32_t crc = 0;

	if (!layout_of(ctx, header->mod, header->fec, &frame_layout)) {
		return -3;
	}
	if (header->fec != OFDM_FEC_RS) {
		return blocks_get(&frame_layout, work->bytes, data);
	}
	for (unsigned int unit = 0, data_index = 0; unit < frame_layout.units && data_index < frame_layout.user + 4U; unit++) {
		const uint8_t *src = unit_byte(work, &frame_layout, unit, 0);

		for (unsigned int pos = 0; pos < frame_layout.k && data_index < frame_layout.user + 4U; pos++, data_index++) {
			if (data_index < frame_layout.user) {
				data[data_index] = src[pos];
			} else {
				crc |= (uint32_t)src[pos] << (8U * (data_index - frame_layout.user));
			}
		}
	}
	return qam_crc32(data, frame_layout.user) == crc ? 0 : -3;
}

int ofdm_frame_fec(const struct ofdm_ctx *ctx, const struct ofdm_fhdr *header, struct ofdm_fwork *work,
		   uint8_t *data, int *corrected)
{
	const struct bch_code *code;
	struct layout frame_layout;
	int ret;

	if (header->fec == OFDM_FEC_RS) {
		ret = ofdm_frame_fec_units(ctx, header, work, 0, ~0U, corrected);
		return ret != 0 ? ret : ofdm_frame_check(ctx, header, work, data);
	}
	*corrected = 0;
	if (!layout_of(ctx, header->mod, header->fec, &frame_layout)) {
		return -3;
	}
	/* The CRC first: a clean frame (the usual one at a low error rate) needs no decoding. */
	if (blocks_get(&frame_layout, work->bytes, data) == 0) {
		return 0;
	}
	code = header->fec == OFDM_FEC_NONE ? NULL : code_for(work, header->fec);
	if (code == NULL) {
		return -3;
	}
	for (unsigned int unit = 0; unit < frame_layout.units; unit++) {
		uint8_t *blk = &work->bytes[(size_t)unit * frame_layout.len];
		int errors = bch_decode(code, blk, frame_layout.k, &blk[frame_layout.k]);

		if (errors < 0) {
			return -3;
		}
		*corrected += errors;
	}
	/* Nothing to correct, yet the CRC failed: errors the blocks cannot see. */
	return *corrected > 0 ? blocks_get(&frame_layout, work->bytes, data) : -3;
}
