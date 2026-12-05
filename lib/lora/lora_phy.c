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
#define LORA_HOT(fn) ESP_SDR_CODE(PACED_SAMPLE, fn) __attribute__((noinline, noclone))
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
/* Self time per part: a stack of the part that runs, the cycles since the last switch go to it. */
struct lora_phy_prof lora_phy_prof;
static uint8_t prof_stack[8];
static unsigned prof_sp;
static uint8_t prof_cur = LORA_PROF_REST;
static uint32_t prof_last;

static inline uint32_t prof_now(void)
{
	uint32_t c;

	__asm__ volatile("rsr.ccount %0" : "=r"(c));
	return c;
}

void lora_prof_enter(unsigned id)
{
	uint32_t t = prof_now();

	lora_phy_prof.cycles[prof_cur] += (uint32_t)(t - prof_last);
	prof_stack[prof_sp++ & 7U] = prof_cur;
	prof_cur = (uint8_t)id;
	prof_last = prof_now();
}

void lora_prof_leave(void)
{
	uint32_t t = prof_now();

	lora_phy_prof.cycles[prof_cur] += (uint32_t)(t - prof_last);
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
 * one call on the spectrum x of n bins, over reps calls (`slora pietest`). */
uint32_t lora_phy_peak_probe(int16_t *x, uint32_t n, uint32_t reps, bool terr, float need, float *sink)
{
	struct lora_peak p;
	float acc = 0.0f;
	uint32_t t0;

	lora_peak_find_t(x, n, terr, need, &p); /* the caches warm */
	t0 = prof_now();
	for (uint32_t k = 0; k < reps; k++) {
		x[1] = (int16_t)k;
		lora_peak_find_t(x, n, terr, need, &p);
		acc += p.bin + p.noise;
	}
	*sink = acc;
	return (prof_now() - t0) / reps;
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

static uint16_t crc16_ccitt(const uint8_t *d, size_t n)
{
	uint16_t crc = 0;

	for (size_t i = 0; i < n; i++) {
		crc ^= (uint16_t)(d[i] << 8);
		for (int b = 0; b < 8; b++) {
			crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
		}
	}
	return crc;
}

uint16_t lora_phy_payload_crc(const uint8_t *p, size_t n)
{
	uint16_t crc = crc16_ccitt(p, n > 2 ? n - 2 : 0);
	uint8_t hi = n >= 2 ? p[n - 2] : 0, lo = n >= 1 ? p[n - 1] : 0;

	return (uint16_t)(crc ^ (hi << 8) ^ lo);
}

static const uint8_t hdr_matrix[5][12] = {
	{1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0},
	{1, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 1},
	{0, 1, 0, 0, 1, 0, 0, 1, 1, 0, 1, 0},
	{0, 0, 1, 0, 0, 1, 0, 1, 0, 1, 1, 1},
	{0, 0, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1},
};

uint8_t lora_phy_header_checksum(uint8_t n0, uint8_t n1, uint8_t n2)
{
	uint8_t bits[12], out = 0;
	const uint8_t nib[3] = {n0, n1, n2};

	for (int n = 0; n < 3; n++) {
		for (int i = 0; i < 4; i++) {
			bits[4 * n + i] = (nib[n] >> (3 - i)) & 1;
		}
	}
	for (int r = 0; r < 5; r++) {
		int s = 0;

		for (int i = 0; i < 12; i++) {
			s += hdr_matrix[r][i] & bits[i];
		}
		out = (uint8_t)((out << 1) | (s & 1));
	}
	return out;
}

static inline unsigned popc(unsigned v)
{
	return (unsigned)__builtin_popcount(v);
}

static uint8_t hamming_encode(uint8_t nib, int cr)
{
	unsigned b0 = nib & 1, b1 = (nib >> 1) & 1, b2 = (nib >> 2) & 1, b3 = (nib >> 3) & 1;
	unsigned p[4] = {b0 ^ b1 ^ b2, b1 ^ b2 ^ b3, b0 ^ b1 ^ b3, b0 ^ b2 ^ b3};
	unsigned cw = nib;

	if (cr == 1) {
		return (uint8_t)(nib | ((popc(nib) & 1) << 4));
	}
	for (int i = 0; i < cr; i++) {
		cw |= p[i] << (4 + i);
	}
	return (uint8_t)cw;
}

/* hamming_decode: nearest codeword, ties to the received data bits. */
static uint8_t hamming_decode(unsigned cw, int cr, bool *err)
{
	unsigned best = cw & 15, bd = 99;

	for (unsigned n = 0; n < 16; n++) {
		unsigned d = popc(hamming_encode((uint8_t)n, cr) ^ cw);

		if (bd == 99 || d < bd || (d == bd && n == (cw & 15))) {
			best = n;
			bd = d;
		}
	}
	*err = bd != 0;
	return (uint8_t)best;
}

static unsigned gray_decode(unsigned v)
{
	unsigned r = v;

	for (v >>= 1; v; v >>= 1) {
		r ^= v;
	}
	return r;
}

static unsigned gray_encode(unsigned v)
{
	return v ^ (v >> 1);
}

static inline unsigned pmod(int a, unsigned m)
{
	int r = a % (int)m;

	return (unsigned)(r < 0 ? r + (int)m : r);
}

static size_t sf_payload(uint8_t sf, enum lora_phy_ldro ldro)
{
	return lora_phy_ldro_on(sf, ldro) ? sf - 2U : sf;
}

size_t lora_phy_symbol_count(size_t len, uint8_t sf, uint8_t cr, bool crc,
			     enum lora_phy_ldro ldro)
{
	size_t total = 2 * len + (crc ? 4 : 0) + 5;
	size_t first = lora_phy_sf_first(sf), sp = sf_payload(sf, ldro);
	size_t rest = total > first ? total - first : 0;

	return 8 + ((rest + sp - 1) / sp) * (cr + 4U);
}

int lora_phy_encode(const uint8_t *payload, size_t len, uint8_t sf, uint8_t cr, bool crc,
		    enum lora_phy_ldro ldro, uint16_t *syms, size_t max)
{
	uint8_t nib[2 * LORA_PHY_MAX_PAYLOAD + 4 + 5 + 16];
	size_t nn = 0, pos = 0, ns = 0;
	unsigned N = 1U << sf;
	uint8_t chk;
	bool first = true;

	if (len > LORA_PHY_MAX_PAYLOAD || sf < 5 || sf > 12 || cr < 1 || cr > 4 ||
	    !lora_phy_ldro_valid(sf, ldro)) {
		return -EINVAL;
	}
	chk = lora_phy_header_checksum((uint8_t)(len >> 4), (uint8_t)(len & 15),
				       (uint8_t)((cr << 1) | (crc ? 1 : 0)));
	nib[nn++] = (uint8_t)(len >> 4);
	nib[nn++] = (uint8_t)(len & 15);
	nib[nn++] = (uint8_t)((cr << 1) | (crc ? 1 : 0));
	nib[nn++] = (chk >> 4) & 1;
	nib[nn++] = chk & 15;
	for (size_t i = 0; i < len; i++) {
		uint8_t b = payload[i] ^ whiten_byte(i);

		nib[nn++] = b & 15;
		nib[nn++] = b >> 4;
	}
	if (crc) {
		uint16_t c = lora_phy_payload_crc(payload, len);

		nib[nn++] = c & 15;
		nib[nn++] = (c >> 4) & 15;
		nib[nn++] = (c >> 8) & 15;
		nib[nn++] = (c >> 12) & 15;
	}
	while (first || pos < nn) {
		int cr_blk = first ? 4 : cr;
		size_t sf_app = first ? lora_phy_sf_first(sf) : sf_payload(sf, ldro);
		unsigned cw_len = 4 + cr_blk;
		uint8_t words[12];
		bool reduced = sf_app == (size_t)sf - 2;

		for (size_t i = 0; i < sf_app; i++) {
			uint8_t nb = pos + i < nn ? nib[pos + i] : 0;

			words[i] = hamming_encode(nb, cr_blk);
		}
		pos += sf_app;
		for (unsigned i = 0; i < cw_len; i++) {
			unsigned v = 0, g;

			for (size_t j = 0; j < sf_app; j++) {
				v = (v << 1) | ((words[pmod((int)i - (int)j - 1, sf_app)] >> i) & 1U);
			}
			g = gray_decode(v);
			if (ns >= max) {
				return -ENOSPC;
			}
			syms[ns++] = (uint16_t)(reduced ? ((g << 2) + SYM_OFFSET) % N
						       : (g + SYM_OFFSET) % N);
		}
		first = false;
	}
	return (int)ns;
}

/* block_vals + deinterleave_block + hamming: one block of cw_len symbols into sf_app nibbles. */
static void decode_block(const uint16_t *syms, unsigned cw_len, size_t sf_app, int cr, uint8_t sf,
			 uint8_t *nib, uint16_t *errs)
{
	unsigned N = 1U << sf;
	bool reduced = sf_app == (size_t)sf - 2;
	unsigned words[12] = {0};

	for (unsigned i = 0; i < cw_len; i++) {
		unsigned n = (unsigned)(((int)syms[i] - SYM_OFFSET + (int)N)) % N;
		unsigned v;

		if (reduced) {
			n = ((n + REDUCED_ROUND) >> 2) % (N >> 2);
		}
		v = gray_encode(n);
		for (size_t j = 0; j < sf_app; j++) {
			unsigned bit = (v >> (sf_app - 1 - j)) & 1U;

			words[pmod((int)i - (int)j - 1, sf_app)] |= bit << i;
		}
	}
	for (size_t i = 0; i < sf_app; i++) {
		bool e;

		nib[i] = hamming_decode(words[i], cr, &e);
		*errs += e;
	}
}

/* decode_header: the first block only */
static bool header_of(const uint16_t *syms, uint8_t sf, uint8_t nib[12], uint8_t *len, uint8_t *cr,
		      bool *crc)
{
	uint16_t errs = 0;
	unsigned chk;

	decode_block(syms, 8, lora_phy_sf_first(sf), 4, sf, nib, &errs);
	chk = ((nib[3] & 1U) << 4) | nib[4];
	*len = (uint8_t)((nib[0] << 4) | nib[1]);
	*cr = nib[2] >> 1;
	*crc = nib[2] & 1;
	return chk == lora_phy_header_checksum(nib[0], nib[1], nib[2]) && *cr >= 1 && *cr <= 4;
}

int lora_phy_decode_symbols(const uint16_t *syms, size_t n, uint8_t sf, enum lora_phy_ldro ldro,
			    struct lora_phy_decoded *out)
{
	uint8_t nib[2 * LORA_PHY_MAX_PAYLOAD + 4 + 32];
	uint8_t hn[12];
	size_t first = lora_phy_sf_first(sf), have, need, pos = 8, sp = sf_payload(sf, ldro);
	uint8_t len, cr;
	bool crc;
	uint16_t errs = 0;

	memset(out, 0, sizeof(*out));
	if (!lora_phy_ldro_valid(sf, ldro)) {
		return -EINVAL;
	}
	if (n < 8) {
		return -ENODATA;
	}
	out->header_ok = header_of(syms, sf, hn, &len, &cr, &crc);
	if (!out->header_ok) {
		return 1;
	}
	{
		uint8_t dummy[12];
		uint16_t e2 = 0;

		decode_block(syms, 8, first, 4, sf, dummy, &e2);
		errs = e2;
		memcpy(nib, dummy, first);
	}
	out->len = len;
	out->cr = cr;
	out->crc_present = crc;
	/* the nibbles after the 5 header ones */
	memmove(nib, nib + 5, first - 5);
	have = first - 5;
	need = 2U * len + (crc ? 4 : 0);
	while (have < need) {
		if (pos + 4 + cr > n) {
			return -ENODATA;
		}
		decode_block(syms + pos, 4U + cr, sp, cr, sf, nib + have, &errs);
		have += sp;
		pos += 4U + cr;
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
static inline uint32_t dec_of(const struct lora_phy_cfg *c)
{
	return c->fe_decim == 2U ? 2U : 1U;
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

static void hb_reset(struct lora_hb *hb)
{
	memset(hb->e, 0, sizeof(hb->e));
	memset(hb->o, 0, sizeof(hb->o));
	hb->nin = 0;
}

static void hb_init(struct lora_hb *hb)
{
	memcpy(hb->taps, hb_tab, sizeof(hb_tab));
	hb_reset(hb);
}

/* The lag of the stream the resampler sees against the input, in its own samples. */
static inline double hb_lag(const struct lora_phy *rx)
{
	return rx->dec == 2U ? HB_DELAY : 0.0;
}

static bool cfg_ok(const struct lora_phy_cfg *c, uint32_t *nt_out)
{
	double r;
	uint32_t nt;

	if (c->sf < 5 || c->sf > 12 || !(c->bw_hz > 0) || !(c->fs_hz >= c->bw_hz) || c->fe_decim > 2U) {
		return false;
	}
	/* the halfband passes +-0.2156 fs (what folds onto it is above 0.2844 fs): the signal's band at the
	 * offset prior (the NCO runs after the filter) with 25 kHz around it (at least 50 kHz of margin) must fit */
	if (c->fe_decim == 2U &&
	    !(0.5 * c->bw_hz + fmax(50e3, fabs(c->cfo_prior_hz) + 25e3) <= 0.215625 * c->fs_hz * (1.0 + 1e-9))) {
		return false;
	}
	if (!lora_phy_ldro_valid(c->sf, (enum lora_phy_ldro)c->ldro)) {
		return false;
	}
	r = c->fs_hz / (double)dec_of(c) / c->bw_hz;
	/* the kernel (half width HW r input samples) around the centre of taps 2 floor(HW r) + 2 wide:
	 * the centre is at tap floor(HW r) plus the phase */
	nt = 2U * (uint32_t)floor(HW * r) + 2U;
	if (nt > LORA_PHY_MAX_TAPS) {
		return false;
	}
	if (c->hist_syms && c->hist_syms < MIN_HIST) {
		return false;
	}
	if (c->gain_q8 > 32767) {
		return false;
	}
	/* the DC estimate is updated once a chunk of at most 2^(dc_shift - 6) samples: 6 to 14 (the
	 * updates of the scalar front end are in 64 bits, those of the vector one count every eighth
	 * sample and fit 32) */
	if (c->dc_shift != 0U && (c->dc_shift < 6U || c->dc_shift > 14U)) {
		return false;
	}
	*nt_out = nt;
	return true;
}

static uint32_t ring_chips(const struct lora_phy_cfg *c)
{
	uint32_t h = c->hist_syms ? c->hist_syms : LORA_PHY_HIST_SYMS;

	return h * (1U << c->sf) + 64;
}

/* The window's scratch planes hold a chunk of at most this many chips (lora_window_q works in chunks). */
#define ZCH (LORA_WIN_ZCH)

int lora_phy_mem_regions(const struct lora_phy_cfg *cfg, size_t size[LORA_REG_COUNT])
{
	uint32_t nt, N;

	if (!cfg_ok(cfg, &nt)) {
		return -EINVAL;
	}
	N = 1U << cfg->sf;
	/* each region carries 16 bytes to align itself */
	/* the input history (two planes, mirrored), the front end's constants, the window's scratch planes */
	size[LORA_REG_HIST] = 4U * HBUF * 2 + 128U + 2U * 2U * MIN(N, ZCH) + 16U +
			      (cfg->fe_decim == 2U ? sizeof(struct lora_hb) : 0U);
	/* + 16 bytes of pad: lora_pie_rs_g reads that far past the last row */
	size[LORA_REG_TAPS] = (size_t)(LORA_PHY_PHASES + 1) * ((nt + 7U) & ~7U) * 2 + 16U + 16U;
	size[LORA_REG_FFT] = 4U * N + 16U;
	size[LORA_REG_TW] = 2U * N + 16U;
	/* the interpolator taps (one row a window), the chirp phases (init and the ramp table), the
	 * dechirp tables, plain and with the carrier offset ramp (one pass a window) */
	size[LORA_REG_COLD] = (size_t)(LORA_PHY_PHASES + 1) * INTERP_LD * 2 + 2U * N + 6U * 2U * N + 16U;
	size[LORA_REG_RING] = (size_t)(ring_chips(cfg) + RING_PAD) * 4 + 16U;
	return 0;
}

int lora_phy_mem_split(const struct lora_phy_cfg *cfg, size_t *hot, size_t *ring)
{
	size_t sz[LORA_REG_COUNT];

	if (lora_phy_mem_regions(cfg, sz) != 0) {
		return -EINVAL;
	}
	*hot = sz[LORA_REG_HIST] + sz[LORA_REG_TAPS] + sz[LORA_REG_FFT] + sz[LORA_REG_TW] +
	       sz[LORA_REG_COLD];
	*ring = sz[LORA_REG_RING];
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
static void rx_rdy(struct lora_phy *rx)
{
	int64_t ti = rx->u_int - rx->hwr_int;

	if ((int64_t)rx->u_frac - (int64_t)rx->hwr_frac < 0) {
		ti--;
	}
	ti += (int64_t)rx->nt1;
	rx->rdy_at = ti < 0 ? 0U : (uint64_t)ti;
}

/* The input samples (n_pushed) that make the output the state machine waits for possible: the one
 * that brings n_out to need_out (the next output if that is reached already). The outputs before
 * it do not wake anything, so the input up to it can be conditioned in one go. */
static uint64_t rx_wake_at(const struct lora_phy *rx)
{
	const uint64_t k = rx->need_out > rx->n_out ? rx->need_out - rx->n_out - 1U : 0U;
	const uint64_t f = (uint64_t)rx->u_frac + k * rx->step_frac;
	int64_t ti = rx->u_int + (int64_t)k * rx->step_int + (int64_t)(f >> 32) - rx->hwr_int;

	if ((uint32_t)f < rx->hwr_frac) {
		ti--;
	}
	ti += (int64_t)rx->nt1;
	return ti < 0 ? 0U : (uint64_t)ti;
}

#define FE_BARRIER() __atomic_thread_fence(__ATOMIC_SEQ_CST)

static void fft_bias_cal(struct lora_phy *rx);
static inline void fft_bias_apply(const struct lora_phy *rx, int16_t *x);
void lora_phy_reset(struct lora_phy *rx)
{
	rx->wpos = 0;
	rx->n_real = rx->n_pushed = rx->n_out = 0;
	rx->need_out = 0;
	rx->u_int = 0;
	rx->u_frac = 0;
	rx->fe.n = 0;
	rx->n_filled = rx->fe_limit = 0;
	rx->fe.nco_ph = 0;
	rx->fe.nco_dph = rx->nco_dph_prior;
	rx->fe.dc_r = rx->fe.dc_i = 0;
	if (rx->fe.hb != NULL && rx->feo == NULL) {
		hb_reset(rx->fe.hb); /* with a ring the producer's epoch does (it owns the state then) */
	}
	if (rx->feo != NULL) {
		/* a new epoch: the producer starts over when it sees it, and nothing it made so far is
		 * read (the consumer's count is 0 now) */
		rx->feo->rd = 0;
		FE_BARRIER();
		rx->feo->epoch = rx->feo->epoch + 1U;
		FE_BARRIER();
	}
	rx->flush = false;
	rx->defer = rx->pending = false;
	rx->rf_t = rx->rf_nu = rx->rf_nd = rx->sd_ph = 0;
	rx->end_chips = 0;
	rx->state = ST_DETECT;
	rx->p0i = IHW; /* a window from chip 0 would reach before the stream: the scalar path (SF11: 6 ms) */
	rx->p0q = 0;
	rx->nrun = 0;
	rx_rdy(rx);
	memset(&rx->stats, 0, sizeof(rx->stats));
}

int lora_phy_init(struct lora_phy *rx, const struct lora_phy_cfg *cfg, void *mem, size_t mem_size,
		  lora_phy_frame_cb_t cb, void *user)
{
	size_t hot, ring;

	if (lora_phy_mem_split(cfg, &hot, &ring) != 0) {
		return -EINVAL;
	}
	if (mem == NULL || mem_size < hot + ring) {
		return -ENOMEM;
	}
	/* the ring first: its size is a multiple of 4, the hot region aligns itself */
	return lora_phy_init_split(rx, cfg, (uint8_t *)mem + ring, hot, mem, ring, cb, user);
}

int lora_phy_init_split(struct lora_phy *rx, const struct lora_phy_cfg *cfg, void *hot_mem,
			size_t hot_size, void *ring_mem, size_t ring_size, lora_phy_frame_cb_t cb,
			void *user)
{
	size_t sz[LORA_REG_COUNT];
	void *base[LORA_REG_COUNT];
	size_t hot = 0;

	if (lora_phy_mem_regions(cfg, sz) != 0) {
		return -EINVAL;
	}
	if (hot_mem == NULL || ((uintptr_t)hot_mem & 3U)) {
		return -ENOMEM;
	}
	for (int i = 0; i < LORA_REG_RING; i++) {
		base[i] = (uint8_t *)hot_mem + hot;
		hot += sz[i];
	}
	if (hot_size < hot) {
		return -ENOMEM;
	}
	base[LORA_REG_RING] = ring_mem;
	/* the sizes are multiples of 4: each region starts 4 byte aligned */
	return lora_phy_init_regions(rx, cfg, base, sz, cb, user);
}

int lora_phy_init_regions(struct lora_phy *rx, const struct lora_phy_cfg *cfg,
			  void *const base[LORA_REG_COUNT], const size_t size[LORA_REG_COUNT],
			  lora_phy_frame_cb_t cb, void *user)
{
	uint32_t nt = 0, N;
	uint8_t *m, *mt, *mf, *mw, *mc;
	size_t need[LORA_REG_COUNT];
	void *ring_mem = base[LORA_REG_RING];
	int64_t sq, hq;

	if (lora_phy_mem_regions(cfg, need) != 0) {
		return -EINVAL;
	}
	for (int i = 0; i < LORA_REG_COUNT; i++) {
		if (base[i] == NULL || size[i] < need[i] || ((uintptr_t)base[i] & 3U)) {
			return -ENOMEM;
		}
	}
	cfg_ok(cfg, &nt);
	N = 1U << cfg->sf;
	memset(rx, 0, sizeof(*rx));
	rx->cfg = *cfg;
	rx->cb = cb;
	rx->user = user;
	rx->N = N;
	rx->nt1 = nt;
	rx->hist = cfg->hist_syms ? cfg->hist_syms : LORA_PHY_HIST_SYMS;
	rx->dec = dec_of(cfg);
	rx->r = cfg->fs_hz / (double)rx->dec / cfg->bw_hz;
	rx->ns = N;
	rx->tol = fmin(3.0, fmax(1.5, N / 32.0));
	rx->thr = log((double)N) + DET_MARGIN;
	rx->thr_f = (float)rx->thr;
	rx->tol_f = (float)rx->tol;
	rx->bw_f = (float)cfg->bw_hz;
	sq = (int64_t)llround(rx->r * 4294967296.0);
	hq = (int64_t)floor(HW * rx->r) << 32;
	rx->step_int = sq >> 32;
	rx->step_frac = (uint32_t)sq;
	rx->hwr_int = hq >> 32;
	rx->hwr_frac = (uint32_t)hq;
	rx->gain = cfg->gain_q8 ? cfg->gain_q8 : 256;
	rx->cap = ring_chips(cfg);
	/* each region 16 byte aligned (the vector kernels' tables and buffers: all sizes are multiples
	 * of 16, so one alignment serves a region; the 16 spare bytes) */
#define ALIGN16(r) ((uint8_t *)(((uintptr_t)base[r] + 15U) & ~(uintptr_t)15U))
	m = ALIGN16(LORA_REG_HIST);
	mt = ALIGN16(LORA_REG_TAPS);
	mf = ALIGN16(LORA_REG_FFT);
	mw = ALIGN16(LORA_REG_TW);
	mc = ALIGN16(LORA_REG_COLD);
#undef ALIGN16
	/* the input history */
	rx->hbi = (int16_t *)m;
	m += HBUF * 4;
	rx->hbq = (int16_t *)m;
	m += HBUF * 4;
	rx->nt1p = (nt + 7U) & ~7U;
	rx->chunk_max = HBUF - rx->nt1p - 8U;
	if (cfg->dc_shift != 0U && (1U << (cfg->dc_shift - 6U)) < rx->chunk_max) {
		rx->chunk_max = 1U << (cfg->dc_shift - 6U);
	}
	rx->fe_k = (int16_t *)m;
	m += 128U;
	rx->zi = (int16_t *)m;
	m += 2U * MIN(N, ZCH);
	rx->zq = (int16_t *)m;
	m += 2U * MIN(N, ZCH);
	rx->hb = NULL;
	if (rx->dec == 2U) {
		rx->hb = (struct lora_hb *)(void *)m;
		hb_init(rx->hb);
		m += sizeof(struct lora_hb);
	}
	/* the taps of the resampler, the FFT buffer, the twiddles */
	rx->taps1 = (const int16_t *)mt;
	lora_taps_init((int16_t *)mt, rx->r, nt, rx->nt1p, LORA_PHY_PHASES, HW, 0.5, floor(HW * rx->r));
	rx->fft = (int16_t *)mf;
	rx->tw = (int16_t *)mw;
	lora_tw_init(rx->tw, N);
	fft_bias_cal(rx);
	/* the cold region */
	rx->taps2 = (const int16_t *)mc;
	lora_taps_init((int16_t *)mc, 1.0, INTERP_TAPS, INTERP_LD, LORA_PHY_PHASES, (double)IHW,
		       INTERP_FC, (double)IHW);
	mc += (size_t)(LORA_PHY_PHASES + 1) * INTERP_LD * 2;
	rx->chirp = (uint16_t *)mc;
	lora_chirp_init(rx->chirp, N);
	mc += 2U * N;
	rx->cc = (int16_t *)mc;
	mc += 2U * N;
	rx->cs = (int16_t *)mc;
	mc += 2U * N;
	rx->rcc = (int16_t *)mc;
	mc += 2U * N;
	rx->rcs = (int16_t *)mc;
	mc += 2U * N;
	rx->dcc = (int16_t *)mc;
	mc += 2U * N;
	rx->dcs = (int16_t *)mc;
	mc += 2U * N;
	{
		/* the interpolator's phase 0: centre tap 1 (Q15, saturated), the others 0 */
		const int16_t *t0 = rx->taps2;

		rx->delta0 = t0[IHW] == 32767;
		for (uint32_t i = 0; i < INTERP_TAPS; i++) {
			rx->delta0 = rx->delta0 && (i == IHW || t0[i] == 0);
		}
	}
	lora_cos_init(rx->cos_tab);
	for (uint32_t k = 0; k < N; k++) {
		int32_t c, sn;

		lora_cs(rx->cos_tab, (uint32_t)rx->chirp[k] << (31U - cfg->sf), &c, &sn);
		rx->cc[k] = (int16_t)c;
		rx->cs[k] = (int16_t)sn;
	}
	{
		uint8_t *r = (uint8_t *)(((uintptr_t)ring_mem + 15U) & ~(uintptr_t)15U);

		rx->ring_i = (int16_t *)r;
		rx->ring_q = (int16_t *)(r + 2U * (rx->cap + RING_PAD));
	}
	/* the NCO follows the decimator: it runs at fs_hz / dec */
	rx->nco_dph_prior = (uint32_t)(int32_t)lrint(cfg->cfo_prior_hz * (double)rx->dec / cfg->fs_hz * 4294967296.0);
	rx->feo = NULL;
	rx->fe = (struct lora_fe){.nco_dph = rx->nco_dph_prior, .gain = rx->gain,
				  .dc_shift = cfg->dc_shift, .chunk_max = rx->chunk_max,
				  .inv = cfg->iq_inverted, .cos_tab = rx->cos_tab, .bi = rx->hbi,
				  .bq = rx->hbq, .size = HBUF, .mirror = HBUF, .k = rx->fe_k,
				  .hb = rx->hb};
	lora_phy_reset(rx);
	return 0;
}

/* ------------------------------------------------------------------ input */

static void run(struct lora_phy *rx);

/* One output of the resampler, if the input it needs is in: the stream at the chip rate. */
LORA_HOT(rs_produce) static bool rs_produce(struct lora_phy *rx)
{
	int64_t ti, tf;
	const uint32_t nt = rx->nt1;
	const int16_t *h;
	int32_t ar = 0, ai = 0; /* floored like the vector kernels (lora_pie_rs) */
	uint32_t fi, carry;

	if (rx->n_pushed < rx->rdy_at) {
		return false;
	}
	ti = rx->u_int - rx->hwr_int;
	tf = (int64_t)rx->u_frac - (int64_t)rx->hwr_frac;
	if (tf < 0) {
		tf += 1LL << 32;
		ti--;
	}
	fi = (uint32_t)((tf + (1LL << 24)) >> 25); /* 0..128 */
	h = rx->taps1 + (size_t)fi * rx->nt1p;
	if (ti >= 0) {
		/* the history is mirrored: a window from any index below HBUF does not wrap */
		const uint32_t ix = (uint32_t)ti & (HBUF - 1U);
		const int16_t *si = rx->hbi + ix, *sq = rx->hbq + ix;

#if defined(LORA_PHY_PIE_KERN)
		{
			unsigned int key = lora_pie_begin();

			lora_pie_rs(si, sq, h, rx->nt1p >> 3, &rx->ring_i[rx->wpos],
				    &rx->ring_q[rx->wpos]);
			lora_pie_end(key);
		}
		goto produced;
#endif
		for (uint32_t n = 0; n < nt; n++) {
			ar += (int32_t)si[n] * h[n];
			ai += (int32_t)sq[n] * h[n];
		}
	} else {
		for (uint32_t n = 0; n < nt; n++) {
			int64_t a = ti + n;
			uint32_t ix;

			if (a < 0) {
				continue;
			}
			ix = (uint32_t)a & (HBUF - 1U);
			ar += (int32_t)rx->hbi[ix] * h[n];
			ai += (int32_t)rx->hbq[ix] * h[n];
		}
	}
	rx->ring_i[rx->wpos] = lora_sat16(ar >> 15);
	rx->ring_q[rx->wpos] = lora_sat16(ai >> 15);
#if defined(LORA_PHY_PIE_KERN)
produced:
#endif
	if (++rx->wpos == rx->cap) {
		rx->wpos = 0;
	}
	rx->n_out++;
	carry = (uint32_t)(rx->u_frac + rx->step_frac < rx->u_frac);
	rx->u_frac += rx->step_frac;
	rx->u_int += rx->step_int + carry;
	rx_rdy(rx);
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
LORA_HOT(rs_batch) static uint32_t rs_batch(struct lora_phy *rx)
{
	int64_t t0;
	struct lora_pie_rsg job;
	uint32_t m;
	unsigned int key;

	if (rx->n_pushed < rx->rdy_at || rx->flush) {
		return 0;
	}
	t0 = rx->u_int - rx->hwr_int - (rx->u_frac < rx->hwr_frac ? 1 : 0);
	if (t0 < 0) {
		return 0;
	}
	m = rx->cap - rx->wpos;
	if (rx->need_out > rx->n_out) {
		m = (uint32_t)LMIN(rx->need_out - rx->n_out, (uint64_t)m);
	} else if (!rx->defer) {
		/* the window must run before the next output: one at a time (lora_phy_ingest() has
		 * no window to run in between) */
		m = LMIN(m, 1U);
	}
	/* the outputs j with ti_j <= n_pushed - nt1; the kernel's position word (see lora_pie.S) has
	 * 22 bits of fraction: its steps are truncated, the position here is stepped exactly below */
	job = (struct lora_pie_rsg){((uint32_t)t0 << 22) | ((rx->u_frac - rx->hwr_frac) >> 10),
				    (rx->step_int << 22) | (rx->step_frac >> 10),
				    ((uint32_t)(rx->n_pushed - rx->nt1) << 22) | 0x3FFFFFU, m, rx->hbi,
				    rx->hbq, rx->taps1, rx->nt1p >> 3, &rx->ring_i[rx->wpos],
				    &rx->ring_q[rx->wpos], 0};
	key = lora_pie_begin();
	lora_pie_rs_g(&job);
	lora_pie_end(key);
	m = job.n;
	if (m == 0U) {
		return 0;
	}
	/* the stream position advances by m steps, exactly */
	{
		const uint64_t sf = (uint64_t)m * rx->step_frac + rx->u_frac;

		rx->u_frac = (uint32_t)sf;
		rx->u_int += (int64_t)m * rx->step_int + (int64_t)(sf >> 32);
	}
	rx->n_out += m;
	rx->wpos += m;
	if (rx->wpos == rx->cap) {
		rx->wpos = 0;
	}
	rx_rdy(rx);
	return m;
}
#endif

/* A sample after the front end into the resampler (the flush path: zeros after the end). */
static void push(struct lora_phy *rx, int32_t xr, int32_t xi)
{
	uint32_t hp = (uint32_t)(rx->n_pushed & (HBUF - 1U));

	rx->hbi[hp] = rx->hbi[hp + HBUF] = (int16_t)xr;
	rx->hbq[hp] = rx->hbq[hp + HBUF] = (int16_t)xi;
	rx->n_pushed++;
	while (rs_produce(rx)) {
		if (!rx->flush && rx->n_out >= rx->need_out) {
			run(rx);
		}
	}
}

/*
 * The front end of @p take samples, into the input history: DC remover, digital gain, the NCO
 * that removes the carrier offset, the IQ inversion. The three switches are constants of an
 * instance, so that the loop has no branch on them.
 */
static inline __attribute__((always_inline)) void fe_loop(struct lora_fe *fe, const int16_t *iq,
							  uint32_t take, const bool dc_on,
							  const bool gain_on, const bool nco_on)
{
	int32_t dcr = fe->dc_r, dci = fe->dc_i;
	/* The DC estimate (Q8) is rounded once per chunk and the mean is updated per chunk: for the
	 * 2^14 sample time constant that is the per sample recursion with 16 instructions less a
	 * sample. The gain and the DC are one step: sat16(((x - dc) g + 128) >> 8). */
	const int32_t dr = dc_on ? (dcr + 128) >> 8 : 0, di = dc_on ? (dci + 128) >> 8 : 0;
	int32_t sum_r = 0, sum_i = 0;
	uint32_t ph = fe->nco_ph;
	const uint32_t dph = fe->nco_dph, sh = fe->dc_shift;
	const int32_t g = (int32_t)fe->gain;
	const bool inv = fe->inv;
	const int16_t *tab = fe->cos_tab;
	int16_t *hbi = fe->bi, *hbq = fe->bq;
	const uint32_t mask = fe->size - 1U, mir = fe->mirror;
	uint32_t hp = (uint32_t)(fe->n & mask);

	for (uint32_t j = 0; j < take; j++) {
		int32_t xr = iq[2U * j], xi = iq[2U * j + 1U];

		if (dc_on) {
			sum_r += xr;
			sum_i += xi;
			xr -= dr;
			xi -= di;
		}
		if (gain_on) {
			xr = lora_sat16((xr * g + 128) >> 8);
			xi = lora_sat16((xi * g + 128) >> 8);
		} else if (dc_on) {
			xr = lora_sat16(xr);
			xi = lora_sat16(xi);
		}
		if (nco_on) {
			uint32_t i = (ph + (1U << 21)) >> 22;
			int32_t cc = tab[i & (LORA_COS_N - 1)], ss = tab[(i - 256U) & (LORA_COS_N - 1)];

			ph += dph;
			/* x exp(-j phi) */
			{
				int32_t yr = (xr * cc + xi * ss + 16384) >> 15;
				int32_t yi = (xi * cc - xr * ss + 16384) >> 15;

				xr = lora_sat16(yr);
				xi = lora_sat16(yi);
			}
		}
		if (inv) {
			xi = lora_sat16(-xi);
		}
		hbi[hp] = hbi[hp + mir] = (int16_t)xr;
		hbq[hp] = hbq[hp + mir] = (int16_t)xi;
		hp = (hp + 1U) & mask;
	}
	if (dc_on) {
		const int32_t t = (int32_t)take;

		const uint64_t seen = fe->n + (uint64_t)take;

		if (seen < (1ULL << sh)) {
			/* the first 2^sh samples: the running mean, so that a stream that starts with a
			 * DC offset (times the gain: far above a weak frame) is centred within a few
			 * symbols and not after the time constant */
			dcr += (int32_t)((((int64_t)sum_r * 256) - (int64_t)t * dcr) / (int64_t)seen);
			dci += (int32_t)((((int64_t)sum_i * 256) - (int64_t)t * dci) / (int64_t)seen);
		} else {
			/* 64 bits: a chunk of 2^(sh - 6) samples at sh 14 has sums beyond 2^31 */
			dcr += (int32_t)((((int64_t)sum_r * 256) - (int64_t)t * dcr) >> sh);
			dci += (int32_t)((((int64_t)sum_i * 256) - (int64_t)t * dci) >> sh);
		}
	}
	fe->dc_r = dcr;
	fe->dc_i = dci;
	fe->nco_ph = ph;
}

LORA_HOT(fe_scalar) static void fe_scalar(struct lora_fe *fe, const int16_t *iq, uint32_t take)
{
	unsigned sel = (fe->dc_shift ? 4U : 0U) | (fe->gain != 256 ? 2U : 0U) |
		       (fe->nco_dph ? 1U : 0U);

	switch (sel) {
	case 0:
		fe_loop(fe, iq, take, false, false, false);
		break;
	case 1:
		fe_loop(fe, iq, take, false, false, true);
		break;
	case 2:
		fe_loop(fe, iq, take, false, true, false);
		break;
	case 3:
		fe_loop(fe, iq, take, false, true, true);
		break;
	case 4:
		fe_loop(fe, iq, take, true, false, false);
		break;
	case 5:
		fe_loop(fe, iq, take, true, false, true);
		break;
	case 6:
		fe_loop(fe, iq, take, true, true, false);
		break;
	default:
		fe_loop(fe, iq, take, true, true, true);
		break;
	}
	fe->n += take;
}

#if defined(LORA_PHY_PIE_KERN)
/*
 * The front end on the vector unit (lora_pie_fe) for the blocks of 8 samples that start at a
 * multiple of 8 of the history index; the head and the tail are the scalar loop. The DC estimate
 * of the vector part is the mean of every 8th sample (lane 0 of the blocks): its time constant is
 * the same, its noise a little more.
 */
LORA_HOT(fe_block) static void fe_block(struct lora_fe *fe, const int16_t *iq, uint32_t take)
{
	const uint32_t hp0 = (uint32_t)(fe->n & (fe->size - 1U));
	const uint32_t head = (8U - (hp0 & 7U)) & 7U;
	uint32_t nb, sh = fe->dc_shift;

	if (take < head + 16U) {
		fe_scalar(fe, iq, take);
		return;
	}
	if (head != 0U) {
		fe_scalar(fe, iq, head);
		iq += 2U * head;
		take -= head;
	}
	nb = take >> 3;
	{
		const bool dc_on = sh != 0U, nco_on = fe->nco_dph != 0U;
		const int32_t g = (int32_t)fe->gain, xl = LMIN(32767, 32767 * 256 / g);
		const int32_t dr = dc_on ? (fe->dc_r + 128) >> 8 : 0, di = dc_on ? (fe->dc_i + 128) >> 8 : 0;
		const uint32_t dph = fe->nco_dph;
		int16_t *kc = fe->k;
		int32_t sum_r = 0, sum_i = 0;
		uint32_t left = nb;
		const int16_t *p = iq;

		if (fe->k_g != (uint32_t)g || fe->k_dph != dph) {
			/* the constants that do not change from chunk to chunk: built when the gain or the
			 * NCO step does (at most once a frame) */
			for (uint32_t k = 0; k < 8U; k++) {
				const uint32_t idx = (k * dph + (1U << 21)) >> 22;

				kc[k] = (int16_t)xl;
				kc[8 + k] = (int16_t)-xl;
				kc[32 + k] = (int16_t)g;
				kc[40 + k] = fe->cos_tab[idx & (LORA_COS_N - 1)];
				kc[48 + k] = fe->cos_tab[(idx - 256U) & (LORA_COS_N - 1)];
			}
			fe->k_g = (uint32_t)g;
			fe->k_dph = dph;
		}
		{
			/* the DC, in every lane: two 16 bit halves a word */
			const uint32_t wr = (uint16_t)lora_sat16(dr) * 0x10001U,
				       wi = (uint16_t)lora_sat16(di) * 0x10001U;
			uint32_t *kw = (uint32_t *)(void *)(kc + 16);

			for (uint32_t k = 0; k < 4U; k++) {
				kw[k] = wr;
				kw[4U + k] = wi;
			}
		}
		if (dc_on) {
			for (uint32_t b = 0; b < nb; b++) {
				sum_r += iq[16U * b];
				sum_i += iq[16U * b + 1U];
			}
		}
		while (left != 0U) {
			const uint32_t hp = (uint32_t)(fe->n & (fe->size - 1U));
			const uint32_t run = LMIN(left, (fe->size - hp) >> 3);
			const struct lora_pie_fe_job job = {
				p, run, fe->bi + hp, fe->bq + hp,
				(fe->inv ? 1U : 0U) | (nco_on ? 2U : 0U), fe->nco_ph,
				8U * dph, fe->cos_tab, kc, fe->mirror};
			unsigned int key = lora_pie_begin();

			lora_pie_fe(&job);
			lora_pie_end(key);
			fe->nco_ph += 8U * dph * run;
			fe->n += 8U * run;
			p += 16U * run;
			left -= run;
		}
		if (dc_on) {
			const int32_t t = (int32_t)nb;
			const uint64_t seen = fe->n;

			if (seen < (1ULL << sh)) {
				const int32_t d = (int32_t)(seen >> 3) + 1;

				fe->dc_r += ((sum_r * 256) - t * fe->dc_r) / d;
				fe->dc_i += ((sum_i * 256) - t * fe->dc_i) / d;
			} else {
				fe->dc_r += ((sum_r * 256) - t * fe->dc_r) >> (sh - 3U);
				fe->dc_i += ((sum_i * 256) - t * fe->dc_i) >> (sh - 3U);
			}
		}
	}
	if ((take & 7U) != 0U) {
		fe_scalar(fe, iq + 16U * nb, take & 7U);
	}
}
#else
static inline void fe_block(struct lora_fe *fe, const int16_t *iq, uint32_t take)
{
	fe_scalar(fe, iq, take);
}
#endif

/* The sample s (I, Q) of the input stream's index n into the scratch of its stream (even or odd index): mf is
 * the first output of this block. */
static inline void hb_put(struct lora_hb *hb, uint64_t n, uint64_t mf, const int16_t *s)
{
	int16_t *a = (n & 1U) != 0U ? hb->o : hb->e;
	const uint32_t i = ((n & 1U) != 0U ? LORA_HB_HO : LORA_HB_HE) + (uint32_t)((n >> 1) - mf);

	a[2U * i] = s[0];
	a[2U * i + 1U] = s[1];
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
LORA_HOT(hb_block) static uint32_t hb_block(struct lora_hb *hb, const int16_t *iq, uint32_t s)
{
	const uint64_t n0 = hb->nin, mf = (n0 + 1U) >> 1;
	const uint32_t head = ((n0 & 1U) != 0U && s != 0U) ? 1U : 0U;
	const uint32_t jn = (uint32_t)(((n0 + s + 1U) >> 1) - mf);
	uint32_t nb = 0, ng = 0, i;

#if defined(LORA_PHY_PIE_KERN)
	nb = (s - head) >> 3;
	ng = jn >> 2;
#endif
	if (head != 0U) {
		hb_put(hb, n0, mf, iq);
	}
	for (i = head + 8U * nb; i < s; i++) {
		hb_put(hb, n0 + i, mf, iq + 2U * i);
	}
#if defined(LORA_PHY_PIE_KERN)
	if (nb != 0U || ng != 0U) {
		const struct lora_pie_hb_job job = {iq + 2U * head, nb, hb->e + 2U * LORA_HB_HE,
						    hb->o + 2U * LORA_HB_HO, ng, hb->e, hb->o, hb->out, hb->taps};
		unsigned int key = lora_pie_begin();

		lora_pie_hb(&job);
		lora_pie_end(key);
	}
#endif
	for (i = 4U * ng; i < jn; i++) {
		lora_hb_one(hb->e + 2U * i, hb->o + 2U * i, hb->taps, hb->out + 2U * i);
	}
	if (jn != 0U) {
		for (i = 0; i < 2U * HB_D; i++) {
			hb->e[2U + i] = hb->e[2U * (jn + 1U) + i];
		}
		for (i = 0; i < 12U; i++) {
			hb->o[4U + i] = hb->o[2U * (jn + 2U) + i];
		}
	}
	hb->nin += s;
	return jn;
}

/*
 * The front end behind the decimator, for take input samples: the halfband of a block of at most LORA_HB_BLK,
 * then the conditioning (fe_block) of what it made, at half the rate. fe->n counts the decimated samples.
 */
LORA_HOT(fe_dec) static void fe_dec(struct lora_fe *fe, const int16_t *iq, uint32_t take)
{
	struct lora_hb *hb = fe->hb;

	while (take != 0U) {
		const uint32_t s = LMIN(take, LORA_HB_BLK);
		const uint32_t j = hb_block(hb, iq, s);

		if (j != 0U) {
			fe_block(fe, hb->out, j);
		}
		iq += 2U * s;
		take -= s;
	}
}

_Static_assert(LORA_HB_HE + LORA_HB_OUTN + 16U <= LORA_HB_SCR, "the scratch holds a block and the last group's reads");
_Static_assert(LORA_HB_BLK / 2U <= LORA_HB_OUTN, "the output holds a block");
_Static_assert(2U * (LORA_HB_OUTN + 2U) + 12U <= 2U * LORA_HB_SCR, "the history move reads inside the scratch");

/* take input samples through the front end: fe->n advances by take, or by the decimated count. */
static inline void fe_run(struct lora_fe *fe, const int16_t *iq, uint32_t take)
{
	if (fe->hb != NULL) {
		fe_dec(fe, iq, take);
	} else {
		fe_block(fe, iq, take);
	}
}

/*
 * A block of input in chunks that each end with the sample that makes the next resampler output
 * possible: the state machine wakes up at that output, and what it decides (the retune of the
 * NCO) applies to the next input sample, not to a block.
 */
/* n samples of a plane to d and again HBUF samples on (the history is mirrored), in words: d and s
 * are 4 byte aligned or both 2 bytes off (a memcpy would take the halfwords one at a time). */
static inline void copy2(int16_t *d, const int16_t *s, uint32_t n)
{
	if (((uintptr_t)d & 2U) != 0U && n != 0U) {
		d[0] = d[HBUF] = s[0];
		d++;
		s++;
		n--;
	}
	{
		uint32_t *dw = (uint32_t *)(void *)d;
		const uint32_t *sw = (const uint32_t *)(const void *)s;

		for (uint32_t i = 0; i < n / 2U; i++) {
			const uint32_t v = sw[i];

			dw[i] = v;
			dw[i + HBUF / 2U] = v;
		}
	}
	if ((n & 1U) != 0U) {
		d[n - 1U] = d[n - 1U + HBUF] = s[n - 1U];
	}
}

/* The samples the front end on the other CPU made, into the history: a chunk of the resampler at a
 * time is as far ahead as the history allows (chunk_max, the rule of a chunk of input), so a
 * chunk that a wake cuts short is only a count. The ring's count and the history's index both
 * come from the epoch's sample count (0 at a reset). */
static void fe_take(struct lora_phy *rx, uint32_t take)
{
	struct lora_fe_ring *r = rx->feo;
	const uint64_t end = rx->n_pushed + take;

	if (rx->n_filled < end) {
		const uint64_t upto = LMIN(rx->fe_limit, rx->n_pushed + rx->chunk_max);

		while (rx->n_filled < upto) {
			const uint32_t sp = (uint32_t)rx->n_filled & (r->fe.size - 1U);
			const uint32_t hp = (uint32_t)(rx->n_filled & (HBUF - 1U));
			const uint32_t room =
				(uint32_t)LMIN(upto - rx->n_filled, LMIN(r->fe.size - sp, HBUF - hp));
			const uint32_t al = (uint32_t)rx->n_filled & 7U;
			uint32_t seg;

#if defined(LORA_PHY_PIE_KERN)
			if (al == 0U && room >= 8U) {
				/* whole blocks of 8 on the vector unit */
				unsigned int key = lora_pie_begin();

				lora_pie_cp(r->fe.bi + sp, r->fe.bq + sp, rx->hbi + hp, rx->hbq + hp, room >> 3);
				lora_pie_end(key);
				seg = room & ~7U;
			} else
#endif
			{
				seg = al != 0U ? LMIN(room, 8U - al) : room;
				copy2(rx->hbi + hp, r->fe.bi + sp, seg);
				copy2(rx->hbq + hp, r->fe.bq + sp, seg);
			}
			rx->n_filled += seg;
		}
		FE_BARRIER();
		r->rd = (uint32_t)rx->n_filled;
	}
	rx->n_pushed = end;
	rx->n_real += take;
}

/* iq NULL: the n samples are in the ring of the front end on the other CPU. */
LORA_HOT(ingest) static void ingest(struct lora_phy *rx, const int16_t *iq, size_t n)
{
	LORA_PROF_ENTER(LORA_PROF_FRONT);
	while (n != 0U) {
		/* windows waiting for lora_phy_work(): nothing to wake, chunks of the largest size */
		const uint64_t wake = rx->flush ? rx->rdy_at
				      : (rx->pending ? UINT64_MAX : rx_wake_at(rx));
		uint64_t need = wake > rx->n_pushed ? wake - rx->n_pushed : 1U;
		uint32_t take = need < n ? (uint32_t)need : (uint32_t)n;

		/* The history holds HBUF samples: the outputs of a chunk read back to its start. And the
		 * DC estimate is updated once a chunk: at most 1/64 of its time constant. */
		if (take > rx->chunk_max) {
			take = rx->chunk_max;
		}
		if (iq != NULL && rx->fe.hb != NULL) {
			/* the decimator: n counts input samples, an output needs two of them (less the odd
			 * one of the call before), at most chunk_max outputs */
			const uint64_t o = need < rx->chunk_max ? need : rx->chunk_max;
			/* the fewest samples that make o outputs: 2 o - 1 from an even count, 2 o from an odd one */
			const uint64_t in = 2U * o - 1U + (rx->fe.hb->nin & 1U);

			take = in < n ? (uint32_t)in : (uint32_t)n;
		}

		uint32_t t0 = PROF_T(), t1;

		if (iq != NULL) {
			rx->fe.n = rx->n_pushed;
			fe_run(&rx->fe, iq, take);
			rx->n_real += rx->fe.n - rx->n_pushed;
			rx->n_pushed = rx->fe.n;
			iq += 2U * take;
		} else {
			fe_take(rx, take);
		}
		n -= take;
		t1 = PROF_T();
		LORA_PROF_FE(t1 - t0);
		while (true) {
#if defined(LORA_PHY_PIE_KERN)
			uint32_t got = rs_batch(rx);

			if (got == 0U) {
				got = rs_produce(rx) ? 1U : 0U;
			}
#else
			uint32_t got = rs_produce(rx) ? 1U : 0U;
#endif
			LORA_PROF_RS(PROF_T() - t1, got);
			if (got == 0U) {
				break;
			}
			if (!rx->flush && rx->n_out >= rx->need_out) {
				if (rx->defer) {
					rx->pending = true;
				} else {
					run(rx);
				}
			}
			t1 = PROF_T();
		}
	}
	LORA_PROF_LEAVE();
}

/* ------------------------------------------------------------------ windows */

enum { W_READY, W_WAIT, W_END, W_LOST };

/* The window at chip position P (a symbol starting there) reads the ring from floor(P) - IHW to
 * floor(P) + N + IHW. */
static int win_state(struct lora_phy *rx, double P)
{
	int64_t ip = (int64_t)floor(P);
	int64_t hi = ip + (int64_t)rx->N + IHW;
	int64_t lo = ip - (int64_t)IHW;

	if ((int64_t)rx->n_out > (int64_t)rx->cap && lo < (int64_t)rx->n_out - (int64_t)rx->cap) {
		rx->lost_short = (uint32_t)((int64_t)rx->n_out - (int64_t)rx->cap - lo);
		return W_LOST;
	}
	if (!rx->flush) {
		if ((int64_t)rx->n_out > hi) {
			return W_READY;
		}
		rx->need_out = (uint64_t)hi + 1;
		return W_WAIT;
	}
	/* the reference: p0 + ns + 2 < len(x), in samples */
	return (P + rx->ns + 2.0 / rx->r < rx->end_chips) ? W_READY : W_END;
}

struct pk {
	float bin, pk, noise, terr;
};

static void ramp_build(struct lora_phy *rx, float cfo_hz, bool up);

/* The window at integer chip position ip plus the Q32 fraction fq. */
LORA_HOT(spec_peak_q) static void spec_peak_q(struct lora_phy *rx, int64_t ip, uint32_t fq, bool up,
				 float cfo_hz, float need, struct pk *o)
{
	struct lora_win w = {
		.n = rx->N, .nt = INTERP_TAPS, .phases = LORA_PHY_PHASES, .step_q = 1LL << 32,
		.hwr_q = (int64_t)IHW << 32, .bw_f = rx->bw_f, .taps = rx->taps2,
		.chirp = rx->chirp, .cos_tab = rx->cos_tab, .tw = rx->tw, .ld = INTERP_LD, .ring_i = rx->ring_i,
		.ring_q = rx->ring_q, .zi = rx->zi, .zq = rx->zq, .cc = rx->cc, .cs = rx->cs,
		.cap = rx->cap, .n_in = rx->n_out, .sf = rx->cfg.sf, .delta0 = rx->delta0,
		.yield = rx->yield_now, .yield_ctx = rx->yield_ctx,
	};
	struct lora_peak p;

#if defined(LORA_PHY_PIE_KERN) && defined(LORA_FFT_DIF)
	/* A window with a carrier offset takes the vector path through a dechirp table with the ramp in
	 * it: one table per direction and offset, built when the offset changes (cells and refinement
	 * use one offset for a dozen windows; at SF11 the scalar window costs 10 times more). */
	if (cfo_hz != 0.0f) {
		if (up) {
			if (!rx->ramp_ok || cfo_hz != rx->ramp_cfo) {
				ramp_build(rx, cfo_hz, true);
			}
			w.rcc = rx->rcc;
			w.rcs = rx->rcs;
		} else {
			if (!rx->dramp_ok || cfo_hz != rx->dramp_cfo) {
				ramp_build(rx, cfo_hz, false);
			}
			w.rcc = rx->dcc;
			w.rcs = rx->dcs;
		}
	}
#else
	if (up && rx->ramp_ok && cfo_hz == rx->ramp_cfo && cfo_hz != 0.0f) {
		w.rcc = rx->rcc;
		w.rcs = rx->rcs;
	}
#endif
	PROF_WINDOW(rx);
	rx->wcount++;
	lora_window_q(&w, ip, fq, up, cfo_hz, rx->fft);
	fft_bias_apply(rx, rx->fft);
	LORA_PROF_ENTER(LORA_PROF_PEAK);
	lora_peak_find_t(rx->fft, rx->N, rx->state == ST_PAYLOAD, need, &p);
	LORA_PROF_LEAVE();
	o->bin = p.bin;
	o->pk = p.pk;
	o->noise = p.noise;
	o->terr = p.terr;
}

/* The window at a chip position as a double (the states that are not per symbol). */
static void spec_peak(struct lora_phy *rx, double P, bool up, double cfo_hz, struct pk *o)
{
	double ipd = floor(P);
	int64_t fq = (int64_t)((P - ipd) * 4294967296.0);

	if (fq >= 4294967296LL) {
		fq = 4294967295LL;
	}
	spec_peak_q(rx, (int64_t)ipd, (uint32_t)fq, up, (float)cfo_hz, 0.0f, o);
}

/* win_state() for an integer position and a Q32 fraction: no double unless the stream ended. */
static int win_state_q(struct lora_phy *rx, int64_t ip, uint32_t fq)
{
	int64_t hi = ip + (int64_t)rx->N + IHW;
	int64_t lo = ip - (int64_t)IHW;

	if (rx->flush) {
		return win_state(rx, (double)ip + (double)fq / 4294967296.0);
	}
	if ((int64_t)rx->n_out > (int64_t)rx->cap && lo < (int64_t)rx->n_out - (int64_t)rx->cap) {
		rx->lost_short = (uint32_t)((int64_t)rx->n_out - (int64_t)rx->cap - lo);
		return W_LOST;
	}
	if ((int64_t)rx->n_out > hi) {
		return W_READY;
	}
	rx->need_out = (uint64_t)hi + 1;
	return W_WAIT;
}

static double wrapn(double x, double N)
{
	return fmod(fmod(x + N / 2.0, N) + N, N) - N / 2.0;
}

static double pymod(double a, double m)
{
	double r = fmod(a, m);

	return r < 0 ? r + m : r;
}

static bool is_down(const struct lora_phy *rx, double pd, double nd, double pu, double nu)
{
	double rd = pd / fmax(nd, 1e-30);

	return rd > pu / fmax(nu, 1e-30) + 2.0 && rd > rx->thr;
}

static float snr_lin(const struct lora_phy *rx, const struct pk *p)
{
	float v;

	if (p->noise <= 0.0f) {
		return 1e30f;
	}
	v = (p->pk / p->noise - 1.0f) / (float)rx->N;
	return v > 1e-9f ? v : 1e-9f;
}

/* x - y for two bins in [0, N), wrapped to [-N / 2, N / 2]. */
static inline float wrap_bins(float x, float y, float N)
{
	float d = x - y;

	return d > 0.5f * N ? d - N : (d < -0.5f * N ? d + N : d);
}

/* Back to the search at chip position p0, with the NCO at the prior again. */
static void restart(struct lora_phy *rx, double p0)
{
	double f = floor(p0);
	int64_t q = (int64_t)((p0 - f) * 4294967296.0);

	/* The detect windows sit on a whole chip (the scan's origin is arbitrary anyway): the interpolator's phase 0
	 * is the identity, and lora_window_q reads the chip ring in place. */
	(void)q;
	rx->p0i = (int64_t)f;
	rx->p0q = 0;
	rx->nrun = 0;
	rx->rf_t = rx->rf_nu = rx->rf_nd = rx->sd_ph = 0;
	rx->state = ST_DETECT;
}

/* two symbols, 16 bits each, first symbol in the low half */
static int32_t hdr_pack(const uint16_t *s)
{
	return (int32_t)((uint32_t)s[0] | ((uint32_t)s[1] << 16));
}

/* Diagnostic trace (cfg.trace, NULL = off): one call per event, positions in chip rate samples. */
#define TRACE(rx, ev, pos, a, b)                                                                   \
	do {                                                                                       \
		if ((rx)->cfg.trace) {                                                             \
			(rx)->cfg.trace((rx)->cfg.trace_ctx, (ev), (int64_t)(pos), (int32_t)(a),   \
					(int32_t)(b));                                             \
		}                                                                                  \
	} while (0)

static void lost_reset(struct lora_phy *rx)
{
	double p = (double)rx->n_out - 4.0 * rx->ns;

	TRACE(rx, LORA_PHY_EV_LOST, rx->n_out, (int32_t)rx->state, rx->lost_short);

	rx->stats.overrun++;
	rx->stats.overrun_state = (uint32_t)rx->state;
	rx->stats.overrun_short = rx->lost_short;
	restart(rx, p < 0 ? 0 : p);
}

static int cmp_f(const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;

	return x < y ? -1 : (x > y);
}

static void deliver(struct lora_phy *rx)
{
	struct lora_phy_decoded d;
	struct lora_phy_frame f;
	float *tmp = rx->snr;
	uint32_t n = rx->total;
	int rc;

	rc = lora_phy_decode_symbols(rx->syms, n, rx->cfg.sf, (enum lora_phy_ldro)rx->cfg.ldro, &d);
	if (rc != 0) {
		TRACE(rx, LORA_PHY_EV_DECODE_FAIL, rx->Ps, n, rc);
		return;
	}
	TRACE(rx, LORA_PHY_EV_DELIVER, rx->Ps, d.len >= 2 ? (d.payload[0] << 8) | d.payload[1] : -1,
	      (rx->sync_ok ? 1 : 0) | (d.crc_ok ? 2 : 0) | ((int32_t)d.len << 8));
	memset(&f, 0, sizeof(f));
	memcpy(f.payload, d.payload, d.len);
	f.len = d.len;
	f.sf = rx->cfg.sf;
	f.cr = d.cr;
	f.crc_present = d.crc_present;
	f.crc_ok = d.crc_ok;
	f.sync_ok = rx->sync_ok;
	f.nibble_errors = d.nibble_errors;
	f.cfo_hz = (float)rx->cfo_hz_out;
	f.sfo_ppm = (float)((double)rx->rho / rx->N * 1e6);
	f.nsyms = (uint16_t)n;
	memcpy(f.syms, rx->syms, n * sizeof(uint16_t));
	qsort(tmp, n, sizeof(float), cmp_f);
	{
		double med = (n & 1) ? (double)tmp[n / 2]
				: 0.5 * ((double)tmp[n / 2 - 1] + (double)tmp[n / 2]);

		f.snr_db = (float)(10.0 * log10(med));
	}
	/* input samples: the decimated stream lags the input by HB_DELAY of its samples */
	f.start_sample = (uint64_t)fmax((rx->S * rx->r - hb_lag(rx)) * (double)rx->dec, 0.0);
	f.end_sample = (uint64_t)fmax((rx->end_pos * rx->r - hb_lag(rx)) * (double)rx->dec, 0.0);
	rx->stats.frames++;
	if (rx->cb) {
		rx->cb(&f, rx->user);
	}
}

/* ------------------------------------------------------------------ state machine */

/* End of the sync, after the two sync word windows (b1, b2 in bins): sync word, payload set up,
 * the NCO retuned to the estimate of the frame so that the carrier offset is out before the
 * BW / 2 filter for the samples that follow. */
static void ramp_build(struct lora_phy *rx, float cfo_hz, bool up);

static void sync_done(struct lora_phy *rx, double b1, double b2)
{
	double N = rx->N, ns = rx->ns, bw = rx->cfg.bw_hz;
	double cfo_hz = rx->cfo_c * bw / N;
	unsigned sh = 3;
	unsigned sw = rx->cfg.sync_word;
	double exp_hi = (double)(((sw >> 4) << sh) % rx->N);
	double exp_lo = (double)(((sw & 15) << sh) % rx->N);

	rx->sync_ok = fabs(wrapn(b1 - exp_hi, N)) <= 2.0 && fabs(wrapn(b2 - exp_lo, N)) <= 2.0;
	rx->cfo_hz_out = (rx->cfg.iq_inverted ? -cfo_hz : cfo_hz) + rx->cfg.cfo_prior_hz;
	rx->Ps = rx->S + (2.25 + (rx->cfg.sf < 7 ? SFD_GAP56 : 0)) * ns;
	if (rx->cfg.require_sync && !rx->sync_ok) {
		/* false preamble or another network: dropped before the header, the search resumes
		 * after the SFD */
		rx->stats.bad_sync++;
		TRACE(rx, LORA_PHY_EV_BAD_SYNC, rx->Ps, (int32_t)lora_roundf((float)(b1 * 16.0)),
		      (int32_t)lora_roundf((float)(b2 * 16.0)));
		rx->end_pos = rx->Ps;
		restart(rx, rx->end_pos);
		return;
	}
	rx->e = 0.0f;
	rx->rho = (float)rx->rho0;
	{
		double fl = floor(rx->Ps);

		rx->pay_i = (int64_t)fl;
		rx->pay_f = (float)(rx->Ps - fl);
	}
	rx->k = 0;
	rx->total = 8;
	/* The residual carrier offset (against the prior the NCO mixes out) is taken out by the
	 * window's ramp, as in the cells before: the NCO stays where it is, so that samples that
	 * are in the chip ring already (lora_phy_ingest()) were conditioned like those that follow. */
	rx->pay_cfo = (float)cfo_hz;
	ramp_build(rx, rx->pay_cfo, true);
	rx->state = ST_PAYLOAD;
}

/* The up dechirp table of the payload with the carrier offset ramp folded in: window k of the
 * scalar path multiplies by exp(j (ramp k - chirp k)), the kernel by cc - j cs, so cc = cos and cs
 * = -sin of that phase. The vector path then serves the payload with an offset too. */
static void ramp_build(struct lora_phy *rx, float cfo_hz, bool up)
{
	const uint32_t shift = 31U - rx->cfg.sf;
	uint32_t dphi = cfo_hz == 0.0f ? 0U
		: (uint32_t)(int32_t)lora_roundf(-cfo_hz / rx->bw_f * 4294967296.0f);
	uint32_t ramp = 0;

	for (uint32_t k = 0; k < rx->N; k++) {
		int32_t c, sn;
		const uint32_t ch = (uint32_t)rx->chirp[k] << shift;
		uint32_t ph = (up ? 0U - ch : ch) + ramp;

		lora_cs(rx->cos_tab, ph, &c, &sn);
		if (up) {
			rx->rcc[k] = (int16_t)c;
			rx->rcs[k] = (int16_t)lora_sat16(-sn);
		} else {
			rx->dcc[k] = (int16_t)c;
			rx->dcs[k] = (int16_t)lora_sat16(sn);
		}
		ramp += dphi;
	}
	if (up) {
		rx->ramp_cfo = cfo_hz;
		rx->ramp_ok = true;
	} else {
		rx->dramp_cfo = cfo_hz;
		rx->dramp_ok = true;
	}
}

/* The two sync word windows, one per call (a window each: see lora_phy_work()). */
static bool sync_step(struct lora_phy *rx)
{
	double N = rx->N, ns = rx->ns;
	double cfo_hz = rx->cfo_c * rx->cfg.bw_hz / N;
	struct pk pk;

	if (rx->sd_ph == 0) {
		spec_peak(rx, rx->S - 2 * ns, true, cfo_hz, &pk);
		rx->sd_b1 = pymod(wrapn(pk.bin, N), N);
		rx->sd_ph = 1;
		return true;
	}
	spec_peak(rx, rx->S - ns, true, cfo_hz, &pk);
	rx->sd_ph = 0;
	sync_done(rx, rx->sd_b1, pymod(wrapn(pk.bin, N), N));
	return true;
}

/* One refinement iteration over aligned preamble and SFD cells (find_frame, it 0 and 1). One
 * window per call (the peaks collect in rf_eu and rf_ed, rf_t counts the windows), so that the
 * burst of a frame start can be interleaved with the input (lora_phy_work()). */
static bool refine(struct lora_phy *rx)
{
	double N = rx->N, ns = rx->ns, bw = rx->cfg.bw_hz;
	double c = rx->cfo_c, cfo_hz = c * bw / N, S = rx->S, rho0 = rx->rho0;
	int it = rx->ref_it, ws;
	const int nup = it ? 8 : 5; /* the cells S - 3 ns ... S - 10 ns (it 1), S - 3 ns ... S - 7 ns */
	double *eu = rx->rf_eu, *ed = rx->rf_ed;
	int neu, ned;
	double e_u = 0, e_d = 0;
	struct pk pk;

	/* the cells S and S + N: wait until their samples are in, after the last update of S */
	ws = win_state(rx, S + ns);
	if (ws == W_WAIT) {
		return false;
	}
	if (ws == W_LOST || win_state(rx, S - 11.0 * ns) == W_LOST) {
		lost_reset(rx);
		return true;
	}
	while (rx->rf_t < nup) {
		double st = S - (3 + rx->rf_t) * ns;

		if (st < rx->Pu - 1e-6) {
			rx->rf_t = nup;
			break;
		}
		spec_peak(rx, st, true, cfo_hz, &pk);
		eu[rx->rf_nu++] = wrapn(pk.bin, N);
		rx->rf_t++;
		return true;
	}
	while (rx->rf_t < nup + 2) {
		double st = S + (rx->rf_t - nup) * ns;

		rx->rf_t++;
		if (win_state(rx, st) == W_READY) {
			spec_peak(rx, st, false, cfo_hz, &pk);
			ed[rx->rf_nd++] = wrapn(pk.bin, N);
			return true;
		}
	}
	neu = rx->rf_nu;
	ned = rx->rf_nd;
	rx->rf_t = rx->rf_nu = rx->rf_nd = 0;
	if (!neu || !ned) {
		rx->state = ST_SYNC;
		return true;
	}
	if (it == 1 && neu >= 5) {
		/* least squares line of the residual over the cell index */
		double jm = 0, em = 0, sxx = 0, sxy = 0, slope, icpt, res = 0, meas, prior;

		for (int i = 0; i < neu; i++) {
			jm += 3 + i;
			em += eu[i];
		}
		jm /= neu;
		em /= neu;
		for (int i = 0; i < neu; i++) {
			sxx += (3 + i - jm) * (3 + i - jm);
			sxy += (3 + i - jm) * (eu[i] - em);
		}
		slope = sxy / sxx;
		icpt = em - slope * jm;
		for (int i = 0; i < neu; i++) {
			double d = eu[i] - (slope * (3 + i) + icpt);

			res += d * d;
		}
		/* np.std with ddof 2 */
		res = sqrt(res / (neu - 2));
		meas = fmax(res, 0.02) / sqrt(sxx);
		prior = 40e-6 * N;
		rho0 = slope * prior * prior / (prior * prior + meas * meas);
	}
	for (int i = 0; i < (neu < 5 ? neu : 5); i++) {
		e_u += eu[i];
	}
	e_u /= (neu < 5 ? neu : 5);
	for (int i = 0; i < ned; i++) {
		e_d += ed[i];
	}
	e_d /= ned;
	c += (e_u + e_d) / 2.0;
	S -= (e_u - e_d) / 2.0;
	rx->cfo_c = c;
	rx->S = S;
	rx->rho0 = rho0;
	if (it == 0) {
		rx->ref_it = 1;
		return true;
	}
	rx->state = ST_SYNC;
	return true;
}

/* The states of a frame's start (the SFD walk, the cells, the refinement), a few windows per
 * frame: in flash, with the soft double arithmetic they need. */
__attribute__((noinline)) static bool step_cold(struct lora_phy *rx)
{
	double N = rx->N, ns = rx->ns;
	struct pk pk;
	int ws;

	switch (rx->state) {
	case ST_SFD: {
		double bu, pu, nu;
		bool consistent, anydown = false;

		if (rx->iter >= 70000) {
			rx->state = ST_SFD_FIN;
			return true;
		}
		ws = win_state(rx, rx->w);
		if (ws == W_WAIT) {
			return false;
		}
		if (ws == W_END) {
			rx->state = ST_SFD_FIN;
			return true;
		}
		if (ws == W_LOST) {
			lost_reset(rx);
			return true;
		}
		spec_peak(rx, rx->w, true, 0.0, &pk);
		bu = pk.bin;
		pu = pk.pk;
		nu = pk.noise;
		consistent = fabs(wrapn(bu - rx->ubin, N)) <= rx->tol && pu / fmax(nu, 1e-30) > rx->thr;
		/* A downchirp dechirped as an upchirp is flat, but its largest bin passes the threshold
		 * now and then and lies within the tolerance of the preamble bin by chance (about 1 %
		 * of the windows): an upchirp of the preamble is at least a quarter of the power seen. */
		if (consistent && rx->sfd_pu > 0.0f && pu < 0.25 * (double)rx->sfd_pu) {
			consistent = false;
		}
		if (consistent && pu > (double)rx->sfd_pu) {
			rx->sfd_pu = (float)pu;
		}
		for (int i = 0; i < rx->ntail; i++) {
			if (is_down(rx, rx->tail[i].pd, rx->tail[i].nd, rx->tail[i].pu, rx->tail[i].nu)) {
				anydown = true;
			}
		}
		if (consistent && !anydown) {
			rx->ntail = 0;
		} else {
			int first = -1;
			struct pk d;

			spec_peak(rx, rx->w, false, 0.0, &d);
			rx->tail[rx->ntail].diff = (double)d.pk / fmax((double)d.noise, 1e-30) - pu / fmax(nu, 1e-30);
			rx->tail[rx->ntail].pd = d.pk;
			rx->tail[rx->ntail].nd = d.noise;
			rx->tail[rx->ntail].pu = pu;
			rx->tail[rx->ntail].nu = nu;
			rx->tail[rx->ntail].w = rx->w;
			rx->tail[rx->ntail].bd = d.bin;
			rx->ntail++;
			for (int i = 0; i < rx->ntail; i++) {
				if (is_down(rx, rx->tail[i].pd, rx->tail[i].nd, rx->tail[i].pu,
					    rx->tail[i].nu)) {
					first = i;
					break;
				}
			}
			if (rx->ntail >= 7 || (first >= 0 && rx->ntail - first >= 3)) {
				rx->state = ST_SFD_FIN;
				return true;
			}
		}
		rx->w += ns;
		rx->iter++;
		return true;
	}
	case ST_SFD_FIN: {
		int best = 0;
		double pd1, bd1, w1, pd2 = 0, bd2 = 0, w2 = 0;
		bool have2 = false;
		double Pd, dbin, xx, cc, tau, T0, qq;

		if (rx->ntail == 0) {
			TRACE(rx, LORA_PHY_EV_SFD_FAIL, rx->Pu, LORA_PHY_SFD_NO_DOWN, rx->iter);
			restart(rx, rx->resume);
			return true;
		}
		for (int i = 1; i < rx->ntail; i++) {
			if (rx->tail[i].diff > rx->tail[best].diff) {
				best = i;
			}
		}
		if (!is_down(rx, rx->tail[best].pd, rx->tail[best].nd, rx->tail[best].pu,
			     rx->tail[best].nu)) {
			TRACE(rx, LORA_PHY_EV_SFD_FAIL, rx->Pu, LORA_PHY_SFD_NOT_DOWN, rx->ntail);
			restart(rx, rx->w);
			return true;
		}
		pd1 = rx->tail[best].pd;
		w1 = rx->tail[best].w;
		bd1 = rx->tail[best].bd;
		ws = win_state(rx, w1 + ns);
		if (ws == W_WAIT) {
			return false;
		}
		if (ws == W_LOST) {
			lost_reset(rx);
			return true;
		}
		if (ws == W_READY) {
			struct pk d;

			spec_peak(rx, w1 + ns, false, 0.0, &d);
			pd2 = d.pk;
			bd2 = d.bin;
			w2 = w1 + ns;
			have2 = true;
		}
		if (have2 && (pd2 > pd1 || (pd2 == pd1 && w2 > w1))) {
			Pd = w2;
			dbin = bd2;
		} else {
			Pd = w1;
			dbin = bd1;
		}
		xx = (rx->ubin + dbin - (rx->Pu - Pd)) / 2.0;
		cc = pymod(xx + N / 4.0, N / 2.0) - N / 4.0;
		tau = pymod(rx->ubin - cc, N);
		T0 = rx->Pu - tau;
		qq = T0 + floor((Pd - T0) / ns) * ns;
		rx->cfo_c = cc;
		rx->q = qq;
		rx->S = qq + ns;
		rx->cell_m = -1;
		rx->ref_it = 0;
		rx->rho0 = 0.0;
		if (win_state(rx, qq - 11.0 * ns) == W_LOST) {
			lost_reset(rx);
			return true;
		}
		rx->state = ST_CELL;
		return true;
	}
	case ST_CELL: {
		/* the first aligned cell among q - N, q, q + N that is a downchirp */
		double cfo_hz = rx->cfo_c * rx->cfg.bw_hz / N;

		while (rx->cell_m <= 1) {
			double cell = rx->q + rx->cell_m * ns;
			struct pk pd, pu;

			if (cell <= rx->Pu) {
				rx->cell_m++;
				continue;
			}
			ws = win_state(rx, cell);
			if (ws == W_WAIT) {
				return false;
			}
			if (ws == W_LOST) {
				lost_reset(rx);
				return true;
			}
			spec_peak(rx, cell, false, cfo_hz, &pd);
			spec_peak(rx, cell, true, cfo_hz, &pu);
			if (is_down(rx, pd.pk, pd.noise, pu.pk, pu.noise)) {
				rx->S = cell;
				break;
			}
			rx->cell_m++;
			/* the next cell in the next call: two windows each */
			return true;
		}
		rx->state = ST_REF;
		return true;
	}
	case ST_REF:
		return refine(rx);
	case ST_SYNC:
		return sync_step(rx);
	default:
		rx->need_out = UINT64_MAX;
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
static inline uint32_t fbias_bins(uint32_t n)
{
	const uint32_t k = n / 8U;

	return k < 4U ? 4U : (k > FBIAS_KMAX ? FBIAS_KMAX : k);
}

/*
 * The table is in storage order: the bins below K = fbias_bins() are, in the bit reversed storage of
 * the kernel, the multiples of N / K (bin k at rev(k) * N / K), so the correction is a strided loop.
 * The signal is cancelled exactly: every run transforms a noise window x and then -x, and the
 * kernel's bias is half the sum of the two spectra (floor of x and of -x do not cancel, the signal does).
 */
static void fft_bias_cal(struct lora_phy *rx)
{
	const uint32_t N = rx->N, K = fbias_bins(N);
	int32_t acc[FBIAS_KMAX][2] = {{0}};
	/* the bias depends on the level (late stages near 0 and 1 LSB are not floored uniformly):
	 * calibrate at the level the noise will have at the FFT: the input noise (per component)
	 * times the digital gain, and times sqrt(bw / fs) for what the filters leave of its band */
	const double nz = rx->cfg.noise_rms > 0.0 ? rx->cfg.noise_rms : 13.0;
	const double lvl = nz * ((rx->cfg.gain_q8 > 0U ? rx->cfg.gain_q8 : 256U) / 256.0) *
			   sqrt(rx->cfg.bw_hz / rx->cfg.fs_hz);
	const int32_t rms = (int32_t)(lvl < 1.0 ? 1.0 : (lvl > 1000.0 ? 1000.0 : lvl));

	memset(rx->fbias_t, 0, sizeof(rx->fbias_t));
	rx->fbias_on = false;
	rx->fbias_k = (uint8_t)K;
#ifdef LORA_FFT_DIF
	rx->fbias_stride = (uint16_t)(N / K);
#else
	rx->fbias_stride = 1U;
#endif
	for (uint32_t r = 0; r < FBIAS_RUNS; r++) {
		for (uint32_t pass = 0; pass < 2U; pass++) {
			uint32_t seed = 12345U + 7919U * r; /* the same noise in both passes */

			for (uint32_t i = 0; i < 2U * N; i++) {
				int32_t v = 0;

				/* four uniforms: about Gaussian, rms 37837 before the scaling to rms */
				for (int q = 0; q < 4; q++) {
					seed = seed * 1664525U + 1013904223U;
					v += (int32_t)(seed >> 16) - 32768;
				}
				v = (int32_t)((int64_t)v * rms / 37837);
				rx->fft[i] = (int16_t)(pass ? -v : v);
			}
			lora_fft(rx->fft, N, rx->tw);
			for (uint32_t j = 0; j < K; j++) {
				const uint32_t sp = j * rx->fbias_stride;

				acc[j][0] += rx->fft[2U * sp];
				acc[j][1] += rx->fft[2U * sp + 1U];
			}
		}
	}
	for (uint32_t j = 0; j < K; j++) {
		for (uint32_t c = 0; c < 2U; c++) {
			const int32_t d = (int32_t)(2U * FBIAS_RUNS);
			int32_t v = (acc[j][c] + (acc[j][c] >= 0 ? d / 2 : -d / 2)) / d;

			rx->fbias_t[2U * j + c] = (int8_t)(v > 127 ? 127 : (v < -127 ? -127 : v));
			rx->fbias_on = rx->fbias_on || v != 0;
		}
	}
}

static inline void fft_bias_apply(const struct lora_phy *rx, int16_t *x)
{
	const uint32_t K = rx->fbias_k, st = 2U * rx->fbias_stride;
	const int8_t *t = rx->fbias_t;

	if (!rx->fbias_on) {
		return;
	}
	for (uint32_t j = 0; j < K; j++, x += st) {
		x[0] = lora_sat16((int32_t)x[0] - t[2U * j]);
		x[1] = lora_sat16((int32_t)x[1] - t[2U * j + 1U]);
	}
}

LORA_HOT(step) static bool step(struct lora_phy *rx)
{
	double N = rx->N, ns = rx->ns;
	struct pk pk;
	int ws;

	switch (rx->state) {
	case ST_DETECT: {
		/* one window per symbol, no double: the position is an integer and a Q32 fraction */
		const int64_t ip = rx->p0i;
		const uint32_t fq = rx->p0q;
		bool good;

		ws = win_state_q(rx, ip, fq);
		if (ws == W_WAIT) {
			return false;
		}
		if (ws == W_END) {
			rx->state = ST_DONE;
			return false;
		}
		if (ws == W_LOST) {
			lost_reset(rx);
			return true;
		}
		spec_peak_q(rx, ip, fq, true, 0.0f, rx->thr_f, &pk);
		good = pk.noise > 0.0f && pk.pk >= rx->thr_f * pk.noise; /* no division */
		if (!good) {
			rx->nrun = 0;
		} else {
			if (rx->nrun && fabsf(wrap_bins(pk.bin, rx->run_bf[rx->nrun - 1],
							(float)rx->N)) <= rx->tol_f) {
				/* the run goes on */
			} else {
				rx->nrun = 0;
			}
			rx->run_pi[rx->nrun] = ip;
			rx->run_pq[rx->nrun] = fq;
			rx->run_bf[rx->nrun++] = pk.bin;
		}
		if (rx->nrun >= DET_RUNS) {
			double mean = 0;

			for (int i = 0; i < rx->nrun; i++) {
				rx->run_p[i] = (double)rx->run_pi[i] + (double)rx->run_pq[i] / 4294967296.0;
				rx->run_b[i] = (double)rx->run_bf[i];
			}
			for (int i = 0; i < rx->nrun; i++) {
				mean += wrapn(rx->run_b[i] - rx->run_b[0], N);
			}
			mean /= rx->nrun;
			rx->Pu = rx->run_p[0];
			rx->ubin = pymod(rx->run_b[0] + mean, N);
			rx->resume = rx->run_p[rx->nrun - 1] + ns;
			rx->w = rx->resume;
			rx->ntail = 0;
			rx->sfd_pu = 0.0f;
			rx->iter = 0;
			rx->state = ST_SFD;
			rx->stats.detections++;
			TRACE(rx, LORA_PHY_EV_DET, rx->Pu, (int32_t)(rx->ubin * 16.0 + 0.5), rx->nrun);
			return true;
		}
		rx->p0i += (int64_t)rx->N;
		return true;
	}
	case ST_PAYLOAD: {
		/* no double: symbol k's window is pay_i + k N + (pay_f + e), e in float chips */
		float u = rx->pay_f + rx->e;
		int32_t fl = (int32_t)u;
		float frac, b, rr, rc;
		uint32_t fq;
		int64_t ip, grid;
		bool reduced;
		bool hdr_ldro = lora_phy_ldro_on(rx->cfg.sf, (enum lora_phy_ldro)rx->cfg.ldro);

		if ((float)fl > u) {
			fl--;
		}
		frac = u - (float)fl;
		fq = frac >= 1.0f ? 0xFFFFFFFFU : (uint32_t)(frac * 4294967296.0f);
		ip = rx->pay_i + (int64_t)rx->k * (int64_t)rx->N + fl;
		ws = win_state_q(rx, ip, fq);
		if (ws == W_WAIT) {
			return false;
		}
		if (ws == W_END) {
			rx->state = ST_DONE;
			return false;
		}
		if (ws == W_LOST) {
			lost_reset(rx);
			return true;
		}
		spec_peak_q(rx, ip, fq, true, rx->pay_cfo, 0.0f, &pk);
		b = pk.bin;
		reduced = (rx->k < 8 && lora_phy_sf_first(rx->cfg.sf) == rx->cfg.sf - 2) ||
			  (rx->k >= 8 && hdr_ldro);
		if (reduced) {
			grid = 4 * (int64_t)lora_rintf((b - (float)SYM_OFFSET) / 4.0f) + SYM_OFFSET;
			grid = (grid % (int64_t)rx->N + (int64_t)rx->N) % (int64_t)rx->N;
		} else {
			grid = ((int64_t)lora_rintf(b)) % (int64_t)rx->N;
		}
		rx->syms[rx->k] = (uint16_t)grid;
		rr = pk.terr;
		rx->snr[rx->k] = snr_lin(rx, &pk);
		rc = rr > 0.4f ? 0.4f : (rr < -0.4f ? -0.4f : rr);
		rx->e -= (float)ALPHA * rc;
		rx->rho -= (float)BETA * rc;
		rx->e += rx->rho;
		rx->k++;
		if (rx->k == 8) {
			uint8_t hn[12], len, cr;
			bool crc;

			if (!header_of(rx->syms, rx->cfg.sf, hn, &len, &cr, &crc)) {
				/* false preamble: the header checksum rejects it */
				rx->stats.bad_header++;
				TRACE(rx, LORA_PHY_EV_HDR_BAD, rx->Ps, hdr_pack(rx->syms),
				      hdr_pack(rx->syms + 2));
				TRACE(rx, LORA_PHY_EV_HDR_BAD2, rx->Ps, hdr_pack(rx->syms + 4),
				      hdr_pack(rx->syms + 6));
				rx->end_pos = rx->Ps + 8 * ns;
				restart(rx, rx->end_pos);
				return true;
			}
			rx->total = (uint32_t)lora_phy_symbol_count(
				len, rx->cfg.sf, cr, crc, (enum lora_phy_ldro)rx->cfg.ldro);
			if (rx->total > LORA_PHY_MAX_SYMBOLS) {
				rx->stats.too_long++;
				TRACE(rx, LORA_PHY_EV_TOO_LONG, rx->Ps, rx->total, len);
				restart(rx, rx->Ps + 8 * ns);
				return true;
			}
		}
		if (rx->k >= rx->total) {
			/* e is in chips, ns in chips too */
			rx->end_pos = rx->Ps + (double)rx->total * N + (double)rx->e;
			deliver(rx);
			restart(rx, rx->end_pos);
		}
		return true;
	}
	default:
		return step_cold(rx);
	}
}

LORA_HOT(run) static void run(struct lora_phy *rx)
{
	LORA_PROF_ENTER(LORA_PROF_REST);
	while (step(rx)) {
	}
	LORA_PROF_LEAVE();
}

void lora_phy_feed(struct lora_phy *rx, const int16_t *iq, size_t n)
{
	if (!rx->flush) {
		ingest(rx, iq, n);
	}
}

void lora_phy_ingest(struct lora_phy *rx, const int16_t *iq, size_t n)
{
	if (!rx->flush) {
		rx->defer = true;
		ingest(rx, iq, n);
		rx->defer = false;
	}
}

void lora_phy_fe_attach(struct lora_phy *rx, struct lora_fe_ring *r, int16_t *bi, int16_t *bq,
			uint32_t cap)
{
	r->fe = (struct lora_fe){.nco_dph = rx->nco_dph_prior, .gain = rx->gain,
				 .dc_shift = rx->cfg.dc_shift, .chunk_max = rx->chunk_max,
				 .inv = rx->cfg.iq_inverted, .cos_tab = rx->cos_tab, .bi = bi, .bq = bq,
				 .size = cap, .mirror = 0, .k = r->k,
					 .hb = rx->hb}; /* the decimator's state is the receiver's (its HIST region) */
	r->wr = r->rd = r->ack = 0;
	r->epoch = 1;
	FE_BARRIER();
	rx->feo = r;
	lora_phy_reset(rx);
}

void lora_phy_fe_detach(struct lora_phy *rx)
{
	rx->feo = NULL;
}

LORA_HOT(lora_phy_fe_produce) uint32_t lora_phy_fe_produce(struct lora_phy *rx, const int16_t *iq, uint32_t n)
{
	struct lora_fe_ring *r = rx->feo;
	struct lora_fe *fe = &r->fe;
	const uint32_t e = r->epoch;
	uint32_t done = 0;

	FE_BARRIER();
	if (r->ack != e) {
		/* a new epoch: start over, and say so only when the count the consumer reads is 0 */
		fe->n = 0;
		fe->nco_ph = 0;
		fe->dc_r = fe->dc_i = 0;
		if (fe->hb != NULL) {
			hb_reset(fe->hb);
		}
		r->wr = 0;
		FE_BARRIER();
		r->ack = e;
		FE_BARRIER();
	}
	while (done < n) {
		const uint32_t used = (uint32_t)fe->n - r->rd;
		uint32_t take = n - done;

		if (used >= fe->size) {
			break; /* full (or the consumer reset: used is stale until the next call) */
		}
		if (fe->hb != NULL) {
			/* take and done count input samples: an output needs two (less the odd one before) */
			const uint32_t o = LMIN(fe->size - used, fe->chunk_max);

			take = LMIN(take, 2U * o + (uint32_t)(fe->hb->nin & 1U));
		} else {
			take = LMIN(take, LMIN(fe->size - used, fe->chunk_max));
		}
		fe_run(fe, iq + 2U * done, take);
		done += take;
	}
	FE_BARRIER();
	if (r->epoch == e) {
		r->wr = (uint32_t)fe->n;
	}
	return done;
}

uint32_t lora_phy_fe_avail(const struct lora_phy *rx)
{
	const struct lora_fe_ring *r = rx->feo;
	const uint32_t e = r->epoch;
	uint32_t w, d;

	FE_BARRIER();
	if (r->ack != e) {
		return 0;
	}
	FE_BARRIER();
	w = r->wr;
	d = w - (uint32_t)rx->n_pushed;
	/* the ring's size and what the consumer has copied ahead into the history */
	return d > r->fe.size + HBUF ? 0U : d;
}

size_t lora_phy_pump(struct lora_phy *rx, size_t max)
{
	size_t n = lora_phy_fe_avail(rx);

	if (rx->flush || n == 0U) {
		return 0;
	}
	n = n < max ? n : max;
	rx->fe_limit = rx->n_pushed + lora_phy_fe_avail(rx);
	ingest(rx, NULL, n);
	return n;
}

size_t lora_phy_pump_ingest(struct lora_phy *rx, size_t max)
{
	size_t n = lora_phy_fe_avail(rx);

	if (rx->flush || n == 0U) {
		return 0;
	}
	n = n < max ? n : max;
	rx->fe_limit = rx->n_pushed + lora_phy_fe_avail(rx);
	rx->defer = true;
	ingest(rx, NULL, n);
	rx->defer = false;
	return n;
}

bool lora_phy_work(struct lora_phy *rx)
{
	const uint32_t w0 = rx->wcount;
	bool more;

	if (rx->flush) {
		return false;
	}
	LORA_PROF_ENTER(LORA_PROF_REST);
	rx->yield_now = rx->yield;
	while ((more = step(rx)) && rx->wcount == w0) {
	}
	rx->yield_now = NULL;
	LORA_PROF_LEAVE();
	rx->pending = rx->pending || more;
	return more;
}

void lora_phy_set_yield(struct lora_phy *rx, void (*fn)(void *ctx), void *ctx)
{
	rx->yield = fn;
	rx->yield_ctx = ctx;
}

int32_t lora_phy_slack(const struct lora_phy *rx)
{
	/* the position the state works at, and how many symbols it still looks back from there */
	int64_t at;
	unsigned back;

	switch (rx->state) {
	case ST_DETECT:
		at = rx->p0i;
		back = 14; /* a run found now has its frame start (refine: 11 cells) behind it */
		break;
	case ST_SFD:
	case ST_SFD_FIN:
		/* the finish looks back from the first downchirp window, up to ntail windows behind
		 * w: its REF state 12 symbols from there */
		at = (int64_t)rx->w;
		back = 14U + (unsigned)rx->ntail;
		break;
	case ST_CELL:
		at = (int64_t)rx->q;
		back = 12;
		break;
	case ST_REF:
		at = (int64_t)rx->S;
		back = 12;
		break;
	case ST_SYNC:
		at = (int64_t)rx->S;
		back = 3;
		break;
	case ST_PAYLOAD:
		at = rx->pay_i + (int64_t)rx->k * (int64_t)rx->N;
		back = 1;
		break;
	default:
		return (int32_t)rx->cap;
	}
	at -= (int64_t)back * (int64_t)rx->N + IHW;
	return (int32_t)((int64_t)rx->cap - ((int64_t)rx->n_out - at));
}

void lora_phy_flush(struct lora_phy *rx)
{
	uint32_t pad = (uint32_t)ceil(12.0 * rx->r) + rx->nt1 + 16;

	if (rx->flush) {
		return;
	}
	rx->flush = true;
	rx->pending = false;
	if (rx->fe.hb != NULL && rx->feo == NULL) {
		/* the filter's tail: the signal's last HB_DELAY samples are still in it. 12 raw samples of the
		 * DC estimate push them out; the conditioning then maps them to about zero but not exactly
		 * (the DC remover's gain is 32102/32768 and everything floors), and they count as real */
		int16_t z[24];
		const int16_t dr = (int16_t)((rx->fe.dc_r + 128) >> 8), di = (int16_t)((rx->fe.dc_i + 128) >> 8);

		for (uint32_t k = 0; k < 12U; k++) {
			z[2U * k] = dr;
			z[2U * k + 1U] = di;
		}
		rx->fe.n = rx->n_pushed;
		fe_dec(&rx->fe, z, 12U);
		rx->n_real += rx->fe.n - rx->n_pushed;
		rx->n_pushed = rx->fe.n;
		while (rs_produce(rx)) {
		}
	}
	rx->end_chips = (double)rx->n_real / rx->r;
	/* zeros after the end, like the reference's zero padded array: the outputs the last windows
	 * read */
	for (uint32_t i = 0; i < pad; i++) {
		push(rx, 0, 0);
	}
	run(rx);
}

struct collect {
	struct lora_phy_frame *out;
	size_t max, n;
};

static void collect_cb(const struct lora_phy_frame *f, void *user)
{
	struct collect *c = user;

	if (c->n < c->max) {
		c->out[c->n] = *f;
	}
	c->n++;
}

size_t lora_phy_decode_buffer(struct lora_phy *rx, const int16_t *iq, size_t n, size_t block,
			      struct lora_phy_frame *out, size_t max)
{
	struct collect c = {out, max, 0};
	lora_phy_frame_cb_t cb = rx->cb;
	void *user = rx->user;

	rx->cb = collect_cb;
	rx->user = &c;
	lora_phy_reset(rx);
	if (block == 0) {
		block = n;
	}
	for (size_t i = 0; i < n; i += block) {
		lora_phy_feed(rx, iq + 2 * i, (n - i) < block ? (n - i) : block);
	}
	lora_phy_flush(rx);
	rx->cb = cb;
	rx->user = user;
	return c.n < max ? c.n : max;
}

uint16_t lora_phy_gain_for(double rms_in, double target)
{
	double g = rms_in > 0 ? 256.0 * target / rms_in : 256.0;

	return (uint16_t)fmin(32767.0, fmax(1.0, rint(g)));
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
	static int16_t ri[CAP + 64] __attribute__((aligned(16))), rq[CAP + 64] __attribute__((aligned(16)));
	static int16_t zi[64] __attribute__((aligned(16))), zq[64] __attribute__((aligned(16)));
	static int16_t mi[64], mq[64];
	int16_t row[40] __attribute__((aligned(16))) = {0};
	struct lora_win w = {0};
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
	w.nt = 9;
	w.cap = CAP;
	w.ring_i = ri;
	w.ring_q = rq;
	for (uint32_t base = 0; base < CAP; base++) {
		for (int i = 0; i < CAP; i++) {
			/* the ring holds the stream from ring index base on, wrapped: lin[j] sits at (base + j) mod CAP */
			ri[(base + (uint32_t)i) % CAP] = lin_i[i];
			rq[(base + (uint32_t)i) % CAP] = lin_q[i];
		}
		for (uint32_t cn = 8; cn <= 64; cn += 8) {
			lora_wdot_ring(&w, base, row, cn, zi, zq);
			lora_pie_wdot_model(lin_i, lin_q, row, cn, mi, mq);
			for (uint32_t k = 0; k < cn; k++) {
				bad += zi[k] != mi[k] || zq[k] != mq[k];
			}
		}
	}
	return bad;
}
#endif
