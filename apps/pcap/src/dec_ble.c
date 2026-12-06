/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The Bluetooth LE decoder of apps/pcap (decode.h, doc/modem/burst-gating.md "Decoders"): LE 1M and LE 2M
 * packets in a closed burst at 4 or 2 MS/s, the algorithm of apps/chancap/tools/ble_pcap.py. An
 * FM discriminator (dec_step(), a binary angle a sample) summed over a symbol at every sampling
 * phase, the access addresses looked for at every position whatever the carrier offset, the
 * bits sliced at the preamble's level, dewhitened and CRC checked with the vendored upstream
 * lib/bluetooth_le/bluetooth_le.c (its directory on the include path, its source
 * linked in). Plain C, no Zephyr: tests/unit/pcap_ble runs it on native_sim.
 *
 * The search runs per sampling phase, in sample order, in two steps. The coarse step, at every
 * position (of every other phase at 4 samples a symbol): each soft symbol sliced once against
 * the mean of the 32 symbols from it on (all of them signal where an access address starts up
 * to 31 symbols before, whatever precedes the packet), the last 32 decisions compared with
 * every address. Where an address comes within max_errors + GATE_SLACK bits (and
 * |ones - zeros| / 8 more for an unbalanced one), the fine step is ble_pcap.py's find_aa() at
 * the positions from there to one symbol past the first match: the normalised correlation of
 * the 32 soft symbols with the address's +-1 pattern and their bit errors against the window's
 * own midpoint. The best match with at most max_errors errors is taken (fewest errors, then
 * highest correlation). Matches are taken in time order: ble_pcap.py takes the best match of
 * the whole rest of a capture, which can skip a packet before a better one.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "bluetooth_le.h"
#include "dec_util.h"
#include "decode.h"

#define SYM_RATE_1M 1000000U
#define SYM_RATE_2M 2000000U

/* Symbols of the preambles, of the access address, and of the shortest packet after the
 * preamble (address, PDU header, CRC). */
#define PRE_1M     8U
#define PRE_2M     16U
#define AA_SYMS    32U
#define MIN_SYMS   (32U + 16U + 24U)
/* Preamble symbols before the address whose mean is the slicing level: alternating, so the
 * Gaussian filter's intersymbol interference cancels. */
#define LEVEL_SYMS 6U
/* The coarse step's bit errors beyond max_errors (its level is not the window's midpoint). */
#define GATE_SLACK 4U

/* Longer bursts are refused: sample indices stay well within 32 bits. */
#define N_MAX (1U << 24)

/* The RF channels: 2402 MHz + 2 MHz c for c = 0 .. 39, a frequency within 500 kHz. */
#define RF_BASE_HZ 2402000000LL
#define RF_STEP_HZ 2000000LL
#define RF_TOL_HZ  500000LL
#define RF_COUNT   40

/* CONNECT_IND: advertising PDU type 5, a payload of InitA, AdvA and 22 bytes of LLData whose
 * access address and CRCInit sit at these offsets of dec_ble_pkt.air (ubt_le.h). */
#define PDU_CONNECT_IND 5U
#define CONNECT_LEN     34U
#define AIR_CONN_AA     18U
#define AIR_CONN_CRC    22U

/*
 * LE 1M packets whose samples LE 2M skips, at most: one takes 80 symbols or more, 320 samples
 * at 4 MS/s (the only rate with LE 2M).
 */
#define CLAIMS(n) ((n) / 256U + 2U)

/* A configured access address as the search uses it. */
struct pat {
	uint32_t aa;
	uint32_t crc_init;
	/* Its ones, zeros, ones - zeros, and 1024 - (ones - zeros)^2 (32^2 / 32 times the
	 * variance of its +-1 pattern). */
	int32_t n1, n0, psum;
	int64_t varp;
	/* The coarse step's bit errors at most. */
	uint32_t gate;
};

/* One PHY's view of the burst: the symbol sums per sampling phase. */
struct pass {
	const int16_t *s[4];
	uint32_t k[4];
	uint32_t sps;
	uint32_t pre;
	uint32_t sym_rate;
	enum dec_ble_phy phy;
};

/* Samples [from, to) of an LE 1M packet: LE 2M looks for nothing there. */
struct claim {
	int32_t from, to;
};

struct ctx {
	const struct burst *b;
	const struct dec_ble_cfg *cfg;
	struct pat pat[DEC_BLE_AA_MAX];
	unsigned int npat;
	/* The channel's centre, MHz, for le_dewhiten(). */
	unsigned int mhz;
	/* n binary angles (the last one 0), n symbol sums, the claims. */
	int16_t *d;
	int16_t *sums;
	struct claim *claims;
	uint32_t nclaims, claims_max;
	dec_ble_emit emit;
	void *user;
	int count;
};

/* A position the fine step accepted: phase, symbol, address, bit errors, correlation (Q14). */
struct match {
	uint32_t p, k;
	const struct pat *pat;
	uint32_t errors;
	int32_t r;
};

/* In the coarse step's loop: inline at -Os too. */
static inline __attribute__((always_inline)) uint32_t popcount32(uint32_t value)
{
	value = value - ((value >> 1) & 0x55555555U);
	value = (value & 0x33333333U) + ((value >> 2) & 0x33333333U);
	value = (value + (value >> 4)) & 0x0F0F0F0FU;
	return (value * 0x01010101U) >> 24;
}

/* CRCInit as the CONNECT_IND carries it to the start state of btle_crcgen_lut(): bit reversed. */
static uint32_t rev24(uint32_t value)
{
	uint32_t reversed = 0;

	for (unsigned int i = 0; i < 24U; i++) {
		reversed |= ((value >> i) & 1U) << (23U - i);
	}
	return reversed;
}

static uint32_t isqrt64(uint64_t value)
{
	uint64_t root = 0, bit = 1ULL << 62;

	while (bit > value) {
		bit >>= 2;
	}
	while (bit != 0U) {
		if (value >= root + bit) {
			value -= root + bit;
			root = (root >> 1) + bit;
		} else {
			root >>= 1;
		}
		bit >>= 2;
	}
	return (uint32_t)root;
}

int dec_ble_rf_channel(uint64_t freq_hz)
{
	int64_t shifted_hz, channel, dev;

	if (freq_hz > (uint64_t)INT64_MAX / 2U) {
		return -1;
	}
	shifted_hz = (int64_t)freq_hz - RF_BASE_HZ + RF_STEP_HZ / 2;
	if (shifted_hz < 0) {
		return -1;
	}
	channel = shifted_hz / RF_STEP_HZ;
	dev = shifted_hz - channel * RF_STEP_HZ - RF_STEP_HZ / 2;
	if (channel >= RF_COUNT || dev <= -RF_TOL_HZ || dev >= RF_TOL_HZ) {
		return -1;
	}
	return (int)channel;
}

size_t dec_ble_scratch(uint32_t sample_count)
{
	/* Alignment, the claims, the angles and the symbol sums. */
	return 4U + (size_t)CLAIMS(sample_count) * sizeof(struct claim) +
	       2U * (size_t)sample_count * sizeof(int16_t);
}

static unsigned int patterns(const struct dec_ble_cfg *cfg, struct pat *pats_out)
{
	unsigned int pat_count = 0;

	for (unsigned int i = 0; i < cfg->aa_count; i++) {
		int32_t ones = (int32_t)popcount32(cfg->aa[i].aa);
		int32_t psum = 2 * ones - 32;

		/* A constant pattern correlates with nothing. */
		if (ones == 0 || ones == 32) {
			continue;
		}
		pats_out[pat_count].aa = cfg->aa[i].aa;
		pats_out[pat_count].crc_init = cfg->aa[i].crc_init & 0xFFFFFFU;
		pats_out[pat_count].n1 = ones;
		pats_out[pat_count].n0 = 32 - ones;
		pats_out[pat_count].psum = psum;
		pats_out[pat_count].varp = 1024 - psum * psum;
		pats_out[pat_count].gate =
			cfg->max_errors + GATE_SLACK + (uint32_t)(psum < 0 ? -psum : psum) / 8U;
		pat_count++;
	}
	return pat_count;
}

/*
 * The phase step from every sample to the next: one dec_step() a sample. Not inlined: inside
 * dec_ble_run() the S3 ran out of registers for dec_angle() (spills in the loop), and the burst's
 * length in a local, which a store to angles_out could otherwise change, gives a counted loop.
 */
static __attribute__((noinline)) void angles(const struct burst *burst, int16_t *angles_out)
{
	const int16_t *iq_pairs = burst->iq;
	const uint32_t sample_count = burst->n;

	for (uint32_t i = 0; i + 1U < sample_count; i++, iq_pairs += 2) {
		/* +pi (32768) wraps to -pi: the same angle. */
		angles_out[i] =
			(int16_t)dec_step(iq_pairs[0], iq_pairs[1], iq_pairs[2], iq_pairs[3]);
	}
	angles_out[sample_count - 1U] = 0;
}

/*
 * ble_pcap.py's symbol_sums() and phase split: the angles summed over a symbol (sps of them)
 * from every sample on, divided by sps (rounded, to stay within int16), the sums of the
 * samples p, p + sps, p + 2 sps, ... in a row for phase p. Phase by phase, each sum from its
 * own sps angles: a running sum over all phases at once took the S3 20 instructions a sample at
 * 2 samples a symbol, this 8.
 */
static void symbol_sums(struct ctx *ctx, struct pass *pass)
{
	const uint32_t sps = pass->sps;
	const uint32_t total = ctx->b->n - sps;
	const uint32_t stride = (total + sps - 1U) / sps;
	int16_t *const sums = ctx->sums;

	for (uint32_t phase = 0; phase < sps; phase++) {
		const uint32_t symbol_count = total > phase ? (total - phase + sps - 1U) / sps : 0U;
		const int16_t *angle_at = ctx->d + phase;
		int16_t *sums_out = sums + phase * stride;

		pass->s[phase] = sums_out;
		pass->k[phase] = symbol_count;
		if (sps == 2U) {
			for (uint32_t k = 0; k < symbol_count; k++, angle_at += 2) {
				sums_out[k] = (int16_t)((angle_at[0] + angle_at[1] + 1) >> 1);
			}
		} else {
			for (uint32_t k = 0; k < symbol_count; k++, angle_at += 4) {
				sums_out[k] = (int16_t)((angle_at[0] + angle_at[1] + angle_at[2] +
							 angle_at[3] + 2) >>
							2);
			}
		}
	}
}

/*
 * find_aa() at one position: the normalised correlation (Q14) of the 32 soft symbols from @p
 * symbols with the address's +-1 pattern, and the bit errors against the window's own midpoint (the
 * middle between the mean of the symbols where the address has ones and that where it has zeros),
 * returned. A flat window matches nothing.
 */
static uint32_t exact(const int16_t *symbols, const struct pat *pat, int32_t *corr_out)
{
	int32_t sum = 0, ones_sum = 0, zeros_sum, num, den;
	int64_t square_sum = 0, cross, var;
	uint32_t errors = 0, i;

	for (i = 0; i < AA_SYMS; i++) {
		int32_t symbol = symbols[i];

		sum += symbol;
		square_sum += (int64_t)symbol * symbol;
		if (((pat->aa >> i) & 1U) != 0U) {
			ones_sum += symbol;
		}
	}
	var = 32 * square_sum - (int64_t)sum * sum;
	if (var <= 0) {
		*corr_out = 0;
		return AA_SYMS;
	}
	zeros_sum = sum - ones_sum;
	cross = 32 * (int64_t)(ones_sum - zeros_sum) - (int64_t)pat->psum * sum;
	*corr_out =
		(int32_t)(cross * 16384 / (int64_t)isqrt64((uint64_t)var * (uint64_t)pat->varp));
	num = ones_sum * pat->n0 + zeros_sum * pat->n1;
	den = 2 * pat->n1 * pat->n0;
	for (i = 0; i < AA_SYMS; i++) {
		errors += (uint32_t)(symbols[i] * den > num) ^ ((pat->aa >> i) & 1U);
	}
	return errors;
}

/*
 * The fine step from sample position @p start_pos (phase start_pos % sps, symbol
 * start_pos / sps) to one symbol past the first position that matches; positions up to
 * @p done were looked at before. True with the best match in @p best.
 */
static bool fine(const struct ctx *ctx, const struct pass *pass, int32_t start_pos, uint32_t k0min,
		 int32_t *done, struct match *best)
{
	const int32_t sps = (int32_t)pass->sps;
	int32_t pos = start_pos > *done ? start_pos : *done + 1;
	int32_t xend = start_pos + sps - 1;
	bool found = false;

	for (; pos <= xend; pos++) {
		uint32_t phase = (uint32_t)pos % pass->sps, k = (uint32_t)pos / pass->sps;

		*done = pos;
		if (k < k0min || pass->k[phase] < MIN_SYMS || k > pass->k[phase] - MIN_SYMS) {
			continue;
		}
		for (unsigned int j = 0; j < ctx->npat; j++) {
			int32_t corr;
			uint32_t bit_errors = exact(pass->s[phase] + k, &ctx->pat[j], &corr);

			if (bit_errors > ctx->cfg->max_errors) {
				continue;
			}
			if (!found) {
				xend = pos + sps - 1;
			}
			if (!found || bit_errors < best->errors ||
			    (bit_errors == best->errors && corr > best->r)) {
				best->p = phase;
				best->k = k;
				best->pat = &ctx->pat[j];
				best->errors = bit_errors;
				best->r = corr;
				found = true;
			}
		}
	}
	return found;
}

/*
 * @p nbytes bytes of the symbols from @p symbols, a one where a symbol lies above the level
 * num / den, the first symbol on air in each byte's bit 7 (as le_dewhiten() takes them).
 */
static void slice(const int16_t *symbols, int32_t num, int32_t den, uint8_t *out, uint32_t nbytes)
{
	for (uint32_t i = 0; i < nbytes; i++, symbols += 8) {
		uint32_t byte_value = 0;

		for (uint32_t j = 0; j < 8U; j++) {
			byte_value = (byte_value << 1) | (uint32_t)(symbols[j] * den > num);
		}
		out[i] = (uint8_t)byte_value;
	}
}

/* Mean I^2 + Q^2 over samples [from, to) of the burst. */
static float power(const struct burst *burst, int32_t from, int32_t to_sample)
{
	uint64_t acc = 0;

	if (from < 0) {
		from = 0;
	}
	if (to_sample > (int32_t)burst->n) {
		to_sample = (int32_t)burst->n;
	}
	if (to_sample <= from) {
		return 0.0f;
	}
	for (int32_t i = from; i < to_sample; i++) {
		int32_t i_value = burst->iq[2 * i], q_value = burst->iq[2 * i + 1];

		acc += (uint32_t)(i_value * i_value) + (uint32_t)(q_value * q_value);
	}
	return (float)acc / (float)(to_sample - from);
}

static uint32_t le_get(const uint8_t *bytes_in, unsigned int bytes)
{
	uint32_t value = 0;

	for (unsigned int i = 0; i < bytes; i++) {
		value |= (uint32_t)bytes_in[i] << (8U * i);
	}
	return value;
}

/*
 * The packet whose access address the fine step found: sliced at the mean of the preamble's
 * last LEVEL_SYMS symbols (at the window's midpoint without room for them), the header
 * dewhitened for the length, then all of it; the CRC checked, the packet emitted unless its
 * CRC failed and bad ones are not kept. Returns the symbol the search goes on from: after the
 * packet, or after the address when the CRC failed (its length is not to be trusted) or the
 * burst ends before the packet does (ble_pcap.py's decode()).
 */
static uint32_t decode(struct ctx *ctx, const struct pass *pass, const struct match *match)
{
	const struct pat *pat = match->pat;
	const int16_t *symbols = pass->s[match->p] + match->k;
	const uint32_t avail = pass->k[match->p] - match->k;
	const uint32_t sps = pass->sps;
	struct dec_ble_pkt pkt;
	int32_t num = 0, den, aa_pos, end;
	uint32_t received_aa = 0, len, nbytes, i;
	uint8_t hdr[2];
	bool trusted;

	if (match->k >= LEVEL_SYMS) {
		for (i = 1; i <= LEVEL_SYMS; i++) {
			num += symbols[-(int32_t)i];
		}
		den = (int32_t)LEVEL_SYMS;
	} else {
		int32_t ones_sum = 0, zeros_sum = 0;

		for (i = 0; i < AA_SYMS; i++) {
			if (((pat->aa >> i) & 1U) != 0U) {
				ones_sum += symbols[i];
			} else {
				zeros_sum += symbols[i];
			}
		}
		num = ones_sum * pat->n0 + zeros_sum * pat->n1;
		den = 2 * pat->n1 * pat->n0;
	}
	for (i = 0; i < AA_SYMS; i++) {
		received_aa |= (uint32_t)(symbols[i] * den > num) << i;
	}
	slice(symbols + AA_SYMS, num, den, hdr, 2U);
	le_dewhiten(hdr, 2U, ctx->mhz);
	len = hdr[1];
	nbytes = 2U + len + 3U;
	if (AA_SYMS + 8U * nbytes > avail) {
		return match->k + AA_SYMS;
	}

	memset(&pkt, 0, sizeof(pkt));
	pkt.phy = pass->phy;
	pkt.aa = pat->aa;
	pkt.aa_errors = (uint8_t)popcount32(received_aa ^ pat->aa);
	for (i = 0; i < 4U; i++) {
		pkt.air[i] = (uint8_t)(pat->aa >> (8U * i));
	}
	slice(symbols + AA_SYMS, num, den, pkt.air + 4, nbytes);
	le_dewhiten(pkt.air + 4, nbytes, ctx->mhz);
	pkt.len = (uint16_t)(4U + nbytes);
	pkt.crc_checked = pat->crc_init != 0U;
	if (pkt.crc_checked) {
		pkt.crc_ok = btle_crcgen_lut(rev24(pat->crc_init), pkt.air + 4, (int)(2U + len)) ==
			     le_get(pkt.air + 6U + len, 3U);
	}
	aa_pos = (int32_t)(match->p + match->k * sps);
	pkt.start = aa_pos - (int32_t)(pass->pre * sps);
	end = aa_pos + (int32_t)((AA_SYMS + 8U * nbytes) * sps);
	/* The level is a mean angle a sample: times sps a symbol. */
	pkt.offset_hz = (int32_t)lrintf(
		dec_angle_hz((float)num / (float)den * (float)sps, (float)pass->sym_rate));
	pkt.power = power(ctx->b, pkt.start, end);
	if (pat->aa == DEC_BLE_ADV_AA && pkt.crc_ok && (pkt.air[4] & 0x0FU) == PDU_CONNECT_IND &&
	    len >= CONNECT_LEN) {
		pkt.conn_aa = le_get(pkt.air + AIR_CONN_AA, 4U);
		pkt.conn_crc_init = le_get(pkt.air + AIR_CONN_CRC, 3U);
	}

	trusted = !pkt.crc_checked || pkt.crc_ok;
	if (trusted && pass->phy == DEC_BLE_PHY_1M && ctx->nclaims < ctx->claims_max) {
		ctx->claims[ctx->nclaims].from = pkt.start;
		ctx->claims[ctx->nclaims].to = end;
		ctx->nclaims++;
	}
	if (trusted || ctx->cfg->keep_bad) {
		ctx->count++;
		if (ctx->emit != NULL) {
			ctx->emit(&pkt, ctx->user);
		}
	}
	return trusted ? match->k + AA_SYMS + 8U * nbytes : match->k + AA_SYMS;
}

/*
 * The coarse step of one sampling phase, resumable: the next symbol to push, the first push
 * that completes a window to test, the end (an address from symbol K - 72 on leaves no room
 * for a packet, so pushes stop at K - 41), the last 32 decisions (the newest in bit 31: the
 * address's bit 0, first on air, in bit 0), the sum of the 32 symbols from the next one on,
 * and the pending hit: the sample position of its window's first symbol, -1 for none.
 */
struct coarse {
	const int16_t *s;
	uint32_t p;
	uint32_t k, ktest, kend;
	uint32_t reg;
	int32_t fsum;
	int32_t hit;
};

static void coarse_start(struct coarse *coarse, const struct pass *pass, uint32_t phase,
			 uint32_t first_symbol)
{
	const uint32_t symbol_count = pass->k[phase];

	coarse->s = pass->s[phase];
	coarse->p = phase;
	coarse->k = first_symbol;
	coarse->ktest = first_symbol + AA_SYMS - 1U;
	coarse->kend = symbol_count >= MIN_SYMS ? symbol_count - (MIN_SYMS - AA_SYMS) : 0U;
	coarse->reg = 0;
	coarse->fsum = 0;
	coarse->hit = -1;
	if (first_symbol < coarse->kend) {
		for (uint32_t i = 0; i < AA_SYMS; i++) {
			coarse->fsum += coarse->s[first_symbol + i];
		}
	}
}

/* One symbol into the decisions: above the mean of the 32 from it on, or not. */
#define COARSE_PUSH()                                                                              \
	do {                                                                                       \
		int32_t v_ = sums[k];                                                              \
                                                                                                   \
		reg = (reg >> 1) | ((uint32_t)(32 * v_ > fsum) << 31);                             \
		fsum += sums[k + AA_SYMS] - v_;                                                    \
		k++;                                                                               \
	} while (0)

/* Whether one of the context's addresses is within its gate of the decisions @p reg. */
static inline __attribute__((always_inline)) bool any_address_within_gate(const struct ctx *ctx,
									   uint32_t reg)
{
	for (unsigned int j = 0; j < ctx->npat; j++) {
		if (popcount32(reg ^ ctx->pat[j].aa) <= ctx->pat[j].gate) {
			return true;
		}
	}
	return false;
}

/* The phase's next hit: the next window within an address's gate (coarse->hit, -1 at the end). */
static void coarse_next(struct coarse *coarse, const struct ctx *ctx, uint32_t sps)
{
	const int16_t *sums = coarse->s;
	const uint32_t kend = coarse->kend;
	uint32_t k = coarse->k, reg = coarse->reg;
	int32_t fsum = coarse->fsum;

	coarse->hit = -1;
	while (k < kend && k < coarse->ktest) {
		COARSE_PUSH();
	}
	if (ctx->npat == 1U) {
		const uint32_t access_address = ctx->pat[0].aa, gate = ctx->pat[0].gate;

		while (k < kend) {
			COARSE_PUSH();
			if (popcount32(reg ^ access_address) <= gate) {
				coarse->hit = (int32_t)(coarse->p + (k - AA_SYMS) * sps);
				break;
			}
		}
	} else {
		while (k < kend && coarse->hit < 0) {
			COARSE_PUSH();
			if (any_address_within_gate(ctx, reg)) {
				coarse->hit = (int32_t)(coarse->p + (k - AA_SYMS) * sps);
			}
		}
	}
	coarse->k = k;
	coarse->reg = reg;
	coarse->fsum = fsum;
}

/* Every scanned phase from symbol @p first_symbol on, each to its first hit. */
static void coarse_restart(struct coarse *coarse_phases, uint32_t phase_count, uint32_t step,
			   const struct ctx *ctx, const struct pass *pass, uint32_t first_symbol)
{
	for (uint32_t i = 0; i < phase_count; i++) {
		coarse_start(&coarse_phases[i], pass, i * step, first_symbol);
		coarse_next(&coarse_phases[i], ctx, pass->sps);
	}
}

/*
 * Every packet of one PHY, in time order (see the top of the file): the phases' coarse hits
 * merged in sample order, the fine step at each. At 4 samples a symbol the coarse step scans
 * every other phase (a symbol sum one sample off the eye's centre still decides right) and the
 * fine step starts a sample before the hit.
 */
static void scan(struct ctx *ctx, const struct pass *pass)
{
	const uint32_t step = pass->sps == 4U ? 2U : 1U, phase_count = pass->sps / step;
	struct coarse coarse_phases[4];
	struct match match = {0};
	uint32_t k0min = 0, claim_index = 0;
	int32_t done = -1;

	coarse_restart(coarse_phases, phase_count, step, ctx, pass, 0U);
	for (;;) {
		uint32_t first = phase_count;
		int32_t hit_pos;

		for (uint32_t i = 0; i < phase_count; i++) {
			if (coarse_phases[i].hit >= 0 &&
			    (first == phase_count ||
			     coarse_phases[i].hit < coarse_phases[first].hit)) {
				first = i;
			}
		}
		if (first == phase_count) {
			break;
		}
		hit_pos = coarse_phases[first].hit;
		if (pass->phy == DEC_BLE_PHY_2M) {
			while (claim_index < ctx->nclaims &&
			       ctx->claims[claim_index].to <= hit_pos) {
				claim_index++;
			}
			if (claim_index < ctx->nclaims &&
			    ctx->claims[claim_index].from <= hit_pos) {
				k0min = ((uint32_t)ctx->claims[claim_index].to + pass->sps - 1U) /
					pass->sps;
				coarse_restart(coarse_phases, phase_count, step, ctx, pass, k0min);
				continue;
			}
		}
		hit_pos -= (int32_t)(step - 1U);
		if (fine(ctx, pass, hit_pos > 0 ? hit_pos : 0, k0min, &done, &match)) {
			k0min = decode(ctx, pass, &match);
			coarse_restart(coarse_phases, phase_count, step, ctx, pass, k0min);
			continue;
		}
		coarse_next(&coarse_phases[first], ctx, pass->sps);
	}
}

int dec_ble_run(const struct burst *burst, const struct dec_ble_cfg *cfg, void *scratch,
		size_t scratch_len, dec_ble_emit emit, void *user)
{
	struct ctx ctx;
	struct pass pass;
	int rf_channel;

	if (burst == NULL || cfg == NULL) {
		return -EINVAL;
	}
	if (burst->rate_hz != 4000000U && burst->rate_hz != 2000000U) {
		return -ENOTSUP;
	}
	if (cfg->aa_count > DEC_BLE_AA_MAX || cfg->max_errors > 2U || burst->n > N_MAX ||
	    (burst->n != 0U && burst->iq == NULL)) {
		return -EINVAL;
	}
	/* Dewhitening needs the channel: a frequency off the grid is the caller's mistake. */
	rf_channel = dec_ble_rf_channel(burst->freq_hz);
	if (rf_channel < 0) {
		return -EINVAL;
	}
	if (scratch == NULL || scratch_len < dec_ble_scratch(burst->n)) {
		return -ENOMEM;
	}

	memset(&ctx, 0, sizeof(ctx));
	ctx.b = burst;
	ctx.cfg = cfg;
	ctx.emit = emit;
	ctx.user = user;
	ctx.mhz = 2402U + 2U * (unsigned int)rf_channel;
	ctx.npat = patterns(cfg, ctx.pat);
	/* Not even the shortest packet at 2 samples a symbol. */
	if (ctx.npat == 0U || burst->n < 2U * MIN_SYMS) {
		return 0;
	}
	ctx.claims = (struct claim *)(((uintptr_t)scratch + 3U) & ~(uintptr_t)3U);
	ctx.claims_max = CLAIMS(burst->n);
	ctx.d = (int16_t *)(ctx.claims + ctx.claims_max);
	ctx.sums = ctx.d + burst->n;
	angles(burst, ctx.d);

	if (!cfg->skip_1m) {
		pass.sps = burst->rate_hz / SYM_RATE_1M;
		pass.pre = PRE_1M;
		pass.sym_rate = SYM_RATE_1M;
		pass.phy = DEC_BLE_PHY_1M;
		symbol_sums(&ctx, &pass);
		scan(&ctx, &pass);
	}

	if (cfg->phy_2m && burst->rate_hz == 4000000U) {
		pass.sps = 2U;
		pass.pre = PRE_2M;
		pass.sym_rate = SYM_RATE_2M;
		pass.phy = DEC_BLE_PHY_2M;
		symbol_sums(&ctx, &pass);
		scan(&ctx, &pass);
	}
	return ctx.count;
}
