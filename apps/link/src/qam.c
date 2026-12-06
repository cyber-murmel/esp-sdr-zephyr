/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * QAM physical layer, see qam.h. Transmit sums a pulse table over the span
 * (one load and add per span symbol and sample, I and Q packed in one
 * word). Receive: Schmidl-Cox search on every QAM_SPS-th sample, fine timing
 * against the known preamble, frequency offset from the two preamble
 * halves, a 7 tap symbol spaced equalizer solved by least squares over the
 * preamble, then a decision directed phase loop over header and payload.
 */

#include <math.h>
#include <string.h>

#include <esp_sdr/esp_sdr_dsp.h>

#include "hamming.h"
#include "qam.h"

#ifdef QAM_DEBUG
#include <stdio.h>
#include <stdlib.h>
#endif

#define MIN_SZ(a, b) ((a) < (b) ? (a) : (b))
#define MIN_INT(a, b) ((a) < (b) ? (a) : (b))
#define MAX_INT(a, b) ((a) > (b) ? (a) : (b))
/* Samples compared between two frame copies at a wrap. */
#define WRAP_OVERLAP 512
#define TAPS   QAM_EQ_TAPS
#define HALF   (TAPS / 2)
#define UNK    (TAPS + 1) /* taps and a bias */
/* Phase loop gains (per symbol). */
#ifndef QAM_LMS_MU
#define QAM_LMS_MU 0.04f
#endif
/* LMS update on every n-th symbol (power of two), with n times the step. */
#ifndef QAM_LMS_EVERY
#define QAM_LMS_EVERY 4
#endif

#ifndef QAM_PLL_KP
#define QAM_PLL_KP 0.05f
#define QAM_PLL_KI 0.0008f
#endif

/* Hot loops in IRAM on the target: code and literals then skip the flash cache. */
#include <esp_sdr/esp_sdr_place.h>

/* Placed by category (esp_sdr_place.h), never inlined into a caller placed elsewhere. */
#if defined(__ZEPHYR__)
#define QAM_HOT(cat, fn) ESP_SDR_CODE(cat, fn) __attribute__((noinline))
#else
#define QAM_HOT(cat, fn)
#endif
/* Least preamble metric (normalized correlation, squared) for a detection. */
#define METRIC_MIN 0.3f
/* Fine timing search in samples: the coarse plateau widens when the symbols
 * before the preamble happen to repeat its end.
 */
#define FINE_RANGE QAM_FINE_RANGE

struct cf {
	float re, im;
};

static inline struct cf cmul(struct cf left, struct cf right)
{
	return (struct cf){left.re * right.re - left.im * right.im, left.re * right.im + left.im * right.re};
}

/* exp(j a). */
static inline struct cf cis(float angle)
{
	return (struct cf){cosf(angle), sinf(angle)};
}

uint32_t (*qam_clock)(void);

static inline uint32_t clk(void)
{
	return qam_clock != NULL ? qam_clock() : 0U;
}

#define PROF(i)                                                                            \
	do {                                                                               \
		uint32_t t_ = clk();                                                       \
		info->prof[i] = t_ - prof_t;                                               \
		prof_t = t_;                                                               \
	} while (0)

/* Least normalized cross-correlation with the preamble: tones pass Schmidl-Cox. */
#define XCORR_MIN 0.25f

/* Preamble half: 64 QPSK points (0..3) from a 16-bit Galois LFSR. */
static uint8_t preamble[QAM_PRE_HALF];
static bool preamble_ready;

static void preamble_init(void)
{
	uint16_t lfsr = 0xace1;

	if (preamble_ready) {
		return;
	}
	for (int k = 0; k < QAM_PRE_HALF; k++) {
		uint8_t point = 0;

		for (int bit_index = 0; bit_index < 2; bit_index++) {
			unsigned int bit = lfsr & 1U;

			lfsr = (uint16_t)((lfsr >> 1) ^ (bit ? 0xb400U : 0U));
			point = (uint8_t)((point << 1) | bit);
		}
		preamble[k] = point;
	}
	preamble_ready = true;
}

/* QPSK point p: I bit 1, Q bit 0; bit 1 = positive. */
static inline struct cf qpsk_point(unsigned int point)
{
	const float amplitude = 0.70710678f;

	return (struct cf){(point & 2U) ? amplitude : -amplitude, (point & 1U) ? amplitude : -amplitude};
}

unsigned int qam_bits(enum qam_mod mod)
{
	return 2U * ((unsigned int)mod + 1U);
}

/* Levels per axis, and the level spacing half-step for unit average power. */
static unsigned int axis_levels(enum qam_mod mod)
{
	return 1U << ((unsigned int)mod + 1U);
}

static float axis_scale(unsigned int k)
{
	return sqrtf(3.0f / (2.0f * (float)(k * k - 1U)));
}

static const uint16_t unit_coded[QAM_FECS] = {RS_N, HAM_N * 15, QAM_UNIT};
static const uint16_t unit_data[QAM_FECS] = {RS_K, HAM_K * 15, QAM_UNIT};

unsigned int qam_unit_coded(enum qam_fec fec)
{
	return fec < QAM_FECS ? unit_coded[fec] : 0;
}

unsigned int qam_unit_data(enum qam_fec fec)
{
	return fec < QAM_FECS ? unit_data[fec] : 0;
}

/* Offset of data byte @p data_byte (0 .. qam_unit_data()) inside its coded unit. */
static inline unsigned int data_offset(enum qam_fec fec, unsigned int data_byte)
{
	return fec == QAM_FEC_HAMMING ? data_byte / HAM_K * HAM_N + data_byte % HAM_K : data_byte;
}

static size_t payload_syms(enum qam_mod mod, enum qam_fec fec, unsigned int ncw)
{
	unsigned int bps = qam_bits(mod);

	return (ncw * qam_unit_coded(fec) * 8U + bps - 1U) / bps;
}

size_t qam_frame_samples(enum qam_mod mod, enum qam_fec fec, unsigned int ncw)
{
	size_t samples;

	if (mod >= QAM_MODS || fec >= QAM_FECS) {
		return 0;
	}
	samples = (QAM_PRE_SYMS + QAM_HDR_SYMS + payload_syms(mod, fec, ncw)) * QAM_SPS;
	return samples <= QAM_FRAME_MAX_SAMPLES ? samples : 0;
}

unsigned int qam_ncw_max(enum qam_mod mod, enum qam_fec fec)
{
	unsigned int ncw = 0;

	while (ncw < QAM_NCW_MAX && qam_frame_samples(mod, fec, ncw + 1U) != 0) {
		ncw++;
	}
	return ncw;
}

uint16_t qam_crc16(const uint8_t *bytes, size_t length_bytes)
{
	uint16_t crc = 0xffff;

	for (size_t i = 0; i < length_bytes; i++) {
		crc ^= (uint16_t)(bytes[i] << 8);
		for (int bit_index = 0; bit_index < 8; bit_index++) {
			crc = (crc & 0x8000U) ? (uint16_t)((crc << 1) ^ 0x1021U) : (uint16_t)(crc << 1);
		}
	}
	return crc;
}

static const uint32_t crc32_nibble[16] = {
	0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
	0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
	0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c,
};

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "the CRC-32 reads four bytes as a little endian word"
#endif

/*
 * Byte tables (4 KB), built from the nibble one: crc32_tab[0] a byte, [k] the
 * same followed by k zero bytes, so four bytes are four lookups (slicing by 4)
 * from an aligned word.
 */
static ESP_SDR_DATA(TABLE, crc32_tab) uint32_t crc32_tab[4][256];
static bool crc32_ready;

void qam_crc_init(void)
{
	for (unsigned int byte_value = 0; byte_value < 256U; byte_value++) {
		uint32_t remainder = byte_value;

		remainder = (remainder >> 4) ^ crc32_nibble[remainder & 15U];
		remainder = (remainder >> 4) ^ crc32_nibble[remainder & 15U];
		crc32_tab[0][byte_value] = remainder;
	}
	for (unsigned int k = 1; k < 4U; k++) {
		for (unsigned int byte_value = 0; byte_value < 256U; byte_value++) {
			uint32_t remainder = crc32_tab[k - 1U][byte_value];

			crc32_tab[k][byte_value] = (remainder >> 8) ^ crc32_tab[0][remainder & 0xffU];
		}
	}
	crc32_ready = true;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *bytes, size_t length_bytes)
{
	if (!crc32_ready) {
		qam_crc_init();
	}
	/* Bytes to a word boundary, words, the rest. */
	while (length_bytes > 0U && ((uintptr_t)bytes & 3U) != 0U) {
		crc = (crc >> 8) ^ crc32_tab[0][(crc ^ *bytes++) & 0xffU];
		length_bytes--;
	}
	for (; length_bytes >= 4U; length_bytes -= 4U, bytes += 4) {
		uint32_t word = crc ^ *(const uint32_t *)(const void *)bytes;

		crc = crc32_tab[3][word & 0xffU] ^ crc32_tab[2][(word >> 8) & 0xffU] ^
		      crc32_tab[1][(word >> 16) & 0xffU] ^ crc32_tab[0][word >> 24];
	}
	while (length_bytes-- > 0U) {
		crc = (crc >> 8) ^ crc32_tab[0][(crc ^ *bytes++) & 0xffU];
	}
	return crc;
}

uint32_t qam_crc32_cont(uint32_t crc, const uint8_t *bytes, size_t length_bytes)
{
	return ~crc32_update(~crc, bytes, length_bytes);
}

uint32_t qam_crc32(const uint8_t *bytes, size_t length_bytes)
{
	return ~crc32_update(0xffffffffU, bytes, length_bytes);
}

static void hdr_pack(const struct qam_hdr *header, uint8_t bytes[QAM_HDR_BYTES])
{
	uint16_t crc;

	bytes[0] = (uint8_t)((header->pair ? 0x80U : 0U) | ((header->type & 1U) << 6) | ((header->mod & 7U) << 3) |
			 ((header->fec & 3U) << 1) | (header->full ? 1U : 0U));
	bytes[1] = header->dst;
	bytes[2] = header->src;
	bytes[3] = header->ncw;
	bytes[4] = (uint8_t)header->seq;
	bytes[5] = (uint8_t)(header->seq >> 8);
	crc = qam_crc16(bytes, 6);
	bytes[6] = (uint8_t)crc;
	bytes[7] = (uint8_t)(crc >> 8);
}

static bool hdr_unpack(const uint8_t bytes[QAM_HDR_BYTES], struct qam_hdr *header)
{
	if (qam_crc16(bytes, 6) != (uint16_t)(bytes[6] | (bytes[7] << 8))) {
		return false;
	}
	header->pair = bytes[0] >> 7;
	header->type = (bytes[0] >> 6) & 1U;
	header->mod = (bytes[0] >> 3) & 7U;
	header->fec = (bytes[0] >> 1) & 3U;
	header->full = bytes[0] & 1U;
	header->ncw = bytes[3];
	header->dst = bytes[1];
	header->src = bytes[2];
	header->seq = (uint16_t)(bytes[4] | (bytes[5] << 8));
	return true;
}

/* Raised cosine at t symbols. */
static float rc(float symbols)
{
	const float beta = QAM_RC_BETA;
	float scaled = 2.0f * beta * symbols;

	if (fabsf(1.0f - scaled * scaled) < 1e-5f) {
		return ESP_SDR_TAU_F / 8.0f * esp_sdr_sincf(1.0f / (2.0f * beta));
	}
	return esp_sdr_sincf(symbols) * cosf(ESP_SDR_TAU_F / 2.0f * beta * symbols) / (1.0f - scaled * scaled);
}

static inline __attribute__((always_inline)) void pulse_table_add(struct qam_tx *transmitter, int span_index, int phase,
							  float gain, const float *levels, unsigned int level_count)
{
	for (unsigned int i = 0; i < QAM_LEVELS_MAX + 2; i++) {
		if (i < level_count || i >= QAM_LEVEL_QPSK) {
			int32_t tap_value = (int32_t)lrintf(gain * levels[i]);

			transmitter->table[span_index][i][phase / 2] += phase % 2 ? tap_value * 65536 : tap_value;
		}
	}
}

void qam_tx_init(struct qam_tx *transmitter, enum qam_mod mod, int amp)
{
	unsigned int k = axis_levels(mod);
	float level_scale = axis_scale(k), lev[QAM_LEVELS_MAX + 2];

	preamble_init();
	for (unsigned int i = 0; i < k; i++) {
		lev[i] = level_scale * (float)(2 * (int)i - (int)(k - 1U));
	}
	lev[QAM_LEVEL_QPSK] = -0.70710678f;
	lev[QAM_LEVEL_QPSK + 1] = 0.70710678f;
	memset(transmitter->table, 0, sizeof(transmitter->table));
	for (int span_index = 0; span_index < QAM_SPAN; span_index++) {
		for (int phase = 0; phase < QAM_SPS; phase++) {
			/* Span position s holds symbol k + 4 - s at output symbol k. */
			float gain = 16.0f * (float)amp *
				  rc((float)(span_index - QAM_SPAN / 2) + (float)phase / (float)QAM_SPS);

			pulse_table_add(transmitter, span_index, phase, gain, lev, k);
		}
	}
	transmitter->amp = amp;
	transmitter->mod = mod;
}

/* Bits to axis level, Gray per axis. */
static inline uint8_t gray_decode(unsigned int gray)
{
	unsigned int binary = gray;

	for (unsigned int shift = 1; shift < 8; shift <<= 1) {
		binary ^= binary >> shift;
	}
	return (uint8_t)binary;
}

/*
 * Units of a frame: ncw whole ones, or with "full" as many as fit plus a
 * short last unit (RS shortened by virtual leading zeros, fewer Hamming
 * blocks, fewer uncoded bytes).
 */
struct layout {
	unsigned int ncw, un, uk;
	unsigned int last_coded, last_data, last_start;
	size_t coded, user;
};

/* Longest frame: half of it for each frame of a pair. */
static inline size_t frame_max(bool pair)
{
	return pair ? QAM_FRAME_MAX_SAMPLES / 2 / QAM_SPS * QAM_SPS : QAM_FRAME_MAX_SAMPLES;
}

static bool layout_of(enum qam_mod mod, enum qam_fec fec, unsigned int ncw, bool full, bool pair,
		      struct layout *frame_layout)
{
	if (mod >= QAM_MODS || fec >= QAM_FECS) {
		return false;
	}
	frame_layout->un = qam_unit_coded(fec);
	frame_layout->uk = qam_unit_data(fec);
	if (full) {
		size_t bytes = (size_t)(frame_max(pair) / QAM_SPS - QAM_PRE_SYMS - QAM_HDR_SYMS) *
			       qam_bits(mod) / 8U;
		unsigned int remainder_bytes;

		ncw = (unsigned int)(bytes / frame_layout->un);
		remainder_bytes = (unsigned int)(bytes - (size_t)ncw * frame_layout->un);
		if (fec == QAM_FEC_HAMMING) {
			remainder_bytes -= remainder_bytes % HAM_N;
		}
		frame_layout->last_coded = frame_layout->un;
		frame_layout->last_data = frame_layout->uk;
		frame_layout->last_start = 0;
		if ((fec == QAM_FEC_RS && remainder_bytes > RS_NROOTS) || (fec != QAM_FEC_RS && remainder_bytes > 0)) {
			ncw++;
			frame_layout->last_coded = remainder_bytes;
			frame_layout->last_data = fec == QAM_FEC_RS        ? remainder_bytes - RS_NROOTS
				       : fec == QAM_FEC_HAMMING ? remainder_bytes / HAM_N * HAM_K
								: remainder_bytes;
			frame_layout->last_start = fec == QAM_FEC_RS ? RS_N - remainder_bytes : 0;
		}
	} else {
		frame_layout->last_coded = frame_layout->un;
		frame_layout->last_data = frame_layout->uk;
		frame_layout->last_start = 0;
	}
	if (ncw > QAM_NCW_MAX) {
		return false;
	}
	frame_layout->ncw = ncw;
	frame_layout->coded = ncw == 0 ? 0 : (size_t)(ncw - 1U) * frame_layout->un + frame_layout->last_coded;
	frame_layout->user = ncw == 0 ? 0 : (size_t)(ncw - 1U) * frame_layout->uk + frame_layout->last_data - QAM_CRC_BYTES;
	if (ncw > 0 && (size_t)(ncw - 1U) * frame_layout->uk + frame_layout->last_data <= QAM_CRC_BYTES) {
		return false;
	}
	return (QAM_PRE_SYMS + QAM_HDR_SYMS + (frame_layout->coded * 8U + qam_bits(mod) - 1U) / qam_bits(mod)) *
		       QAM_SPS <=
	       frame_max(pair);
}

static inline bool hdr_layout(const struct qam_hdr *header, struct layout *frame_layout)
{
	return layout_of((enum qam_mod)header->mod, (enum qam_fec)header->fec, header->ncw, header->full, header->pair, frame_layout);
}

/* Coded unit c's length, and where its on-air bytes start in its slot. */
static inline unsigned int unit_len(const struct layout *frame_layout, unsigned int unit)
{
	return unit + 1U == frame_layout->ncw ? frame_layout->last_coded : frame_layout->un;
}

static inline unsigned int unit_start(const struct layout *frame_layout, unsigned int unit)
{
	return unit + 1U == frame_layout->ncw ? frame_layout->last_start : 0U;
}

/* Slot offset of data byte d of the frame. */
static inline size_t data_slot(const struct layout *frame_layout, enum qam_fec fec, size_t data_index)
{
	unsigned int unit = (unsigned int)(data_index / frame_layout->uk), i;

	if (unit >= frame_layout->ncw) {
		unit = frame_layout->ncw - 1U;
	}
	i = (unsigned int)(data_index - (size_t)unit * frame_layout->uk);
	return (size_t)unit * QAM_UNIT + unit_start(frame_layout, unit) + data_offset(fec, i);
}

/* Next interleaved position: units in turn, skipping a short last unit once it ends. */
static inline void interleave_next(const struct layout *frame_layout, unsigned int *unit, unsigned int *pos)
{
	if (++*unit + 1U == frame_layout->ncw && *pos >= frame_layout->last_coded) {
		++*unit;
	}
	if (*unit >= frame_layout->ncw) {
		*unit = 0;
		++*pos;
		if (frame_layout->ncw == 1U && *pos >= frame_layout->last_coded) {
			return;
		}
	}
}

size_t qam_hdr_frame_samples(const struct qam_hdr *header)
{
	struct layout frame_layout;

	if (!hdr_layout(header, &frame_layout)) {
		return 0;
	}
	return (QAM_PRE_SYMS + QAM_HDR_SYMS + (frame_layout.coded * 8U + qam_bits((enum qam_mod)header->mod) - 1U) /
						     qam_bits((enum qam_mod)header->mod)) *
	       QAM_SPS;
}

size_t qam_hdr_payload_bytes(const struct qam_hdr *header)
{
	struct layout frame_layout;

	return hdr_layout(header, &frame_layout) ? frame_layout.user : 0;
}

size_t qam_full_payload_bytes(enum qam_mod mod, enum qam_fec fec)
{
	struct layout frame_layout;

	return layout_of(mod, fec, 0, true, false, &frame_layout) ? frame_layout.user : 0;
}

/* Preamble then header as QPSK points (I bit 1, Q bit 0) from tx->sym_* at @p symbol_start. */
static inline __attribute__((always_inline)) void preamble_header_symbols(struct qam_tx *transmitter, const uint8_t *header_bytes,
							      size_t symbol_start)
{
	for (int i = 0; i < QAM_PRE_SYMS + QAM_HDR_SYMS; i++) {
		unsigned int point = i < QAM_PRE_SYMS ? preamble[i % QAM_PRE_HALF]
						      : (header_bytes[(i - QAM_PRE_SYMS) / 4] >>
							 (6 - 2 * ((i - QAM_PRE_SYMS) % 4))) & 3U;

		transmitter->sym_i[symbol_start + i] = (uint8_t)(QAM_LEVEL_QPSK + (point >> 1));
		transmitter->sym_q[symbol_start + i] = (uint8_t)(QAM_LEVEL_QPSK + (point & 1U));
	}
}

/* Parity of every unit of the frame; tx->cw holds the data already. */
static inline __attribute__((always_inline)) void units_encode(struct qam_tx *transmitter, const struct layout *frame_layout,
						enum qam_fec fec)
{
	for (unsigned int unit = 0; unit < frame_layout->ncw; unit++) {
		uint8_t *unit_bytes = &transmitter->cw[unit * QAM_UNIT];

		if (fec == QAM_FEC_RS) {
			/* A short unit is shortened: the zeros in front stay virtual. */
			rs_encode(unit_bytes);
		} else if (fec == QAM_FEC_HAMMING) {
			for (unsigned int block = 0; block < unit_len(frame_layout, unit); block += HAM_N) {
				ham_encode(&unit_bytes[block]);
			}
		}
	}
}

/* Map one frame's symbols to tx->sym_* from @p ks0; returns its length in samples, 0 if bad. */
ESP_SDR_CODE(EVENT, map_frame)
static size_t map_frame(struct qam_tx *transmitter, const struct qam_hdr *hdr, const uint8_t *data,
			size_t ks0)
{
	enum qam_mod mod = (enum qam_mod)hdr->mod;
	enum qam_fec fec = (enum qam_fec)hdr->fec;
	unsigned int q = (unsigned int)mod + 1U, k = 1U << q;
	unsigned int bps = 2U * q, nbits = 0, j = 0;
	size_t len = qam_hdr_frame_samples(hdr), symbol_index;
	uint8_t header_bytes[QAM_HDR_BYTES];
	uint32_t acc = 0;
	struct layout frame_layout;
	unsigned int ncw;
	size_t user;

	if (len == 0 || !hdr_layout(hdr, &frame_layout) || hdr->mod != transmitter->mod) {
		return 0;
	}
	ncw = frame_layout.ncw;
	user = frame_layout.user;
	if (ncw > 0 && data == NULL && user > 0) {
		return 0;
	}

	hdr_pack(hdr, header_bytes);
	preamble_header_symbols(transmitter, header_bytes, ks0);

	if (ncw > 0) {
		uint32_t crc = ~crc32_update(0xffffffffU, data, user);

		memset(transmitter->cw, 0, (size_t)ncw * QAM_UNIT);
		/* User data, then its CRC-32 (little endian), into the units' data bytes. */
		for (size_t data_index = 0; data_index < user + QAM_CRC_BYTES; data_index++) {
			uint8_t byte_value = data_index < user ? data[data_index] : (uint8_t)(crc >> (8 * (data_index - user)));

			transmitter->cw[data_slot(&frame_layout, fec, data_index)] = byte_value;
		}
		units_encode(transmitter, &frame_layout, fec);
	}

	/* Interleaved bytes (the units in turn), MSB first, into symbols. */
	symbol_index = ks0 + QAM_PRE_SYMS + QAM_HDR_SYMS;
	for (unsigned int pos = 0, unit = 0; j < frame_layout.coded; j++) {
		acc = (acc << 8) | transmitter->cw[unit * QAM_UNIT + unit_start(&frame_layout, unit) + pos];
		nbits += 8;
		interleave_next(&frame_layout, &unit, &pos);
		while (nbits >= bps) {
			unsigned int symbol_bits = (acc >> (nbits - bps)) & ((1U << bps) - 1U);

			nbits -= bps;
			transmitter->sym_i[symbol_index] = gray_decode(symbol_bits >> q);
			transmitter->sym_q[symbol_index++] = gray_decode(symbol_bits & (k - 1U));
		}
	}
	if (nbits > 0) {
		unsigned int symbol_bits = (acc << (bps - nbits)) & ((1U << bps) - 1U);

		transmitter->sym_i[symbol_index] = gray_decode(symbol_bits >> q);
		transmitter->sym_q[symbol_index++] = gray_decode(symbol_bits & (k - 1U));
	}
	/* Normally a no-op: the frame length is the mapped symbols rounded up. */
	while (symbol_index < ks0 + len / QAM_SPS) {
		transmitter->sym_i[symbol_index] = 0;
		transmitter->sym_q[symbol_index++] = 0;
	}
	return len;
}

/* Cyclic convolution with the pulse over nsym symbols: the loop is seamless. */
QAM_HOT(SAMPLE, shape)
static void shape(struct qam_tx *transmitter, size_t nsym, uint32_t *out)
{
	transmitter->clipped = 0;
	for (size_t symbol_index = 0; symbol_index < nsym; symbol_index++) {
		int32_t accum_i[QAM_SPS / 2] = {0}, accum_q[QAM_SPS / 2] = {0};
		ptrdiff_t symbol_at = (ptrdiff_t)symbol_index + QAM_SPAN / 2;

		if (symbol_at >= (ptrdiff_t)nsym) {
			symbol_at -= (ptrdiff_t)nsym;
		}
		/* Span position p holds symbol s + SPAN / 2 - p. */
		for (int span_pos = 0; span_pos < QAM_SPAN; span_pos++) {
			const int32_t *row_i = transmitter->table[span_pos][transmitter->sym_i[symbol_at]];
			const int32_t *row_q = transmitter->table[span_pos][transmitter->sym_q[symbol_at]];

			for (int phase = 0; phase < QAM_SPS / 2; phase++) {
				accum_i[phase] += row_i[phase];
				accum_q[phase] += row_q[phase];
			}
			if (--symbol_at < 0) {
				symbol_at += (ptrdiff_t)nsym;
			}
		}
		for (int phase = 0; phase < QAM_SPS; phase++) {
			/* Unpack the phase pair: the low half is signed, borrows go up. */
			int32_t packed_i = accum_i[phase / 2], packed_q = accum_q[phase / 2];
			int32_t low_i = (int16_t)packed_i, low_q = (int16_t)packed_q;
			int32_t i = phase % 2 ? (packed_i - low_i) >> 16 : low_i;
			int32_t value_q = phase % 2 ? (packed_q - low_q) >> 16 : low_q;

			i = (i + 8) >> 4;
			value_q = (value_q + 8) >> 4;

			if (i > 511 || i < -511 || value_q > 511 || value_q < -511) {
				transmitter->clipped++;
				i = i > 511 ? 511 : (i < -511 ? -511 : i);
				value_q = value_q > 511 ? 511 : (value_q < -511 ? -511 : value_q);
			}
			out[symbol_index * QAM_SPS + phase] = esp_sdr_tx_word(i, value_q);
		}
	}
}

QAM_HOT(EVENT, qam_tx_build)
size_t qam_tx_build(struct qam_tx *transmitter, const struct qam_hdr *hdr, const uint8_t *data,
			    uint32_t *out)
{
	size_t len = map_frame(transmitter, hdr, data, 0);

	if (len > 0) {
		shape(transmitter, len / QAM_SPS, out);
	}
	return len;
}

QAM_HOT(EVENT, qam_tx_build_pair)
size_t qam_tx_build_pair(struct qam_tx *transmitter, const struct qam_hdr *header_a, const uint8_t *data_a,
				 const struct qam_hdr *header_b, const uint8_t *data_b, uint32_t *out)
{
	size_t samples_a, samples_b;

	if (!header_a->pair || !header_b->pair || header_a->mod != header_b->mod || header_a->fec != header_b->fec ||
	    header_a->ncw != header_b->ncw || header_a->full != header_b->full) {
		return 0;
	}
	samples_a = map_frame(transmitter, header_a, data_a, 0);
	samples_b = samples_a > 0 ? map_frame(transmitter, header_b, data_b, samples_a / QAM_SPS) : 0;
	if (samples_b == 0) {
		return 0;
	}
	shape(transmitter, (samples_a + samples_b) / QAM_SPS, out);
	return samples_a + samples_b;
}


QAM_HOT(SAMPLE, qam_rx_power)
float qam_rx_power(const uint32_t *words, size_t sample_count)
{
	float energy = 0.0f, mean_i = 0.0f, mean_q = 0.0f;

	/* 32-bit sums are exact for chunks of 1024 (10-bit samples). */
	for (size_t chunk_start = 0; chunk_start < sample_count; chunk_start += 1024) {
		int32_t sum_i = 0, sum_q = 0, sum_energy = 0;
		size_t chunk_end = MIN_SZ(sample_count, chunk_start + 1024);

		for (size_t j = chunk_start; j < chunk_end; j++) {
			int i = esp_sdr_rx_i(words[j]), q = esp_sdr_rx_q(words[j]);

			sum_i += i;
			sum_q += q;
			sum_energy += i * i + q * q;
		}
		energy += (float)sum_energy;
		mean_i += (float)sum_i;
		mean_q += (float)sum_q;
	}
	if (sample_count == 0) {
		return 0.0f;
	}
	mean_i /= (float)sample_count;
	mean_q /= (float)sample_count;
	return energy / (float)sample_count - mean_i * mean_i - mean_q * mean_q;
}

/* Copies on either side of a symbol that averaging may use. */
#define AVG_K 16
/* Energy map of the window for averaging: stretches of this many samples (32 cover a bank). */
#define AVG_CHUNK 512
/* A copy joins only if it matches this one this well (normalized correlation). */
#define AVG_COHERENCE 0.97f

/* Receive state while decoding one frame. */
struct rxs {
	const uint32_t *w;
	int n;
	float dcfi, dcfq;
	/* Frame start, length in transmit samples (0 until the header is known). */
	int t0;
	int len;
	/*
	 * Next symbol: position in receive samples (Q32; the sample clocks
	 * differ like the carriers, so it advances by QAM_SPS * ratio), the
	 * frame length in receive samples (Q32), derotation phasor, its step per
	 * symbol, the phase correction at a wrap.
	 */
	int64_t pos, step_q, len_q;
	struct cf rot, step, wrap;
	int count;
	/*
	 * Copy averaging (payload): up to navg loop copies per symbol, copy c
	 * (c * len_q away) phase aligned by cph[c + AVG_K].
	 */
	int navg;
	struct cf cph[2 * AVG_K + 1];
	float inv_navg;
	/* Window stretches (AVG_CHUNK samples) where the signal is on: bit per stretch. */
	uint32_t on;
};

static inline struct cf sample(const struct rxs *rx_state, int index)
{
	uint32_t word = rx_state->w[index];

	return (struct cf){(float)esp_sdr_rx_i(word) - rx_state->dcfi, (float)esp_sdr_rx_q(word) - rx_state->dcfq};
}

/* Cubic Lagrange interpolation between samples index and index + 1, fraction in [0, 1). */
static inline struct cf interp(const struct rxs *rx_state, int index, float fraction)
{
	struct cf sample_prev = sample(rx_state, index > 0 ? index - 1 : 0), sample_at = sample(rx_state, index);
	struct cf sample_next = sample(rx_state, index + 1), sample_after = sample(rx_state, index + 2);
	float mu_minus_1 = fraction - 1.0f, mu_minus_2 = fraction - 2.0f;
	float mu_plus_1 = fraction + 1.0f;
	float coef_prev = -fraction * mu_minus_1 * mu_minus_2 * (1.0f / 6.0f);
	float coef_at = mu_plus_1 * mu_minus_1 * mu_minus_2 * 0.5f;
	float coef_next = -mu_plus_1 * fraction * mu_minus_2 * 0.5f;
	float coef_after = mu_plus_1 * fraction * mu_minus_1 * (1.0f / 6.0f);

	return (struct cf){coef_prev * sample_prev.re + coef_at * sample_at.re + coef_next * sample_next.re + coef_after * sample_after.re,
			   coef_prev * sample_prev.im + coef_at * sample_at.im + coef_next * sample_next.im + coef_after * sample_after.im};
}

/*
 * Averaged symbol sample: every copy of this frame position in the window
 * (pos + c * len_q for integer c), each phase aligned, the sum scaled back to
 * one copy. pos runs on without wrapping; the copies cover the window.
 */
static struct cf next_y_avg(struct rxs *rx_state)
{
	struct cf acc = {0.0f, 0.0f}, y;
	float frame_len_fraction = (float)rx_state->len_q * 2.3283064e-10f;
	float position_fraction = (float)rx_state->pos * 2.3283064e-10f;
	int copy = (int)ceilf((1.0f - position_fraction) / frame_len_fraction), used = 0;
	int64_t position_q32 = rx_state->pos + (int64_t)copy * rx_state->len_q;

	for (; used < rx_state->navg && copy <= AVG_K; copy++, position_q32 += rx_state->len_q) {
		int index = (int)(position_q32 >> 32);
		struct cf aligned;

		if (copy < -AVG_K || index < 1) {
			continue;
		}
		if (index + 2 >= rx_state->n) {
			break;
		}
		/* Not this copy: it did not match, or the transmitter was off there. */
		if ((rx_state->cph[copy + AVG_K].re == 0.0f && rx_state->cph[copy + AVG_K].im == 0.0f) ||
		    !(rx_state->on & (1UL << ((index + 1) / AVG_CHUNK)))) {
			continue;
		}
		aligned = cmul(interp(rx_state, index, (float)(uint32_t)position_q32 * 2.3283064e-10f), rx_state->cph[copy + AVG_K]);
		acc.re += aligned.re;
		acc.im += aligned.im;
		used++;
	}
	if (used > 0) {
		float scale = 1.0f / (float)used;

		acc.re *= scale;
		acc.im *= scale;
	}
	y = cmul(acc, rx_state->rot);
	rx_state->pos += rx_state->step_q;
	rx_state->rot = cmul(rx_state->rot, rx_state->step);
	if (++rx_state->count == 256) {
		float norm = 1.0f / sqrtf(rx_state->rot.re * rx_state->rot.re + rx_state->rot.im * rx_state->rot.im);

		rx_state->rot.re *= norm;
		rx_state->rot.im *= norm;
		rx_state->count = 0;
	}
	return y;
}

/* Next symbol spaced sample, derotated, following the cyclic frame across the window end. */
static inline struct cf next_y(struct rxs *rx_state)
{
	int index = (int)(rx_state->pos >> 32);
	struct cf output;

	if (rx_state->navg > 1) {
		return next_y_avg(rx_state);
	}

	if (index + 2 >= rx_state->n) {
		if (rx_state->len_q == 0) {
			return (struct cf){0.0f, 0.0f};
		}
		rx_state->pos -= rx_state->len_q;
		rx_state->rot = cmul(rx_state->rot, rx_state->wrap);
		index = (int)(rx_state->pos >> 32);
	}
	output = cmul(interp(rx_state, index, (float)(uint32_t)rx_state->pos * 2.3283064e-10f), rx_state->rot);
	rx_state->pos += rx_state->step_q;
	rx_state->rot = cmul(rx_state->rot, rx_state->step);
	if (++rx_state->count == 256) {
		float norm = 1.0f / sqrtf(rx_state->rot.re * rx_state->rot.re + rx_state->rot.im * rx_state->rot.im);

		rx_state->rot.re *= norm;
		rx_state->rot.im *= norm;
		rx_state->count = 0;
	}
	return output;
}

/* Schmidl-Cox runs on every SEARCH_STEP-th sample: two symbols. */
#define SEARCH_STEP (2 * QAM_SPS)
#define SEARCH_HALF (QAM_PRE_HALF * QAM_SPS / SEARCH_STEP)
/* Stop once past a clear peak: the metric falls as (1 - d / SEARCH_HALF)^2. */
#define SEARCH_CLEAR 0.7f
#define SEARCH_PAST  0.25f

/*
 * Schmidl-Cox over u(i) = x(SEARCH_STEP i) - dc, halves of SEARCH_HALF
 * subsamples, i from imin to imax. Returns the best i (or -1), its metric
 * and the correlation there.
 */
QAM_HOT(SAMPLE, search)
static int search(const uint32_t *words, int dci, int dcq, int imin, int imax, float *metric,
			  float *pr_best, float *pi_best)
{
	const int half = SEARCH_HALF, step = SEARCH_STEP, lag = SEARCH_HALF * SEARCH_STEP;
	int32_t corr_re = 0, corr_im = 0, energy_first = 0, energy_second = 0;
	int best_i = -1;
	float best = 0.0f, bpr = 0.0f, bpi = 0.0f;
	const uint32_t *cursor = &words[imin * step];

	for (int pair_index = 0; pair_index < half; pair_index++) {
		uint32_t word_first = cursor[pair_index * step], word_second = cursor[pair_index * step + lag];
		int first_i = esp_sdr_rx_i(word_first) - dci, first_q = esp_sdr_rx_q(word_first) - dcq;
		int second_i = esp_sdr_rx_i(word_second) - dci, second_q = esp_sdr_rx_q(word_second) - dcq;

		corr_re += first_i * second_i + first_q * second_q;
		corr_im += first_q * second_i - first_i * second_q;
		energy_first += first_i * first_i + first_q * first_q;
		energy_second += second_i * second_i + second_q * second_q;
	}
	for (int i = imin;; i++, cursor += step) {
		float metric_numerator = (float)corr_re * (float)corr_re + (float)corr_im * (float)corr_im;
		float den = (float)energy_first * (float)energy_second;

		if (metric_numerator > best * den && den > 0.0f) {
			best = metric_numerator / den;
			best_i = i;
			bpr = (float)corr_re;
			bpi = (float)corr_im;
		} else if (best > SEARCH_CLEAR && metric_numerator < SEARCH_PAST * best * den) {
			break;
		}
		if (i == imax) {
			break;
		}
		/* Slide: drop the products at the cursor, add those one lag (h) ahead. */
		uint32_t word_first = cursor[0], word_second = cursor[lag], word_third = cursor[2 * lag];
		int first_i = esp_sdr_rx_i(word_first) - dci, first_q = esp_sdr_rx_q(word_first) - dcq;
		int second_i = esp_sdr_rx_i(word_second) - dci, second_q = esp_sdr_rx_q(word_second) - dcq;
		int third_i = esp_sdr_rx_i(word_third) - dci, third_q = esp_sdr_rx_q(word_third) - dcq;
		int second_energy = second_i * second_i + second_q * second_q;

		corr_re += second_i * third_i + second_q * third_q - (first_i * second_i + first_q * second_q);
		corr_im += second_q * third_i - second_i * third_q - (first_q * second_i - first_i * second_q);
		energy_first += second_energy - (first_i * first_i + first_q * first_q);
		energy_second += third_i * third_i + third_q * third_q - second_energy;
	}
	*metric = best;
	*pr_best = bpr;
	*pi_best = bpi;
	return best_i;
}

/* |sum over the first syms preamble symbols of y(start + QAM_SPS symbol) phasors[symbol] conj(a_symbol)|^2. */
QAM_HOT(SAMPLE, preamble_corr)
static float preamble_corr(const struct rxs *rx_state, const struct cf *phasors, int start, int syms)
{
	struct cf sum = {0.0f, 0.0f};

	for (int symbol = 0; symbol < syms; symbol++) {
		struct cf phased = cmul(sample(rx_state, start + symbol * QAM_SPS), phasors[symbol]);
		unsigned int point = preamble[symbol % QAM_PRE_HALF];

		/* y * conj(a), a = (+-1 +-j) / sqrt(2) without the scale. */
		float signed_re = (point & 2U) ? phased.re : -phased.re, signed_im = (point & 2U) ? phased.im : -phased.im;
		float swapped_re = (point & 1U) ? phased.im : -phased.im, swapped_im = (point & 1U) ? -phased.re : phased.re;

		sum.re += signed_re + swapped_re;
		sum.im += signed_im + swapped_im;
	}
	return 0.5f * (sum.re * sum.re + sum.im * sum.im);
}

/* Solve the Hermitian positive definite a x = v (Cholesky); false if singular. */
static bool solve(struct cf matrix[UNK][UNK], struct cf rhs[UNK], struct cf solution[UNK])
{
	struct cf lower[UNK][UNK];
	struct cf forward[UNK];
	float inv[UNK];

	memset(lower, 0, sizeof(lower));
	for (int j = 0; j < UNK; j++) {
		float diagonal = matrix[j][j].re;

		for (int k = 0; k < j; k++) {
			diagonal -= lower[j][k].re * lower[j][k].re + lower[j][k].im * lower[j][k].im;
		}
		if (diagonal <= 0.0f) {
			return false;
		}
		diagonal = sqrtf(diagonal);
		inv[j] = 1.0f / diagonal;
		lower[j][j] = (struct cf){diagonal, 0.0f};
		for (int i = j + 1; i < UNK; i++) {
			struct cf sum = matrix[i][j];

			for (int k = 0; k < j; k++) {
				/* sum -= lower[i][k] * conj(lower[j][k]) */
				sum.re -= lower[i][k].re * lower[j][k].re + lower[i][k].im * lower[j][k].im;
				sum.im -= lower[i][k].im * lower[j][k].re - lower[i][k].re * lower[j][k].im;
			}
			lower[i][j] = (struct cf){sum.re * inv[j], sum.im * inv[j]};
		}
	}
	/* L z = v, then L^H x = z. */
	for (int i = 0; i < UNK; i++) {
		struct cf sum = rhs[i];

		for (int k = 0; k < i; k++) {
			struct cf product = cmul(lower[i][k], forward[k]);

			sum.re -= product.re;
			sum.im -= product.im;
		}
		forward[i] = (struct cf){sum.re * inv[i], sum.im * inv[i]};
	}
	for (int i = UNK - 1; i >= 0; i--) {
		struct cf sum = forward[i];

		for (int k = i + 1; k < UNK; k++) {
			/* conj(l[k][i]) * x[k] */
			struct cf conjugate = {lower[k][i].re, -lower[k][i].im};
			struct cf product = cmul(conjugate, solution[k]);

			sum.re -= product.re;
			sum.im -= product.im;
		}
		solution[i] = (struct cf){sum.re * inv[i], sum.im * inv[i]};
	}
	return true;
}

/* Equalizer and decision directed phase loop. */
struct eq {
	struct cf w[TAPS], b;
	/* The last TAPS inputs twice over, so a window never wraps. */
	struct cf ring[2 * TAPS];
	int pos;
	/* exp(-j theta), the loop's integrator, symbols since renormalizing. */
	struct cf rot;
	float nu;
	int count;
	float sig, err;
	/* LMS step, normalized by the input power (0: taps fixed after training). */
	float mu, mu_b;
};

static inline struct cf eq_out(struct eq *equalizer, struct cf input)
{
	struct cf output = equalizer->b;
	const struct cf *window;

	equalizer->ring[equalizer->pos] = input;
	equalizer->ring[equalizer->pos + TAPS] = input;
	if (++equalizer->pos == TAPS) {
		equalizer->pos = 0;
	}
	/* Oldest first: ring[pos .. pos + TAPS - 1]. */
	window = &equalizer->ring[equalizer->pos];
	for (int tap = 0; tap < TAPS; tap++) {
		output.re += equalizer->w[tap].re * window[tap].re - equalizer->w[tap].im * window[tap].im;
		output.im += equalizer->w[tap].re * window[tap].im + equalizer->w[tap].im * window[tap].re;
	}
	return cmul(output, equalizer->rot);
}

static inline void eq_track(struct eq *equalizer, struct cf output, struct cf decision)
{
	float error_re = output.re - decision.re, error_im = output.im - decision.im;

	if (equalizer->mu > 0.0f && (equalizer->count & (QAM_LMS_EVERY - 1)) == 0) {
		/*
		 * Decision directed LMS on the taps: the error back before the
		 * phase loop's rotation, w -= mu e conj(x).
		 */
		struct cf error_back = cmul((struct cf){error_re, error_im}, (struct cf){equalizer->rot.re, -equalizer->rot.im});
		const struct cf *window = &equalizer->ring[equalizer->pos];

		for (int tap = 0; tap < TAPS; tap++) {
			equalizer->w[tap].re -= equalizer->mu * (error_back.re * window[tap].re + error_back.im * window[tap].im);
			equalizer->w[tap].im -= equalizer->mu * (error_back.im * window[tap].re - error_back.re * window[tap].im);
		}
		equalizer->b.re -= equalizer->mu * equalizer->mu_b * error_back.re;
		equalizer->b.im -= equalizer->mu * equalizer->mu_b * error_back.im;
	}
	/* Im(z conj(d)): weighs the outer points more, saves a division. */
	float phase_error = output.im * decision.re - output.re * decision.im;
	float delta;

	equalizer->sig += decision.re * decision.re + decision.im * decision.im;
	equalizer->err += error_re * error_re + error_im * error_im;
	equalizer->nu += QAM_PLL_KI * phase_error;
	delta = QAM_PLL_KP * phase_error + equalizer->nu;
	/* rot *= exp(-j delta), small angle. */
	equalizer->rot = cmul(equalizer->rot, (struct cf){1.0f - 0.5f * delta * delta, -delta});
	if (++equalizer->count == 64) {
		float norm = 1.0f / sqrtf(equalizer->rot.re * equalizer->rot.re + equalizer->rot.im * equalizer->rot.im);

		equalizer->rot.re *= norm;
		equalizer->rot.im *= norm;
		equalizer->count = 0;
	}
}

static inline unsigned int slice(float value, unsigned int k, float inv_c, float scale, float *level)
{
	float position = (value * inv_c + (float)(k - 1U)) * 0.5f + 0.5f;
	int i = position > 0.0f ? (int)position : 0;

	if (i > (int)k - 1) {
		i = (int)k - 1;
	}
	*level = scale * (float)(2 * i - (int)(k - 1U));
	return (unsigned int)i;
}

/* Least squares equalizer over the preamble; false if it is singular. */
ESP_SDR_CODE(EVENT, train)
static bool train(struct qam_rx *receiver, struct rxs *rx_state, struct eq *equalizer, struct qam_rx_info *info)
{
	struct cf normal_matrix[UNK][UNK], cross_vector[UNK], solution[UNK];
	struct cf *ytr = (struct cf *)receiver->ytr;
	float trace = 0.0f, side = 0.0f;

	for (int symbol = 0; symbol < QAM_PRE_SYMS + HALF; symbol++) {
		ytr[symbol] = next_y(rx_state);
	}
	memset(normal_matrix, 0, sizeof(normal_matrix));
	memset(cross_vector, 0, sizeof(cross_vector));
	for (int symbol = HALF; symbol < QAM_PRE_SYMS; symbol++) {
		struct cf regressor[UNK];
		struct cf reference = qpsk_point(preamble[symbol % QAM_PRE_HALF]);

		for (int tap = 0; tap < TAPS; tap++) {
			regressor[tap] = ytr[symbol - HALF + tap];
		}
		regressor[TAPS] = (struct cf){1.0f, 0.0f};
		for (int i = 0; i < UNK; i++) {
			/* conj(x_i) x_j and conj(x_i) d */
			for (int j = i; j < UNK; j++) {
				normal_matrix[i][j].re += regressor[i].re * regressor[j].re + regressor[i].im * regressor[j].im;
				normal_matrix[i][j].im += regressor[i].re * regressor[j].im - regressor[i].im * regressor[j].re;
			}
			cross_vector[i].re += regressor[i].re * reference.re + regressor[i].im * reference.im;
			cross_vector[i].im += regressor[i].re * reference.im - regressor[i].im * reference.re;
		}
	}
	for (int i = 0; i < UNK; i++) {
		for (int j = 0; j < i; j++) {
			normal_matrix[i][j] = (struct cf){normal_matrix[j][i].re, -normal_matrix[j][i].im};
		}
		trace += normal_matrix[i][i].re;
	}
	for (int i = 0; i < UNK; i++) {
		normal_matrix[i][i].re += 1e-4f * trace / UNK;
	}
	if (!solve(normal_matrix, cross_vector, solution)) {
		return false;
	}
	memset(equalizer, 0, sizeof(*equalizer));
	equalizer->rot = (struct cf){1.0f, 0.0f};
	for (int tap = 0; tap < TAPS; tap++) {
		equalizer->w[tap] = solution[tap];
		/* The ring then holds y(PRE - HALF - 1 .. PRE + HALF - 1), oldest first. */
		equalizer->ring[tap] = equalizer->ring[tap + TAPS] = ytr[QAM_PRE_SYMS - TAPS + HALF + tap];
		receiver->w_re[tap] = solution[tap].re;
		receiver->w_im[tap] = solution[tap].im;
		if (tap != HALF) {
			side += solution[tap].re * solution[tap].re + solution[tap].im * solution[tap].im;
		}
	}
	equalizer->b = solution[TAPS];
	{
		float power_y = 0.0f;

		for (int symbol = 0; symbol < QAM_PRE_SYMS; symbol++) {
			power_y += ytr[symbol].re * ytr[symbol].re + ytr[symbol].im * ytr[symbol].im;
		}
		power_y /= QAM_PRE_SYMS;
		equalizer->mu = QAM_LMS_MU * QAM_LMS_EVERY / ((float)TAPS * power_y);
		/* The bias input is 1, not py. */
		equalizer->mu_b = power_y;
	}
	receiver->b_re = solution[TAPS].re;
	receiver->b_im = solution[TAPS].im;
	info->isi_db = 10.0f * log10f((solution[HALF].re * solution[HALF].re + solution[HALF].im * solution[HALF].im) /
				      (side + 1e-20f));
	return true;
}

/* Demap the payload into the interleaved codeword buffer. */
QAM_HOT(SAMPLE, demod_payload)
static void demod_payload(struct qam_rx *receiver, struct rxs *rx_state, struct eq *equalizer,
				  const struct qam_hdr *hdr)
{
	uint8_t *codewords = receiver->cw;
	unsigned int q = hdr->mod + 1U, k = 1U << q, bps = 2U * q;
	unsigned int nbits = 0, pos = 0, unit = 0;
	size_t j = 0, coded_bytes;
	float level_scale = axis_scale(k), inv_cs = 1.0f / level_scale;
	size_t nsym;
	uint32_t acc = 0;
	struct layout frame_layout;

	(void)hdr_layout(hdr, &frame_layout);
	coded_bytes = frame_layout.coded;
	nsym = (coded_bytes * 8U + bps - 1U) / bps;

	for (size_t symbol_index = 0; symbol_index < nsym; symbol_index++) {
		struct cf output = eq_out(equalizer, next_y(rx_state));
		struct cf decision;
		unsigned int index_i = slice(output.re, k, inv_cs, level_scale, &decision.re);
		unsigned int index_q = slice(output.im, k, inv_cs, level_scale, &decision.im);

		eq_track(equalizer, output, decision);
#ifdef QAM_DEBUG
		{
			extern void qam_debug_sym(size_t symbol_index, struct cf output, struct cf decision);

			qam_debug_sym(symbol_index, output, decision);
		}
#endif
		acc = (acc << bps) | ((index_i ^ (index_i >> 1)) << q) | (index_q ^ (index_q >> 1));
		nbits += bps;
		while (nbits >= 8 && j < coded_bytes) {
			nbits -= 8;
			codewords[unit * QAM_UNIT + unit_start(&frame_layout, unit) + pos] = (uint8_t)(acc >> nbits);
			j++;
			interleave_next(&frame_layout, &unit, &pos);
		}
	}
}

_Static_assert(sizeof(struct eq) <= sizeof(((struct qam_rx *)0)->eq), "qam_rx.eq too small");

/* Between qam_rx_begin*() and qam_rx_finish(). */
struct rx_job {
	struct rxs r;
	uint32_t prof_t;
};

_Static_assert(sizeof(struct rx_job) <= sizeof(((struct qam_rx *)0)->job), "qam_rx.job too small");

/* DC of every SEARCH_STEP-th sample; returns the integer DC for the search. */
static void dc_estimate(struct rxs *rx_state, int *dci, int *dcq)
{
	int32_t sum_i = 0, sum_q = 0, cnt = 0;

	for (int sample_index = 0; sample_index < rx_state->n; sample_index += SEARCH_STEP) {
		sum_i += esp_sdr_rx_i(rx_state->w[sample_index]);
		sum_q += esp_sdr_rx_q(rx_state->w[sample_index]);
		cnt++;
	}
	rx_state->dcfi = (float)sum_i / (float)cnt;
	rx_state->dcfq = (float)sum_q / (float)cnt;
	*dci = (sum_i + cnt / 2) / cnt;
	*dcq = (sum_q + cnt / 2) / cnt;
}

/*
 * Copy averaging from here on (the payload): how many copies the window
 * holds, and each copy's phase against the one at the current position,
 * measured from the samples (offset times the period plus phase noise).
 */
static void setup_avg(struct rxs *rx_state, int want)
{
	int len = (int)(rx_state->len_q >> 32), index = (int)(rx_state->pos >> 32);
	int fit = len > 0 ? (rx_state->n - 4) / len : 0;

	rx_state->navg = MIN_INT(MIN_INT(want, fit), 2 * AVG_K + 1);
	if (rx_state->navg < 2) {
		rx_state->navg = 0;
		return;
	}
	rx_state->inv_navg = 1.0f / (float)rx_state->navg;
	/* Energy per stretch (every 4th sample): on where above half the loudest. */
	{
		float chunk_energy[32] = {0}, emax = 0.0f;
		int nch = MIN_INT((rx_state->n + AVG_CHUNK - 1) / AVG_CHUNK, 32);

		for (int k = 0; k < nch; k++) {
			for (int sample_index = k * AVG_CHUNK; sample_index < MIN_INT((k + 1) * AVG_CHUNK, rx_state->n); sample_index += 4) {
				struct cf value = sample(rx_state, sample_index);

				chunk_energy[k] += value.re * value.re + value.im * value.im;
			}
			emax = chunk_energy[k] > emax ? chunk_energy[k] : emax;
		}
		rx_state->on = 0;
		for (int k = 0; k < nch; k++) {
			if (chunk_energy[k] > 0.5f * emax) {
				rx_state->on |= 1UL << k;
			}
		}
	}
	for (int copy = -AVG_K; copy <= AVG_K; copy++) {
		struct cf correlation = {0.0f, 0.0f};
		float energy_this = 0.0f, energy_copy = 0.0f;
		/* A stretch of this copy and of copy c, both inside the window. */
		int start = index - WRAP_OVERLAP / 2, sh = copy * len;

		if (start + sh < 1) {
			start = 1 - sh;
		}
		if (start < 1) {
			start = 1;
		}
		if (start + sh + WRAP_OVERLAP + 3 > rx_state->n) {
			start = rx_state->n - 3 - WRAP_OVERLAP - sh;
		}
		if (copy == 0) {
			rx_state->cph[copy + AVG_K] = (struct cf){1.0f, 0.0f};
			continue;
		}
		if (start < 1 || start + WRAP_OVERLAP + 3 > rx_state->n) {
			rx_state->cph[copy + AVG_K] = (struct cf){0.0f, 0.0f};
			continue;
		}
		for (int sample_index = start; sample_index < start + WRAP_OVERLAP; sample_index++) {
			struct cf sample_copy = sample(rx_state, sample_index + sh), sample_this = sample(rx_state, sample_index);

			correlation.re += sample_copy.re * sample_this.re + sample_copy.im * sample_this.im;
			correlation.im += sample_copy.im * sample_this.re - sample_copy.re * sample_this.im;
			energy_this += sample_this.re * sample_this.re + sample_this.im * sample_this.im;
			energy_copy += sample_copy.re * sample_copy.re + sample_copy.im * sample_copy.im;
		}
		{
			float magnitude = sqrtf(correlation.re * correlation.re + correlation.im * correlation.im);

			/* exp(-j arg d): copy c back onto this one; none if they do not match. */
			rx_state->cph[copy + AVG_K] = magnitude > AVG_COHERENCE * sqrtf(energy_this * energy_copy)
						    ? (struct cf){correlation.re / magnitude, -correlation.im / magnitude}
						    : (struct cf){0.0f, 0.0f};
		}
	}
}

/* Fine timing against the known preamble: whole symbols first, then samples. */
static inline __attribute__((always_inline)) int timing_fine_search(const struct rxs *rxs, struct cf *phasor, int t_center,
						 float cfo, float *correlation_best)
{
	struct cf step = cis(-ESP_SDR_TAU_F * cfo * QAM_SPS);
	struct cf current = {1.0f, 0.0f};
	int center = t_center, tbest = 0;
	float cbest = -1.0f;

	for (int symbol = 0; symbol < QAM_PRE_SYMS; symbol++) {
		phasor[symbol] = current;
		current = cmul(current, step);
	}
	for (int pass = 0; pass < 2; pass++) {
		int range_low = pass == 0 ? -FINE_RANGE : -(QAM_SPS - 1);
		int range_high = pass == 0 ? FINE_RANGE : QAM_SPS - 1;
		int stride = pass == 0 ? QAM_SPS : 1;

		for (int tau = range_low; tau <= range_high; tau += stride) {
			int candidate = center + tau;
			float metric;

			if (candidate < 0 || (pass == 1 && tau == 0)) {
				continue;
			}
			/* One half is enough to pick the symbol. */
			metric = preamble_corr(rxs, phasor, candidate,
					       pass == 0 ? QAM_PRE_HALF : QAM_PRE_SYMS);
#ifdef QAM_DEBUG
			if (getenv("TAU")) {
				printf("tau %d %.3g\n", candidate - t_center, (double)metric);
			}
#endif
			if (metric > cbest) {
				cbest = metric;
				tbest = candidate;
			}
		}
		center = tbest;
		if (pass == 0) {
			cbest = preamble_corr(rxs, phasor, tbest, QAM_PRE_SYMS);
		}
	}
	*correlation_best = cbest;
	return tbest;
}

/* The preamble correlation against the energy of the samples it covers, 0 to 1. */
static inline __attribute__((always_inline)) float preamble_xcorr(const struct rxs *rxs, int start, float correlation)
{
	float energy = 0.0f;

	for (int symbol = 0; symbol < QAM_PRE_SYMS; symbol++) {
		struct cf sample_value = sample(rxs, start + symbol * QAM_SPS);

		energy += sample_value.re * sample_value.re + sample_value.im * sample_value.im;
	}
	return energy > 0.0f ? correlation / (energy * (float)QAM_PRE_SYMS) : 0.0f;
}

/* Offset again at the full rate over the preamble, edges excluded (pulse tails). */
static inline __attribute__((always_inline)) float cfo_refine(const struct rxs *rxs)
{
	struct cf product = {0.0f, 0.0f};
	const int lag = QAM_PRE_HALF * QAM_SPS;

	for (int sample_index = QAM_SPAN * QAM_SPS / 2; sample_index < lag - QAM_SPAN * QAM_SPS / 2; sample_index++) {
		struct cf sample_first = sample(rxs, rxs->t0 + sample_index), sample_second = sample(rxs, rxs->t0 + sample_index + lag);

		product.re += sample_first.re * sample_second.re + sample_first.im * sample_second.im;
		product.im += sample_first.im * sample_second.re - sample_first.re * sample_second.im;
	}
	return -atan2f(product.im, product.re) / (ESP_SDR_TAU_F * (float)lag);
}

/* Header: each new sample y(k + HALF) yields the output for symbol k. */
static inline __attribute__((always_inline)) void header_bytes_demod(struct rxs *rxs, struct eq *equalizer, uint8_t *header_bytes)
{
	memset(header_bytes, 0, QAM_HDR_BYTES);
	for (int symbol = 0; symbol < QAM_HDR_SYMS; symbol++) {
		struct cf output = eq_out(equalizer, next_y(rxs));
		struct cf decision = {output.re > 0.0f ? 0.70710678f : -0.70710678f,
			       output.im > 0.0f ? 0.70710678f : -0.70710678f};

		header_bytes[symbol / 4] |=
			(uint8_t)((((output.re > 0.0f) << 1) | (output.im > 0.0f)) << (6 - 2 * (symbol % 4)));
		eq_track(equalizer, output, decision);
	}
}

/*
 * The frame wraps: its end comes from the copy before. Both copies overlap at the window end;
 * their phase step there (offset plus phase noise over one period) replaces the one the offset
 * estimate predicts.
 */
static inline __attribute__((always_inline)) void wrap_phase_estimate(struct rxs *rxs, int window_samples)
{
	struct cf correlation = {0.0f, 0.0f};
	int from = MAX_INT(rxs->t0, rxs->len), end = MIN_INT(window_samples, from + WRAP_OVERLAP);

	for (int sample_index = from; sample_index < end; sample_index++) {
		struct cf sample_late = sample(rxs, sample_index), sample_early = sample(rxs, sample_index - rxs->len);

		correlation.re += sample_late.re * sample_early.re + sample_late.im * sample_early.im;
		correlation.im += sample_late.im * sample_early.re - sample_late.re * sample_early.im;
	}
	if (end - from >= WRAP_OVERLAP / 4) {
		float magnitude = sqrtf(correlation.re * correlation.re + correlation.im * correlation.im);

		if (magnitude > 0.0f) {
			rxs->wrap = (struct cf){correlation.re / magnitude, correlation.im / magnitude};
		}
	}
}

/*
 * From a coarse start and offset: fine timing, the offset again, training
 * and the header. Leaves rx->job ready for the payload.
 */
ESP_SDR_CODE(EVENT, acquire)
static int acquire(struct qam_rx *receiver, size_t window_samples, int t_center, float cfo, struct qam_hdr *hdr,
		   struct qam_rx_info *info)
{
	struct rx_job *j = (struct rx_job *)receiver->job;
	int tbest;
	float ratio, cbest;
	struct cf *phasors = (struct cf *)receiver->ph;
	struct eq *equalizer = (struct eq *)receiver->eq;
	uint8_t header_bytes[QAM_HDR_BYTES];
	uint32_t prof_t = j->prof_t;

	tbest = timing_fine_search(&j->r, phasors, t_center, cfo, &cbest);
	info->xcorr = preamble_xcorr(&j->r, tbest, cbest);
	j->r.t0 = tbest;
	info->start = tbest;
	if (info->xcorr < XCORR_MIN) {
		PROF(1);
		return QAM_RX_NONE;
	}

	cfo = cfo_refine(&j->r);
	info->cfo_hz = cfo * 80e6f;
	PROF(1);

	/* Receive samples per transmit sample, from the carrier offset (one crystal each). */
	ratio = receiver->carrier_hz > 0.0f ? 1.0f - info->cfo_hz / receiver->carrier_hz : 1.0f;
	j->r.pos = (int64_t)j->r.t0 << 32;
	j->r.step_q = (int64_t)((double)QAM_SPS * (double)ratio * 4294967296.0);
	j->r.rot = cis(-ESP_SDR_TAU_F * cfo * (float)j->r.t0);
	j->r.step = cis(-ESP_SDR_TAU_F * cfo * QAM_SPS * ratio);
	if (!train(receiver, &j->r, equalizer, info)) {
		return QAM_RX_NONE;
	}
	PROF(2);

	header_bytes_demod(&j->r, equalizer, header_bytes);
	PROF(3);
	if (!hdr_unpack(header_bytes, hdr)) {
		return QAM_RX_HEADER;
	}
	/* A pair loops two frames: the copies repeat after both. */
	j->r.len = (int)qam_hdr_frame_samples(hdr) * (hdr->pair ? 2 : 1);
	if (hdr->mod >= QAM_MODS || j->r.len == 0 || j->r.len > (int)window_samples) {
		return QAM_RX_HEADER;
	}
	j->r.len_q = (int64_t)((double)j->r.len * (double)ratio * 4294967296.0);
	j->r.wrap = cis(ESP_SDR_TAU_F * cfo * (float)j->r.len);
	/*
	 * The equalizer reads HALF symbols past the frame end and interpolation
	 * two samples more: measure whenever those reads leave the window.
	 */
	if (j->r.t0 + j->r.len + (HALF + 1) * QAM_SPS + 3 > (int)window_samples) {
		wrap_phase_estimate(&j->r, (int)window_samples);
	}

	if (receiver->avg > 1) {
		setup_avg(&j->r, receiver->avg);
	}
	j->prof_t = prof_t;
	return 0;
}

int qam_rx_begin(struct qam_rx *receiver, const uint32_t *words, size_t window_samples, struct qam_hdr *hdr,
		 struct qam_rx_info *info)
{
	struct rx_job *j = (struct rx_job *)receiver->job;
	int imin = (FINE_RANGE + SEARCH_STEP - 1) / SEARCH_STEP;
	int imax = ((int)window_samples - QAM_SEARCH_MARGIN) / SEARCH_STEP;
	int ibest, dci, dcq;
	float best, pbr, pbi;
	uint32_t prof_t = clk();

	preamble_init();
	memset(info, 0, sizeof(*info));
	memset(j, 0, sizeof(*j));
	j->r.w = words;
	j->r.n = (int)window_samples;
	if (imax <= imin) {
		return QAM_RX_NONE;
	}
	dc_estimate(&j->r, &dci, &dcq);
	ibest = search(words, dci, dcq, imin, imax, &best, &pbr, &pbi);
	PROF(0);
	info->metric = best;
#ifdef QAM_DEBUG
	if (getenv("TAU")) {
		printf("coarse %d metric %.4f\n", ibest * SEARCH_STEP, (double)best);
	}
#endif
	if (ibest < 0 || best < METRIC_MIN) {
		return QAM_RX_NONE;
	}
	j->prof_t = prof_t;
	/* Coarse offset (cycles per sample) from the half lag. */
	return acquire(receiver, window_samples, ibest * SEARCH_STEP,
		       -atan2f(pbi, pbr) / (ESP_SDR_TAU_F * (float)(SEARCH_HALF * SEARCH_STEP)),
		       hdr, info);
}

int qam_rx_begin_at(struct qam_rx *receiver, const uint32_t *words, size_t window_samples, int start, float cfo_hz,
		    struct qam_hdr *hdr, struct qam_rx_info *info)
{
	struct rx_job *j = (struct rx_job *)receiver->job;
	int dci, dcq;

	preamble_init();
	memset(info, 0, sizeof(*info));
	memset(j, 0, sizeof(*j));
	j->r.w = words;
	j->r.n = (int)window_samples;
	j->prof_t = clk();
	if (start < 0 || start + QAM_SEARCH_MARGIN > (int)window_samples) {
		return QAM_RX_NONE;
	}
	dc_estimate(&j->r, &dci, &dcq);
	info->metric = 1.0f;
	return acquire(receiver, window_samples, start, cfo_hz / 80e6f, hdr, info);
}

int qam_rx_finish(struct qam_rx *receiver, const struct qam_hdr *hdr, struct qam_rx_info *info)
{
	struct rx_job *j = (struct rx_job *)receiver->job;
	struct eq *equalizer = (struct eq *)receiver->eq;
	uint32_t prof_t = j->prof_t;

	demod_payload(receiver, &j->r, equalizer, hdr);
	info->mer_db = 10.0f * log10f(equalizer->sig / (equalizer->err + 1e-20f));
	PROF(4);

	{
		struct layout frame_layout;

		(void)hdr_layout(hdr, &frame_layout);
		for (unsigned int unit = 0; unit < frame_layout.ncw; unit++) {
			uint8_t *unit_bytes = &receiver->cw[unit * QAM_UNIT];
			int ret = 0;

			if (hdr->fec == QAM_FEC_RS) {
				unsigned int start_offset = unit_start(&frame_layout, unit);

				/* A shortened unit's virtual zeros must stay zero. */
				memset(unit_bytes, 0, start_offset);
				ret = rs_decode(unit_bytes);
				for (unsigned int i = 0; i < start_offset && ret >= 0; i++) {
					ret = unit_bytes[i] == 0 ? ret : -1;
				}
			} else if (hdr->fec == QAM_FEC_HAMMING) {
				for (unsigned int block = 0; block < unit_len(&frame_layout, unit) && ret >= 0; block += HAM_N) {
					int block_errors = ham_decode(&unit_bytes[block]);

					ret = block_errors < 0 ? -1 : ret + block_errors;
				}
			}
			if (ret < 0) {
				info->failed++;
			} else {
				info->corrected += ret;
			}
		}
		PROF(5);
		if (info->failed > 0) {
			return QAM_RX_DATA;
		}
		if (frame_layout.ncw > 0) {
			uint32_t crc = 0xffffffffU, got = 0;

			for (size_t data_index = 0; data_index < frame_layout.user + QAM_CRC_BYTES; data_index++) {
				uint8_t byte_value = receiver->cw[data_slot(&frame_layout, (enum qam_fec)hdr->fec, data_index)];

				if (data_index < frame_layout.user) {
					crc = crc32_update(crc, &byte_value, 1);
				} else {
					got |= (uint32_t)byte_value << (8 * (data_index - frame_layout.user));
				}
			}
			if (~crc != got) {
				return QAM_RX_DATA;
			}
		}
	}
	return 0;
}

int qam_rx_decode(struct qam_rx *receiver, const uint32_t *words, size_t window_samples, struct qam_hdr *hdr,
		  struct qam_rx_info *info)
{
	int ret = qam_rx_begin(receiver, words, window_samples, hdr, info);

	return ret != 0 ? ret : qam_rx_finish(receiver, hdr, info);
}

void qam_rx_data(const struct qam_rx *receiver, const struct qam_hdr *hdr, uint8_t *out)
{
	struct layout frame_layout;

	if (!hdr_layout(hdr, &frame_layout)) {
		return;
	}
	for (size_t data_index = 0; data_index < frame_layout.user; data_index++) {
		out[data_index] = receiver->cw[data_slot(&frame_layout, (enum qam_fec)hdr->fec, data_index)];
	}
}
