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
	ST_PAYLOAD,
	ST_DONE,
};

/* ------------------------------------------------------------------ receiver setup */

#define HBUF 512U	/* input history of the resampler, samples (power of two, > max taps) */
#define INTERP_FC 0.5	/* cutoff of the interpolator in BW (0.65 was measured: no better) */
#define IHW 6U		/* half width of the second interpolator, chips */
#define INTERP_TAPS (2U * IHW + 2U)
#define MIN_HIST 14

static bool cfg_ok(const struct lora_phy_cfg *c, uint32_t *nt_out)
{
	double r;
	uint32_t nt;

	if (c->sf < 5 || c->sf > 12 || !(c->bw_hz > 0) || !(c->fs_hz >= c->bw_hz)) {
		return false;
	}
	if (!lora_phy_ldro_valid(c->sf, (enum lora_phy_ldro)c->ldro)) {
		return false;
	}
	r = c->fs_hz / c->bw_hz;
	nt = (uint32_t)ceil(2 * HW * r) + 2;
	if (nt > LORA_PHY_MAX_TAPS) {
		return false;
	}
	if (c->hist_syms && c->hist_syms < MIN_HIST) {
		return false;
	}
	if (c->gain_q8 > 32767) {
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

size_t lora_phy_mem_size(const struct lora_phy_cfg *cfg)
{
	uint32_t nt, N;

	if (!cfg_ok(cfg, &nt)) {
		return 0;
	}
	N = 1U << cfg->sf;
	return (size_t)(LORA_PHY_PHASES + 1) * (nt + INTERP_TAPS) * 2 + 4U * N + 2U * N + 2U * N +
	       HBUF * 4 + (size_t)ring_chips(cfg) * 4 + 16U;
}

void lora_phy_reset(struct lora_phy *rx)
{
	rx->wpos = 0;
	rx->n_real = rx->n_pushed = rx->n_out = 0;
	rx->need_out = 0;
	rx->u_int = 0;
	rx->u_frac = 0;
	rx->nco_ph = 0;
	rx->nco_dph = rx->nco_dph_prior;
	rx->dc_r = rx->dc_i = 0;
	rx->flush = false;
	rx->end_chips = 0;
	rx->state = ST_DETECT;
	rx->p0 = 0.0;
	rx->nrun = 0;
	memset(&rx->stats, 0, sizeof(rx->stats));
}

int lora_phy_init(struct lora_phy *rx, const struct lora_phy_cfg *cfg, void *mem, size_t mem_size,
		  lora_phy_frame_cb_t cb, void *user)
{
	uint32_t nt, N;
	uint8_t *m = mem;
	size_t need = lora_phy_mem_size(cfg);
	int64_t sq, hq;

	if (need == 0) {
		return -EINVAL;
	}
	if (mem == NULL || mem_size < need || ((uintptr_t)mem & 3U)) {
		return -ENOMEM;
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
	rx->r = cfg->fs_hz / cfg->bw_hz;
	rx->ns = N;
	rx->tol = fmin(3.0, fmax(1.5, N / 32.0));
	rx->thr = log((double)N) + DET_MARGIN;
	sq = (int64_t)llround(rx->r * 4294967296.0);
	hq = (int64_t)llround(HW * rx->r * 4294967296.0);
	rx->step_int = sq >> 32;
	rx->step_frac = (uint32_t)sq;
	rx->hwr_int = hq >> 32;
	rx->hwr_frac = (uint32_t)hq;
	rx->gain = cfg->gain_q8 ? cfg->gain_q8 : 256;
	rx->cap = ring_chips(cfg);
	rx->taps1 = (const int16_t *)m;
	lora_taps_init((int16_t *)m, rx->r, nt, LORA_PHY_PHASES, HW, 0.5);
	m += (size_t)(LORA_PHY_PHASES + 1) * nt * 2;
	rx->taps2 = (const int16_t *)m;
	lora_taps_init((int16_t *)m, 1.0, INTERP_TAPS, LORA_PHY_PHASES, (double)IHW, INTERP_FC);
	m += (size_t)(LORA_PHY_PHASES + 1) * INTERP_TAPS * 2;
	rx->tw = (int16_t *)m;
	lora_tw_init(rx->tw, N);
	m += 2U * N;
	rx->chirp = (uint16_t *)m;
	lora_chirp_init(rx->chirp, N);
	m += 2U * N;
	m = (uint8_t *)(((uintptr_t)m + 15U) & ~(uintptr_t)15U); /* FFT buffer 16 byte aligned */
	rx->fft = (int16_t *)m;
	m += 4U * N;
	rx->hbuf = (int16_t *)m;
	m += HBUF * 4;
	rx->ring = (int16_t *)m;
	lora_cos_init(rx->cos_tab);
	rx->nco_dph_prior = (uint32_t)(int32_t)lrint(cfg->cfo_prior_hz / cfg->fs_hz * 4294967296.0);
	lora_phy_reset(rx);
	return 0;
}

/* ------------------------------------------------------------------ input */

static void run(struct lora_phy *rx);

/* One output of the resampler, if the input it needs is in: the stream at the chip rate. */
static bool rs_produce(struct lora_phy *rx)
{
	int64_t ti = rx->u_int - rx->hwr_int;
	int64_t tf = (int64_t)rx->u_frac - (int64_t)rx->hwr_frac;
	const uint32_t nt = rx->nt1;
	const int16_t *h;
	int32_t ar = 16384, ai = 16384;
	uint32_t fi, carry;

	if (tf < 0) {
		tf += 1LL << 32;
		ti--;
	}
	if (ti + (int64_t)nt > (int64_t)rx->n_pushed) {
		return false;
	}
	fi = (uint32_t)((tf + (1LL << 24)) >> 25); /* 0..128 */
	h = rx->taps1 + (size_t)fi * nt;
	if (ti >= 0) {
		uint32_t ix = (uint32_t)ti & (HBUF - 1U);

		for (uint32_t n = 0; n < nt; n++) {
			const int16_t *s = &rx->hbuf[2U * ((ix + n) & (HBUF - 1U))];

			ar += (int32_t)s[0] * h[n];
			ai += (int32_t)s[1] * h[n];
		}
	} else {
		for (uint32_t n = 0; n < nt; n++) {
			int64_t a = ti + n;
			const int16_t *s;

			if (a < 0) {
				continue;
			}
			s = &rx->hbuf[2U * ((uint32_t)a & (HBUF - 1U))];
			ar += (int32_t)s[0] * h[n];
			ai += (int32_t)s[1] * h[n];
		}
	}
	rx->ring[2 * (size_t)rx->wpos] = lora_sat16(ar >> 15);
	rx->ring[2 * (size_t)rx->wpos + 1] = lora_sat16(ai >> 15);
	if (++rx->wpos == rx->cap) {
		rx->wpos = 0;
	}
	rx->n_out++;
	carry = (uint32_t)(rx->u_frac + rx->step_frac < rx->u_frac);
	rx->u_frac += rx->step_frac;
	rx->u_int += rx->step_int + carry;
	return true;
}

/* A sample after the front end into the resampler. A wake up of the state machine happens at
 * the output it asked for, so what it decides (the retune of the NCO) applies to the next input
 * sample, not to a block. */
static void push(struct lora_phy *rx, int32_t xr, int32_t xi)
{
	uint32_t hp = (uint32_t)(rx->n_pushed & (HBUF - 1U));

	rx->hbuf[2 * hp] = (int16_t)xr;
	rx->hbuf[2 * hp + 1] = (int16_t)xi;
	rx->n_pushed++;
	while (rs_produce(rx)) {
		if (!rx->flush && rx->n_out >= rx->need_out) {
			run(rx);
		}
	}
}

static void ingest(struct lora_phy *rx, const int16_t *iq, size_t n)
{
	const struct lora_phy_cfg *c = &rx->cfg;
	int32_t g = rx->gain;

	for (size_t i = 0; i < n; i++) {
		int32_t xr = iq[2 * i], xi = iq[2 * i + 1];

		if (c->dc_shift) {
			/* running mean in Q8, subtracted */
			rx->dc_r += ((xr * 256) - rx->dc_r) >> c->dc_shift;
			rx->dc_i += ((xi * 256) - rx->dc_i) >> c->dc_shift;
			xr = lora_sat16(xr - ((rx->dc_r + 128) >> 8));
			xi = lora_sat16(xi - ((rx->dc_i + 128) >> 8));
		}
		if (g != 256) {
			xr = lora_sat16((xr * g + 128) >> 8);
			xi = lora_sat16((xi * g + 128) >> 8);
		}
		if (rx->nco_dph) {
			int32_t cc, ss;

			lora_cs(rx->cos_tab, rx->nco_ph, &cc, &ss);
			rx->nco_ph += rx->nco_dph;
			/* x exp(-j phi) */
			{
				int32_t yr = (xr * cc + xi * ss + 16384) >> 15;
				int32_t yi = (xi * cc - xr * ss + 16384) >> 15;

				xr = lora_sat16(yr);
				xi = lora_sat16(yi);
			}
		}
		if (c->iq_inverted) {
			xi = lora_sat16(-xi);
		}
		rx->n_real++;
		push(rx, xr, xi);
	}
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
	double bin, pk, noise, terr;
};

static void spec_peak(struct lora_phy *rx, double P, bool up, double cfo_hz, struct pk *o)
{
	struct lora_win w = {
		.n = rx->N, .nt = INTERP_TAPS, .phases = LORA_PHY_PHASES, .step_q = 1LL << 32,
		.hwr_q = (int64_t)IHW << 32, .bw_f = (float)rx->cfg.bw_hz, .taps = rx->taps2,
		.chirp = rx->chirp, .cos_tab = rx->cos_tab, .tw = rx->tw, .ring = rx->ring,
		.cap = rx->cap, .n_in = rx->n_out, .sf = rx->cfg.sf,
	};
	struct lora_peak p;

	lora_window(&w, P, up, (float)cfo_hz, rx->fft);
	lora_peak_find(rx->fft, rx->N, &p);
	o->bin = (double)p.bin;
	o->pk = (double)p.pk;
	o->noise = (double)p.noise;
	o->terr = (double)p.terr;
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

static double snr_lin(const struct lora_phy *rx, const struct pk *p)
{
	if (p->noise <= 0) {
		return 1e30;
	}
	return fmax((p->pk / p->noise - 1.0) / rx->N, 1e-9);
}

/* Back to the search at chip position p0, with the NCO at the prior again. */
static void restart(struct lora_phy *rx, double p0)
{
	rx->p0 = p0;
	rx->nrun = 0;
	rx->nco_dph = rx->nco_dph_prior;
	rx->state = ST_DETECT;
}

static void lost_reset(struct lora_phy *rx)
{
	double p = (double)rx->n_out - 4.0 * rx->ns;

	rx->stats.overrun++;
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
		return;
	}
	if (rx->cfg.require_sync && !rx->sync_ok) {
		rx->stats.bad_sync++;
		return;
	}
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
	f.sfo_ppm = (float)(rx->rho / rx->N * 1e6);
	f.nsyms = (uint16_t)n;
	memcpy(f.syms, rx->syms, n * sizeof(uint16_t));
	qsort(tmp, n, sizeof(float), cmp_f);
	{
		double med = (n & 1) ? (double)tmp[n / 2]
				: 0.5 * ((double)tmp[n / 2 - 1] + (double)tmp[n / 2]);

		f.snr_db = (float)(10.0 * log10(med));
	}
	f.start_sample = (uint64_t)fmax(rx->S * rx->r, 0.0);
	f.end_sample = (uint64_t)fmax(rx->end_pos * rx->r, 0.0);
	rx->stats.frames++;
	if (rx->cb) {
		rx->cb(&f, rx->user);
	}
}

/* ------------------------------------------------------------------ state machine */

/* End of the sync: sync word, payload set up, the NCO retuned to the estimate of the frame so
 * that the carrier offset is out before the BW / 2 filter for the samples that follow. */
static void sync_done(struct lora_phy *rx)
{
	double N = rx->N, ns = rx->ns, bw = rx->cfg.bw_hz;
	double cfo_hz = rx->cfo_c * bw / N;
	struct pk pk;
	unsigned sh = 3;
	unsigned sw = rx->cfg.sync_word;
	double exp_hi = (double)(((sw >> 4) << sh) % rx->N);
	double exp_lo = (double)(((sw & 15) << sh) % rx->N);
	double b1, b2;

	spec_peak(rx, rx->S - 2 * ns, true, cfo_hz, &pk);
	b1 = pymod(wrapn(pk.bin, N), N);
	spec_peak(rx, rx->S - ns, true, cfo_hz, &pk);
	b2 = pymod(wrapn(pk.bin, N), N);
	rx->sync_ok = fabs(wrapn(b1 - exp_hi, N)) <= 2.0 && fabs(wrapn(b2 - exp_lo, N)) <= 2.0;
	rx->cfo_hz_out = (rx->cfg.iq_inverted ? -cfo_hz : cfo_hz) + rx->cfg.cfo_prior_hz;
	rx->Ps = rx->S + (2.25 + (rx->cfg.sf < 7 ? SFD_GAP56 : 0)) * ns;
	rx->e = 0.0;
	rx->rho = rx->rho0;
	rx->k = 0;
	rx->total = 8;
	/* the NCO mixes the original domain: the whole estimate of the frame goes out */
	rx->nco_dph = (uint32_t)(int32_t)lrint(rx->cfo_hz_out / rx->cfg.fs_hz * 4294967296.0);
	rx->state = ST_PAYLOAD;
}

/* One refinement iteration over aligned preamble and SFD cells (find_frame, it 0 and 1). */
static bool refine(struct lora_phy *rx)
{
	double N = rx->N, ns = rx->ns, bw = rx->cfg.bw_hz;
	double c = rx->cfo_c, cfo_hz = c * bw / N, S = rx->S, rho0 = rx->rho0;
	int it = rx->ref_it, ws;
	double eu[8], ed[2];
	int neu = 0, ned = 0;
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
	for (int j = 3; j < (it ? 11 : 8); j++) {
		double st = S - j * ns;

		if (st < rx->Pu - 1e-6) {
			break;
		}
		spec_peak(rx, st, true, cfo_hz, &pk);
		eu[neu++] = wrapn(pk.bin, N);
	}
	for (int j = 0; j < 2; j++) {
		double st = S + j * ns;

		if (win_state(rx, st) == W_READY) {
			spec_peak(rx, st, false, cfo_hz, &pk);
			ed[ned++] = wrapn(pk.bin, N);
		}
	}
	if (!neu || !ned) {
		sync_done(rx);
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
	sync_done(rx);
	return true;
}

static bool step(struct lora_phy *rx)
{
	double N = rx->N, ns = rx->ns;
	struct pk pk;
	int ws;

	switch (rx->state) {
	case ST_DETECT: {
		double b;
		bool good;

		ws = win_state(rx, rx->p0);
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
		spec_peak(rx, rx->p0, true, 0.0, &pk);
		b = pk.bin;
		good = pk.noise > 0 && pk.pk / pk.noise >= rx->thr;
		if (good && rx->nrun && fabs(wrapn(b - rx->run_b[rx->nrun - 1], N)) <= rx->tol) {
			rx->run_p[rx->nrun] = rx->p0;
			rx->run_b[rx->nrun++] = b;
		} else if (good) {
			rx->run_p[0] = rx->p0;
			rx->run_b[0] = b;
			rx->nrun = 1;
		} else {
			rx->nrun = 0;
		}
		if (rx->nrun >= DET_RUNS) {
			double mean = 0;

			for (int i = 0; i < rx->nrun; i++) {
				mean += wrapn(rx->run_b[i] - rx->run_b[0], N);
			}
			mean /= rx->nrun;
			rx->Pu = rx->run_p[0];
			rx->ubin = pymod(rx->run_b[0] + mean, N);
			rx->resume = rx->run_p[rx->nrun - 1] + ns;
			rx->w = rx->resume;
			rx->ntail = 0;
			rx->iter = 0;
			rx->state = ST_SFD;
			return true;
		}
		rx->p0 += ns;
		return true;
	}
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
			rx->tail[rx->ntail].diff = d.pk / fmax(d.noise, 1e-30) - pu / fmax(nu, 1e-30);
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
		}
		rx->state = ST_REF;
		return true;
	}
	case ST_REF:
		return refine(rx);
	case ST_PAYLOAD: {
		double st = rx->Ps + (rx->k * N + rx->e);
		double b, rr, rc;
		int64_t grid;
		bool reduced;
		bool hdr_ldro = lora_phy_ldro_on(rx->cfg.sf, (enum lora_phy_ldro)rx->cfg.ldro);

		ws = win_state(rx, st);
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
		/* the carrier offset is out of the stream by the NCO */
		spec_peak(rx, st, true, 0.0, &pk);
		b = pk.bin;
		reduced = (rx->k < 8 && lora_phy_sf_first(rx->cfg.sf) == rx->cfg.sf - 2) ||
			  (rx->k >= 8 && hdr_ldro);
		if (reduced) {
			grid = (int64_t)(4.0 * rint((b - SYM_OFFSET) / 4.0)) + SYM_OFFSET;
			grid = (grid % (int64_t)rx->N + (int64_t)rx->N) % (int64_t)rx->N;
		} else {
			grid = ((int64_t)rint(b)) % (int64_t)rx->N;
		}
		rx->syms[rx->k] = (uint16_t)grid;
		rr = pk.terr;
		rx->snr[rx->k] = (float)snr_lin(rx, &pk);
		rc = fmax(-0.4, fmin(0.4, rr));
		rx->e -= ALPHA * rc;
		rx->rho -= BETA * rc;
		rx->e += rx->rho;
		rx->k++;
		if (rx->k == 8) {
			uint8_t hn[12], len, cr;
			bool crc;

			if (!header_of(rx->syms, rx->cfg.sf, hn, &len, &cr, &crc)) {
				/* false preamble: the header checksum rejects it */
				rx->stats.bad_header++;
				rx->end_pos = rx->Ps + 8 * ns;
				restart(rx, rx->end_pos);
				return true;
			}
			rx->total = (uint32_t)lora_phy_symbol_count(
				len, rx->cfg.sf, cr, crc, (enum lora_phy_ldro)rx->cfg.ldro);
			if (rx->total > LORA_PHY_MAX_SYMBOLS) {
				rx->stats.too_long++;
				restart(rx, rx->Ps + 8 * ns);
				return true;
			}
		}
		if (rx->k >= rx->total) {
			/* e is in chips, ns in chips too */
			rx->end_pos = rx->Ps + (double)rx->total * N + rx->e;
			deliver(rx);
			restart(rx, rx->end_pos);
		}
		return true;
	}
	default:
		rx->need_out = UINT64_MAX;
		return false;
	}
}

static void run(struct lora_phy *rx)
{
	while (step(rx)) {
	}
}

void lora_phy_feed(struct lora_phy *rx, const int16_t *iq, size_t n)
{
	if (!rx->flush) {
		ingest(rx, iq, n);
	}
}

void lora_phy_flush(struct lora_phy *rx)
{
	uint32_t pad = (uint32_t)ceil(12.0 * rx->r) + rx->nt1 + 16;

	if (rx->flush) {
		return;
	}
	rx->flush = true;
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
