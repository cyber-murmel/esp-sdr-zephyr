/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Soft LoRa receiver: coding chain and frame state machine, bit exact with the coding chain and
 * the receiver logic of apps/lora/tools/lora_ref.py (function names in the comments). The
 * signal processing is in lora_dsp.h.
 */

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <esp_sdr/lora_phy.h>

#include "lora_dsp.h"

/* Hot code in IRAM on the S3 (the flash cache would thrash on the state machine and the soft
 * float library), never inlined into a caller placed elsewhere. */
#include <esp_sdr/esp_sdr_place.h>
#ifdef LORA_PHY_IRAM
#define LORA_HOT(fn) ESP_SDR_HOT_WITH(PACED_SAMPLE, fn, noinline, noclone)
#else
#define LORA_HOT(fn)
#endif

const uint8_t lora_brt[256] = {
#define R2(n) n, n + 128, n + 64, n + 192
#define R4(n) R2(n), R2(n + 32), R2(n + 16), R2(n + 48)
#define R6(n) R4(n), R4(n + 8), R4(n + 4), R4(n + 12)
	R6(0), R6(2), R6(1), R6(3)
#undef R2
#undef R4
#undef R6
};

#ifdef LORA_PHY_PROF
#include <esp_sdr/util/cycles.h>

/* Self time per part: a stack of the part that runs, the cycles since the last switch go to it. */
struct lora_phy_prof lora_phy_prof;
static uint8_t prof_stack[8];
static unsigned prof_sp;
static uint8_t prof_cur = LORA_PROF_REST;
static uint32_t prof_last;

static ALWAYS_INLINE uint32_t prof_now(void)
{
	return esp_sdr_cycles();
}

void lora_prof_enter(unsigned id)
{
	uint32_t now_cycles = prof_now();

	lora_phy_prof.cycles[prof_cur] += (uint32_t)(now_cycles - prof_last);
	prof_stack[prof_sp++ & 7U] = prof_cur;
	prof_cur = (uint8_t)id;
	prof_last = prof_now();
}

void lora_prof_leave(void)
{
	uint32_t now_cycles = prof_now();

	lora_phy_prof.cycles[prof_cur] += (uint32_t)(now_cycles - prof_last);
	prof_cur = prof_stack[--prof_sp & 7U];
	prof_last = prof_now();
}

void lora_phy_prof_reset(void)
{
	memset(&lora_phy_prof, 0, sizeof(lora_phy_prof));
	prof_sp = 0;
	prof_cur = LORA_PROF_REST;
	prof_last = prof_now();
}
#define PROF_WINDOW(rx) (lora_phy_prof.windows[(rx)->state & 7]++)
#define PROF_T() prof_now()
#define LORA_PROF_FE(d) (lora_phy_prof.fe_cycles += (d), lora_phy_prof.chunks++)
#define LORA_PROF_RS(d, got) (lora_phy_prof.rs_cycles += (d), lora_phy_prof.outputs += (got))
#else
#define PROF_T() 0U
#define LORA_PROF_FE(d) ((void)(d))
#define LORA_PROF_RS(d, got) ((void)(d))
void lora_phy_prof_reset(void)
{
}
#define PROF_WINDOW(rx) ((void)0)
#endif

#ifdef LORA_PHY_PROF
/* The peak search of a window as compiled for the receiver (in this file, -O3, IRAM): cycles of
 * one call on the spectrum of bin_count bins, over reps calls (`slora pietest`). */
uint32_t lora_phy_peak_probe(int16_t *spectrum, uint32_t bin_count, uint32_t reps, bool terr, float need, float *sink)
{
	struct lora_peak peak;
	float acc = 0.0f;
	uint32_t start_cycles;

	lora_peak_find_t(spectrum, bin_count, terr, need, &peak); /* the caches warm */
	start_cycles = prof_now();
	for (uint32_t k = 0; k < reps; k++) {
		spectrum[1] = (int16_t)k;
		lora_peak_find_t(spectrum, bin_count, terr, need, &peak);
		acc += peak.bin + peak.noise;
	}
	*sink = acc;
	return (prof_now() - start_cycles) / reps;
}
#endif

#define HW 3.0		/* half width of the resampler in chips */
#define ALPHA 0.1	/* timing tracker gain, lora_ref Demod.alpha */
#define BETA 0.004	/* drift tracker gain, Demod.beta */
#define DET_RUNS 4
#define DET_MARGIN 1.0
#define SYM_OFFSET 1
#define REDUCED_ROUND 2
#define SFD_GAP56 2

/* ------------------------------------------------------------------ coding chain */

/* whitening_sequence of lora_ref.py: LFSR x^8 + x^6 + x^5 + x^4 + 1, seed 0xFF, 255 byte period */
static const uint8_t whiten_tab[255] = {
	0xFF, 0xFE, 0xFC, 0xF8, 0xF0, 0xE1, 0xC2, 0x85, 0x0B, 0x17, 0x2F, 0x5E,
	0xBC, 0x78, 0xF1, 0xE3, 0xC6, 0x8D, 0x1A, 0x34, 0x68, 0xD0, 0xA0, 0x40,
	0x80, 0x01, 0x02, 0x04, 0x08, 0x11, 0x23, 0x47, 0x8E, 0x1C, 0x38, 0x71,
	0xE2, 0xC4, 0x89, 0x12, 0x25, 0x4B, 0x97, 0x2E, 0x5C, 0xB8, 0x70, 0xE0,
	0xC0, 0x81, 0x03, 0x06, 0x0C, 0x19, 0x32, 0x64, 0xC9, 0x92, 0x24, 0x49,
	0x93, 0x26, 0x4D, 0x9B, 0x37, 0x6E, 0xDC, 0xB9, 0x72, 0xE4, 0xC8, 0x90,
	0x20, 0x41, 0x82, 0x05, 0x0A, 0x15, 0x2B, 0x56, 0xAD, 0x5B, 0xB6, 0x6D,
	0xDA, 0xB5, 0x6B, 0xD6, 0xAC, 0x59, 0xB2, 0x65, 0xCB, 0x96, 0x2C, 0x58,
	0xB0, 0x61, 0xC3, 0x87, 0x0F, 0x1F, 0x3E, 0x7D, 0xFB, 0xF6, 0xED, 0xDB,
	0xB7, 0x6F, 0xDE, 0xBD, 0x7A, 0xF5, 0xEB, 0xD7, 0xAE, 0x5D, 0xBA, 0x74,
	0xE8, 0xD1, 0xA2, 0x44, 0x88, 0x10, 0x21, 0x43, 0x86, 0x0D, 0x1B, 0x36,
	0x6C, 0xD8, 0xB1, 0x63, 0xC7, 0x8F, 0x1E, 0x3C, 0x79, 0xF3, 0xE7, 0xCE,
	0x9C, 0x39, 0x73, 0xE6, 0xCC, 0x98, 0x31, 0x62, 0xC5, 0x8B, 0x16, 0x2D,
	0x5A, 0xB4, 0x69, 0xD2, 0xA4, 0x48, 0x91, 0x22, 0x45, 0x8A, 0x14, 0x29,
	0x52, 0xA5, 0x4A, 0x95, 0x2A, 0x54, 0xA9, 0x53, 0xA7, 0x4E, 0x9D, 0x3B,
	0x77, 0xEE, 0xDD, 0xBB, 0x76, 0xEC, 0xD9, 0xB3, 0x67, 0xCF, 0x9E, 0x3D,
	0x7B, 0xF7, 0xEF, 0xDF, 0xBF, 0x7E, 0xFD, 0xFA, 0xF4, 0xE9, 0xD3, 0xA6,
	0x4C, 0x99, 0x33, 0x66, 0xCD, 0x9A, 0x35, 0x6A, 0xD4, 0xA8, 0x51, 0xA3,
	0x46, 0x8C, 0x18, 0x30, 0x60, 0xC1, 0x83, 0x07, 0x0E, 0x1D, 0x3A, 0x75,
	0xEA, 0xD5, 0xAA, 0x55, 0xAB, 0x57, 0xAF, 0x5F, 0xBE, 0x7C, 0xF9, 0xF2,
	0xE5, 0xCA, 0x94, 0x28, 0x50, 0xA1, 0x42, 0x84, 0x09, 0x13, 0x27, 0x4F,
	0x9F, 0x3F, 0x7F,
};

static inline uint8_t whiten_byte(size_t i)
{
	return whiten_tab[i % 255];
}

static uint16_t crc16_ccitt(const uint8_t *data, size_t length_bytes)
{
	uint16_t crc = 0;

	for (size_t i = 0; i < length_bytes; i++) {
		crc ^= (uint16_t)(data[i] << 8);
		for (int bit_index = 0; bit_index < 8; bit_index++) {
			crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
		}
	}
	return crc;
}

uint16_t lora_phy_payload_crc(const uint8_t *payload, size_t length_bytes)
{
	uint16_t crc = crc16_ccitt(payload, length_bytes > 2 ? length_bytes - 2 : 0);
	uint8_t high_byte = length_bytes >= 2 ? payload[length_bytes - 2] : 0, low_byte = length_bytes >= 1 ? payload[length_bytes - 1] : 0;

	return (uint16_t)(crc ^ (high_byte << 8) ^ low_byte);
}

static const uint8_t hdr_matrix[5][12] = {
	{1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0},
	{1, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 1},
	{0, 1, 0, 0, 1, 0, 0, 1, 1, 0, 1, 0},
	{0, 0, 1, 0, 0, 1, 0, 1, 0, 1, 1, 1},
	{0, 0, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1},
};

uint8_t lora_phy_header_checksum(uint8_t nibble0, uint8_t nibble1, uint8_t nibble2)
{
	uint8_t bits[12], out = 0;
	const uint8_t nib[3] = {nibble0, nibble1, nibble2};

	for (int nibble_index = 0; nibble_index < 3; nibble_index++) {
		for (int i = 0; i < 4; i++) {
			bits[4 * nibble_index + i] = (nib[nibble_index] >> (3 - i)) & 1;
		}
	}
	for (int row = 0; row < 5; row++) {
		int parity_sum = 0;

		for (int i = 0; i < 12; i++) {
			parity_sum += hdr_matrix[row][i] & bits[i];
		}
		out = (uint8_t)((out << 1) | (parity_sum & 1));
	}
	return out;
}

static inline unsigned popc(unsigned value)
{
	return (unsigned)__builtin_popcount(value);
}

static uint8_t hamming_encode(uint8_t nib, int code_rate)
{
	unsigned bit0 = nib & 1, bit1 = (nib >> 1) & 1, bit2 = (nib >> 2) & 1, bit3 = (nib >> 3) & 1;
	unsigned parity[4] = {bit0 ^ bit1 ^ bit2, bit1 ^ bit2 ^ bit3, bit0 ^ bit1 ^ bit3, bit0 ^ bit2 ^ bit3};
	unsigned codeword = nib;

	if (code_rate == 1) {
		return (uint8_t)(nib | ((popc(nib) & 1) << 4));
	}
	for (int i = 0; i < code_rate; i++) {
		codeword |= parity[i] << (4 + i);
	}
	return (uint8_t)codeword;
}

/* hamming_decode: nearest codeword, ties to the received data bits. */
static uint8_t hamming_decode(unsigned received, int code_rate, bool *err)
{
	unsigned best = received & 15, best_distance = 99;

	for (unsigned candidate = 0; candidate < 16; candidate++) {
		unsigned distance = popc(hamming_encode((uint8_t)candidate, code_rate) ^ received);

		if (best_distance == 99 || distance < best_distance || (distance == best_distance && candidate == (received & 15))) {
			best = candidate;
			best_distance = distance;
		}
	}
	*err = best_distance != 0;
	return (uint8_t)best;
}

static unsigned gray_decode(unsigned value)
{
	unsigned result = value;

	for (value >>= 1; value; value >>= 1) {
		result ^= value;
	}
	return result;
}

static unsigned gray_encode(unsigned value)
{
	return value ^ (value >> 1);
}

static inline unsigned pmod(int dividend, unsigned modulus)
{
	int remainder = dividend % (int)modulus;

	return (unsigned)(remainder < 0 ? remainder + (int)modulus : remainder);
}

static size_t sf_payload(uint8_t spread_factor, enum lora_phy_ldro ldro)
{
	return lora_phy_ldro_on(spread_factor, ldro) ? spread_factor - 2U : spread_factor;
}

size_t lora_phy_symbol_count(size_t len, uint8_t spread_factor, uint8_t code_rate, bool crc,
			     enum lora_phy_ldro ldro)
{
	size_t total = 2 * len + (crc ? 4 : 0) + 5;
	size_t first = lora_phy_sf_first(spread_factor), payload_rows = sf_payload(spread_factor, ldro);
	size_t rest = total > first ? total - first : 0;

	return 8 + ((rest + payload_rows - 1) / payload_rows) * (code_rate + 4U);
}

int lora_phy_encode(const uint8_t *payload, size_t len, uint8_t spread_factor, uint8_t code_rate, bool crc,
		    enum lora_phy_ldro ldro, uint16_t *syms, size_t max)
{
	uint8_t nib[2 * LORA_PHY_MAX_PAYLOAD + 4 + 5 + 16];
	size_t nibble_count = 0, pos = 0, symbol_count = 0;
	unsigned chip_count = 1U << spread_factor;
	uint8_t chk;
	bool first = true;

	if (len > LORA_PHY_MAX_PAYLOAD || spread_factor < 5 || spread_factor > 12 || code_rate < 1 || code_rate > 4 ||
	    !lora_phy_ldro_valid(spread_factor, ldro)) {
		return -EINVAL;
	}
	chk = lora_phy_header_checksum((uint8_t)(len >> 4), (uint8_t)(len & 15),
				       (uint8_t)((code_rate << 1) | (crc ? 1 : 0)));
	nib[nibble_count++] = (uint8_t)(len >> 4);
	nib[nibble_count++] = (uint8_t)(len & 15);
	nib[nibble_count++] = (uint8_t)((code_rate << 1) | (crc ? 1 : 0));
	nib[nibble_count++] = (chk >> 4) & 1;
	nib[nibble_count++] = chk & 15;
	for (size_t i = 0; i < len; i++) {
		uint8_t whitened = payload[i] ^ whiten_byte(i);

		nib[nibble_count++] = whitened & 15;
		nib[nibble_count++] = whitened >> 4;
	}
	if (crc) {
		uint16_t crc_value = lora_phy_payload_crc(payload, len);

		nib[nibble_count++] = crc_value & 15;
		nib[nibble_count++] = (crc_value >> 4) & 15;
		nib[nibble_count++] = (crc_value >> 8) & 15;
		nib[nibble_count++] = (crc_value >> 12) & 15;
	}
	while (first || pos < nibble_count) {
		int cr_blk = first ? 4 : code_rate;
		size_t sf_app = first ? lora_phy_sf_first(spread_factor) : sf_payload(spread_factor, ldro);
		unsigned cw_len = 4 + cr_blk;
		uint8_t words[12];
		bool reduced = sf_app == (size_t)spread_factor - 2;

		for (size_t i = 0; i < sf_app; i++) {
			uint8_t nibble = pos + i < nibble_count ? nib[pos + i] : 0;

			words[i] = hamming_encode(nibble, cr_blk);
		}
		pos += sf_app;
		for (unsigned i = 0; i < cw_len; i++) {
			unsigned bits_value = 0, gray_value;

			for (size_t j = 0; j < sf_app; j++) {
				bits_value = (bits_value << 1) | ((words[pmod((int)i - (int)j - 1, sf_app)] >> i) & 1U);
			}
			gray_value = gray_decode(bits_value);
			if (symbol_count >= max) {
				return -ENOSPC;
			}
			syms[symbol_count++] = (uint16_t)(reduced ? ((gray_value << 2) + SYM_OFFSET) % chip_count
						       : (gray_value + SYM_OFFSET) % chip_count);
		}
		first = false;
	}
	return (int)symbol_count;
}

/* block_vals + deinterleave_block + hamming: one block of cw_len symbols into sf_app nibbles. */
static void decode_block(const uint16_t *syms, unsigned cw_len, size_t sf_app, int code_rate, uint8_t spread_factor,
			 uint8_t *nib, uint16_t *errs)
{
	unsigned chip_count = 1U << spread_factor;
	bool reduced = sf_app == (size_t)spread_factor - 2;
	unsigned words[12] = {0};

	for (unsigned i = 0; i < cw_len; i++) {
		unsigned symbol_value = (unsigned)(((int)syms[i] - SYM_OFFSET + (int)chip_count)) % chip_count;
		unsigned gray_bits;

		if (reduced) {
			symbol_value = ((symbol_value + REDUCED_ROUND) >> 2) % (chip_count >> 2);
		}
		gray_bits = gray_encode(symbol_value);
		for (size_t j = 0; j < sf_app; j++) {
			unsigned bit = (gray_bits >> (sf_app - 1 - j)) & 1U;

			words[pmod((int)i - (int)j - 1, sf_app)] |= bit << i;
		}
	}
	for (size_t i = 0; i < sf_app; i++) {
		bool had_error;

		nib[i] = hamming_decode(words[i], code_rate, &had_error);
		*errs += had_error;
	}
}

/* decode_header: the first block only */
static bool header_of(const uint16_t *syms, uint8_t spread_factor, uint8_t nib[12], uint8_t *len, uint8_t *code_rate,
		      bool *crc)
{
	uint16_t errs = 0;
	unsigned chk;

	decode_block(syms, 8, lora_phy_sf_first(spread_factor), 4, spread_factor, nib, &errs);
	chk = ((nib[3] & 1U) << 4) | nib[4];
	*len = (uint8_t)((nib[0] << 4) | nib[1]);
	*code_rate = nib[2] >> 1;
	*crc = nib[2] & 1;
	return chk == lora_phy_header_checksum(nib[0], nib[1], nib[2]) && *code_rate >= 1 && *code_rate <= 4;
}

int lora_phy_decode_symbols(const uint16_t *syms, size_t syms_count, uint8_t spread_factor, enum lora_phy_ldro ldro,
			    struct lora_phy_decoded *out)
{
	uint8_t nib[2 * LORA_PHY_MAX_PAYLOAD + 4 + 32];
	uint8_t header_nibbles[12];
	size_t first = lora_phy_sf_first(spread_factor), have, need, pos = 8, payload_rows = sf_payload(spread_factor, ldro);
	uint8_t len, code_rate;
	bool crc;
	uint16_t errs = 0;

	memset(out, 0, sizeof(*out));
	if (!lora_phy_ldro_valid(spread_factor, ldro)) {
		return -EINVAL;
	}
	if (syms_count < 8) {
		return -ENODATA;
	}
	out->header_ok = header_of(syms, spread_factor, header_nibbles, &len, &code_rate, &crc);
	if (!out->header_ok) {
		return 1;
	}
	{
		uint8_t dummy[12];
		uint16_t header_errors = 0;

		decode_block(syms, 8, first, 4, spread_factor, dummy, &header_errors);
		errs = header_errors;
		memcpy(nib, dummy, first);
	}
	out->len = len;
	out->cr = code_rate;
	out->crc_present = crc;
	/* the nibbles after the 5 header ones */
	memmove(nib, nib + 5, first - 5);
	have = first - 5;
	need = 2U * len + (crc ? 4 : 0);
	while (have < need) {
		if (pos + 4 + code_rate > syms_count) {
			return -ENODATA;
		}
		decode_block(syms + pos, 4U + code_rate, payload_rows, code_rate, spread_factor, nib + have, &errs);
		have += payload_rows;
		pos += 4U + code_rate;
	}
	for (size_t i = 0; i < len; i++) {
		out->payload[i] = (uint8_t)((nib[2 * i] | (nib[2 * i + 1] << 4)) ^ whiten_byte(i));
	}
	out->crc_ok = true;
	if (crc) {
		uint16_t got = (uint16_t)(nib[2 * len] | (nib[2 * len + 1] << 4) |
					  (nib[2 * len + 2] << 8) | (nib[2 * len + 3] << 12));

		out->crc_ok = lora_phy_payload_crc(out->payload, len) == got;
	}
	out->nibble_errors = errs;
	return 0;
}

enum {
	ST_DETECT,
	ST_SFD,
	ST_SFD_FIN,
	ST_CELL,
	ST_REF,
	ST_SYNC,
	ST_PAYLOAD,
	ST_DONE,
};

/* ------------------------------------------------------------------ receiver setup */

#define HBUF 512U	/* input history of the resampler, samples (power of two, > max taps) */
#define INTERP_FC 0.5	/* cutoff of the interpolator in BW (0.65 was measured: no better) */
#define IHW 3U		/* half width of the second interpolator, chips */
#define INTERP_TAPS (2U * IHW + 2U)
#define INTERP_LD 8U /* taps per phase as stored: a multiple of 8 */
_Static_assert(INTERP_TAPS <= INTERP_LD, "the interpolator's taps per phase");
#if defined(LORA_PHY_PIE_KERN)
_Static_assert(INTERP_TAPS <= 9, "lora_pie_wdot holds two vectors of taps");
#endif
#define RING_PAD 16U /* samples past the ring's end that a vector load may read */
#define MIN_HIST 14
#define LMIN(a, b) ((a) < (b) ? (a) : (b))
#ifndef MIN
#define MIN(a, b) LMIN(a, b)
#endif

/* The decimation of the front end: 1 or 2. */
static inline uint32_t dec_of(const struct lora_phy_cfg *cfg)
{
	return cfg->fe_decim == 2U ? 2U : 1U;
}

/*
 * The halfband decimator: h = {-584 0 662 0 -1074 0 1773 0 -3282 0 10364 16384 10364 0 -3282 0 1773 0
 * -1074 0 662 0 -584} / 32768 (23 taps, tmp/lora/design/halfband.py: flat within 0.18 dB to +-0.2156 fs, 33.8 dB
 * against what folds onto it). The table is lora_hb_one's: the 12 taps of the even indices, then the centre.
 * Output m is the filter over the input samples 2 m - 22 .. 2 m, centred on 2 m - 11: the decimated stream lags
 * by HB_DELAY of its samples (the start of the stream is zeros before it).
 */
#define HB_DELAY 5.5
#define HB_D	 11U /* the centre tap's index */
static const int16_t hb_tab[16] = {-584, 662, -1074, 1773, -3282, 10364, 10364, -3282, 1773, -1074, 662, -584, 16384, 0, 0, 0};

static void hb_reset(struct lora_hb *halfband)
{
	memset(halfband->e, 0, sizeof(halfband->e));
	memset(halfband->o, 0, sizeof(halfband->o));
	halfband->nin = 0;
}

static void hb_init(struct lora_hb *halfband)
{
	memcpy(halfband->taps, hb_tab, sizeof(hb_tab));
	hb_reset(halfband);
}

/* The lag of the stream the resampler sees against the input, in its own samples. */
static inline double hb_lag(const struct lora_phy *phy)
{
	return phy->dec == 2U ? HB_DELAY : 0.0;
}

static bool cfg_ok(const struct lora_phy_cfg *cfg, uint32_t *nt_out)
{
	double samples_per_chip;
	uint32_t tap_count;

	if (cfg->sf < 5 || cfg->sf > 12 || !(cfg->bw_hz > 0) || !(cfg->fs_hz >= cfg->bw_hz) || cfg->fe_decim > 2U) {
		return false;
	}
	/* the halfband passes +-0.2156 fs (what folds onto it is above 0.2844 fs): the signal's band at the
	 * offset prior (the NCO runs after the filter) with 25 kHz around it (at least 50 kHz of margin) must fit */
	if (cfg->fe_decim == 2U &&
	    !(0.5 * cfg->bw_hz + fmax(50e3, fabs(cfg->cfo_prior_hz) + 25e3) <= 0.215625 * cfg->fs_hz * (1.0 + 1e-9))) {
		return false;
	}
	if (!lora_phy_ldro_valid(cfg->sf, (enum lora_phy_ldro)cfg->ldro)) {
		return false;
	}
	samples_per_chip = cfg->fs_hz / (double)dec_of(cfg) / cfg->bw_hz;
	/* the kernel (half width HW r input samples) around the centre of taps 2 floor(HW r) + 2 wide:
	 * the centre is at tap floor(HW r) plus the phase */
	tap_count = 2U * (uint32_t)floor(HW * samples_per_chip) + 2U;
	if (tap_count > LORA_PHY_MAX_TAPS) {
		return false;
	}
	if (cfg->hist_syms && cfg->hist_syms < MIN_HIST) {
		return false;
	}
	if (cfg->gain_q8 > 32767) {
		return false;
	}
	/* the DC estimate is updated once a chunk of at most 2^(dc_shift - 6) samples: 6 to 14 (the
	 * updates of the scalar front end are in 64 bits, those of the vector one count every eighth
	 * sample and fit 32) */
	if (cfg->dc_shift != 0U && (cfg->dc_shift < 6U || cfg->dc_shift > 14U)) {
		return false;
	}
	*nt_out = tap_count;
	return true;
}

static uint32_t ring_chips(const struct lora_phy_cfg *cfg)
{
	uint32_t history_symbols = cfg->hist_syms ? cfg->hist_syms : LORA_PHY_HIST_SYMS;

	return history_symbols * (1U << cfg->sf) + 64;
}

/* The window's scratch planes hold a chunk of at most this many chips (lora_window_q works in chunks). */
#define ZCH (LORA_WIN_ZCH)

int lora_phy_mem_regions(const struct lora_phy_cfg *cfg, size_t size[LORA_REG_COUNT])
{
	uint32_t tap_count, chip_count;

	if (!cfg_ok(cfg, &tap_count)) {
		return -EINVAL;
	}
	chip_count = 1U << cfg->sf;
	/* each region carries 16 bytes to align itself */
	/* the input history (two planes, mirrored), the front end's constants, the window's scratch planes */
	size[LORA_REG_HIST] = 4U * HBUF * 2 + 128U + 2U * 2U * MIN(chip_count, ZCH) + 16U +
			      (cfg->fe_decim == 2U ? sizeof(struct lora_hb) : 0U);
	/* + 16 bytes of pad: lora_pie_rs_g reads that far past the last row */
	size[LORA_REG_TAPS] = (size_t)(LORA_PHY_PHASES + 1) * ((tap_count + 7U) & ~7U) * 2 + 16U + 16U;
	size[LORA_REG_FFT] = 4U * chip_count + 16U;
	size[LORA_REG_TW] = 2U * chip_count + 16U;
	/* the interpolator taps (one row a window), the chirp phases (init and the ramp table), the
	 * dechirp tables, plain and with the carrier offset ramp (one pass a window) */
	size[LORA_REG_COLD] = (size_t)(LORA_PHY_PHASES + 1) * INTERP_LD * 2 + 2U * chip_count + 6U * 2U * chip_count + 16U;
	size[LORA_REG_RING] = (size_t)(ring_chips(cfg) + RING_PAD) * 4 + 16U;
	return 0;
}

int lora_phy_mem_split(const struct lora_phy_cfg *cfg, size_t *hot, size_t *ring)
{
	size_t region_bytes[LORA_REG_COUNT];

	if (lora_phy_mem_regions(cfg, region_bytes) != 0) {
		return -EINVAL;
	}
	*hot = region_bytes[LORA_REG_HIST] + region_bytes[LORA_REG_TAPS] + region_bytes[LORA_REG_FFT] + region_bytes[LORA_REG_TW] +
	       region_bytes[LORA_REG_COLD];
	*ring = region_bytes[LORA_REG_RING];
	return 0;
}

size_t lora_phy_mem_size(const struct lora_phy_cfg *cfg)
{
	size_t hot, ring;

	if (lora_phy_mem_split(cfg, &hot, &ring) != 0) {
		return 0;
	}
	return hot + ring;
}

/* The input samples (n_pushed) the next resampler output needs: its first tap's position plus
 * the taps. */
static void rx_rdy(struct lora_phy *phy)
{
	int64_t first_tap_sample = phy->u_int - phy->hwr_int;

	if ((int64_t)phy->u_frac - (int64_t)phy->hwr_frac < 0) {
		first_tap_sample--;
	}
	first_tap_sample += (int64_t)phy->nt1;
	phy->rdy_at = first_tap_sample < 0 ? 0U : (uint64_t)first_tap_sample;
}

/* The input samples (n_pushed) that make the output the state machine waits for possible: the one
 * that brings n_out to need_out (the next output if that is reached already). The outputs before
 * it do not wake anything, so the input up to it can be conditioned in one go. */
static uint64_t rx_wake_at(const struct lora_phy *phy)
{
	const uint64_t k = phy->need_out > phy->n_out ? phy->need_out - phy->n_out - 1U : 0U;
	const uint64_t frac_sum = (uint64_t)phy->u_frac + k * phy->step_frac;
	int64_t first_tap_sample = phy->u_int + (int64_t)k * phy->step_int + (int64_t)(frac_sum >> 32) - phy->hwr_int;

	if ((uint32_t)frac_sum < phy->hwr_frac) {
		first_tap_sample--;
	}
	first_tap_sample += (int64_t)phy->nt1;
	return first_tap_sample < 0 ? 0U : (uint64_t)first_tap_sample;
}

#define FE_BARRIER() __atomic_thread_fence(__ATOMIC_SEQ_CST)

static void fft_bias_cal(struct lora_phy *phy);
static inline void fft_bias_apply(const struct lora_phy *phy, int16_t *spectrum);
void lora_phy_reset(struct lora_phy *phy)
{
	phy->wpos = 0;
	phy->n_real = phy->n_pushed = phy->n_out = 0;
	phy->need_out = 0;
	phy->u_int = 0;
	phy->u_frac = 0;
	phy->fe.n = 0;
	phy->n_filled = phy->fe_limit = 0;
	phy->fe.nco_ph = 0;
	phy->fe.nco_dph = phy->nco_dph_prior;
	phy->fe.dc_r = phy->fe.dc_i = 0;
	if (phy->fe.hb != NULL && phy->feo == NULL) {
		hb_reset(phy->fe.hb); /* with a ring the producer's epoch does (it owns the state then) */
	}
	if (phy->feo != NULL) {
		/* a new epoch: the producer starts over when it sees it, and nothing it made so far is
		 * read (the consumer's count is 0 now) */
		phy->feo->rd = 0;
		FE_BARRIER();
		phy->feo->epoch = phy->feo->epoch + 1U;
		FE_BARRIER();
	}
	phy->flush = false;
	phy->defer = phy->pending = false;
	phy->rf_t = phy->rf_nu = phy->rf_nd = phy->sd_ph = 0;
	phy->end_chips = 0;
	phy->state = ST_DETECT;
	phy->p0i = IHW; /* a window from chip 0 would reach before the stream: the scalar path (SF11: 6 ms) */
	phy->p0q = 0;
	phy->nrun = 0;
	rx_rdy(phy);
	memset(&phy->stats, 0, sizeof(phy->stats));
}

int lora_phy_init(struct lora_phy *phy, const struct lora_phy_cfg *cfg, void *mem, size_t mem_size,
		  lora_phy_frame_cb_t frame_cb, void *user)
{
	size_t hot, ring;

	if (lora_phy_mem_split(cfg, &hot, &ring) != 0) {
		return -EINVAL;
	}
	if (mem == NULL || mem_size < hot + ring) {
		return -ENOMEM;
	}
	/* the ring first: its size is a multiple of 4, the hot region aligns itself */
	return lora_phy_init_split(phy, cfg, (uint8_t *)mem + ring, hot, mem, ring, frame_cb, user);
}

int lora_phy_init_split(struct lora_phy *phy, const struct lora_phy_cfg *cfg, void *hot_mem,
			size_t hot_size, void *ring_mem, size_t ring_size, lora_phy_frame_cb_t frame_cb,
			void *user)
{
	size_t region_bytes[LORA_REG_COUNT];
	void *base[LORA_REG_COUNT];
	size_t hot = 0;

	if (lora_phy_mem_regions(cfg, region_bytes) != 0) {
		return -EINVAL;
	}
	if (hot_mem == NULL || ((uintptr_t)hot_mem & 3U)) {
		return -ENOMEM;
	}
	for (int i = 0; i < LORA_REG_RING; i++) {
		base[i] = (uint8_t *)hot_mem + hot;
		hot += region_bytes[i];
	}
	if (hot_size < hot) {
		return -ENOMEM;
	}
	base[LORA_REG_RING] = ring_mem;
	/* the sizes are multiples of 4: each region starts 4 byte aligned */
	return lora_phy_init_regions(phy, cfg, base, region_bytes, frame_cb, user);
}

static uint8_t *region_aligned(void *const region)
{
	return (uint8_t *)(((uintptr_t)region + 15U) & ~(uintptr_t)15U);
}

static int init_regions_check(const struct lora_phy_cfg *cfg, void *const base[LORA_REG_COUNT],
			      const size_t size[LORA_REG_COUNT])
{
	size_t need[LORA_REG_COUNT];

	if (lora_phy_mem_regions(cfg, need) != 0) {
		return -EINVAL;
	}
	for (int i = 0; i < LORA_REG_COUNT; i++) {
		if (base[i] == NULL || size[i] < need[i] || ((uintptr_t)base[i] & 3U)) {
			return -ENOMEM;
		}
	}
	return 0;
}

static void init_scalars(struct lora_phy *phy, const struct lora_phy_cfg *cfg,
			 lora_phy_frame_cb_t frame_cb, void *user, uint32_t tap_count)
{
	const uint32_t chip_count = 1U << cfg->sf;
	int64_t step_q32, half_width_q32;

	memset(phy, 0, sizeof(*phy));
	phy->cfg = *cfg;
	phy->cb = frame_cb;
	phy->user = user;
	phy->N = chip_count;
	phy->nt1 = tap_count;
	phy->hist = cfg->hist_syms ? cfg->hist_syms : LORA_PHY_HIST_SYMS;
	phy->dec = dec_of(cfg);
	phy->r = cfg->fs_hz / (double)phy->dec / cfg->bw_hz;
	phy->ns = chip_count;
	phy->tol = fmin(3.0, fmax(1.5, chip_count / 32.0));
	phy->thr = log((double)chip_count) + DET_MARGIN;
	phy->thr_f = (float)phy->thr;
	phy->tol_f = (float)phy->tol;
	phy->bw_f = (float)cfg->bw_hz;
	step_q32 = (int64_t)llround(phy->r * 4294967296.0);
	half_width_q32 = (int64_t)floor(HW * phy->r) << 32;
	phy->step_int = step_q32 >> 32;
	phy->step_frac = (uint32_t)step_q32;
	phy->hwr_int = half_width_q32 >> 32;
	phy->hwr_frac = (uint32_t)half_width_q32;
	phy->gain = cfg->gain_q8 ? cfg->gain_q8 : 256;
	phy->cap = ring_chips(cfg);
}

/* The hot regions: the input history, the resampler taps, the FFT buffer and the twiddles.
 * Each region starts 16 byte aligned (the vector kernels' tables and buffers: all sizes are
 * multiples of 16, so one alignment serves a region; the 16 spare bytes). */
static void init_hot_regions(struct lora_phy *phy, const struct lora_phy_cfg *cfg,
			     void *const base[LORA_REG_COUNT], uint32_t tap_count)
{
	const uint32_t chip_count = phy->N;
	uint8_t *hist_cursor = region_aligned(base[LORA_REG_HIST]);
	uint8_t *taps_mem = region_aligned(base[LORA_REG_TAPS]);

	phy->hbi = (int16_t *)hist_cursor;
	hist_cursor += HBUF * 4;
	phy->hbq = (int16_t *)hist_cursor;
	hist_cursor += HBUF * 4;
	phy->nt1p = (tap_count + 7U) & ~7U;
	phy->chunk_max = HBUF - phy->nt1p - 8U;
	if (cfg->dc_shift != 0U && (1U << (cfg->dc_shift - 6U)) < phy->chunk_max) {
		phy->chunk_max = 1U << (cfg->dc_shift - 6U);
	}
	phy->fe_k = (int16_t *)hist_cursor;
	hist_cursor += 128U;
	phy->zi = (int16_t *)hist_cursor;
	hist_cursor += 2U * MIN(chip_count, ZCH);
	phy->zq = (int16_t *)hist_cursor;
	hist_cursor += 2U * MIN(chip_count, ZCH);
	phy->hb = NULL;
	if (phy->dec == 2U) {
		phy->hb = (struct lora_hb *)(void *)hist_cursor;
		hb_init(phy->hb);
	}
	phy->taps1 = (const int16_t *)taps_mem;
	lora_taps_init((int16_t *)taps_mem, phy->r, tap_count, phy->nt1p, LORA_PHY_PHASES, HW, 0.5,
		       floor(HW * phy->r));
	phy->fft = (int16_t *)region_aligned(base[LORA_REG_FFT]);
	phy->tw = (int16_t *)region_aligned(base[LORA_REG_TW]);
	lora_tw_init(phy->tw, chip_count);
	fft_bias_cal(phy);
}

/* The interpolator's phase 0: centre tap 1 (Q15, saturated), the others 0. */
static bool interp_phase0_is_delta(const int16_t *taps)
{
	bool is_delta = taps[IHW] == 32767;

	for (uint32_t i = 0; i < INTERP_TAPS; i++) {
		is_delta = is_delta && (i == IHW || taps[i] == 0);
	}
	return is_delta;
}

static void init_cold_regions(struct lora_phy *phy, const struct lora_phy_cfg *cfg,
			      void *const base[LORA_REG_COUNT])
{
	const uint32_t chip_count = phy->N;
	uint8_t *cold_cursor = region_aligned(base[LORA_REG_COLD]);
	int16_t **const tables[] = {&phy->cc, &phy->cs, &phy->rcc, &phy->rcs, &phy->dcc, &phy->dcs};

	phy->taps2 = (const int16_t *)cold_cursor;
	lora_taps_init((int16_t *)cold_cursor, 1.0, INTERP_TAPS, INTERP_LD, LORA_PHY_PHASES,
		       (double)IHW, INTERP_FC, (double)IHW);
	cold_cursor += (size_t)(LORA_PHY_PHASES + 1) * INTERP_LD * 2;
	phy->chirp = (uint16_t *)cold_cursor;
	lora_chirp_init(phy->chirp, chip_count);
	cold_cursor += 2U * chip_count;
	for (size_t i = 0; i < sizeof(tables) / sizeof(tables[0]); i++) {
		*tables[i] = (int16_t *)cold_cursor;
		cold_cursor += 2U * chip_count;
	}
	phy->delta0 = interp_phase0_is_delta(phy->taps2);
	lora_cos_init(phy->cos_tab);
	for (uint32_t k = 0; k < chip_count; k++) {
		int32_t cos_value, sin_value;

		lora_cs(phy->cos_tab, (uint32_t)phy->chirp[k] << (31U - cfg->sf), &cos_value,
			&sin_value);
		phy->cc[k] = (int16_t)cos_value;
		phy->cs[k] = (int16_t)sin_value;
	}
}

int lora_phy_init_regions(struct lora_phy *phy, const struct lora_phy_cfg *cfg,
			  void *const base[LORA_REG_COUNT], const size_t size[LORA_REG_COUNT],
			  lora_phy_frame_cb_t frame_cb, void *user)
{
	uint32_t tap_count = 0;
	uint8_t *ring_base;
	int result = init_regions_check(cfg, base, size);

	if (result != 0) {
		return result;
	}
	cfg_ok(cfg, &tap_count);
	init_scalars(phy, cfg, frame_cb, user, tap_count);
	init_hot_regions(phy, cfg, base, tap_count);
	init_cold_regions(phy, cfg, base);
	ring_base = region_aligned(base[LORA_REG_RING]);
	phy->ring_i = (int16_t *)ring_base;
	phy->ring_q = (int16_t *)(ring_base + 2U * (phy->cap + RING_PAD));
	/* the NCO follows the decimator: it runs at fs_hz / dec */
	phy->nco_dph_prior =
		(uint32_t)(int32_t)lrint(cfg->cfo_prior_hz * (double)phy->dec / cfg->fs_hz * 4294967296.0);
	phy->feo = NULL;
	phy->fe = (struct lora_fe){.nco_dph = phy->nco_dph_prior, .gain = phy->gain,
				   .dc_shift = cfg->dc_shift, .chunk_max = phy->chunk_max,
				   .inv = cfg->iq_inverted, .cos_tab = phy->cos_tab, .bi = phy->hbi,
				   .bq = phy->hbq, .size = HBUF, .mirror = HBUF, .k = phy->fe_k,
				   .hb = phy->hb};
	lora_phy_reset(phy);
	return 0;
}

/* ------------------------------------------------------------------ input */

static void run(struct lora_phy *phy);

/* One output of the resampler, if the input it needs is in: the stream at the chip rate. */
LORA_HOT(rs_produce) static bool rs_produce(struct lora_phy *phy)
{
	int64_t tap_int, tap_frac;
	const uint32_t tap_count = phy->nt1;
	const int16_t *taps_row;
	int32_t acc_re = 0, acc_im = 0; /* floored like the vector kernels (lora_pie_rs) */
	uint32_t phase_index, carry;

	if (phy->n_pushed < phy->rdy_at) {
		return false;
	}
	tap_int = phy->u_int - phy->hwr_int;
	tap_frac = (int64_t)phy->u_frac - (int64_t)phy->hwr_frac;
	if (tap_frac < 0) {
		tap_frac += 1LL << 32;
		tap_int--;
	}
	phase_index = (uint32_t)((tap_frac + (1LL << 24)) >> 25); /* 0..128 */
	taps_row = phy->taps1 + (size_t)phase_index * phy->nt1p;
	if (tap_int >= 0) {
		/* the history is mirrored: a window from any index below HBUF does not wrap */
		const uint32_t ring_index = (uint32_t)tap_int & (HBUF - 1U);
		const int16_t *src_i = phy->hbi + ring_index, *src_q = phy->hbq + ring_index;

#if defined(LORA_PHY_PIE_KERN)
		{
			unsigned int key = lora_pie_begin();

			lora_pie_rs(src_i, src_q, taps_row, phy->nt1p >> 3, &phy->ring_i[phy->wpos],
				    &phy->ring_q[phy->wpos]);
			lora_pie_end(key);
		}
		goto produced;
#endif
		for (uint32_t tap_index = 0; tap_index < tap_count; tap_index++) {
			acc_re += (int32_t)src_i[tap_index] * taps_row[tap_index];
			acc_im += (int32_t)src_q[tap_index] * taps_row[tap_index];
		}
	} else {
		for (uint32_t tap_index = 0; tap_index < tap_count; tap_index++) {
			int64_t sample_index = tap_int + tap_index;
			uint32_t ring_index;

			if (sample_index < 0) {
				continue;
			}
			ring_index = (uint32_t)sample_index & (HBUF - 1U);
			acc_re += (int32_t)phy->hbi[ring_index] * taps_row[tap_index];
			acc_im += (int32_t)phy->hbq[ring_index] * taps_row[tap_index];
		}
	}
	phy->ring_i[phy->wpos] = lora_sat16(acc_re >> 15);
	phy->ring_q[phy->wpos] = lora_sat16(acc_im >> 15);
#if defined(LORA_PHY_PIE_KERN)
produced:
#endif
	if (++phy->wpos == phy->cap) {
		phy->wpos = 0;
	}
	phy->n_out++;
	carry = (uint32_t)(phy->u_frac + phy->step_frac < phy->u_frac);
	phy->u_frac += phy->step_frac;
	phy->u_int += phy->step_int + carry;
	rx_rdy(phy);
	return true;
}

#if defined(LORA_PHY_PIE_KERN)
_Static_assert(HBUF == LORA_HBUF, "lora_pie_rs_g's history index");

/*
 * The outputs of the resampler that the input in the history allows, up to the one that wakes the
 * state machine (n_out reaches need_out), in one vector kernel call: the kernel steps the position
 * and the tap phase itself. Returns how many (0: none, or the output is at the stream's start or in
 * the flush, where rs_produce() takes it).
 */
LORA_HOT(rs_batch) static uint32_t rs_batch(struct lora_phy *phy)
{
	int64_t first_tap_int;
	struct lora_pie_rsg job;
	uint32_t output_count;
	unsigned int key;

	if (phy->n_pushed < phy->rdy_at || phy->flush) {
		return 0;
	}
	first_tap_int = phy->u_int - phy->hwr_int - (phy->u_frac < phy->hwr_frac ? 1 : 0);
	if (first_tap_int < 0) {
		return 0;
	}
	output_count = phy->cap - phy->wpos;
	if (phy->need_out > phy->n_out) {
		output_count = (uint32_t)LMIN(phy->need_out - phy->n_out, (uint64_t)output_count);
	} else if (!phy->defer) {
		/* the window must run before the next output: one at a time (lora_phy_ingest() has
		 * no window to run in between) */
		output_count = LMIN(output_count, 1U);
	}
	/* the outputs j with ti_j <= n_pushed - nt1; the kernel's position word (see lora_pie.S) has
	 * 22 bits of fraction: its steps are truncated, the position here is stepped exactly below */
	job = (struct lora_pie_rsg){((uint32_t)first_tap_int << 22) | ((phy->u_frac - phy->hwr_frac) >> 10),
				    (phy->step_int << 22) | (phy->step_frac >> 10),
				    ((uint32_t)(phy->n_pushed - phy->nt1) << 22) | 0x3FFFFFU, output_count, phy->hbi,
				    phy->hbq, phy->taps1, phy->nt1p >> 3, &phy->ring_i[phy->wpos],
				    &phy->ring_q[phy->wpos], 0};
	key = lora_pie_begin();
	lora_pie_rs_g(&job);
	lora_pie_end(key);
	output_count = job.n;
	if (output_count == 0U) {
		return 0;
	}
	/* the stream position advances by m steps, exactly */
	{
		const uint64_t frac_sum = (uint64_t)output_count * phy->step_frac + phy->u_frac;

		phy->u_frac = (uint32_t)frac_sum;
		phy->u_int += (int64_t)output_count * phy->step_int + (int64_t)(frac_sum >> 32);
	}
	phy->n_out += output_count;
	phy->wpos += output_count;
	if (phy->wpos == phy->cap) {
		phy->wpos = 0;
	}
	rx_rdy(phy);
	return output_count;
}
#endif

/* A sample after the front end into the resampler (the flush path: zeros after the end). */
static void push(struct lora_phy *phy, int32_t sample_re, int32_t sample_im)
{
	uint32_t hist_pos = (uint32_t)(phy->n_pushed & (HBUF - 1U));

	phy->hbi[hist_pos] = phy->hbi[hist_pos + HBUF] = (int16_t)sample_re;
	phy->hbq[hist_pos] = phy->hbq[hist_pos + HBUF] = (int16_t)sample_im;
	phy->n_pushed++;
	while (rs_produce(phy)) {
		if (!phy->flush && phy->n_out >= phy->need_out) {
			run(phy);
		}
	}
}

/*
 * The front end of @p take samples, into the input history: DC remover, digital gain, the NCO
 * that removes the carrier offset, the IQ inversion. The three switches are constants of an
 * instance, so that the loop has no branch on them.
 */
static inline __attribute__((always_inline)) void fe_loop(struct lora_fe *front, const int16_t *iq_samples,
							  uint32_t take, const bool dc_on,
							  const bool gain_on, const bool nco_on)
{
	int32_t dcr = front->dc_r, dci = front->dc_i;
	/* The DC estimate (Q8) is rounded once per chunk and the mean is updated per chunk: for the
	 * 2^14 sample time constant that is the per sample recursion with 16 instructions less a
	 * sample. The gain and the DC are one step: sat16(((x - dc) g + 128) >> 8). */
	const int32_t dc_off_re = dc_on ? (dcr + 128) >> 8 : 0, dc_off_im = dc_on ? (dci + 128) >> 8 : 0;
	int32_t sum_r = 0, sum_i = 0;
	uint32_t phase = front->nco_ph;
	const uint32_t dph = front->nco_dph, sh = front->dc_shift;
	const int32_t gain = (int32_t)front->gain;
	const bool inv = front->inv;
	const int16_t *tab = front->cos_tab;
	int16_t *hbi = front->bi, *hbq = front->bq;
	const uint32_t mask = front->size - 1U, mir = front->mirror;
	uint32_t hist_pos = (uint32_t)(front->n & mask);

	for (uint32_t j = 0; j < take; j++) {
		int32_t in_re = iq_samples[2U * j], in_im = iq_samples[2U * j + 1U];

		if (dc_on) {
			sum_r += in_re;
			sum_i += in_im;
			in_re -= dc_off_re;
			in_im -= dc_off_im;
		}
		if (gain_on) {
			in_re = lora_sat16((in_re * gain + 128) >> 8);
			in_im = lora_sat16((in_im * gain + 128) >> 8);
		} else if (dc_on) {
			in_re = lora_sat16(in_re);
			in_im = lora_sat16(in_im);
		}
		if (nco_on) {
			uint32_t i = (phase + (1U << 21)) >> 22;
			int32_t cos_value = tab[i & (LORA_COS_N - 1)], sin_value = tab[(i - 256U) & (LORA_COS_N - 1)];

			phase += dph;
			/* x exp(-j phi) */
			{
				int32_t rot_re = (in_re * cos_value + in_im * sin_value + 16384) >> 15;
				int32_t rot_im = (in_im * cos_value - in_re * sin_value + 16384) >> 15;

				in_re = lora_sat16(rot_re);
				in_im = lora_sat16(rot_im);
			}
		}
		if (inv) {
			in_im = lora_sat16(-in_im);
		}
		hbi[hist_pos] = hbi[hist_pos + mir] = (int16_t)in_re;
		hbq[hist_pos] = hbq[hist_pos + mir] = (int16_t)in_im;
		hist_pos = (hist_pos + 1U) & mask;
	}
	if (dc_on) {
		const int32_t take_signed = (int32_t)take;

		const uint64_t seen = front->n + (uint64_t)take;

		if (seen < (1ULL << sh)) {
			/* the first 2^sh samples: the running mean, so that a stream that starts with a
			 * DC offset (times the gain: far above a weak frame) is centred within a few
			 * symbols and not after the time constant */
			dcr += (int32_t)((((int64_t)sum_r * 256) - (int64_t)take_signed * dcr) / (int64_t)seen);
			dci += (int32_t)((((int64_t)sum_i * 256) - (int64_t)take_signed * dci) / (int64_t)seen);
		} else {
			/* 64 bits: a chunk of 2^(sh - 6) samples at sh 14 has sums beyond 2^31 */
			dcr += (int32_t)((((int64_t)sum_r * 256) - (int64_t)take_signed * dcr) >> sh);
			dci += (int32_t)((((int64_t)sum_i * 256) - (int64_t)take_signed * dci) >> sh);
		}
	}
	front->dc_r = dcr;
	front->dc_i = dci;
	front->nco_ph = phase;
}

LORA_HOT(fe_scalar) static void fe_scalar(struct lora_fe *front, const int16_t *iq_samples, uint32_t take)
{
	unsigned sel = (front->dc_shift ? 4U : 0U) | (front->gain != 256 ? 2U : 0U) |
		       (front->nco_dph ? 1U : 0U);

	switch (sel) {
	case 0:
		fe_loop(front, iq_samples, take, false, false, false);
		break;
	case 1:
		fe_loop(front, iq_samples, take, false, false, true);
		break;
	case 2:
		fe_loop(front, iq_samples, take, false, true, false);
		break;
	case 3:
		fe_loop(front, iq_samples, take, false, true, true);
		break;
	case 4:
		fe_loop(front, iq_samples, take, true, false, false);
		break;
	case 5:
		fe_loop(front, iq_samples, take, true, false, true);
		break;
	case 6:
		fe_loop(front, iq_samples, take, true, true, false);
		break;
	default:
		fe_loop(front, iq_samples, take, true, true, true);
		break;
	}
	front->n += take;
}

#if defined(LORA_PHY_PIE_KERN)
/*
 * The front end on the vector unit (lora_pie_fe) for the blocks of 8 samples that start at a
 * multiple of 8 of the history index; the head and the tail are the scalar loop. The DC estimate
 * of the vector part is the mean of every 8th sample (lane 0 of the blocks): its time constant is
 * the same, its noise a little more.
 */
/* The constants that do not change from chunk to chunk: built when the gain or the NCO step
 * does (at most once a frame). */
static ALWAYS_INLINE void fe_block_constants(struct lora_fe *front, int16_t *consts, int32_t gain,
					     int32_t limit, uint32_t nco_step)
{
	if (front->k_g == (uint32_t)gain && front->k_dph == nco_step) {
		return;
	}
	for (uint32_t k = 0; k < 8U; k++) {
		const uint32_t idx = (k * nco_step + (1U << 21)) >> 22;

		consts[k] = (int16_t)limit;
		consts[8 + k] = (int16_t)-limit;
		consts[32 + k] = (int16_t)gain;
		consts[40 + k] = front->cos_tab[idx & (LORA_COS_N - 1)];
		consts[48 + k] = front->cos_tab[(idx - 256U) & (LORA_COS_N - 1)];
	}
	front->k_g = (uint32_t)gain;
	front->k_dph = nco_step;
}

/* The DC, in every lane: two 16 bit halves a word. */
static ALWAYS_INLINE void fe_block_dc_words(int16_t *consts, int32_t dc_re, int32_t dc_im)
{
	const uint32_t word_re = (uint16_t)lora_sat16(dc_re) * 0x10001U,
		       word_im = (uint16_t)lora_sat16(dc_im) * 0x10001U;
	uint32_t *words = (uint32_t *)(void *)(consts + 16);

	for (uint32_t k = 0; k < 4U; k++) {
		words[k] = word_re;
		words[4U + k] = word_im;
	}
}

static ALWAYS_INLINE void fe_block_dc_update(struct lora_fe *front, int32_t sum_re,
					     int32_t sum_im, uint32_t block_count,
					     uint32_t dc_shift)
{
	const int32_t blocks = (int32_t)block_count;
	const uint64_t seen = front->n;

	if (seen < (1ULL << dc_shift)) {
		const int32_t divisor = (int32_t)(seen >> 3) + 1;

		front->dc_r += ((sum_re * 256) - blocks * front->dc_r) / divisor;
		front->dc_i += ((sum_im * 256) - blocks * front->dc_i) / divisor;
	} else {
		front->dc_r += ((sum_re * 256) - blocks * front->dc_r) >> (dc_shift - 3U);
		front->dc_i += ((sum_im * 256) - blocks * front->dc_i) >> (dc_shift - 3U);
	}
}

LORA_HOT(fe_block) static void fe_block(struct lora_fe *front, const int16_t *iq_samples,
					uint32_t take)
{
	const uint32_t hist_pos = (uint32_t)(front->n & (front->size - 1U));
	const uint32_t head = (8U - (hist_pos & 7U)) & 7U;
	const uint32_t dc_shift = front->dc_shift;
	uint32_t block_count;

	if (take < head + 16U) {
		fe_scalar(front, iq_samples, take);
		return;
	}
	if (head != 0U) {
		fe_scalar(front, iq_samples, head);
		iq_samples += 2U * head;
		take -= head;
	}
	block_count = take >> 3;
	{
		const bool dc_on = dc_shift != 0U, nco_on = front->nco_dph != 0U;
		const int32_t gain = (int32_t)front->gain, limit = LMIN(32767, 32767 * 256 / gain);
		const int32_t dc_re = dc_on ? (front->dc_r + 128) >> 8 : 0,
			      dc_im = dc_on ? (front->dc_i + 128) >> 8 : 0;
		const uint32_t nco_step = front->nco_dph;
		int16_t *consts = front->k;
		int32_t sum_re = 0, sum_im = 0;
		uint32_t left = block_count;
		const int16_t *cursor = iq_samples;

		fe_block_constants(front, consts, gain, limit, nco_step);
		fe_block_dc_words(consts, dc_re, dc_im);
		if (dc_on) {
			for (uint32_t block = 0; block < block_count; block++) {
				sum_re += iq_samples[16U * block];
				sum_im += iq_samples[16U * block + 1U];
			}
		}
		while (left != 0U) {
			const uint32_t pos = (uint32_t)(front->n & (front->size - 1U));
			const uint32_t run = LMIN(left, (front->size - pos) >> 3);
			const struct lora_pie_fe_job job = {
				cursor, run, front->bi + pos, front->bq + pos,
				(front->inv ? 1U : 0U) | (nco_on ? 2U : 0U), front->nco_ph,
				8U * nco_step, front->cos_tab, consts, front->mirror};
			unsigned int key = lora_pie_begin();

			lora_pie_fe(&job);
			lora_pie_end(key);
			front->nco_ph += 8U * nco_step * run;
			front->n += 8U * run;
			cursor += 16U * run;
			left -= run;
		}
		if (dc_on) {
			fe_block_dc_update(front, sum_re, sum_im, block_count, dc_shift);
		}
	}
	if ((take & 7U) != 0U) {
		fe_scalar(front, iq_samples + 16U * block_count, take & 7U);
	}
}
#else
static inline void fe_block(struct lora_fe *front, const int16_t *iq_samples, uint32_t take)
{
	fe_scalar(front, iq_samples, take);
}
#endif

/* The sample sample_iq (I, Q) of the input stream's index input_index into the scratch of its stream (even or odd
 * index): first_output is the first output of this block. */
static inline void hb_put(struct lora_hb *halfband, uint64_t input_index, uint64_t first_output, const int16_t *sample_iq)
{
	int16_t *scratch = (input_index & 1U) != 0U ? halfband->o : halfband->e;
	const uint32_t i = ((input_index & 1U) != 0U ? LORA_HB_HO : LORA_HB_HE) + (uint32_t)((input_index >> 1) - first_output);

	scratch[2U * i] = sample_iq[0];
	scratch[2U * i + 1U] = sample_iq[1];
}

/*
 * The halfband decimator for s raw samples (s <= LORA_HB_BLK): the decimated samples (I, Q) into hb->out, how
 * many. Output m needs the inputs up to 2 m, so N samples so far made ceil(N / 2) outputs. The even and the
 * odd input samples go to two scratch streams (even sample p of the stream at LORA_HB_HE + p - mf, odd one at
 * LORA_HB_HO + p - mf, mf the first output of the block); the first sample of a block that starts at an odd
 * index and the last ones after the whole blocks of 8 are put one at a time, the vector kernel splits the
 * blocks (and filters the outputs, whole fours; the last ones are lora_hb_one). What the next block's first
 * outputs look back on moves to the start of the scratch.
 */
LORA_HOT(hb_block) static uint32_t hb_block(struct lora_hb *halfband, const int16_t *iq_samples, uint32_t sample_count)
{
	const uint64_t input_base = halfband->nin, first_output = (input_base + 1U) >> 1;
	const uint32_t head = ((input_base & 1U) != 0U && sample_count != 0U) ? 1U : 0U;
	const uint32_t output_count = (uint32_t)(((input_base + sample_count + 1U) >> 1) - first_output);
	uint32_t block_count = 0, group_count = 0, i;

#if defined(LORA_PHY_PIE_KERN)
	block_count = (sample_count - head) >> 3;
	group_count = output_count >> 2;
#endif
	if (head != 0U) {
		hb_put(halfband, input_base, first_output, iq_samples);
	}
	for (i = head + 8U * block_count; i < sample_count; i++) {
		hb_put(halfband, input_base + i, first_output, iq_samples + 2U * i);
	}
#if defined(LORA_PHY_PIE_KERN)
	if (block_count != 0U || group_count != 0U) {
		const struct lora_pie_hb_job job = {iq_samples + 2U * head, block_count, halfband->e + 2U * LORA_HB_HE,
						    halfband->o + 2U * LORA_HB_HO, group_count, halfband->e, halfband->o, halfband->out, halfband->taps};
		unsigned int key = lora_pie_begin();

		lora_pie_hb(&job);
		lora_pie_end(key);
	}
#endif
	for (i = 4U * group_count; i < output_count; i++) {
		lora_hb_one(halfband->e + 2U * i, halfband->o + 2U * i, halfband->taps, halfband->out + 2U * i);
	}
	if (output_count != 0U) {
		for (i = 0; i < 2U * HB_D; i++) {
			halfband->e[2U + i] = halfband->e[2U * (output_count + 1U) + i];
		}
		for (i = 0; i < 12U; i++) {
			halfband->o[4U + i] = halfband->o[2U * (output_count + 2U) + i];
		}
	}
	halfband->nin += sample_count;
	return output_count;
}

/*
 * The front end behind the decimator, for take input samples: the halfband of a block of at most LORA_HB_BLK,
 * then the conditioning (fe_block) of what it made, at half the rate. front->n counts the decimated samples.
 */
LORA_HOT(fe_dec) static void fe_dec(struct lora_fe *front, const int16_t *iq_samples, uint32_t take)
{
	struct lora_hb *halfband = front->hb;

	while (take != 0U) {
		const uint32_t sample_count = LMIN(take, LORA_HB_BLK);
		const uint32_t j = hb_block(halfband, iq_samples, sample_count);

		if (j != 0U) {
			fe_block(front, halfband->out, j);
		}
		iq_samples += 2U * sample_count;
		take -= sample_count;
	}
}

_Static_assert(LORA_HB_HE + LORA_HB_OUTN + 16U <= LORA_HB_SCR, "the scratch holds a block and the last group's reads");
_Static_assert(LORA_HB_BLK / 2U <= LORA_HB_OUTN, "the output holds a block");
_Static_assert(2U * (LORA_HB_OUTN + 2U) + 12U <= 2U * LORA_HB_SCR, "the history move reads inside the scratch");

/* take input samples through the front end: front->n advances by take, or by the decimated count. */
static inline void fe_run(struct lora_fe *front, const int16_t *iq_samples, uint32_t take)
{
	if (front->hb != NULL) {
		fe_dec(front, iq_samples, take);
	} else {
		fe_block(front, iq_samples, take);
	}
}

/*
 * A block of input in chunks that each end with the sample that makes the next resampler output
 * possible: the state machine wakes up at that output, and what it decides (the retune of the
 * NCO) applies to the next input sample, not to a block.
 */
/* count samples of a plane to dst and again HBUF samples on (the history is mirrored), in words: dst and src
 * are 4 byte aligned or both 2 bytes off (a memcpy would take the halfwords one at a time). */
static inline void copy2(int16_t *dst, const int16_t *src, uint32_t count)
{
	if (((uintptr_t)dst & 2U) != 0U && count != 0U) {
		dst[0] = dst[HBUF] = src[0];
		dst++;
		src++;
		count--;
	}
	{
		uint32_t *dst_words = (uint32_t *)(void *)dst;
		const uint32_t *src_words = (const uint32_t *)(const void *)src;

		for (uint32_t i = 0; i < count / 2U; i++) {
			const uint32_t word = src_words[i];

			dst_words[i] = word;
			dst_words[i + HBUF / 2U] = word;
		}
	}
	if ((count & 1U) != 0U) {
		dst[count - 1U] = dst[count - 1U + HBUF] = src[count - 1U];
	}
}

/* The samples the front end on the other CPU made, into the history: a chunk of the resampler at a
 * time is as far ahead as the history allows (chunk_max, the rule of a chunk of input), so a
 * chunk that a wake cuts short is only a count. The ring's count and the history's index both
 * come from the epoch's sample count (0 at a reset). */
static void fe_take(struct lora_phy *phy, uint32_t take)
{
	struct lora_fe_ring *ring = phy->feo;
	const uint64_t end = phy->n_pushed + take;

	if (phy->n_filled < end) {
		const uint64_t upto = LMIN(phy->fe_limit, phy->n_pushed + phy->chunk_max);

		while (phy->n_filled < upto) {
			const uint32_t ring_pos = (uint32_t)phy->n_filled & (ring->fe.size - 1U);
			const uint32_t hist_pos = (uint32_t)(phy->n_filled & (HBUF - 1U));
			const uint32_t room =
				(uint32_t)LMIN(upto - phy->n_filled, LMIN(ring->fe.size - ring_pos, HBUF - hist_pos));
			const uint32_t align = (uint32_t)phy->n_filled & 7U;
			uint32_t seg;

#if defined(LORA_PHY_PIE_KERN)
			if (align == 0U && room >= 8U) {
				/* whole blocks of 8 on the vector unit */
				unsigned int key = lora_pie_begin();

				lora_pie_cp(ring->fe.bi + ring_pos, ring->fe.bq + ring_pos, phy->hbi + hist_pos, phy->hbq + hist_pos, room >> 3);
				lora_pie_end(key);
				seg = room & ~7U;
			} else
#endif
			{
				seg = align != 0U ? LMIN(room, 8U - align) : room;
				copy2(phy->hbi + hist_pos, ring->fe.bi + ring_pos, seg);
				copy2(phy->hbq + hist_pos, ring->fe.bq + ring_pos, seg);
			}
			phy->n_filled += seg;
		}
		FE_BARRIER();
		ring->rd = (uint32_t)phy->n_filled;
	}
	phy->n_pushed = end;
	phy->n_real += take;
}

/* Enough outputs for a window: run it now, or leave it to lora_phy_work(). */
static ALWAYS_INLINE void ingest_maybe_run(struct lora_phy *phy)
{
	if (phy->flush || phy->n_out < phy->need_out) {
		return;
	}
	if (phy->defer) {
		phy->pending = true;
	} else {
		run(phy);
	}
}

/* iq_samples NULL: the samples are in the ring of the front end on the other CPU. */
LORA_HOT(ingest) static void ingest(struct lora_phy *phy, const int16_t *iq_samples, size_t remaining)
{
	LORA_PROF_ENTER(LORA_PROF_FRONT);
	while (remaining != 0U) {
		/* windows waiting for lora_phy_work(): nothing to wake, chunks of the largest size */
		const uint64_t wake_at = phy->flush ? phy->rdy_at
				      : (phy->pending ? UINT64_MAX : rx_wake_at(phy));
		uint64_t need_samples = wake_at > phy->n_pushed ? wake_at - phy->n_pushed : 1U;
		uint32_t take = need_samples < remaining ? (uint32_t)need_samples : (uint32_t)remaining;

		/* The history holds HBUF samples: the outputs of a chunk read back to its start. And the
		 * DC estimate is updated once a chunk: at most 1/64 of its time constant. */
		if (take > phy->chunk_max) {
			take = phy->chunk_max;
		}
		if (iq_samples != NULL && phy->fe.hb != NULL) {
			/* the decimator: n counts input samples, an output needs two of them (less the odd
			 * one of the call before), at most chunk_max outputs */
			const uint64_t output_count = need_samples < phy->chunk_max ? need_samples : phy->chunk_max;
			/* the fewest samples that make o outputs: 2 o - 1 from an even count, 2 o from an odd one */
			const uint64_t input_count = 2U * output_count - 1U + (phy->fe.hb->nin & 1U);

			take = input_count < remaining ? (uint32_t)input_count : (uint32_t)remaining;
		}

		uint32_t front_start = PROF_T(), stage_start;

		if (iq_samples != NULL) {
			phy->fe.n = phy->n_pushed;
			fe_run(&phy->fe, iq_samples, take);
			phy->n_real += phy->fe.n - phy->n_pushed;
			phy->n_pushed = phy->fe.n;
			iq_samples += 2U * take;
		} else {
			fe_take(phy, take);
		}
		remaining -= take;
		stage_start = PROF_T();
		LORA_PROF_FE(stage_start - front_start);
		while (true) {
#if defined(LORA_PHY_PIE_KERN)
			uint32_t got = rs_batch(phy);

			if (got == 0U) {
				got = rs_produce(phy) ? 1U : 0U;
			}
#else
			uint32_t got = rs_produce(phy) ? 1U : 0U;
#endif
			LORA_PROF_RS(PROF_T() - stage_start, got);
			if (got == 0U) {
				break;
			}
			ingest_maybe_run(phy);
			stage_start = PROF_T();
		}
	}
	LORA_PROF_LEAVE();
}

/* ------------------------------------------------------------------ windows */

enum { W_READY, W_WAIT, W_END, W_LOST };

/* The window at chip position P (a symbol starting there) reads the ring from floor(P) - IHW to
 * floor(P) + N + IHW. */
static int win_state(struct lora_phy *phy, double position_chips)
{
	int64_t int_pos = (int64_t)floor(position_chips);
	int64_t ring_hi = int_pos + (int64_t)phy->N + IHW;
	int64_t ring_lo = int_pos - (int64_t)IHW;

	if ((int64_t)phy->n_out > (int64_t)phy->cap && ring_lo < (int64_t)phy->n_out - (int64_t)phy->cap) {
		phy->lost_short = (uint32_t)((int64_t)phy->n_out - (int64_t)phy->cap - ring_lo);
		return W_LOST;
	}
	if (!phy->flush) {
		if ((int64_t)phy->n_out > ring_hi) {
			return W_READY;
		}
		phy->need_out = (uint64_t)ring_hi + 1;
		return W_WAIT;
	}
	/* the reference: p0 + ns + 2 < len(x), in samples */
	return (position_chips + phy->ns + 2.0 / phy->r < phy->end_chips) ? W_READY : W_END;
}

struct pk {
	float bin, pk, noise, terr;
};

static void ramp_build(struct lora_phy *phy, float cfo_hz, bool upchirp);

/* The window at integer chip position int_pos plus the Q32 fraction frac_q32. */
LORA_HOT(spec_peak_q) static void spec_peak_q(struct lora_phy *phy, int64_t int_pos, uint32_t frac_q32, bool upchirp,
				 float cfo_hz, float need, struct pk *peak)
{
	struct lora_win win = {
		.n = phy->N, .nt = INTERP_TAPS, .phases = LORA_PHY_PHASES, .step_q = 1LL << 32,
		.hwr_q = (int64_t)IHW << 32, .bw_f = phy->bw_f, .taps = phy->taps2,
		.chirp = phy->chirp, .cos_tab = phy->cos_tab, .tw = phy->tw, .ld = INTERP_LD, .ring_i = phy->ring_i,
		.ring_q = phy->ring_q, .zi = phy->zi, .zq = phy->zq, .cc = phy->cc, .cs = phy->cs,
		.cap = phy->cap, .n_in = phy->n_out, .sf = phy->cfg.sf, .delta0 = phy->delta0,
		.yield = phy->yield_now, .yield_ctx = phy->yield_ctx,
	};
	struct lora_peak found;

#if defined(LORA_PHY_PIE_KERN) && defined(LORA_FFT_DIF)
	/* A window with a carrier offset takes the vector path through a dechirp table with the ramp in
	 * it: one table per direction and offset, built when the offset changes (cells and refinement
	 * use one offset for a dozen windows; at SF11 the scalar window costs 10 times more). */
	if (cfo_hz != 0.0f) {
		if (upchirp) {
			if (!phy->ramp_ok || cfo_hz != phy->ramp_cfo) {
				ramp_build(phy, cfo_hz, true);
			}
			win.rcc = phy->rcc;
			win.rcs = phy->rcs;
		} else {
			if (!phy->dramp_ok || cfo_hz != phy->dramp_cfo) {
				ramp_build(phy, cfo_hz, false);
			}
			win.rcc = phy->dcc;
			win.rcs = phy->dcs;
		}
	}
#else
	if (upchirp && phy->ramp_ok && cfo_hz == phy->ramp_cfo && cfo_hz != 0.0f) {
		win.rcc = phy->rcc;
		win.rcs = phy->rcs;
	}
#endif
	PROF_WINDOW(phy);
	phy->wcount++;
	lora_window_q(&win, int_pos, frac_q32, upchirp, cfo_hz, phy->fft);
	fft_bias_apply(phy, phy->fft);
	LORA_PROF_ENTER(LORA_PROF_PEAK);
	lora_peak_find_t(phy->fft, phy->N, phy->state == ST_PAYLOAD, need, &found);
	LORA_PROF_LEAVE();
	peak->bin = found.bin;
	peak->pk = found.pk;
	peak->noise = found.noise;
	peak->terr = found.terr;
}

/* The window at a chip position as a double (the states that are not per symbol). */
static void spec_peak(struct lora_phy *phy, double position_chips, bool upchirp, double cfo_hz, struct pk *peak)
{
	double ipd = floor(position_chips);
	int64_t frac_q32 = (int64_t)((position_chips - ipd) * 4294967296.0);

	if (frac_q32 >= 4294967296LL) {
		frac_q32 = 4294967295LL;
	}
	spec_peak_q(phy, (int64_t)ipd, (uint32_t)frac_q32, upchirp, (float)cfo_hz, 0.0f, peak);
}

/* win_state() for an integer position and a Q32 fraction: no double unless the stream ended. */
static int win_state_q(struct lora_phy *phy, int64_t int_pos, uint32_t frac_q32)
{
	int64_t ring_hi = int_pos + (int64_t)phy->N + IHW;
	int64_t ring_lo = int_pos - (int64_t)IHW;

	if (phy->flush) {
		return win_state(phy, (double)int_pos + (double)frac_q32 / 4294967296.0);
	}
	if ((int64_t)phy->n_out > (int64_t)phy->cap && ring_lo < (int64_t)phy->n_out - (int64_t)phy->cap) {
		phy->lost_short = (uint32_t)((int64_t)phy->n_out - (int64_t)phy->cap - ring_lo);
		return W_LOST;
	}
	if ((int64_t)phy->n_out > ring_hi) {
		return W_READY;
	}
	phy->need_out = (uint64_t)ring_hi + 1;
	return W_WAIT;
}

static double wrapn(double value, double period)
{
	return fmod(fmod(value + period / 2.0, period) + period, period) - period / 2.0;
}

static double pymod(double value, double period)
{
	double remainder = fmod(value, period);

	return remainder < 0 ? remainder + period : remainder;
}

static bool is_down(const struct lora_phy *phy, double power_down, double noise_down, double power_up, double noise_up)
{
	double ratio_down = power_down / fmax(noise_down, 1e-30);

	return ratio_down > power_up / fmax(noise_up, 1e-30) + 2.0 && ratio_down > phy->thr;
}

static float snr_lin(const struct lora_phy *phy, const struct pk *peak)
{
	float snr;

	if (peak->noise <= 0.0f) {
		return 1e30f;
	}
	snr = (peak->pk / peak->noise - 1.0f) / (float)phy->N;
	return snr > 1e-9f ? snr : 1e-9f;
}

/* bin_a - bin_b for two bins in [0, N), wrapped to [-N / 2, N / 2]. */
static inline float wrap_bins(float bin_a, float bin_b, float period)
{
	float diff = bin_a - bin_b;

	return diff > 0.5f * period ? diff - period : (diff < -0.5f * period ? diff + period : diff);
}

/* Back to the search at chip position position_chips (stored in p0i), with the NCO at the prior again. */
static void restart(struct lora_phy *phy, double position_chips)
{
	double whole_chips = floor(position_chips);
	int64_t q = (int64_t)((position_chips - whole_chips) * 4294967296.0);

	/* The detect windows sit on a whole chip (the scan's origin is arbitrary anyway): the interpolator's phase 0
	 * is the identity, and lora_window_q reads the chip ring in place. */
	(void)q;
	phy->p0i = (int64_t)whole_chips;
	phy->p0q = 0;
	phy->nrun = 0;
	phy->rf_t = phy->rf_nu = phy->rf_nd = phy->sd_ph = 0;
	phy->state = ST_DETECT;
}

/* two symbols, 16 bits each, first symbol in the low half */
static int32_t hdr_pack(const uint16_t *symbols)
{
	return (int32_t)((uint32_t)symbols[0] | ((uint32_t)symbols[1] << 16));
}

/* Diagnostic trace (cfg.trace, NULL = off): one call per event, positions in chip rate samples. */
#define TRACE(rx, ev, pos, a, b)                                                                   \
	do {                                                                                       \
		if ((rx)->cfg.trace) {                                                             \
			(rx)->cfg.trace((rx)->cfg.trace_ctx, (ev), (int64_t)(pos), (int32_t)(a),   \
					(int32_t)(b));                                             \
		}                                                                                  \
	} while (0)

static void lost_reset(struct lora_phy *phy)
{
	double restart_chips = (double)phy->n_out - 4.0 * phy->ns;

	TRACE(phy, LORA_PHY_EV_LOST, phy->n_out, (int32_t)phy->state, phy->lost_short);

	phy->stats.overrun++;
	phy->stats.overrun_state = (uint32_t)phy->state;
	phy->stats.overrun_short = phy->lost_short;
	restart(phy, restart_chips < 0 ? 0 : restart_chips);
}

static int cmp_f(const void *lhs_ptr, const void *rhs_ptr)
{
	float lhs = *(const float *)lhs_ptr, rhs = *(const float *)rhs_ptr;

	return lhs < rhs ? -1 : (lhs > rhs);
}

static void deliver(struct lora_phy *phy)
{
	struct lora_phy_decoded decoded;
	struct lora_phy_frame frame;
	float *tmp = phy->snr;
	uint32_t symbol_count = phy->total;
	int result;

	result = lora_phy_decode_symbols(phy->syms, symbol_count, phy->cfg.sf, (enum lora_phy_ldro)phy->cfg.ldro, &decoded);
	if (result != 0) {
		TRACE(phy, LORA_PHY_EV_DECODE_FAIL, phy->Ps, symbol_count, result);
		return;
	}
	TRACE(phy, LORA_PHY_EV_DELIVER, phy->Ps, decoded.len >= 2 ? (decoded.payload[0] << 8) | decoded.payload[1] : -1,
	      (phy->sync_ok ? 1 : 0) | (decoded.crc_ok ? 2 : 0) | ((int32_t)decoded.len << 8));
	memset(&frame, 0, sizeof(frame));
	memcpy(frame.payload, decoded.payload, decoded.len);
	frame.len = decoded.len;
	frame.sf = phy->cfg.sf;
	frame.cr = decoded.cr;
	frame.crc_present = decoded.crc_present;
	frame.crc_ok = decoded.crc_ok;
	frame.sync_ok = phy->sync_ok;
	frame.nibble_errors = decoded.nibble_errors;
	frame.cfo_hz = (float)phy->cfo_hz_out;
	frame.sfo_ppm = (float)((double)phy->rho / phy->N * 1e6);
	frame.nsyms = (uint16_t)symbol_count;
	memcpy(frame.syms, phy->syms, symbol_count * sizeof(uint16_t));
	qsort(tmp, symbol_count, sizeof(float), cmp_f);
	{
		double med = (symbol_count & 1) ? (double)tmp[symbol_count / 2]
				: 0.5 * ((double)tmp[symbol_count / 2 - 1] + (double)tmp[symbol_count / 2]);

		frame.snr_db = (float)(10.0 * log10(med));
	}
	/* input samples: the decimated stream lags the input by HB_DELAY of its samples */
	frame.start_sample = (uint64_t)fmax((phy->S * phy->r - hb_lag(phy)) * (double)phy->dec, 0.0);
	frame.end_sample = (uint64_t)fmax((phy->end_pos * phy->r - hb_lag(phy)) * (double)phy->dec, 0.0);
	phy->stats.frames++;
	if (phy->cb) {
		phy->cb(&frame, phy->user);
	}
}

/* ------------------------------------------------------------------ state machine */

/* End of the sync, after the two sync word windows (b1, b2 in bins): sync word, payload set up,
 * the NCO retuned to the estimate of the frame so that the carrier offset is out before the
 * BW / 2 filter for the samples that follow. */
static void ramp_build(struct lora_phy *phy, float cfo_hz, bool upchirp);

static void sync_done(struct lora_phy *phy, double first_bin, double second_bin)
{
	double chip_count = phy->N, symbol_chips = phy->ns, bandwidth_hz = phy->cfg.bw_hz;
	double cfo_hz = phy->cfo_c * bandwidth_hz / chip_count;
	unsigned sh = 3;
	unsigned sync_word = phy->cfg.sync_word;
	double exp_hi = (double)(((sync_word >> 4) << sh) % phy->N);
	double exp_lo = (double)(((sync_word & 15) << sh) % phy->N);

	phy->sync_ok = fabs(wrapn(first_bin - exp_hi, chip_count)) <= 2.0 && fabs(wrapn(second_bin - exp_lo, chip_count)) <= 2.0;
	phy->cfo_hz_out = (phy->cfg.iq_inverted ? -cfo_hz : cfo_hz) + phy->cfg.cfo_prior_hz;
	phy->Ps = phy->S + (2.25 + (phy->cfg.sf < 7 ? SFD_GAP56 : 0)) * symbol_chips;
	if (phy->cfg.require_sync && !phy->sync_ok) {
		/* false preamble or another network: dropped before the header, the search resumes
		 * after the SFD */
		phy->stats.bad_sync++;
		TRACE(phy, LORA_PHY_EV_BAD_SYNC, phy->Ps, (int32_t)lora_roundf((float)(first_bin * 16.0)),
		      (int32_t)lora_roundf((float)(second_bin * 16.0)));
		phy->end_pos = phy->Ps;
		restart(phy, phy->end_pos);
		return;
	}
	phy->e = 0.0f;
	phy->rho = (float)phy->rho0;
	{
		double whole_chips = floor(phy->Ps);

		phy->pay_i = (int64_t)whole_chips;
		phy->pay_f = (float)(phy->Ps - whole_chips);
	}
	phy->k = 0;
	phy->total = 8;
	/* The residual carrier offset (against the prior the NCO mixes out) is taken out by the
	 * window's ramp, as in the cells before: the NCO stays where it is, so that samples that
	 * are in the chip ring already (lora_phy_ingest()) were conditioned like those that follow. */
	phy->pay_cfo = (float)cfo_hz;
	ramp_build(phy, phy->pay_cfo, true);
	phy->state = ST_PAYLOAD;
}

/* The up dechirp table of the payload with the carrier offset ramp folded in: window k of the
 * scalar path multiplies by exp(j (ramp k - chirp k)), the kernel by cc - j cs, so cc = cos and cs
 * = -sin of that phase. The vector path then serves the payload with an offset too. */
static void ramp_build(struct lora_phy *phy, float cfo_hz, bool upchirp)
{
	const uint32_t shift = 31U - phy->cfg.sf;
	uint32_t dphi = cfo_hz == 0.0f ? 0U
		: (uint32_t)(int32_t)lora_roundf(-cfo_hz / phy->bw_f * 4294967296.0f);
	uint32_t ramp = 0;

	for (uint32_t k = 0; k < phy->N; k++) {
		int32_t cos_value, sin_value;
		const uint32_t chirp_phase = (uint32_t)phy->chirp[k] << shift;
		uint32_t phase = (upchirp ? 0U - chirp_phase : chirp_phase) + ramp;

		lora_cs(phy->cos_tab, phase, &cos_value, &sin_value);
		if (upchirp) {
			phy->rcc[k] = (int16_t)cos_value;
			phy->rcs[k] = (int16_t)lora_sat16(-sin_value);
		} else {
			phy->dcc[k] = (int16_t)cos_value;
			phy->dcs[k] = (int16_t)lora_sat16(sin_value);
		}
		ramp += dphi;
	}
	if (upchirp) {
		phy->ramp_cfo = cfo_hz;
		phy->ramp_ok = true;
	} else {
		phy->dramp_cfo = cfo_hz;
		phy->dramp_ok = true;
	}
}

/* The two sync word windows, one per call (a window each: see lora_phy_work()). */
static bool sync_step(struct lora_phy *phy)
{
	double chip_count = phy->N, symbol_chips = phy->ns;
	double cfo_hz = phy->cfo_c * phy->cfg.bw_hz / chip_count;
	struct pk peak;

	if (phy->sd_ph == 0) {
		spec_peak(phy, phy->S - 2 * symbol_chips, true, cfo_hz, &peak);
		phy->sd_b1 = pymod(wrapn(peak.bin, chip_count), chip_count);
		phy->sd_ph = 1;
		return true;
	}
	spec_peak(phy, phy->S - symbol_chips, true, cfo_hz, &peak);
	phy->sd_ph = 0;
	sync_done(phy, phy->sd_b1, pymod(wrapn(peak.bin, chip_count), chip_count));
	return true;
}

/* Least squares line of the residual over the cell index (cell i is at index 3 + i): the slope
 * of it, damped by the prior of the drift rate. */
static double refine_rho(const double *errors, int cell_count, double chip_count)
{
	double index_mean = 0, error_mean = 0, sxx = 0, sxy = 0, slope, intercept;
	double residual_sum = 0, measured, prior;

	for (int i = 0; i < cell_count; i++) {
		index_mean += 3 + i;
		error_mean += errors[i];
	}
	index_mean /= cell_count;
	error_mean /= cell_count;
	for (int i = 0; i < cell_count; i++) {
		sxx += (3 + i - index_mean) * (3 + i - index_mean);
		sxy += (3 + i - index_mean) * (errors[i] - error_mean);
	}
	slope = sxy / sxx;
	intercept = error_mean - slope * index_mean;
	for (int i = 0; i < cell_count; i++) {
		double residual = errors[i] - (slope * (3 + i) + intercept);

		residual_sum += residual * residual;
	}
	/* np.std with ddof 2 */
	residual_sum = sqrt(residual_sum / (cell_count - 2));
	measured = fmax(residual_sum, 0.02) / sqrt(sxx);
	prior = 40e-6 * chip_count;
	return slope * prior * prior / (prior * prior + measured * measured);
}

/* One refinement iteration over aligned preamble and SFD cells (find_frame, it 0 and 1). One
 * window per call (the peaks collect in rf_eu and rf_ed, rf_t counts the windows), so that the
 * burst of a frame start can be interleaved with the input (lora_phy_work()). */
static bool refine(struct lora_phy *phy)
{
	double chip_count = phy->N, symbol_chips = phy->ns, bandwidth_hz = phy->cfg.bw_hz;
	double cfo_chips = phy->cfo_c, cfo_hz = cfo_chips * bandwidth_hz / chip_count;
	double start_chips = phy->S, rho0 = phy->rho0;
	int iteration = phy->ref_it, window;
	const int up_cells = iteration ? 8 : 5; /* the cells S - 3 ns ... S - 10 ns (it 1), S - 3 ns ... S - 7 ns */
	double *up_errors = phy->rf_eu, *down_errors = phy->rf_ed;
	int up_count, down_count;
	double up_mean = 0, down_mean = 0;
	struct pk peak;

	/* the cells S and S + N: wait until their samples are in, after the last update of S */
	window = win_state(phy, start_chips + symbol_chips);
	if (window == W_WAIT) {
		return false;
	}
	if (window == W_LOST || win_state(phy, start_chips - 11.0 * symbol_chips) == W_LOST) {
		lost_reset(phy);
		return true;
	}
	while (phy->rf_t < up_cells) {
		double cell_chips = start_chips - (3 + phy->rf_t) * symbol_chips;

		if (cell_chips < phy->Pu - 1e-6) {
			phy->rf_t = up_cells;
			break;
		}
		spec_peak(phy, cell_chips, true, cfo_hz, &peak);
		up_errors[phy->rf_nu++] = wrapn(peak.bin, chip_count);
		phy->rf_t++;
		return true;
	}
	while (phy->rf_t < up_cells + 2) {
		double cell_chips = start_chips + (phy->rf_t - up_cells) * symbol_chips;

		phy->rf_t++;
		if (win_state(phy, cell_chips) == W_READY) {
			spec_peak(phy, cell_chips, false, cfo_hz, &peak);
			down_errors[phy->rf_nd++] = wrapn(peak.bin, chip_count);
			return true;
		}
	}
	up_count = phy->rf_nu;
	down_count = phy->rf_nd;
	phy->rf_t = phy->rf_nu = phy->rf_nd = 0;
	if (!up_count || !down_count) {
		phy->state = ST_SYNC;
		return true;
	}
	if (iteration == 1 && up_count >= 5) {
		rho0 = refine_rho(up_errors, up_count, chip_count);
	}
	for (int i = 0; i < (up_count < 5 ? up_count : 5); i++) {
		up_mean += up_errors[i];
	}
	up_mean /= (up_count < 5 ? up_count : 5);
	for (int i = 0; i < down_count; i++) {
		down_mean += down_errors[i];
	}
	down_mean /= down_count;
	cfo_chips += (up_mean + down_mean) / 2.0;
	start_chips -= (up_mean - down_mean) / 2.0;
	phy->cfo_c = cfo_chips;
	phy->S = start_chips;
	phy->rho0 = rho0;
	if (iteration == 0) {
		phy->ref_it = 1;
		return true;
	}
	phy->state = ST_SYNC;
	return true;
}

static bool tail_is_down(struct lora_phy *phy, int index)
{
	return is_down(phy, phy->tail[index].pd, phy->tail[index].nd, phy->tail[index].pu,
		       phy->tail[index].nu);
}

static bool sfd_any_down(struct lora_phy *phy)
{
	for (int i = 0; i < phy->ntail; i++) {
		if (tail_is_down(phy, i)) {
			return true;
		}
	}
	return false;
}

static int sfd_first_down(struct lora_phy *phy)
{
	for (int i = 0; i < phy->ntail; i++) {
		if (tail_is_down(phy, i)) {
			return i;
		}
	}
	return -1;
}

/* A window of the SFD walk that is no clean upchirp: keep its downchirp reading. True when the
 * walk is over (the tail is full, or three windows after the first downchirp). */
static bool sfd_record_tail(struct lora_phy *phy, double up_power, double up_noise)
{
	struct pk down_peak;
	int first;

	spec_peak(phy, phy->w, false, 0.0, &down_peak);
	phy->tail[phy->ntail].diff = (double)down_peak.pk / fmax((double)down_peak.noise, 1e-30) -
				     up_power / fmax(up_noise, 1e-30);
	phy->tail[phy->ntail].pd = down_peak.pk;
	phy->tail[phy->ntail].nd = down_peak.noise;
	phy->tail[phy->ntail].pu = up_power;
	phy->tail[phy->ntail].nu = up_noise;
	phy->tail[phy->ntail].w = phy->w;
	phy->tail[phy->ntail].bd = down_peak.bin;
	phy->ntail++;
	first = sfd_first_down(phy);
	return phy->ntail >= 7 || (first >= 0 && phy->ntail - first >= 3);
}

static bool step_sfd(struct lora_phy *phy)
{
	const double chip_count = phy->N;
	double up_bin, up_power, up_noise;
	bool consistent;
	struct pk peak;
	int window;

	if (phy->iter >= 70000) {
		phy->state = ST_SFD_FIN;
		return true;
	}
	window = win_state(phy, phy->w);
	if (window == W_WAIT) {
		return false;
	}
	if (window == W_END) {
		phy->state = ST_SFD_FIN;
		return true;
	}
	if (window == W_LOST) {
		lost_reset(phy);
		return true;
	}
	spec_peak(phy, phy->w, true, 0.0, &peak);
	up_bin = peak.bin;
	up_power = peak.pk;
	up_noise = peak.noise;
	consistent = fabs(wrapn(up_bin - phy->ubin, chip_count)) <= phy->tol &&
		     up_power / fmax(up_noise, 1e-30) > phy->thr;
	/* A downchirp dechirped as an upchirp is flat, but its largest bin passes the threshold
	 * now and then and lies within the tolerance of the preamble bin by chance (about 1 %
	 * of the windows): an upchirp of the preamble is at least a quarter of the power seen. */
	if (consistent && phy->sfd_pu > 0.0f && up_power < 0.25 * (double)phy->sfd_pu) {
		consistent = false;
	}
	if (consistent && up_power > (double)phy->sfd_pu) {
		phy->sfd_pu = (float)up_power;
	}
	if (consistent && !sfd_any_down(phy)) {
		phy->ntail = 0;
	} else if (sfd_record_tail(phy, up_power, up_noise)) {
		phy->state = ST_SFD_FIN;
		return true;
	}
	phy->w += phy->ns;
	phy->iter++;
	return true;
}

static bool step_sfd_fin(struct lora_phy *phy)
{
	const double chip_count = phy->N, symbol_chips = phy->ns;
	int best = 0, window;
	double power_first, bin_first, pos_first, power_second = 0, bin_second = 0, pos_second = 0;
	bool have_second = false;
	double down_pos, down_bin, mid_bin, cfo_chips, tau_chips, start_chips, aligned_chips;

	if (phy->ntail == 0) {
		TRACE(phy, LORA_PHY_EV_SFD_FAIL, phy->Pu, LORA_PHY_SFD_NO_DOWN, phy->iter);
		restart(phy, phy->resume);
		return true;
	}
	for (int i = 1; i < phy->ntail; i++) {
		if (phy->tail[i].diff > phy->tail[best].diff) {
			best = i;
		}
	}
	if (!tail_is_down(phy, best)) {
		TRACE(phy, LORA_PHY_EV_SFD_FAIL, phy->Pu, LORA_PHY_SFD_NOT_DOWN, phy->ntail);
		restart(phy, phy->w);
		return true;
	}
	power_first = phy->tail[best].pd;
	pos_first = phy->tail[best].w;
	bin_first = phy->tail[best].bd;
	window = win_state(phy, pos_first + symbol_chips);
	if (window == W_WAIT) {
		return false;
	}
	if (window == W_LOST) {
		lost_reset(phy);
		return true;
	}
	if (window == W_READY) {
		struct pk peak;

		spec_peak(phy, pos_first + symbol_chips, false, 0.0, &peak);
		power_second = peak.pk;
		bin_second = peak.bin;
		pos_second = pos_first + symbol_chips;
		have_second = true;
	}
	if (have_second && (power_second > power_first ||
			    (power_second == power_first && pos_second > pos_first))) {
		down_pos = pos_second;
		down_bin = bin_second;
	} else {
		down_pos = pos_first;
		down_bin = bin_first;
	}
	mid_bin = (phy->ubin + down_bin - (phy->Pu - down_pos)) / 2.0;
	cfo_chips = pymod(mid_bin + chip_count / 4.0, chip_count / 2.0) - chip_count / 4.0;
	tau_chips = pymod(phy->ubin - cfo_chips, chip_count);
	start_chips = phy->Pu - tau_chips;
	aligned_chips = start_chips + floor((down_pos - start_chips) / symbol_chips) * symbol_chips;
	phy->cfo_c = cfo_chips;
	phy->q = aligned_chips;
	phy->S = aligned_chips + symbol_chips;
	phy->cell_m = -1;
	phy->ref_it = 0;
	phy->rho0 = 0.0;
	if (win_state(phy, aligned_chips - 11.0 * symbol_chips) == W_LOST) {
		lost_reset(phy);
		return true;
	}
	phy->state = ST_CELL;
	return true;
}

/* The first aligned cell among q - N, q, q + N that is a downchirp. */
static bool step_cell(struct lora_phy *phy)
{
	const double cfo_hz = phy->cfo_c * phy->cfg.bw_hz / phy->N;

	while (phy->cell_m <= 1) {
		double cell = phy->q + phy->cell_m * phy->ns;
		struct pk down_peak, up_peak;
		int window;

		if (cell <= phy->Pu) {
			phy->cell_m++;
			continue;
		}
		window = win_state(phy, cell);
		if (window == W_WAIT) {
			return false;
		}
		if (window == W_LOST) {
			lost_reset(phy);
			return true;
		}
		spec_peak(phy, cell, false, cfo_hz, &down_peak);
		spec_peak(phy, cell, true, cfo_hz, &up_peak);
		if (is_down(phy, down_peak.pk, down_peak.noise, up_peak.pk, up_peak.noise)) {
			phy->S = cell;
			break;
		}
		phy->cell_m++;
		/* the next cell in the next call: two windows each */
		return true;
	}
	phy->state = ST_REF;
	return true;
}

/* The states of a frame's start (the SFD walk, the cells, the refinement), a few windows per
 * frame: in flash, with the soft double arithmetic they need. */
__attribute__((noinline)) static bool step_cold(struct lora_phy *phy)
{
	switch (phy->state) {
	case ST_SFD:
		return step_sfd(phy);
	case ST_SFD_FIN:
		return step_sfd_fin(phy);
	case ST_CELL:
		return step_cell(phy);
	case ST_REF:
		return refine(phy);
	case ST_SYNC:
		return sync_step(phy);
	default:
		phy->need_out = UINT64_MAX;
		return false;
	}
}

/*
 * The FFT of the S3 (esp-dsp's kernel) floors in every stage: a bias of about -0.75 LSB per stage and
 * component, which the later stages average but do not remove. A stage s deposits it on the bins below 2^s,
 * so the lowest bins of every spectrum carry a constant of the order of -0.75 (log2 N - log2 k) (SF12: about
 * -10-10j at bin 0, at every gain) while the noise bins scale with the digital gain: at a low gain
 * bin 0 stood above the detection threshold in every window of pure noise, formed runs of "preambles"
 * and cost a long sync and header attempt each (bad_header, frames lost behind them). The bias is a
 * property of the kernel, not of the signal: measure it once, on noise through the same FFT, and
 * take it off the lowest bins of every window (at most 128: more bins cost more than the ring of the
 * S3 spares, and above them the bias is under the noise). A rounding FFT (the host) has a small
 * bias too and gets the same measurement; it is not checked there beyond the noise test.
 */
#define FBIAS_RUNS 16U
#define FBIAS_KMAX 128U

/* the bins corrected: N / 8 (at least 4), at most 128 (SF5: 4, SF7: 16, SF12: 128) */
static inline uint32_t fbias_bins(uint32_t bin_count)
{
	const uint32_t k = bin_count / 8U;

	return k < 4U ? 4U : (k > FBIAS_KMAX ? FBIAS_KMAX : k);
}

/* Noise window of a calibration run: the same in both passes (the second negated). */
static void fbias_fill_noise(int16_t *fft, uint32_t chip_count, uint32_t run, uint32_t pass,
			     int32_t rms_level)
{
	uint32_t seed = 12345U + 7919U * run;

	for (uint32_t i = 0; i < 2U * chip_count; i++) {
		int32_t value = 0;

		/* four uniforms: about Gaussian, rms 37837 before the scaling to rms */
		for (int q = 0; q < 4; q++) {
			seed = seed * 1664525U + 1013904223U;
			value += (int32_t)(seed >> 16) - 32768;
		}
		value = (int32_t)((int64_t)value * rms_level / 37837);
		fft[i] = (int16_t)(pass ? -value : value);
	}
}

/*
 * The table is in storage order: the bins below K = fbias_bins() are, in the bit reversed storage of
 * the kernel, the multiples of N / K (bin k at rev(k) * N / K), so the correction is a strided loop.
 * The signal is cancelled exactly: every run transforms a noise window x and then -x, and the
 * kernel's bias is half the sum of the two spectra (floor of x and of -x do not cancel, the signal does).
 */
static void fft_bias_cal(struct lora_phy *phy)
{
	const uint32_t chip_count = phy->N, corrected_bins = fbias_bins(chip_count);
	int32_t acc[FBIAS_KMAX][2] = {{0}};
	/* the bias depends on the level (late stages near 0 and 1 LSB are not floored uniformly):
	 * calibrate at the level the noise will have at the FFT: the input noise (per component)
	 * times the digital gain, and times sqrt(bw / fs) for what the filters leave of its band */
	const double noise_rms = phy->cfg.noise_rms > 0.0 ? phy->cfg.noise_rms : 13.0;
	const double level = noise_rms * ((phy->cfg.gain_q8 > 0U ? phy->cfg.gain_q8 : 256U) / 256.0) *
			     sqrt(phy->cfg.bw_hz / phy->cfg.fs_hz);
	const int32_t rms_level = (int32_t)(level < 1.0 ? 1.0 : (level > 1000.0 ? 1000.0 : level));

	memset(phy->fbias_t, 0, sizeof(phy->fbias_t));
	phy->fbias_on = false;
	phy->fbias_k = (uint8_t)corrected_bins;
#ifdef LORA_FFT_DIF
	phy->fbias_stride = (uint16_t)(chip_count / corrected_bins);
#else
	phy->fbias_stride = 1U;
#endif
	for (uint32_t run = 0; run < FBIAS_RUNS; run++) {
		for (uint32_t pass = 0; pass < 2U; pass++) {
			fbias_fill_noise(phy->fft, chip_count, run, pass, rms_level);
			lora_fft(phy->fft, chip_count, phy->tw);
			for (uint32_t j = 0; j < corrected_bins; j++) {
				const uint32_t src_bin = j * phy->fbias_stride;

				acc[j][0] += phy->fft[2U * src_bin];
				acc[j][1] += phy->fft[2U * src_bin + 1U];
			}
		}
	}
	for (uint32_t j = 0; j < corrected_bins; j++) {
		for (uint32_t component = 0; component < 2U; component++) {
			const int32_t divisor = (int32_t)(2U * FBIAS_RUNS);
			int32_t bias = (acc[j][component] +
					(acc[j][component] >= 0 ? divisor / 2 : -divisor / 2)) / divisor;

			phy->fbias_t[2U * j + component] =
				(int8_t)(bias > 127 ? 127 : (bias < -127 ? -127 : bias));
			phy->fbias_on = phy->fbias_on || bias != 0;
		}
	}
}

static inline void fft_bias_apply(const struct lora_phy *phy, int16_t *spectrum)
{
	const uint32_t corrected_bins = phy->fbias_k, stride = 2U * phy->fbias_stride;
	const int8_t *table = phy->fbias_t;

	if (!phy->fbias_on) {
		return;
	}
	for (uint32_t j = 0; j < corrected_bins; j++, spectrum += stride) {
		spectrum[0] = lora_sat16((int32_t)spectrum[0] - table[2U * j]);
		spectrum[1] = lora_sat16((int32_t)spectrum[1] - table[2U * j + 1U]);
	}
}

/* The peak of a preamble candidate: it extends the run of consistent peaks or starts a new one. */
static ALWAYS_INLINE void detect_update_run(struct lora_phy *phy, int64_t int_pos,
					    uint32_t frac_q32, const struct pk *peak)
{
	const bool good = peak->noise > 0.0f && peak->pk >= phy->thr_f * peak->noise; /* no division */

	if (!good) {
		phy->nrun = 0;
		return;
	}
	if (!(phy->nrun && fabsf(wrap_bins(peak->bin, phy->run_bf[phy->nrun - 1],
					   (float)phy->N)) <= phy->tol_f)) {
		phy->nrun = 0;
	}
	phy->run_pi[phy->nrun] = int_pos;
	phy->run_pq[phy->nrun] = frac_q32;
	phy->run_bf[phy->nrun++] = peak->bin;
}

/* DET_RUNS consistent peaks: a preamble, start walking its SFD. */
static ALWAYS_INLINE void detect_lock(struct lora_phy *phy)
{
	const double chip_count = phy->N;
	double mean = 0;

	for (int i = 0; i < phy->nrun; i++) {
		phy->run_p[i] = (double)phy->run_pi[i] + (double)phy->run_pq[i] / 4294967296.0;
		phy->run_b[i] = (double)phy->run_bf[i];
	}
	for (int i = 0; i < phy->nrun; i++) {
		mean += wrapn(phy->run_b[i] - phy->run_b[0], chip_count);
	}
	mean /= phy->nrun;
	phy->Pu = phy->run_p[0];
	phy->ubin = pymod(phy->run_b[0] + mean, chip_count);
	phy->resume = phy->run_p[phy->nrun - 1] + phy->ns;
	phy->w = phy->resume;
	phy->ntail = 0;
	phy->sfd_pu = 0.0f;
	phy->iter = 0;
	phy->state = ST_SFD;
	phy->stats.detections++;
	TRACE(phy, LORA_PHY_EV_DET, phy->Pu, (int32_t)(phy->ubin * 16.0 + 0.5), phy->nrun);
}

static ALWAYS_INLINE bool step_detect(struct lora_phy *phy)
{
	/* one window per symbol, no double: the position is an integer and a Q32 fraction */
	const int64_t int_pos = phy->p0i;
	const uint32_t frac_q32 = phy->p0q;
	struct pk peak;
	int window = win_state_q(phy, int_pos, frac_q32);

	if (window == W_WAIT) {
		return false;
	}
	if (window == W_END) {
		phy->state = ST_DONE;
		return false;
	}
	if (window == W_LOST) {
		lost_reset(phy);
		return true;
	}
	spec_peak_q(phy, int_pos, frac_q32, true, 0.0f, phy->thr_f, &peak);
	detect_update_run(phy, int_pos, frac_q32, &peak);
	if (phy->nrun >= DET_RUNS) {
		detect_lock(phy);
		return true;
	}
	phy->p0i += (int64_t)phy->N;
	return true;
}

/* The symbol's bin on the grid of the symbol values (the reduced rate ones step by 4). */
static ALWAYS_INLINE int64_t payload_grid(const struct lora_phy *phy, float bin, bool hdr_ldro)
{
	const bool reduced = (phy->k < 8 && lora_phy_sf_first(phy->cfg.sf) == phy->cfg.sf - 2) ||
			     (phy->k >= 8 && hdr_ldro);
	int64_t grid;

	if (reduced) {
		grid = 4 * (int64_t)lora_rintf((bin - (float)SYM_OFFSET) / 4.0f) + SYM_OFFSET;
		return (grid % (int64_t)phy->N + (int64_t)phy->N) % (int64_t)phy->N;
	}
	return ((int64_t)lora_rintf(bin)) % (int64_t)phy->N;
}

/* The 8 header symbols are in: decode the header. False when the frame is dropped (a false
 * preamble, or a frame longer than the symbol budget); the receiver then has restarted. */
static ALWAYS_INLINE bool payload_header_ok(struct lora_phy *phy)
{
	const double symbol_chips = phy->ns;
	uint8_t header_bytes[12], len, coding_rate;
	bool has_crc;

	if (!header_of(phy->syms, phy->cfg.sf, header_bytes, &len, &coding_rate, &has_crc)) {
		/* false preamble: the header checksum rejects it */
		phy->stats.bad_header++;
		TRACE(phy, LORA_PHY_EV_HDR_BAD, phy->Ps, hdr_pack(phy->syms),
		      hdr_pack(phy->syms + 2));
		TRACE(phy, LORA_PHY_EV_HDR_BAD2, phy->Ps, hdr_pack(phy->syms + 4),
		      hdr_pack(phy->syms + 6));
		phy->end_pos = phy->Ps + 8 * symbol_chips;
		restart(phy, phy->end_pos);
		return false;
	}
	phy->total = (uint32_t)lora_phy_symbol_count(len, phy->cfg.sf, coding_rate, has_crc,
						     (enum lora_phy_ldro)phy->cfg.ldro);
	if (phy->total > LORA_PHY_MAX_SYMBOLS) {
		phy->stats.too_long++;
		TRACE(phy, LORA_PHY_EV_TOO_LONG, phy->Ps, phy->total, len);
		restart(phy, phy->Ps + 8 * symbol_chips);
		return false;
	}
	return true;
}

static ALWAYS_INLINE bool step_payload(struct lora_phy *phy)
{
	/* no double: symbol k's window is pay_i + k N + (pay_f + e), e in float chips */
	const double chip_count = phy->N;
	float pos_chips = phy->pay_f + phy->e;
	int32_t whole_chips = (int32_t)pos_chips;
	float frac, bin, timing_error, clamped_error;
	uint32_t frac_q32;
	int64_t int_pos;
	int window;
	bool hdr_ldro = lora_phy_ldro_on(phy->cfg.sf, (enum lora_phy_ldro)phy->cfg.ldro);
	struct pk peak;

	if ((float)whole_chips > pos_chips) {
		whole_chips--;
	}
	frac = pos_chips - (float)whole_chips;
	frac_q32 = frac >= 1.0f ? 0xFFFFFFFFU : (uint32_t)(frac * 4294967296.0f);
	int_pos = phy->pay_i + (int64_t)phy->k * (int64_t)phy->N + whole_chips;
	window = win_state_q(phy, int_pos, frac_q32);
	if (window == W_WAIT) {
		return false;
	}
	if (window == W_END) {
		phy->state = ST_DONE;
		return false;
	}
	if (window == W_LOST) {
		lost_reset(phy);
		return true;
	}
	spec_peak_q(phy, int_pos, frac_q32, true, phy->pay_cfo, 0.0f, &peak);
	bin = peak.bin;
	phy->syms[phy->k] = (uint16_t)payload_grid(phy, bin, hdr_ldro);
	timing_error = peak.terr;
	phy->snr[phy->k] = snr_lin(phy, &peak);
	clamped_error = timing_error > 0.4f ? 0.4f : (timing_error < -0.4f ? -0.4f : timing_error);
	phy->e -= (float)ALPHA * clamped_error;
	phy->rho -= (float)BETA * clamped_error;
	phy->e += phy->rho;
	phy->k++;
	if (phy->k == 8 && !payload_header_ok(phy)) {
		return true;
	}
	if (phy->k >= phy->total) {
		/* e is in chips, ns in chips too */
		phy->end_pos = phy->Ps + (double)phy->total * chip_count + (double)phy->e;
		deliver(phy);
		restart(phy, phy->end_pos);
	}
	return true;
}

LORA_HOT(step) static bool step(struct lora_phy *phy)
{
	switch (phy->state) {
	case ST_DETECT:
		return step_detect(phy);
	case ST_PAYLOAD:
		return step_payload(phy);
	default:
		return step_cold(phy);
	}
}

LORA_HOT(run) static void run(struct lora_phy *phy)
{
	LORA_PROF_ENTER(LORA_PROF_REST);
	while (step(phy)) {
	}
	LORA_PROF_LEAVE();
}

void lora_phy_feed(struct lora_phy *phy, const int16_t *iq_samples, size_t sample_count)
{
	if (!phy->flush) {
		ingest(phy, iq_samples, sample_count);
	}
}

void lora_phy_ingest(struct lora_phy *phy, const int16_t *iq_samples, size_t sample_count)
{
	if (!phy->flush) {
		phy->defer = true;
		ingest(phy, iq_samples, sample_count);
		phy->defer = false;
	}
}

void lora_phy_fe_attach(struct lora_phy *phy, struct lora_fe_ring *ring, int16_t *plane_i, int16_t *plane_q,
			uint32_t cap)
{
	ring->fe = (struct lora_fe){.nco_dph = phy->nco_dph_prior, .gain = phy->gain,
				 .dc_shift = phy->cfg.dc_shift, .chunk_max = phy->chunk_max,
				 .inv = phy->cfg.iq_inverted, .cos_tab = phy->cos_tab, .bi = plane_i, .bq = plane_q,
				 .size = cap, .mirror = 0, .k = ring->k,
					 .hb = phy->hb}; /* the decimator's state is the receiver's (its HIST region) */
	ring->wr = ring->rd = ring->ack = 0;
	ring->epoch = 1;
	FE_BARRIER();
	phy->feo = ring;
	lora_phy_reset(phy);
}

void lora_phy_fe_detach(struct lora_phy *phy)
{
	phy->feo = NULL;
}

LORA_HOT(lora_phy_fe_produce) uint32_t lora_phy_fe_produce(struct lora_phy *phy, const int16_t *iq_samples, uint32_t sample_count)
{
	struct lora_fe_ring *ring = phy->feo;
	struct lora_fe *front = &ring->fe;
	const uint32_t epoch = ring->epoch;
	uint32_t done = 0;

	FE_BARRIER();
	if (ring->ack != epoch) {
		/* a new epoch: start over, and say so only when the count the consumer reads is 0 */
		front->n = 0;
		front->nco_ph = 0;
		front->dc_r = front->dc_i = 0;
		if (front->hb != NULL) {
			hb_reset(front->hb);
		}
		ring->wr = 0;
		FE_BARRIER();
		ring->ack = epoch;
		FE_BARRIER();
	}
	while (done < sample_count) {
		const uint32_t used = (uint32_t)front->n - ring->rd;
		uint32_t take = sample_count - done;

		if (used >= front->size) {
			break; /* full (or the consumer reset: used is stale until the next call) */
		}
		if (front->hb != NULL) {
			/* take and done count input samples: an output needs two (less the odd one before) */
			const uint32_t outputs = LMIN(front->size - used, front->chunk_max);

			take = LMIN(take, 2U * outputs + (uint32_t)(front->hb->nin & 1U));
		} else {
			take = LMIN(take, LMIN(front->size - used, front->chunk_max));
		}
		fe_run(front, iq_samples + 2U * done, take);
		done += take;
	}
	FE_BARRIER();
	if (ring->epoch == epoch) {
		ring->wr = (uint32_t)front->n;
	}
	return done;
}

uint32_t lora_phy_fe_avail(const struct lora_phy *phy)
{
	const struct lora_fe_ring *ring = phy->feo;
	const uint32_t epoch = ring->epoch;
	uint32_t written, available;

	FE_BARRIER();
	if (ring->ack != epoch) {
		return 0;
	}
	FE_BARRIER();
	written = ring->wr;
	available = written - (uint32_t)phy->n_pushed;
	/* the ring's size and what the consumer has copied ahead into the history */
	return available > ring->fe.size + HBUF ? 0U : available;
}

size_t lora_phy_pump(struct lora_phy *phy, size_t max)
{
	size_t count = lora_phy_fe_avail(phy);

	if (phy->flush || count == 0U) {
		return 0;
	}
	count = count < max ? count : max;
	phy->fe_limit = phy->n_pushed + lora_phy_fe_avail(phy);
	ingest(phy, NULL, count);
	return count;
}

size_t lora_phy_pump_ingest(struct lora_phy *phy, size_t max)
{
	size_t count = lora_phy_fe_avail(phy);

	if (phy->flush || count == 0U) {
		return 0;
	}
	count = count < max ? count : max;
	phy->fe_limit = phy->n_pushed + lora_phy_fe_avail(phy);
	phy->defer = true;
	ingest(phy, NULL, count);
	phy->defer = false;
	return count;
}

bool lora_phy_work(struct lora_phy *phy)
{
	const uint32_t windows_before = phy->wcount;
	bool more;

	if (phy->flush) {
		return false;
	}
	LORA_PROF_ENTER(LORA_PROF_REST);
	phy->yield_now = phy->yield;
	while ((more = step(phy)) && phy->wcount == windows_before) {
	}
	phy->yield_now = NULL;
	LORA_PROF_LEAVE();
	phy->pending = phy->pending || more;
	return more;
}

void lora_phy_set_yield(struct lora_phy *phy, void (*fn)(void *ctx), void *ctx)
{
	phy->yield = fn;
	phy->yield_ctx = ctx;
}

int32_t lora_phy_slack(const struct lora_phy *phy)
{
	/* the position the state works at, and how many symbols it still looks back from there */
	int64_t position;
	unsigned back;

	switch (phy->state) {
	case ST_DETECT:
		position = phy->p0i;
		back = 14; /* a run found now has its frame start (refine: 11 cells) behind it */
		break;
	case ST_SFD:
	case ST_SFD_FIN:
		/* the finish looks back from the first downchirp window, up to ntail windows behind
		 * w: its REF state 12 symbols from there */
		position = (int64_t)phy->w;
		back = 14U + (unsigned)phy->ntail;
		break;
	case ST_CELL:
		position = (int64_t)phy->q;
		back = 12;
		break;
	case ST_REF:
		position = (int64_t)phy->S;
		back = 12;
		break;
	case ST_SYNC:
		position = (int64_t)phy->S;
		back = 3;
		break;
	case ST_PAYLOAD:
		position = phy->pay_i + (int64_t)phy->k * (int64_t)phy->N;
		back = 1;
		break;
	default:
		return (int32_t)phy->cap;
	}
	position -= (int64_t)back * (int64_t)phy->N + IHW;
	return (int32_t)((int64_t)phy->cap - ((int64_t)phy->n_out - position));
}

void lora_phy_flush(struct lora_phy *phy)
{
	uint32_t pad = (uint32_t)ceil(12.0 * phy->r) + phy->nt1 + 16;

	if (phy->flush) {
		return;
	}
	phy->flush = true;
	phy->pending = false;
	if (phy->fe.hb != NULL && phy->feo == NULL) {
		/* the filter's tail: the signal's last HB_DELAY samples are still in it. 12 raw samples of the
		 * DC estimate push them out; the conditioning then maps them to about zero but not exactly
		 * (the DC remover's gain is 32102/32768 and everything floors), and they count as real */
		int16_t pad_samples[24];
		const int16_t dc_re_round = (int16_t)((phy->fe.dc_r + 128) >> 8), dc_im_round = (int16_t)((phy->fe.dc_i + 128) >> 8);

		for (uint32_t k = 0; k < 12U; k++) {
			pad_samples[2U * k] = dc_re_round;
			pad_samples[2U * k + 1U] = dc_im_round;
		}
		phy->fe.n = phy->n_pushed;
		fe_dec(&phy->fe, pad_samples, 12U);
		phy->n_real += phy->fe.n - phy->n_pushed;
		phy->n_pushed = phy->fe.n;
		while (rs_produce(phy)) {
		}
	}
	phy->end_chips = (double)phy->n_real / phy->r;
	/* zeros after the end, like the reference's zero padded array: the outputs the last windows
	 * read */
	for (uint32_t i = 0; i < pad; i++) {
		push(phy, 0, 0);
	}
	run(phy);
}

struct collect {
	struct lora_phy_frame *out;
	size_t max, n;
};

static void collect_cb(const struct lora_phy_frame *frame, void *user)
{
	struct collect *collector = user;

	if (collector->n < collector->max) {
		collector->out[collector->n] = *frame;
	}
	collector->n++;
}

size_t lora_phy_decode_buffer(struct lora_phy *phy, const int16_t *iq_samples, size_t sample_count, size_t block,
			      struct lora_phy_frame *out, size_t max)
{
	struct collect collector = {out, max, 0};
	lora_phy_frame_cb_t saved_cb = phy->cb;
	void *user = phy->user;

	phy->cb = collect_cb;
	phy->user = &collector;
	lora_phy_reset(phy);
	if (block == 0) {
		block = sample_count;
	}
	for (size_t i = 0; i < sample_count; i += block) {
		lora_phy_feed(phy, iq_samples + 2 * i, (sample_count - i) < block ? (sample_count - i) : block);
	}
	lora_phy_flush(phy);
	phy->cb = saved_cb;
	phy->user = user;
	return collector.n < max ? collector.n : max;
}

uint16_t lora_phy_gain_for(double rms_in, double target)
{
	double gain = rms_in > 0 ? 256.0 * target / rms_in : 256.0;

	return (uint16_t)fmin(32767.0, fmax(1.0, rint(gain)));
}

#if defined(LORA_FFT_DIF_EMU) && defined(LORA_PHY_PIE_KERN)
/*
 * Test hook (unit.esp_sdr.lora_phy.dif_emu): lora_wdot_ring over a ring of 100 chips at every start and
 * for chunk sizes 8 to 64 against lora_pie_wdot_model on the linear stream, so that every case of the
 * wrap (taps across it, outputs on both sides, a chunk wholly past it) occurs. Returns the number of
 * mismatching outputs.
 */
uint32_t lora_phy_wrap_selftest(void)
{
	enum { CAP = 100, LIN = 4 * CAP + 64 };
	static int16_t lin_i[LIN] __attribute__((aligned(16))), lin_q[LIN] __attribute__((aligned(16)));
	static int16_t ring_i[CAP + 64] __attribute__((aligned(16))), ring_q[CAP + 64] __attribute__((aligned(16)));
	static int16_t out_i[64] __attribute__((aligned(16))), out_q[64] __attribute__((aligned(16)));
	static int16_t model_i[64], model_q[64];
	int16_t row[40] __attribute__((aligned(16))) = {0};
	struct lora_win win = {0};
	uint32_t bad = 0, seed = 12345;

	for (int i = 0; i < LIN; i++) {
		seed = seed * 1664525U + 1013904223U;
		lin_i[i] = (int16_t)(seed >> 16);
		seed = seed * 1664525U + 1013904223U;
		lin_q[i] = (int16_t)(seed >> 16);
	}
	for (int i = 0; i < 9; i++) {
		row[8 + i] = (int16_t)(3000 + 1111 * i);
	}
	win.nt = 9;
	win.cap = CAP;
	win.ring_i = ring_i;
	win.ring_q = ring_q;
	for (uint32_t base = 0; base < CAP; base++) {
		for (int i = 0; i < CAP; i++) {
			/* the ring holds the stream from ring index base on, wrapped: lin[j] sits at (base + j) mod CAP */
			ring_i[(base + (uint32_t)i) % CAP] = lin_i[i];
			ring_q[(base + (uint32_t)i) % CAP] = lin_q[i];
		}
		for (uint32_t count = 8; count <= 64; count += 8) {
			lora_wdot_ring(&win, base, row, count, out_i, out_q);
			lora_pie_wdot_model(lin_i, lin_q, row, count, model_i, model_q);
			for (uint32_t k = 0; k < count; k++) {
				bad += out_i[k] != model_i[k] || out_q[k] != model_q[k];
			}
		}
	}
	return bad;
}
#endif
