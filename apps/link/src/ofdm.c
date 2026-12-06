/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * OFDM physical layer, see ofdm.h. Transmit: subcarriers into the FFT buffer,
 * an unscaled radix-2 inverse FFT, the cyclic prefix and the body out as DAC
 * words. Receive, straight from the capture words: DC from every 4th sample,
 * a Schmidl-Cox search as exact integer sliding sums, the carrier offset from
 * its phase, then per symbol a derotation by table, a forward FFT and per
 * subcarrier one complex multiply by the equalizer the pilots set up. A
 * common phase per symbol, measured against its own decisions, follows the
 * residual offset across the frame.
 */

#include <math.h>
#include <string.h>

#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_tx.h>
#include <esp_sdr/esp_sdr_xtensa.h>

#include "ofdm.h"

#include <esp_sdr/esp_sdr_place.h>

/* Placed by category (esp_sdr_place.h), never inlined into a caller placed elsewhere. */
#if defined(__ZEPHYR__)
#include <zephyr/kernel.h>
#define OFDM_HOT(cat, fn) ESP_SDR_CODE(cat, fn) __attribute__((noinline))
#else
#define OFDM_HOT(cat, fn)
#endif

/* Input scale of the 16-bit receive FFT (ofdm_init(), take_slot()). */
#define FFT16_GAIN 32.0f

#define PREAMBLE_SEED 0x5a17e4a1U
#define PILOT_SEED    0xc39a2b7fU
/* Least preamble metric for a detection. */
#define METRIC_MIN 0.3f
/* Plateau edge: the earliest start whose metric is within this of the best. */
#define PLATEAU 0.9f

uint32_t (*ofdm_clock)(void);

static inline uint32_t clk(void)
{
	return ofdm_clock ? ofdm_clock() : 0U;
}

static float pn_sign(uint32_t seed, unsigned int k)
{
	uint32_t state = seed + k * 2654435761U;

	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return (state & 1U) ? 1.0f : -1.0f;
}

void ofdm_test_bits(uint8_t *bits, size_t nbits, uint32_t seed)
{
	uint32_t state = seed | 1U;

	for (size_t i = 0; i < (nbits + 7U) / 8U; i++) {
		state ^= state << 13;
		state ^= state >> 17;
		state ^= state << 5;
		bits[i] = (uint8_t)state;
	}
}

static inline unsigned int get_bit(const uint8_t *bits, size_t i)
{
	return (bits[i >> 3] >> (7U - (i & 7U))) & 1U;
}

/*
 * Square QAM, Gray coded per axis (I bits high), unit average energy: k
 * levels per axis at (2 l - (k - 1)) s. BPSK is +-1 on I alone.
 */
static const struct cons {
	uint8_t k, q;
	float s, inv2s, off;
} cons[OFDM_MODS] = {
	[OFDM_BPSK] = {2, 1, 1.0f, 0.5f, 0.5f},
	[OFDM_QPSK] = {2, 1, 0.70710678f, 0.70710678f, 0.5f},
	[OFDM_16QAM] = {4, 2, 0.31622777f, 1.58113883f, 1.5f},
	[OFDM_64QAM] = {8, 3, 0.15430335f, 3.24037035f, 3.5f},
};

/* Gray code to level index. */
static const uint8_t gray_dec[8] = {0, 1, 3, 2, 7, 6, 4, 5};

static inline struct ofdm_cf map_point(enum ofdm_mod mod, unsigned int value)
{
	const struct cons *k = &cons[mod];

	if (mod == OFDM_BPSK) {
		return (struct ofdm_cf){value ? 1.0f : -1.0f, 0.0f};
	}
	return (struct ofdm_cf){(float)(2 * gray_dec[value >> k->q] - (k->k - 1)) * k->s,
				(float)(2 * gray_dec[value & (k->k - 1U)] - (k->k - 1)) * k->s};
}

/* Nearest level on one axis: its Gray code, and the level through @p level_out. */
static inline unsigned int slice_axis(const struct cons *k, float coord, float *level_out)
{
	float scaled = coord * k->inv2s + k->off + 0.5f;
	int level = scaled < 0.0f ? 0 : (int)scaled;

	level = level > k->k - 1 ? k->k - 1 : level;
	*level_out = (float)(2 * level - (k->k - 1)) * k->s;
	return (unsigned int)(level ^ (level >> 1));
}

/* The bits of the nearest point to @p point, and that point through @p nearest. */
static inline unsigned int decide(enum ofdm_mod mod, struct ofdm_cf point, struct ofdm_cf *nearest)
{
	const struct cons *k = &cons[mod];
	unsigned int gray_i, gray_q;

	if (mod == OFDM_BPSK) {
		nearest->re = point.re > 0.0f ? 1.0f : -1.0f;
		nearest->im = 0.0f;
		return point.re > 0.0f;
	}
	gray_i = slice_axis(k, point.re, &nearest->re);
	gray_q = slice_axis(k, point.im, &nearest->im);
	return (gray_i << k->q) | gray_q;
}

/* Frequency index of subcarrier a: -floor(c/2) .. -1, 1 .. ceil(c/2). */
static inline int sub_freq(unsigned int channels, unsigned int subcarrier)
{
	int freq = (int)subcarrier - (int)(channels / 2U);

	return freq >= 0 ? freq + 1 : freq;
}

/*
 * The FFT size for @p cfg, 0 if the bandwidth cannot be met. The size is the power of
 * two nearest (in octaves) to the one that spaces the subcarriers over the bandwidth.
 */
static unsigned int fft_size_for(const struct ofdm_cfg *cfg, unsigned int *log2_size)
{
	unsigned int channels = cfg->channels, nfft = OFDM_NFFT_MIN, log2n = 4;
	float ideal = (float)cfg->sample_rate_hz * (float)channels / (float)cfg->bandwidth_hz;

	while (nfft < OFDM_NFFT_MAX && (float)nfft * 1.41421356f < ideal) {
		nfft <<= 1;
		log2n++;
	}
	/* Clamped at either end: the bandwidth would be off by more than an octave's half. */
	if ((float)nfft * 1.41421356f < ideal || (float)nfft > ideal * 1.41421356f) {
		return 0;
	}
	/* Leave a quarter of the band free around Nyquist (aliases of the DAC images). */
	if (channels > nfft * 3U / 4U || channels > OFDM_CH_MAX || nfft / cfg->cp_div == 0U) {
		return 0;
	}
	*log2_size = log2n;
	return nfft;
}

/* Symbols per frame: the configured count, or as many as max_samples holds (0: too few). */
static unsigned int symbol_count(const struct ofdm_ctx *ctx, const struct ofdm_cfg *cfg)
{
	if (cfg->symbols != 0U) {
		return cfg->symbols;
	}
	if (cfg->max_samples < (2U + cfg->pilots) * ctx->slot) {
		return 0;
	}
	return (unsigned int)(cfg->max_samples / ctx->slot) - 1U - cfg->pilots;
}

/* Header, payload and mid pilot positions for @p symbols; false if the frame does not fit. */
static bool payload_layout(struct ofdm_ctx *ctx, const struct ofdm_cfg *cfg, unsigned int symbols)
{
	unsigned int channels = cfg->channels;

	ctx->nhdr = (cfg->hdr_bits + channels - 1U) / channels;
	if (symbols <= ctx->nhdr + (cfg->mid_pilot ? 3U : 0U)) {
		return false;
	}
	ctx->ndata = symbols - ctx->nhdr - (cfg->mid_pilot ? 1U : 0U);
	ctx->mid = ctx->ndata;
	if (!cfg->mid_pilot) {
		return true;
	}
	/* Near the middle, the second half starting a byte at any modulation. */
	for (unsigned int half = ctx->ndata / 2U; half > 0U; half--) {
		if ((half * channels) % 8U == 0U) {
			ctx->mid = half;
			break;
		}
	}
	return ctx->mid != ctx->ndata;
}

/* Bit reversal, subcarrier bins and the twiddle tables of the FFT. */
static void fft_tables_init(struct ofdm_ctx *ctx, const struct ofdm_cfg *cfg)
{
	unsigned int channels = cfg->channels, nfft = ctx->nfft, log2n = ctx->log2n;

	for (unsigned int i = 0; i < nfft; i++) {
		unsigned int reversed = 0;

		for (unsigned int bit = 0; bit < log2n; bit++) {
			reversed |= ((i >> bit) & 1U) << (log2n - 1U - bit);
		}
		ctx->rev[i] = (uint16_t)reversed;
	}
	for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
		int freq = sub_freq(channels, subcarrier);
		unsigned int rx_bin =
			(unsigned int)(freq < 0 ? freq + (int)(nfft / cfg->rx_div) : freq);

		ctx->bin[subcarrier] = (uint16_t)(freq < 0 ? freq + (int)nfft : freq);
		/* Bit reversal over fewer bits: the top one of a smaller index is zero. */
		ctx->binr[subcarrier] = (uint16_t)(ctx->rev[rx_bin] >> (cfg->rx_div - 1U));
	}
	/* esp-dsp radix-2 table: cos, sin of tau i / nfft for i < nfft / 2, bit reversed. */
	for (unsigned int i = 0; i < nfft / 2U; i++) {
		unsigned int reversed = ctx->rev[i] >> 1;
		float angle = ESP_SDR_TAU_F * (float)reversed / (float)nfft;

		ctx->w[2U * i] = cosf(angle);
		ctx->w[2U * i + 1U] = sinf(angle);
		ctx->w16[2U * i] = (int16_t)lrintf(32767.0f * ctx->w[2U * i]);
		ctx->w16[2U * i + 1U] = (int16_t)lrintf(32767.0f * ctx->w[2U * i + 1U]);
	}
}

int ofdm_init(struct ofdm_ctx *ctx, const struct ofdm_cfg *cfg)
{
	unsigned int channels = cfg->channels, pilots = cfg->pilots, log2n = 4, nfft, symbols;

	if (cfg->sample_rate_hz == 0U || cfg->bandwidth_hz == 0U || channels < 2U ||
	    cfg->cp_div < 4U || cfg->cp_div > OFDM_CP_DIV_MAX || pilots < 1U ||
	    pilots > OFDM_PILOTS_MAX || cfg->hdr_bits > OFDM_HDR_BITS_MAX) {
		return -1;
	}
	nfft = fft_size_for(cfg, &log2n);
	if (nfft == 0U) {
		return -1;
	}
	ctx->cfg = *cfg;
	ctx->nfft = nfft;
	ctx->log2n = log2n;
	ctx->cp = nfft / cfg->cp_div;
	ctx->slot = ctx->cp + nfft;
	ctx->spacing_hz = (float)cfg->sample_rate_hz / (float)nfft;
	ctx->bw_hz = ctx->spacing_hz * (float)channels;
	symbols = symbol_count(ctx, cfg);
	if (!payload_layout(ctx, cfg, symbols)) {
		return -1;
	}
	ctx->len = (1U + pilots + symbols) * ctx->slot;
	if (ctx->len > cfg->max_samples) {
		return -1;
	}
	/* At half the rate the subcarriers must still fit (three quarters of the band). */
	if ((cfg->rx_div != 1U && cfg->rx_div != 2U) ||
	    channels > (nfft / cfg->rx_div) * 3U / 4U || ctx->cp % cfg->rx_div != 0U ||
	    nfft / cfg->rx_div < OFDM_NFFT_MIN / 2U) {
		return -1;
	}
	ctx->rnfft = nfft / cfg->rx_div;
	ctx->rcp = ctx->cp / cfg->rx_div;
	ctx->rslot = ctx->rcp + ctx->rnfft;
	ctx->rlen = (1U + pilots + symbols) * ctx->rslot;

	fft_tables_init(ctx, cfg);
	ctx->fscale = (float)ctx->rnfft / FFT16_GAIN;
	/* The context may sit in RAM that is not cleared at boot. */
	ctx->sc_err = NULL;
	ctx->havg_n = 0;
	ctx->w0.e16_src = NULL;
	ctx->rx.dslot = 0.0f;
	ctx->veq[0].sar = 0;
	ctx->veq[1].sar = 0;
	return 0;
}

/*
 * Forward FFT of @p buf in place, unscaled: natural order in, bit reversed out
 * (read through ctx->rev / ctx->binr). The esp-dsp S3 kernel, or the same
 * algorithm in C (host, and the reference it is checked against).
 */
#ifndef OFDM_FFT16
#define OFDM_FFT16 1
#endif

#if defined(CONFIG_APP_OFDM_ESP_DSP)
extern int dsps_fft2r_fc32_aes3_(float *data, int N, float *w);
extern int dsps_fft2r_sc16_aes3_(int16_t *data, int N, int16_t *w);

/*
 * What the esp-dsp 16-bit kernel expects of its surroundings: it checks that the power of
 * two N is one and that its table (here ours, passed in) was initialised.
 */
uint8_t dsps_fft2r_sc16_initialized = 1;

/* Hidden: the kernel's call8 cannot take a dynamic symbol (multiapp's link extension). */
__attribute__((visibility("hidden"))) int dsp_is_power_of_two(int value)
{
	return value > 0 && (value & (value - 1)) == 0;
}

/*
 * The receive FFT in 16 bit: the input is scaled by FFT16_GAIN (10 bit samples, so 16 bit
 * after derotation with room to spare), every stage halves, so the output is X * G / N.
 * In place on the worker's buffer, bit reversed like the float one.
 * The vector registers are not part of the thread context: no other thread may run on
 * this CPU while they are live. Interrupts masked on this CPU for the 7 us (a scheduler
 * lock would take the global spinlock of an SMP kernel).
 */
static inline void fft16(const struct ofdm_ctx *ctx, int16_t *q, unsigned int size)
{
	unsigned int key = arch_irq_lock();

	esp_sdr_pie_enable();
	(void)dsps_fft2r_sc16_aes3_(q, (int)size, (int16_t *)ctx->w16);
	arch_irq_unlock(key);
}

static inline void fft(const struct ofdm_ctx *ctx, struct ofdm_cf *buf, unsigned int size)
{
	(void)dsps_fft2r_fc32_aes3_((float *)buf, (int)size, (float *)ctx->w);
}
#else
OFDM_HOT(SAMPLE, fft)
static void fft(const struct ofdm_ctx *ctx, struct ofdm_cf *buf, unsigned int size)
{
	float *data = (float *)buf;
	const float *twiddles = ctx->w;

	for (unsigned int half_span = size / 2U, group_count = 1; half_span > 0;
	     half_span >>= 1, group_count <<= 1) {
		unsigned int index_upper = 0;

		for (unsigned int j = 0; j < group_count; j++, index_upper += half_span) {
			float cos_w = twiddles[2U * j], sin_w = twiddles[2U * j + 1U];

			for (unsigned int i = 0; i < half_span; i++, index_upper++) {
				float *upper = &data[2U * index_upper];
				float *lower = &data[2U * (index_upper + half_span)];
				float rotated_re = cos_w * lower[0] + sin_w * lower[1];
				float rotated_im = cos_w * lower[1] - sin_w * lower[0];

				lower[0] = upper[0] - rotated_re;
				lower[1] = upper[1] - rotated_im;
				upper[0] += rotated_re;
				upper[1] += rotated_im;
			}
		}
	}
}
#endif

void ofdm_test_fft(struct ofdm_ctx *ctx)
{
	fft(ctx, ctx->w0.buf, ctx->nfft);
}

/*
 * One slot out of the FFT buffer: the inverse transform is the forward one of
 * the conjugate, conjugated again here (Q negated); the samples are read
 * through the bit reversal. Cyclic prefix first, scaled and clipped.
 */
OFDM_HOT(SAMPLE, emit)
static void emit(const struct ofdm_ctx *ctx, struct ofdm_txbuf *txbuf, float gain,
			  uint32_t *out)
{
	unsigned int nfft = ctx->nfft;
	uint32_t clipped = 0;

	for (unsigned int i = 0; i < ctx->slot; i++) {
		const struct ofdm_cf *point = &txbuf->buf[ctx->rev[(i + nfft - ctx->cp) & (nfft - 1U)]];
		float out_i = point->re * gain, out_q = -point->im * gain;
		/* Rounded inline: lrintf() is a library call (in flash on the target). */
		int int_i = (int)(out_i + (out_i >= 0.0f ? 0.5f : -0.5f));
		int int_q = (int)(out_q + (out_q >= 0.0f ? 0.5f : -0.5f));

		if (int_i > 511 || int_i < -511 || int_q > 511 || int_q < -511) {
			clipped++;
			int_i = int_i > 511 ? 511 : (int_i < -511 ? -511 : int_i);
			int_q = int_q > 511 ? 511 : (int_q < -511 ? -511 : int_q);
		}
		out[i] = esp_sdr_tx_word(int_i, int_q);
	}
	txbuf->clipped += clipped;
}

#if defined(CONFIG_APP_OFDM_ESP_DSP) && OFDM_FFT16
/*
 * The transmit side on the 16-bit kernel: subcarrier values scaled to S, the output (the
 * transform over nfft, so S / nfft per unit subcarrier) a power of two K times the DAC value,
 * K the biggest of 8, 4, 2, 1 that keeps the largest input (the preamble's sqrt(2) points
 * and a margin) inside 16 bit. Bits are read a byte at a time, the constellation through a
 * level table by the Gray coded value.
 */
struct bitrd {
	const uint8_t *p;
	uint32_t acc;
	unsigned int n;
};

static inline unsigned int rd_bits(struct bitrd *reader, unsigned int bit_count)
{
	while (reader->n < bit_count) {
		reader->acc = (reader->acc << 8) | *reader->p++;
		reader->n += 8U;
	}
	reader->n -= bit_count;
	return (reader->acc >> reader->n) & ((1U << bit_count) - 1U);
}

/*
 * Samples n0 .. n0 + cnt - 1 (natural order, read through the bit reversal) of the 16-bit
 * FFT output as DAC words: a constant shift (rounded), clipped to +-511, Q negated.
 */
static inline __attribute__((always_inline)) uint32_t emit_run(const uint32_t *__restrict q32,
							       const uint16_t *__restrict rev,
							       unsigned int first, unsigned int cnt,
							       const int sh,
							       uint32_t *__restrict out)
{
	const int rnd = 1 << (sh - 1);
	uint32_t clipped = 0;

	for (unsigned int i = 0; i < cnt; i++) {
		uint32_t word = q32[rev[first + i]];
		int level_i = ((int)(int16_t)word + rnd) >> sh;
		int level_q = (rnd - (int)(int16_t)(word >> 16)) >> sh;
		int clip_i = level_i > 511 ? 511 : (level_i < -511 ? -511 : level_i);
		int clip_q = level_q > 511 ? 511 : (level_q < -511 ? -511 : level_q);

		clipped += (uint32_t)((clip_i != level_i) | (clip_q != level_q));
		out[i] = esp_sdr_tx_word((int16_t)clip_i, (int16_t)clip_q);
	}
	return clipped;
}

/*
 * One slot out of the 16-bit FFT buffer, prefix first: its clipped samples. A loop per
 * shift (the shift a constant: no shift register set per sample) and from flash (internal
 * RAM is short; the loop stays in the cache).
 */
ESP_SDR_CODE(SAMPLE, emit16)
static __attribute__((noinline)) uint32_t emit16(const struct ofdm_ctx *ctx, const int16_t *q,
						 unsigned int shift, uint32_t *out)
{
	const uint32_t *q32 = (const uint32_t *)q;
	const uint16_t *rev = ctx->rev;
	unsigned int nfft = ctx->nfft, prefix_len = ctx->cp;

	switch (shift) {
	case 1:
		return emit_run(q32, rev, nfft - prefix_len, prefix_len, 1, out) +
		       emit_run(q32, rev, 0, nfft, 1, &out[prefix_len]);
	case 2:
		return emit_run(q32, rev, nfft - prefix_len, prefix_len, 2, out) +
		       emit_run(q32, rev, 0, nfft, 2, &out[prefix_len]);
	default:
		return emit_run(q32, rev, nfft - prefix_len, prefix_len, 3, out) +
		       emit_run(q32, rev, 0, nfft, 3, &out[prefix_len]);
	}
}

/*
 * One frame's symbols. A shared build (the work buffer given to ofdm_tx_share()) hands its
 * slots out to helpers on other CPUs (ofdm_tx_help()): word holds the build's generation (high
 * 16 bits) and the next slot (low 16), claimed by compare and swap, so a slot always belongs to
 * the build it was claimed from; that build waits for all its slots before it returns, and
 * the next one closes the word before it changes the fields.
 */
struct txjob {
	const struct ofdm_ctx *ctx;
	enum ofdm_mod mod;
	const uint8_t *hdr, *bits;
	uint32_t *out;
	unsigned int shift, nslots, h0, d0, mp;
	int16_t one, root2, lv[8];
	uint32_t word, done, clipped;
};

static struct txjob shared_job;
static struct ofdm_txbuf *shared_tb;
/* The last build the helper helped. */
static uint32_t help_gen;

/* Slot s of the job into the 16-bit FFT buffer @p q, transformed and emitted: its clipped samples
 * (from flash, like the whole build was: internal RAM is short). */
/* A subcarrier's bits to its packed 16-bit point (I low, Q high, conjugated: see emit()). */
static void tx_lut(const struct txjob *j, uint32_t lut[64])
{
	unsigned int bps = ofdm_mod_bits(j->mod), q_bits = cons[j->mod].q, mask = (1U << q_bits) - 1U;

	for (unsigned int value = 0; value < (1U << bps); value++) {
		int16_t i = j->mod == OFDM_BPSK ? j->lv[value] : j->lv[value >> q_bits];
		int16_t q = j->mod == OFDM_BPSK ? 0 : (int16_t)-j->lv[value & mask];

		lut[value] = (uint32_t)(uint16_t)i | ((uint32_t)(uint16_t)q << 16);
	}
}

ESP_SDR_CODE(CHUNK, tx_slot16)
static __attribute__((noinline)) uint32_t tx_slot16(const struct txjob *j, const uint32_t *lut,
						    int16_t *q, unsigned int slot)
{
	const struct ofdm_ctx *ctx = j->ctx;
	unsigned int channels = ctx->cfg.channels, bps = ofdm_mod_bits(j->mod), header_bits = ctx->cfg.hdr_bits;
	memset(q, 0, ctx->nfft * 2U * sizeof(int16_t));
	if (slot >= j->d0 && slot != j->mp) {
		/*
		 * Payload symbol i (the mid pilot's slot skipped) starts at bit i c bps: a byte at a
		 * time into the bit buffer, a table lookup and one store per subcarrier.
		 */
		size_t i = slot - j->d0 - (slot > j->mp ? 1U : 0U), bit_pos = i * channels * bps;
		const uint8_t *__restrict bytes = &j->bits[bit_pos >> 3];
		const uint16_t *__restrict bin = ctx->bin;
		uint32_t *__restrict q32 = (uint32_t *)q;
		uint32_t acc = 0, mask = (1U << bps) - 1U;
		unsigned int bit_count = 0;

		if ((bit_pos & 7U) != 0U) {
			bit_count = 8U - (unsigned int)(bit_pos & 7U);
			acc = *bytes++ & ((1U << bit_count) - 1U);
		}
		for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
			if (bit_count < bps) {
				acc = (acc << 8) | *bytes++;
				bit_count += 8U;
			}
			bit_count -= bps;
			q32[bin[subcarrier]] = lut[(acc >> bit_count) & mask];
		}
	}
	for (unsigned int subcarrier = 0; slot < j->d0 && subcarrier < channels; subcarrier++) {
		int16_t *point = &q[2U * ctx->bin[subcarrier]];

		if (slot == 0) {
			if ((sub_freq(channels, subcarrier) & 1) == 0) {
				point[0] = pn_sign(PREAMBLE_SEED, subcarrier) > 0.0f ? j->root2 : (int16_t)-j->root2;
			}
		} else if (slot < j->h0) {
			point[0] = pn_sign(PILOT_SEED, subcarrier) > 0.0f ? j->one : (int16_t)-j->one;
		} else {
			point[0] = get_bit(j->hdr, ((slot - j->h0) * channels + subcarrier) % header_bits) ? j->one : (int16_t)-j->one;
		}
	}
	if (slot == j->mp) {
		for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
			q[2U * ctx->bin[subcarrier]] = pn_sign(PILOT_SEED, subcarrier) > 0.0f ? j->one : (int16_t)-j->one;
		}
	}
	fft16(ctx, q, ctx->nfft);
	return emit16(ctx, q, j->shift, &j->out[slot * ctx->slot]);
}

/* Claim and build slots of the build @p gen until none are left: false if it is not current. */
static bool tx_work(struct txjob *j, int16_t *q, uint32_t gen, bool (*keep_going)(void *),
		    void *arg)
{
	uint32_t lut[64];
	bool first = true;

	for (;;) {
		uint32_t state = __atomic_load_n(&j->word, __ATOMIC_ACQUIRE), clipped_slot;

		if ((state >> 16) != gen) {
			return false;
		}
		if ((state & 0xffffU) >= j->nslots || (keep_going != NULL && !keep_going(arg))) {
			return true;
		}
		if (!__atomic_compare_exchange_n(&j->word, &state, state + 1U, false, __ATOMIC_ACQ_REL,
						 __ATOMIC_ACQUIRE)) {
			continue;
		}
		if (first) {
			/* This worker's table, once it has a slot of the build. */
			tx_lut(j, lut);
			first = false;
		}
		clipped_slot = tx_slot16(j, lut, q, state & 0xffffU);
		if (clipped_slot != 0U) {
			__atomic_fetch_add(&j->clipped, clipped_slot, __ATOMIC_RELAXED);
		}
		__atomic_fetch_add(&j->done, 1U, __ATOMIC_RELEASE);
	}
}

void ofdm_tx_share(struct ofdm_txbuf *txbuf)
{
	shared_tb = txbuf;
}

void ofdm_tx_help(struct ofdm_txbuf *txbuf, bool (*keep_going)(void *), void *arg)
{
	struct txjob *j = &shared_job;

	while (keep_going(arg)) {
		uint32_t state = __atomic_load_n(&j->word, __ATOMIC_ACQUIRE), gen = state >> 16;

		if (gen == help_gen) {
			continue;
		}
		help_gen = gen;
		/*
		 * A build not seen yet: help it if it has slots left. One already done (the last
		 * frame, when this thread asks before the next one opens) only counts as seen.
		 */
		if ((state & 0xffffU) < j->nslots) {
			(void)tx_work(j, (int16_t *)txbuf->buf, gen, keep_going, arg);
			return;
		}
	}
}

static size_t ofdm_tx_build16(const struct ofdm_ctx *ctx, struct ofdm_txbuf *txbuf, enum ofdm_mod mod,
			      const uint8_t *hdr, const uint8_t *bits, uint32_t *out,
			      unsigned int shift)
{
	unsigned int channels = ctx->cfg.channels, pilots = ctx->cfg.pilots;
	unsigned int header_first = 1U + pilots, data_first = header_first + ctx->nhdr;
	unsigned int mid_pilot_slot = ctx->cfg.mid_pilot ? data_first + ctx->mid : ~0U;
	unsigned int nslots = bits == NULL ? data_first : data_first + ctx->ndata + (ctx->cfg.mid_pilot ? 1U : 0U);
	/* One unit subcarrier in 16 bit: amp / sqrt(c) of the DAC value per unit of the sum. */
	float scale = (float)(1U << shift) * (float)ctx->cfg.amp * (float)ctx->nfft / sqrtf((float)channels);
	const struct cons *k = &cons[mod];
	/* The shared build of a whole frame lets helpers in; the rest (ACKs too) build alone. */
	bool shared = txbuf == shared_tb && bits != NULL;
	struct txjob local, *j = shared ? &shared_job : &local;
	uint32_t old = shared ? __atomic_load_n(&j->word, __ATOMIC_RELAXED) >> 16 : 0U;
	uint32_t gen = (old + 1U) & 0xffffU;

	/*
	 * Closed first (slot 0xffff, never claimed): a helper still holding the last build's
	 * counter would otherwise check it against this build's slot count and claim with it
	 * (found by a host stress test of this protocol).
	 */
	if (shared) {
		__atomic_store_n(&j->word, (old << 16) | 0xffffU, __ATOMIC_RELEASE);
	}
	j->ctx = ctx;
	j->mod = mod;
	j->hdr = hdr;
	j->bits = bits;
	j->out = out;
	j->shift = shift;
	j->nslots = nslots;
	j->h0 = header_first;
	j->d0 = data_first;
	j->mp = mid_pilot_slot;
	j->one = (int16_t)lrintf(scale);
	j->root2 = (int16_t)lrintf(scale * 1.41421356f);
	memset(j->lv, 0, sizeof(j->lv));
	if (mod == OFDM_BPSK) {
		j->lv[0] = (int16_t)-j->one;
		j->lv[1] = j->one;
	} else {
		/* Indexed by the Gray coded bits of one axis. */
		for (unsigned int value = 0; value < k->k; value++) {
			j->lv[value] = (int16_t)lrintf((float)(2 * gray_dec[value] - (int)(k->k - 1U)) * k->s *
						   scale);
		}
	}
	if (!shared) {
		/* Alone (an ACK, or no helper registered): no atomics, its memory may be anywhere. */
		uint32_t lut[64], clipped_total = 0;

		tx_lut(j, lut);
		for (unsigned int slot = 0; slot < nslots; slot++) {
			clipped_total += tx_slot16(j, lut, (int16_t *)txbuf->buf, slot);
		}
		txbuf->clipped = clipped_total;
		return (size_t)nslots * ctx->slot;
	}
	j->done = 0;
	j->clipped = 0;
	/* Open: the generation with slot 0 next (the fields above published with it). */
	__atomic_store_n(&j->word, gen << 16, __ATOMIC_RELEASE);
	(void)tx_work(j, (int16_t *)txbuf->buf, gen, NULL, NULL);
	/* Slots a helper claimed may still be in progress. */
	while (__atomic_load_n(&j->done, __ATOMIC_ACQUIRE) < nslots) {
	}
	txbuf->clipped = __atomic_load_n(&j->clipped, __ATOMIC_RELAXED);
	return (size_t)nslots * ctx->slot;
}
#else
/* No 16-bit transmit path: every build stays on its own CPU. */
void ofdm_tx_share(struct ofdm_txbuf *txbuf)
{
	(void)txbuf;
}

void ofdm_tx_help(struct ofdm_txbuf *txbuf, bool (*keep_going)(void *), void *arg)
{
	(void)txbuf;
	(void)keep_going;
	(void)arg;
}
#endif

/* The slot layout of a frame, computed once per build. */
struct tx_layout {
	unsigned int channels, bps, header_first, data_first, hdr_bits;
	/* The mid pilot's slot (none: past the end). */
	unsigned int mid_pilot_slot;
};

/* The point of subcarrier @p subcarrier in slot @p slot: preamble, pilot, header or payload (bit @p bit_index on). */
static inline __attribute__((always_inline)) void tx_point(const struct tx_layout *layout,
							   enum ofdm_mod mod, const uint8_t *hdr,
							   const uint8_t *bits, unsigned int slot,
							   unsigned int subcarrier, size_t *bit_index,
							   struct ofdm_cf *point)
{
	unsigned int channels = layout->channels;

	if (slot == 0) {
		/* Even subcarriers only, at twice the power: the same RMS. */
		if ((sub_freq(channels, subcarrier) & 1) == 0) {
			*point = (struct ofdm_cf){1.41421356f * pn_sign(PREAMBLE_SEED, subcarrier), 0.0f};
		}
	} else if (slot < layout->header_first || slot == layout->mid_pilot_slot) {
		*point = (struct ofdm_cf){pn_sign(PILOT_SEED, subcarrier), 0.0f};
	} else if (slot < layout->data_first) {
		/* The header bits repeated over all header subcarriers. */
		unsigned int k = ((slot - layout->header_first) * channels + subcarrier) % layout->hdr_bits;

		*point = (struct ofdm_cf){get_bit(hdr, k) ? 1.0f : -1.0f, 0.0f};
	} else {
		unsigned int value = 0;

		for (unsigned int bit = 0; bit < layout->bps; bit++, (*bit_index)++) {
			value = (value << 1) | get_bit(bits, *bit_index);
		}
		*point = map_point(mod, value);
		/* Conjugated in: see emit(). */
		point->im = -point->im;
	}
}

ESP_SDR_CODE(EVENT, ofdm_tx_build)
size_t ofdm_tx_build(const struct ofdm_ctx *ctx, struct ofdm_txbuf *txbuf, enum ofdm_mod mod,
		     const uint8_t *hdr, const uint8_t *bits, uint32_t *out)
{
	unsigned int channels = ctx->cfg.channels;
	unsigned int header_first = 1U + ctx->cfg.pilots, data_first = header_first + ctx->nhdr;
	struct tx_layout layout = {
		.channels = channels, .bps = ofdm_mod_bits(mod), .header_first = header_first,
		.data_first = data_first, .hdr_bits = ctx->cfg.hdr_bits,
		.mid_pilot_slot = ctx->cfg.mid_pilot ? data_first + ctx->mid : ~0U,
	};
	/* No payload: a header-only frame (an ACK), the preamble, pilots and header. */
	unsigned int nslots = bits == NULL ? data_first : data_first + ctx->ndata + (ctx->cfg.mid_pilot ? 1U : 0U);
	/* The unscaled inverse FFT of c unit subcarriers has RMS sqrt(c). */
	float gain = (float)ctx->cfg.amp / sqrtf((float)channels);
	size_t bit_index = 0;

	if (mod >= OFDM_MODS) {
		return 0;
	}
#if defined(CONFIG_APP_OFDM_ESP_DSP) && OFDM_FFT16
	{
		/* The largest input is the preamble's sqrt(2) points (and 5 % more as a margin). */
		float peak = 1.5f * (float)ctx->cfg.amp * (float)ctx->nfft / sqrtf((float)channels);

		for (unsigned int shift = 3; shift > 0U; shift--) {
			if (peak * (float)(1U << shift) < 32000.0f) {
				return ofdm_tx_build16(ctx, txbuf, mod, hdr, bits, out, shift);
			}
		}
	}
#endif
	txbuf->clipped = 0;
	for (unsigned int slot = 0; slot < nslots; slot++) {
		memset(txbuf->buf, 0, ctx->nfft * sizeof(txbuf->buf[0]));
		for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
			tx_point(&layout, mod, hdr, bits, slot, subcarrier, &bit_index, &txbuf->buf[ctx->bin[subcarrier]]);
		}
		fft(ctx, txbuf->buf, ctx->nfft);
		emit(ctx, txbuf, gain, &out[slot * ctx->slot]);
	}
	return (size_t)nslots * ctx->slot;
}

#define sc_best ofdm_sc_best

/*
 * The early edge of the metric's plateau that peaks at @p peak, at most @p prefix_len samples back
 * and not before @p limit: the first sample whose metric is within PLATEAU of the peak's.
 */
static inline __attribute__((always_inline)) int plateau_start(const struct ofdm_ctx *ctx,
							      const struct sc_best *best, int peak,
							      int limit, int prefix_len)
{
	enum { MASK = OFDM_RING - 1U };
	int start = peak;

	for (int k = 1; k <= prefix_len && peak - k >= limit; k++) {
		int j = (peak - k) & MASK;

		if (ctx->rnum[j] * best->den < PLATEAU * best->num * ctx->rden[j]) {
			break;
		}
		start = peak - k;
	}
	return start;
}

/*
 * Schmidl-Cox scan over t = t0, t0 + st, .. t1: P(t) = sum conj(x[t + m])
 * x[t + m + L] and both halves' energies over m = 0, st, .. < L, as exact
 * integer sliding sums of the DC-free samples (the preamble's period holds on
 * any subsampling). The metric |P|^2 / (Ra Rb) is at most 1 and compared by
 * cross multiplication (the S3 FPU has no divide). At full resolution (st 1)
 * the cyclic prefix widens the peak to a plateau; best->start is its early
 * edge (later ones cut into the next symbol), from a ring of the last cp + 1
 * metrics.
 */
ESP_SDR_CODE(SAMPLE, sc_scan)
static __attribute__((noinline)) void sc_scan(struct ofdm_ctx *ctx, const uint32_t *words, int start,
					      int end, int stride, int dci, int dcq, struct sc_best *best)
{
	enum { MASK = OFDM_RING - 1U };
	int half = (int)ctx->rnfft / 2, prefix_len = (int)ctx->rcp;
	int32_t corr_re = 0, corr_im = 0, energy_a = 0, energy_b = 0;
	float *rnum = ctx->rnum, *rden = ctx->rden;

	_Static_assert(OFDM_RING > OFDM_NFFT_MAX / 4U && (OFDM_RING & (OFDM_RING - 1U)) == 0U,
		       "ring: a power of two longer than the longest prefix");
	best->num = 0.0f;
	best->den = 1.0f;
	best->t = best->start = -1;
	for (int offset = 0; offset < half; offset += stride) {
		uint32_t word_a = words[start + offset], word_b = words[start + offset + half];
		int a_i = esp_sdr_rx_i(word_a) - dci, a_q = esp_sdr_rx_q(word_a) - dcq;
		int b_i = esp_sdr_rx_i(word_b) - dci, b_q = esp_sdr_rx_q(word_b) - dcq;

		corr_re += a_i * b_i + a_q * b_q;
		corr_im += a_i * b_q - a_q * b_i;
		energy_a += a_i * a_i + a_q * a_q;
		energy_b += b_i * b_i + b_q * b_q;
	}
	for (int pos = start;; pos += stride) {
		float corr_re_f = (float)corr_re, corr_im_f = (float)corr_im;
		float num = corr_re_f * corr_re_f + corr_im_f * corr_im_f, den = (float)energy_a * (float)energy_b;

		if (stride == 1) {
			rnum[pos & MASK] = num;
			rden[pos & MASK] = den;
		}
		/* num / den > best->num / best->den */
		if (num * best->den > best->num * den) {
			best->num = num;
			best->den = den;
			best->pr = corr_re;
			best->pi = corr_im;
			best->t = pos;
			best->start = stride == 1 ? plateau_start(ctx, best, pos, start, prefix_len) : pos;
		}
		if (pos + stride > end) {
			break;
		}
		{
			uint32_t word_a = words[pos], word_b = words[pos + half], word_c = words[pos + 2 * half];
			int a_i = esp_sdr_rx_i(word_a) - dci, a_q = esp_sdr_rx_q(word_a) - dcq;
			int b_i = esp_sdr_rx_i(word_b) - dci, b_q = esp_sdr_rx_q(word_b) - dcq;
			int c_i = esp_sdr_rx_i(word_c) - dci, c_q = esp_sdr_rx_q(word_c) - dcq;
			int energy_mid = b_i * b_i + b_q * b_q;

			corr_re += (b_i * c_i + b_q * c_q) - (a_i * b_i + a_q * b_q);
			corr_im += (b_i * c_q - b_q * c_i) - (a_i * b_q - a_q * b_i);
			energy_a += energy_mid - (a_i * a_i + a_q * a_q);
			energy_b += (c_i * c_i + c_q * c_q) - energy_mid;
		}
	}
}

/*
 * The frame start in t = 0 .. tmax (tlim: the last start a whole frame fits): a coarse scan on every 2nd or 4th sample
 * (both the position and the correlation, which keeps at least 32 terms),
 * then a full resolution one over the prefix around its peak.
 */
/*
 * The coarse scan (st >= 2): sc_scan()'s sums and metric, with a cheap integer pre-test in
 * front of the metric (floating point, about 40 % of a step): |P| <= |pr| + |pi| and
 * Ra Rb >= min(Ra, Rb)^2, so a step whose |pr| + |pi| stays below sqrt(best) min(Ra, Rb) cannot
 * beat the best. Rounded so that it never skips one that could: the same peak as sc_scan().
 */
OFDM_HOT(SAMPLE, sc_scan_coarse)
static void sc_scan_coarse(struct ofdm_ctx *ctx, const uint32_t *words, int start, int end,
				    int stride, int dci, int dcq, struct sc_best *best)
{
	int half = (int)ctx->rnfft / 2;
	int32_t corr_re = 0, corr_im = 0, energy_a = 0, energy_b = 0, sqrt_best = 0;

	best->num = 0.0f;
	best->den = 1.0f;
	best->t = best->start = -1;
	for (int offset = 0; offset < half; offset += stride) {
		uint32_t word_a = words[start + offset], word_b = words[start + offset + half];
		int a_i = esp_sdr_rx_i(word_a) - dci, a_q = esp_sdr_rx_q(word_a) - dcq;
		int b_i = esp_sdr_rx_i(word_b) - dci, b_q = esp_sdr_rx_q(word_b) - dcq;

		corr_re += a_i * b_i + a_q * b_q;
		corr_im += a_i * b_q - a_q * b_i;
		energy_a += a_i * a_i + a_q * a_q;
		energy_b += b_i * b_i + b_q * b_q;
	}
	for (int pos = start;; pos += stride) {
		/* In units of 64 (sums up to 2^27): sqrt_best is sqrt(best) in Q8. */
		int32_t ap = ((corr_re < 0 ? -corr_re : corr_re) + (corr_im < 0 ? -corr_im : corr_im)) >> 6;
		int32_t min_energy = (energy_a < energy_b ? energy_a : energy_b) >> 6;

		if (ap + 1 >= ((min_energy * sqrt_best) >> 8)) {
			float corr_re_f = (float)corr_re, corr_im_f = (float)corr_im;
			float num = corr_re_f * corr_re_f + corr_im_f * corr_im_f, den = (float)energy_a * (float)energy_b;

			/* num / den > best->num / best->den */
			if (num * best->den > best->num * den) {
				best->num = num;
				best->den = den;
				best->pr = corr_re;
				best->pi = corr_im;
				best->t = best->start = pos;
				/* Rounded down: the test stays on the safe side. */
				sqrt_best = den > 0.0f ? (int32_t)(sqrtf(num / den) * 256.0f) : 0;
			}
		}
		if (pos + stride > end) {
			break;
		}
		{
			uint32_t word_a = words[pos], word_b = words[pos + half], word_c = words[pos + 2 * half];
			int a_i = esp_sdr_rx_i(word_a) - dci, a_q = esp_sdr_rx_q(word_a) - dcq;
			int b_i = esp_sdr_rx_i(word_b) - dci, b_q = esp_sdr_rx_q(word_b) - dcq;
			int c_i = esp_sdr_rx_i(word_c) - dci, c_q = esp_sdr_rx_q(word_c) - dcq;
			int energy_mid = b_i * b_i + b_q * b_q;

			corr_re += (b_i * c_i + b_q * c_q) - (a_i * b_i + a_q * b_q);
			corr_im += (b_i * c_q - b_q * c_i) - (a_i * b_q - a_q * b_i);
			energy_a += energy_mid - (a_i * a_i + a_q * a_q);
			energy_b += (c_i * c_i + c_q * c_q) - energy_mid;
		}
	}
}

void (*ofdm_scan_async)(struct ofdm_ctx *ctx, const uint32_t *words, int start, int end,
			int stride, int dci, int dcq, struct ofdm_sc_best *best);
void (*ofdm_scan_wait)(void);

void ofdm_sc_scan(struct ofdm_ctx *ctx, const uint32_t *words, int start, int end, int stride, int dci,
		  int dcq, struct ofdm_sc_best *best)
{
	sc_scan_coarse(ctx, words, start, end, stride, dci, dcq, best);
}

/* sc_scan() over 0 .. tmax, the second half on the other CPU when there is one. */
static void sc_scan_split(struct ofdm_ctx *ctx, const uint32_t *words, int tmax, int stride, int dci,
			  int dcq, struct sc_best *best)
{
	struct sc_best best_late;
	int mid = (tmax / 2 / stride) * stride;
	/* Read once: the shell may switch the split meanwhile (ofdm split). */
	void (*scan_async)(struct ofdm_ctx *, const uint32_t *, int, int, int, int, int,
			   struct ofdm_sc_best *) = ofdm_scan_async;
	void (*scan_wait)(void) = ofdm_scan_wait;

	if (stride < 2) {
		/* Full resolution: the plain scan (its prefix ring needs every metric). */
		sc_scan(ctx, words, 0, tmax, stride, dci, dcq, best);
		return;
	}
	/* Split only when each half is worth the hand-over. */
	if (scan_async == NULL || scan_wait == NULL || mid < 256 * stride) {
		sc_scan_coarse(ctx, words, 0, tmax, stride, dci, dcq, best);
		return;
	}
	scan_async(ctx, words, mid, tmax, stride, dci, dcq, &best_late);
	sc_scan_coarse(ctx, words, 0, mid - stride, stride, dci, dcq, best);
	scan_wait();
	if (best_late.t >= 0 && (best->t < 0 || best_late.num * best->den > best->num * best_late.den)) {
		*best = best_late;
	}
}

/* A coarse peak this clear (normalized metric) needs no finer coarse scan. */
#define COARSE_CLEAR 0.7f

static int search(struct ofdm_ctx *ctx, const uint32_t *words, int tmax, int tlim, int period,
		  int dci, int dcq, float *best_out, float *ang_out)
{
	int half = (int)ctx->rnfft / 2, stride = half >= 128 ? 4 : (half >= 64 ? 2 : 1), low, high;
	struct sc_best coarse, fine;

	/*
	 * Twice the stride first: at a good SNR its peak is clear and the scan
	 * costs half. A weak one (fewer correlation terms are noisier) is
	 * scanned again at the normal stride.
	 */
	if (half / (2 * stride) >= 16) {
		sc_scan_split(ctx, words, tmax, 2 * stride, dci, dcq, &coarse);
		if (coarse.t < 0 || coarse.num < COARSE_CLEAR * coarse.den) {
			sc_scan_split(ctx, words, tmax, stride, dci, dcq, &coarse);
		} else {
			stride *= 2;
		}
	} else {
		sc_scan_split(ctx, words, tmax, stride, dci, dcq, &coarse);
	}
	if (coarse.t < 0) {
		return -1;
	}
	/*
	 * The coarse peak is somewhere on the plateau, give or take a step. Near
	 * the window's beginning the plateau may be cut (the copy began before
	 * the window, its edge would come out late): look at the next copy, one
	 * period on, instead; up to tlim it lies whole in the window.
	 */
	low = coarse.t - (int)ctx->rcp - stride;
	if (low < 0 && coarse.t + period + stride <= tlim) {
		coarse.t += period;
		low += period;
		tmax = tlim;
	}
	high = coarse.t + stride;
	low = low < 0 ? 0 : low;
	high = high > tmax ? tmax : high;
	sc_scan(ctx, words, low, high, 1, dci, dcq, &fine);
	*best_out = fine.den > 0.0f ? fine.num / fine.den : 0.0f;
	*ang_out = atan2f((float)fine.pi, (float)fine.pr);
	return fine.start;
}

/*
 * Derotation over one receive FFT window: rot[i] = exp(-j tau eps i). The
 * phase at each window's first sample is the same for all its subcarriers, so
 * it goes into the tracked phase instead (rx.u).
 */
static void rot_init(struct ofdm_ctx *ctx, float eps)
{
	float angle = -ESP_SDR_TAU_F * eps;
	float step_re = cosf(angle), step_im = sinf(angle), rot_re = 1.0f, rot_im = 0.0f;

	for (unsigned int i = 0; i < ctx->rnfft; i++) {
		float next;

		/* Exact every 64 samples, steps in between. */
		if ((i & 63U) == 0U) {
			rot_re = cosf(angle * (float)i);
			rot_im = sinf(angle * (float)i);
		}
		ctx->rot[i] = (struct ofdm_cf){rot_re, rot_im};
		ctx->rot16[i][0] = (int16_t)lrintf(rot_re * 32767.0f);
		ctx->rot16[i][1] = (int16_t)lrintf(rot_im * 32767.0f);
		next = rot_re * step_re - rot_im * step_im;
		rot_im = rot_re * step_im + rot_im * step_re;
		rot_re = next;
	}
}

bool ofdm_vec_derot = true;
float ofdm_carrier_hz = 2412e6f;
int ofdm_sfo = -1;

#if defined(CONFIG_APP_OFDM_ESP_DSP) && OFDM_FFT16
/*
 * The derotation of 4 n4 receive words (any alignment: ee.ld.128.usar loads the aligned
 * 16 bytes and ee.src.q.qup shifts the pair of chunks by the address's low bits) into
 * int16 pairs scaled by FFT16_GAIN, on the vector unit. Per word w (Q in bits 9:0, I in
 * 19:10): I 64 = (w >> 4) & 0xffc0 in the low half, Q 64 = w << 22 in the high half, minus
 * the DC in the same scale (saturating), clipped to +-23170 so that the rotation (one
 * complex multiply by rot16, Q15, >> 16: the floor of x 32 rot) stays in 16 bit. SAR is
 * written before each shift; the vector unit takes the new value without a sync.
 */
__attribute__((noinline)) static void derot_kernel(int16_t *q, const uint32_t *samples,
						   const int16_t *rot16, unsigned int count4,
						   const uint32_t *dcw, const uint32_t *maskw,
						   const int16_t clip[2])
{
	const uint32_t shift4 = 4, s22 = 22, s16 = 16;

	__asm__ volatile("ee.vldbc.32.ip q7, %[dc], 0\n\t"
			 "ee.vldbc.32.ip q6, %[mk], 0\n\t"
			 "ee.vldbc.16.ip q4, %[cl], 2\n\t"
			 "ee.vldbc.16.ip q5, %[cl], 0\n\t"
			 "ee.ld.128.usar.ip q0, %[x], 16\n\t"
			 "loopnez %[n], 1f\n\t"
			 "ee.ld.128.usar.ip q1, %[x], 16\n\t"
			 "ee.src.q.qup q2, q0, q1\n\t"
			 "wsr.sar %[s4]\n\t"
			 "ee.vsr.32 q3, q2\n\t"
			 "ee.andq q3, q3, q6\n\t"
			 "wsr.sar %[s22]\n\t"
			 "ee.vsl.32 q2, q2\n\t"
			 "ee.orq q3, q3, q2\n\t"
			 "ee.vsubs.s16 q3, q3, q7\n\t"
			 "ee.vmin.s16 q3, q3, q5\n\t"
			 "ee.vmax.s16 q3, q3, q4\n\t"
			 "ee.vld.128.ip q2, %[r], 16\n\t"
			 "wsr.sar %[s16]\n\t"
			 "ee.cmul.s16 q1, q3, q2, 0\n\t"
			 "ee.cmul.s16 q1, q3, q2, 1\n\t"
			 "ee.vst.128.ip q1, %[q], 16\n\t"
			 "1:\n\t"
			 : [q] "+r"(q), [x] "+r"(samples), [r] "+r"(rot16), [cl] "+r"(clip)
			 : [n] "r"(count4), [dc] "r"(dcw), [mk] "r"(maskw), [s4] "r"(shift4),
			   [s22] "r"(s22), [s16] "r"(s16)
			 : "memory");
}

/* derot_kernel() with the vector unit to itself (see fft16()). */
static void derot16(const struct ofdm_ctx *ctx, int16_t *q, const uint32_t *samples, unsigned int count)
{
	static const uint32_t maskw = 0x0000ffc0U;
	static const int16_t clip[2] = {-23170, 23170};
	uint32_t dcw = ((uint32_t)(uint16_t)(int16_t)(ctx->rx.dcq * 64) << 16) |
		       (uint16_t)(int16_t)(ctx->rx.dci * 64);
	unsigned int key = arch_irq_lock();

	esp_sdr_pie_enable();
	derot_kernel(q, samples, (const int16_t *)ctx->rot16, count / 4U, &dcw, &maskw, clip);
	arch_irq_unlock(key);
}
#endif

/*
 * Slot s of the frame at rx.start into the FFT buffer, DC removed and
 * derotated, the window cp/4 early inside the prefix (a late start then still
 * stays clear of the next symbol), and the FFT. Steps rx.u to this slot:
 * against the first pilot's, slot s comes out turned by exp(+j tau eps rslot
 * (s - 1)), which u = exp(-j tau eps rslot (s - 1)) undoes.
 */
OFDM_HOT(CHUNK, take_slot)
static void take_slot(const struct ofdm_ctx *ctx, struct ofdm_worker *worker,
			       const uint32_t *words, unsigned int slot, bool fast)
{
	int pos = ctx->rx.start + (int)(slot * ctx->rslot) + (int)ctx->rcp - (int)(ctx->rcp / 4U);
	const uint32_t *__restrict src;
	bool wrapped = pos + (int)ctx->rnfft > ctx->rx.n;

	/* Past the window's end: the same samples one period earlier (the frame loops). */
	if (wrapped) {
		pos -= ctx->rx.per;
	}
	src = &words[pos];
	const struct ofdm_cf *__restrict rot = ctx->rot;
	struct ofdm_cf *__restrict buf = worker->buf;
	unsigned int nfft = ctx->rnfft;
	int dci = ctx->rx.dci, dcq = ctx->rx.dcq;

#if defined(CONFIG_APP_OFDM_ESP_DSP) && OFDM_FFT16
	worker->q16 = fast;
	if (fast && ofdm_vec_derot) {
		derot16(ctx, (int16_t *)buf, src, nfft);
		fft16(ctx, (int16_t *)buf, nfft);
	} else if (fast) {
		int16_t *q = (int16_t *)buf;

		for (unsigned int i = 0; i < nfft; i++) {
			uint32_t word = src[i];
			float sample_i = (float)(esp_sdr_rx_i(word) - dci) * FFT16_GAIN;
			float sample_q = (float)(esp_sdr_rx_q(word) - dcq) * FFT16_GAIN;
			float rot_re = rot[i].re, rot_im = rot[i].im;

			/* A capture with a big offset or a transient must clip, not wrap. */
			int out_i = (int)(sample_i * rot_re - sample_q * rot_im), out_q = (int)(sample_i * rot_im + sample_q * rot_re);

			out_i = out_i < -32767 ? -32767 : (out_i > 32767 ? 32767 : out_i);
			out_q = out_q < -32767 ? -32767 : (out_q > 32767 ? 32767 : out_q);
			q[2U * i] = (int16_t)out_i;
			q[2U * i + 1U] = (int16_t)out_q;
		}
		fft16(ctx, q, nfft);
	} else {
		for (unsigned int i = 0; i < nfft; i++) {
			uint32_t word = src[i];
			float sample_i = (float)(esp_sdr_rx_i(word) - dci), sample_q = (float)(esp_sdr_rx_q(word) - dcq);
			float rot_re = rot[i].re, rot_im = rot[i].im;

			buf[i].re = sample_i * rot_re - sample_q * rot_im;
			buf[i].im = sample_i * rot_im + sample_q * rot_re;
		}
		fft(ctx, worker->buf, nfft);
	}
#else
	(void)fast;
	for (unsigned int i = 0; i < nfft; i++) {
		uint32_t word = src[i];
		float sample_i = (float)(esp_sdr_rx_i(word) - dci), sample_q = (float)(esp_sdr_rx_q(word) - dcq);
		float rot_re = rot[i].re, rot_im = rot[i].im;

		buf[i].re = sample_i * rot_re - sample_q * rot_im;
		buf[i].im = sample_i * rot_im + sample_q * rot_re;
	}
	fft(ctx, worker->buf, nfft);
#endif
	{
		struct ofdm_cf turn = worker->u, turn_step = ctx->rx.us, overlap_phase = ctx->rx.cw;

		/* The last slot's wrap undone, the step, this slot's wrap. */
		if (worker->wrapped) {
			turn = (struct ofdm_cf){turn.re * overlap_phase.re + turn.im * overlap_phase.im, turn.im * overlap_phase.re - turn.re * overlap_phase.im};
		}
		if (slot > 1U) {
			turn = (struct ofdm_cf){turn.re * turn_step.re - turn.im * turn_step.im, turn.re * turn_step.im + turn.im * turn_step.re};
		}
		if (wrapped) {
			turn = (struct ofdm_cf){turn.re * overlap_phase.re - turn.im * overlap_phase.im, turn.re * overlap_phase.im + turn.im * overlap_phase.re};
		}
		worker->u = turn;
		worker->wrapped = wrapped;
	}
	worker->slot = slot;
	worker->tslot = (float)slot - (wrapped ? (float)ctx->rx.per / (float)ctx->rslot : 0.0f);
}

/* Output bin @p i of the worker's receive FFT as the float FFT would have it. */
static inline struct ofdm_cf fft_out(const struct ofdm_ctx *ctx, const struct ofdm_worker *worker,
				     unsigned int i)
{
#if defined(CONFIG_APP_OFDM_ESP_DSP) && OFDM_FFT16
	if (worker->q16) {
		const int16_t *q = (const int16_t *)worker->buf;

		return (struct ofdm_cf){(float)q[2U * i] * ctx->fscale,
				       (float)q[2U * i + 1U] * ctx->fscale};
	}
#endif
	return worker->buf[i];
}

/* Decided bits, packed MSB first and written a byte at a time (the buffer may be in PSRAM). */
struct bitsink {
	uint8_t *out;
	uint32_t acc;
	unsigned int n;
};

static inline void sink_put(struct bitsink *k, unsigned int value, unsigned int bit_count)
{
	k->acc = (k->acc << bit_count) | value;
	k->n += bit_count;
	if (k->n >= 8U) {
		k->n -= 8U;
		*k->out++ = (uint8_t)(k->acc >> k->n);
	}
}

static inline void sink_flush(struct bitsink *k)
{
	if (k->n > 0U) {
		*k->out = (uint8_t)(k->acc << (8U - k->n));
		k->n = 0;
	}
}

/* Subcarrier a of the worker's FFT output, equalized and rotated by (cr, ci). */
static inline struct ofdm_cf eq_rot(const struct ofdm_ctx *ctx, const struct ofdm_worker *worker,
				    unsigned int subcarrier, float rot_re, float rot_im)
{
	struct ofdm_cf bin = fft_out(ctx, worker, ctx->binr[subcarrier]), channel_eq = ctx->eq[subcarrier];
	float out_re = bin.re * channel_eq.re - bin.im * channel_eq.im, out_im = bin.re * channel_eq.im + bin.im * channel_eq.re;

	return (struct ofdm_cf){out_re * rot_re - out_im * rot_im, out_re * rot_im + out_im * rot_re};
}

static inline struct ofdm_cf cmul(struct ofdm_cf lhs, struct ofdm_cf rhs)
{
	return (struct ofdm_cf){lhs.re * rhs.re - lhs.im * rhs.im, lhs.re * rhs.im + lhs.im * rhs.re};
}

/* Gain of the rate update: a residual offset shows as a steady step in the measured phase. */
#define RATE_GAIN 0.25f

/* The sample clock drift's turn per unit of subcarrier frequency for the worker's slot. */
static inline float sfo_theta(const struct ofdm_ctx *ctx, const struct ofdm_worker *worker)
{
	return ctx->rx.dslot * (worker->tslot - ctx->rx.sref);
}

/* exp(j th k) for subcarrier a's frequency k, stepped along the subcarriers by sfo_next(). */
static inline struct ofdm_cf sfo_first(unsigned int channels, float theta)
{
	float angle = theta * (float)sub_freq(channels, 0);

	return (struct ofdm_cf){cosf(angle), sinf(angle)};
}

static inline struct ofdm_cf sfo_next(unsigned int channels, unsigned int subcarrier, struct ofdm_cf phase,
				      struct ofdm_cf step)
{
	for (int freq_step = sub_freq(channels, subcarrier + 1U) - sub_freq(channels, subcarrier); freq_step > 0; freq_step--) {
		phase = (struct ofdm_cf){phase.re * step.re - phase.im * step.im, phase.re * step.im + phase.im * step.re};
	}
	return phase;
}

/*
 * The rotation for the symbol in the worker's buffer: the tracked phase advanced by its
 * rate, and this window's known phase; then the symbol's own residual
 * rotation (against its decisions at @p mod) corrects the phase in full and
 * the rate in part (a second order loop: a residual carrier offset is
 * followed without lag).
 */
static inline __attribute__((always_inline)) struct ofdm_cf track(const struct ofdm_ctx *ctx,
								  struct ofdm_worker *worker,
								  const enum ofdm_mod mod)
{
	struct ofdm_worker *state = worker;
	struct ofdm_cf turn = cmul(state->trk, state->rate), rotation = cmul(turn, state->u);
	float acc_re = 0.0f, acc_im = 0.0f, magnitude;
	/*
	 * The middle half of the band, every second subcarrier: the strongest
	 * (the band edges sit 8 dB lower, where decisions are least sure) and a
	 * quarter of the work; plenty of them for a phase estimate.
	 */
	unsigned int channels = ctx->cfg.channels, first = channels / 4U, last = channels - first;
	/* Each subcarrier turned against the sample clock drift too, as the decoder will. */
	float theta = sfo_theta(ctx, worker);
	struct ofdm_cf phase = {1.0f, 0.0f}, st = {1.0f, 0.0f};

	if (theta != 0.0f) {
		float ang = theta * (float)sub_freq(channels, first);

		phase = (struct ofdm_cf){cosf(ang), sinf(ang)};
		st = (struct ofdm_cf){cosf(theta), sinf(theta)};
	}
	for (unsigned int subcarrier = first; subcarrier < last; subcarrier += 2U) {
		struct ofdm_cf rotated = cmul(rotation, phase);
		struct ofdm_cf point = eq_rot(ctx, worker, subcarrier, rotated.re, rotated.im), nearest;

		if (subcarrier + 2U < last) {
			phase = sfo_next(channels, subcarrier + 1U, sfo_next(channels, subcarrier, phase, st), st);
		}

		(void)decide(mod, point, &nearest);
		acc_re += point.re * nearest.re + point.im * nearest.im;
		acc_im += point.im * nearest.re - point.re * nearest.im;
	}
	magnitude = sqrtf(acc_re * acc_re + acc_im * acc_im);
	if (magnitude > 0.0f) {
		struct ofdm_cf correction = {acc_re / magnitude, -acc_im / magnitude}, q;
		float scale;

		turn = cmul(turn, correction);
		rotation = cmul(rotation, correction);
		/* Rate: a step of the way towards it times this correction. */
		q = (struct ofdm_cf){1.0f + RATE_GAIN * (correction.re - 1.0f),
				     RATE_GAIN * correction.im};
		q = cmul(state->rate, q);
		scale = 1.0f / sqrtf(q.re * q.re + q.im * q.im);
		state->rate = (struct ofdm_cf){q.re * scale, q.im * scale};
	}
	state->trk = turn;
	return rotation;
}

OFDM_HOT(CHUNK, track_any)
static struct ofdm_cf track_any(const struct ofdm_ctx *ctx, struct ofdm_worker *worker,
					 enum ofdm_mod mod)
{
	return track(ctx, worker, mod);
}

/* One payload symbol: rotation, decisions into @p k and their error. */
static inline __attribute__((always_inline)) void data_symbol_m(const struct ofdm_ctx *ctx,
								struct ofdm_worker *worker,
								const enum ofdm_mod mod,
								struct bitsink *k, float *err)
{
	struct ofdm_cf rotation = track(ctx, worker, mod);
	unsigned int channels = ctx->cfg.channels, bps = ofdm_mod_bits(mod);
	float theta = sfo_theta(ctx, worker);
	struct ofdm_cf phase = sfo_first(channels, theta), step = {cosf(theta), sinf(theta)};

	float err_sum = 0.0f;

	float *sc_err = ctx->sc_err;

	for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
		struct ofdm_cf rotated = {rotation.re * phase.re - rotation.im * phase.im, rotation.re * phase.im + rotation.im * phase.re};
		struct ofdm_cf point = eq_rot(ctx, worker, subcarrier, rotated.re, rotated.im), nearest;

		if (subcarrier + 1U < channels) {
			phase = sfo_next(channels, subcarrier, phase, step);
		}
		unsigned int bits = decide(mod, point, &nearest);
		float point_err = (point.re - nearest.re) * (point.re - nearest.re) + (point.im - nearest.im) * (point.im - nearest.im);

		err_sum += point_err;
		if (sc_err != NULL) {
			sc_err[subcarrier] += point_err;
		}
		sink_put(k, bits, bps);
	}
#ifdef OFDM_DEBUG
	{
		extern void ofdm_debug_symbol(float err_sum, unsigned int channels, struct ofdm_cf rotation);

		ofdm_debug_symbol(err_sum, channels, rotation);
	}
#endif
	*err += err_sum;
}

bool ofdm_vec_enable = true;

#if defined(CONFIG_APP_OFDM_ESP_DSP) && OFDM_FFT16
/*
 * The payload symbol on the vector unit, four subcarriers per step, in a function of its own
 * (it sets SAR, which the compiler does not know about). Per group: z = (g E) >> sar, rotated
 * by r (scaled by 2^sar, so the same shift), t = z + k 128 clamped to 0 .. 256 k - 1, the
 * level l = t >> 8 (by a multiply and the same shift), the error t0 - (t & 0xff00) - 128
 * summed squared in the accumulator. gathered in place becomes l; returns the error energy.
 * consts: five vectors of eight, 128 k, 256 k - 1, 2^(sar - 8), 0xff00, 128.
 */
__attribute__((noinline)) static int32_t veq_kernel(uint32_t *gathered,
						    const int16_t *veq_taps, unsigned int groups,
						    unsigned int sar, const uint32_t *rq32,
						    const int16_t consts[5][8])
{
	const uint32_t *load_ptr = gathered;
	uint32_t *store_ptr = gathered;
	int32_t acc;

	__asm__ volatile("wsr.sar %[sar]\n\t"
			 "rsync\n\t"
			 "ee.vldbc.32.ip q7, %[rq], 0\n\t"
			 "ee.vld.128.ip q6, %[ca], 0\n\t"
			 "ee.vld.128.ip q5, %[ch], 0\n\t"
			 "ee.zero.accx\n\t"
			 "loopnez %[n], 1f\n\t"
			 "ee.vld.128.ip q0, %[gl], 16\n\t"
			 "ee.vld.128.ip q1, %[e], 16\n\t"
			 "ee.cmul.s16 q2, q0, q1, 0\n\t"
			 "ee.cmul.s16 q2, q0, q1, 1\n\t"
			 "ee.cmul.s16 q3, q2, q7, 0\n\t"
			 "ee.cmul.s16 q3, q2, q7, 1\n\t"
			 "ee.vadds.s16 q3, q3, q6\n\t"
			 "ee.zero.q q1\n\t"
			 "ee.vmax.s16 q2, q3, q1\n\t"
			 "ee.vmin.s16 q2, q2, q5\n\t"
			 "ee.vld.128.ip q0, %[cm], 0\n\t"
			 "ee.vmul.s16 q0, q2, q0\n\t"
			 "ee.vst.128.ip q0, %[gs], 16\n\t"
			 "ee.vld.128.ip q1, %[ck], 0\n\t"
			 "ee.andq q1, q2, q1\n\t"
			 "ee.vsubs.s16 q3, q3, q1\n\t"
			 "ee.vld.128.ip q1, %[cb], 0\n\t"
			 "ee.vsubs.s16 q3, q3, q1\n\t"
			 "ee.vmulas.s16.accx q3, q3\n\t"
			 "1:\n\t"
			 "movi %[acc], 0\n\t"
			 "ee.srs.accx %[acc], %[acc], 0\n\t"
			 : [gl] "+r"(load_ptr), [gs] "+r"(store_ptr), [e] "+r"(veq_taps), [acc] "=&r"(acc)
			 : [sar] "r"(sar), [rq] "r"(rq32), [ca] "r"(consts[0]), [ch] "r"(consts[1]),
			   [cm] "r"(consts[2]), [ck] "r"(consts[3]), [cb] "r"(consts[4]), [n] "r"(groups)
			 : "memory");
	return acc;
}

/* (level I, level Q) to the Gray coded bits of the subcarrier, 64-QAM (3 + 3 bits) and 16-QAM (2 + 2). */
static const uint8_t pack64[64] = {
#define G3(l) (((l) ^ ((l) >> 1)) & 7)
#define ROW(i) (G3(i) << 3 | G3(0)), (G3(i) << 3 | G3(1)), (G3(i) << 3 | G3(2)), (G3(i) << 3 | G3(3)), \
	       (G3(i) << 3 | G3(4)), (G3(i) << 3 | G3(5)), (G3(i) << 3 | G3(6)), (G3(i) << 3 | G3(7))
	ROW(0), ROW(1), ROW(2), ROW(3), ROW(4), ROW(5), ROW(6), ROW(7),
#undef ROW
#undef G3
};
static const uint8_t pack16[16] = {
#define G2(l) (((l) ^ ((l) >> 1)) & 3)
#define ROW(i) (G2(i) << 2 | G2(0)), (G2(i) << 2 | G2(1)), (G2(i) << 2 | G2(2)), (G2(i) << 2 | G2(3))
	ROW(0), ROW(1), ROW(2), ROW(3),
#undef ROW
#undef G2
};

/* The worker's 16-bit copy of the equalizer @p veq, rotated against the drift @p theta. */
static inline __attribute__((always_inline)) void e16_rotate(const struct ofdm_ctx *ctx,
							    struct ofdm_worker *worker,
							    const struct ofdm_veq *veq, float theta)
{
	unsigned int channels = ctx->cfg.channels;
	struct ofdm_cf phase = sfo_first(channels, theta), step = {cosf(theta), sinf(theta)};

	for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
		float e_re = (float)veq->e[subcarrier][0], e_im = (float)veq->e[subcarrier][1];
		float rot_re = e_re * phase.re - e_im * phase.im, rot_im = e_re * phase.im + e_im * phase.re;

		rot_re = rot_re > 32767.0f ? 32767.0f : (rot_re < -32767.0f ? -32767.0f : rot_re);
		rot_im = rot_im > 32767.0f ? 32767.0f : (rot_im < -32767.0f ? -32767.0f : rot_im);
		worker->e16[subcarrier][0] = (int16_t)(rot_re + (rot_re >= 0.0f ? 0.5f : -0.5f));
		worker->e16[subcarrier][1] = (int16_t)(rot_im + (rot_im >= 0.0f ? 0.5f : -0.5f));
		if (subcarrier + 1U < channels) {
			phase = sfo_next(channels, subcarrier, phase, step);
		}
	}
	worker->e16_src = veq;
	worker->e16_gen = ctx->rx.gen;
	worker->e16_th = theta;
}

/* The equalizer the vector kernel takes: @p veq, or the worker's copy turned against the drift. */
static inline __attribute__((always_inline)) const int16_t *e16_select(const struct ofdm_ctx *ctx,
								       struct ofdm_worker *worker,
								       const struct ofdm_veq *veq)
{
	float theta;

	if (ctx->rx.dslot == 0.0f) {
		return &veq->e[0][0];
	}
	/* The equalizer turned against the drift, again once the band edge moved 0.02 rad. */
	theta = sfo_theta(ctx, worker);
	if (worker->e16_src != veq || worker->e16_gen != ctx->rx.gen ||
	    fabsf(theta - worker->e16_th) * (float)(ctx->cfg.channels / 2U) > 0.02f) {
		e16_rotate(ctx, worker, veq, theta);
	}
	return &worker->e16[0][0];
}

/* The gathered levels of @p count subcarriers as Gray coded bits into @p k. */
static inline __attribute__((always_inline)) void levels_to_sink(struct bitsink *k,
								 const uint32_t *gathered,
								 unsigned int count, unsigned int bps,
								 unsigned int q_bits)
{
	if (k->n == 0U && ((count * bps) & 7U) == 0U && (bps == 6U || bps == 4U)) {
		/*
		 * Whole bytes: the two Gray coded levels of a subcarrier are one table entry,
		 * and 4 subcarriers (6 bits each) or 2 (4 bits) make 3 or 1 bytes.
		 */
		uint8_t *out = k->out;

		if (bps == 6U) {
			for (unsigned int index = 0; index + 4U <= count; index += 4U) {
				uint32_t word0 = gathered[index], word1 = gathered[index + 1U];
				uint32_t word2 = gathered[index + 2U], word3 = gathered[index + 3U];
				uint32_t packed0 = pack64[((word0 & 7U) << 3) | (word0 >> 16)];
				uint32_t packed1 = pack64[((word1 & 7U) << 3) | (word1 >> 16)];
				uint32_t packed2 = pack64[((word2 & 7U) << 3) | (word2 >> 16)];
				uint32_t packed3 = pack64[((word3 & 7U) << 3) | (word3 >> 16)];
				uint32_t bits24 = (packed0 << 18) | (packed1 << 12) | (packed2 << 6) |
						  packed3;

				out[0] = (uint8_t)(bits24 >> 16);
				out[1] = (uint8_t)(bits24 >> 8);
				out[2] = (uint8_t)bits24;
				out += 3;
			}
		} else {
			for (unsigned int index = 0; index + 2U <= count; index += 2U) {
				uint32_t word0 = gathered[index], word1 = gathered[index + 1U];

				*out++ = (uint8_t)((pack16[((word0 & 3U) << 2) | (word0 >> 16)] << 4) |
						   pack16[((word1 & 3U) << 2) | (word1 >> 16)]);
			}
		}
		k->out = out;
		return;
	}
	for (unsigned int index = 0; index < count; index++) {
		uint32_t word = gathered[index];
		unsigned int level_i = word & 0xffffU, level_q = word >> 16;

		sink_put(k, ((level_i ^ (level_i >> 1)) << q_bits) | (level_q ^ (level_q >> 1)), bps);
	}
}

/* Subcarriers @p first on, past the last whole group: floats. Adds their error to @p err_sum. */
static inline __attribute__((always_inline)) float tail_symbols(const struct ofdm_ctx *ctx,
								struct ofdm_worker *worker,
								const enum ofdm_mod mod,
								struct ofdm_cf rotation, struct bitsink *k,
								unsigned int first, float err_sum)
{
	unsigned int channels = ctx->cfg.channels, bps = ofdm_mod_bits(mod);

	for (unsigned int subcarrier = first; subcarrier < channels; subcarrier++) {
		float angle = sfo_theta(ctx, worker) * (float)sub_freq(channels, subcarrier);
		struct ofdm_cf phase = {cosf(angle), sinf(angle)};
		struct ofdm_cf point = eq_rot(ctx, worker, subcarrier, rotation.re * phase.re - rotation.im * phase.im,
					  rotation.re * phase.im + rotation.im * phase.re), nearest;
		unsigned int bits = decide(mod, point, &nearest);

		err_sum += (point.re - nearest.re) * (point.re - nearest.re) + (point.im - nearest.im) * (point.im - nearest.im);
		sink_put(k, bits, bps);
	}
	return err_sum;
}

static inline __attribute__((always_inline)) void data_symbol_v(const struct ofdm_ctx *ctx,
								struct ofdm_worker *worker,
								const enum ofdm_mod mod,
								struct bitsink *k, float *err)
{
	const struct ofdm_veq *veq = &ctx->veq[mod == OFDM_64QAM];
	const struct cons *constellation = &cons[mod];
	struct ofdm_cf rotation = track(ctx, worker, mod);
	const int16_t *veq_taps;
	unsigned int channels = ctx->cfg.channels, groups = channels / 4U, vector_count = 4U * groups;
	unsigned int bps = ofdm_mod_bits(mod);
	unsigned int sh = (unsigned int)veq->sar;
	/* The gathered subcarriers, in the unused half of the FFT buffer (the FFT takes <= 1 KB). */
	const uint32_t *fft_bins = (const uint32_t *)worker->buf;
	uint32_t *gathered = (uint32_t *)worker->buf + 256;
	int16_t consts[5][8] __attribute__((aligned(16)));
	uint32_t rq32;
	int rot_re = (int)(rotation.re * (float)(1 << sh) + (rotation.re >= 0.0f ? 0.5f : -0.5f));
	int rot_im = (int)(rotation.im * (float)(1 << sh) + (rotation.im >= 0.0f ? 0.5f : -0.5f));
	float err_sum;
	unsigned int irq;

	for (unsigned int subcarrier = 0; subcarrier < vector_count; subcarrier++) {
		gathered[subcarrier] = fft_bins[ctx->binr[subcarrier]];
	}
	for (unsigned int i = 0; i < 8U; i++) {
		consts[0][i] = (int16_t)(constellation->k * 128U);
		consts[1][i] = (int16_t)(256U * constellation->k - 1U);
		consts[2][i] = (int16_t)(1U << (sh - 8U));
		consts[3][i] = (int16_t)0xff00;
		consts[4][i] = 128;
	}
	rq32 = (uint32_t)(uint16_t)rot_re | ((uint32_t)(uint16_t)rot_im << 16);
	veq_taps = e16_select(ctx, worker, veq);
	irq = arch_irq_lock();
	esp_sdr_pie_enable();
	{
		/* Squared error in units of 1 / U, U = 128 / s per unit of the constellation. */
		float acc = (float)veq_kernel(gathered, veq_taps, groups, sh, &rq32, consts);

		err_sum = acc * (constellation->s * constellation->s) * (1.0f / 16384.0f);
	}
	arch_irq_unlock(irq);
	levels_to_sink(k, gathered, vector_count, bps, constellation->q);
	*err += tail_symbols(ctx, worker, mod, rotation, k, vector_count, err_sum);
}
#endif

/*
 * The loops specialised by modulation, so that the constellation constants
 * fold, for the two that carry the data (from flash: internal RAM is short,
 * and a loop this tight runs from the cache); the others run the generic one.
 */
ESP_SDR_CODE(CHUNK, data_symbol_16)
static __attribute__((noinline)) void data_symbol_16(const struct ofdm_ctx *ctx,
						     struct ofdm_worker *worker, struct bitsink *k,
						     float *err)
{
#if defined(CONFIG_APP_OFDM_ESP_DSP) && OFDM_FFT16
	if (worker->q16 && ofdm_vec_enable && ctx->veq[0].sar != 0 && ctx->sc_err == NULL) {
		data_symbol_v(ctx, worker, OFDM_16QAM, k, err);
		return;
	}
#endif
	data_symbol_m(ctx, worker, OFDM_16QAM, k, err);
}

ESP_SDR_CODE(CHUNK, data_symbol_64)
static __attribute__((noinline)) void data_symbol_64(const struct ofdm_ctx *ctx,
						     struct ofdm_worker *worker, struct bitsink *k,
						     float *err)
{
#if defined(CONFIG_APP_OFDM_ESP_DSP) && OFDM_FFT16
	if (worker->q16 && ofdm_vec_enable && ctx->veq[1].sar != 0 && ctx->sc_err == NULL) {
		data_symbol_v(ctx, worker, OFDM_64QAM, k, err);
		return;
	}
#endif
	data_symbol_m(ctx, worker, OFDM_64QAM, k, err);
}

OFDM_HOT(CHUNK, data_symbol_any)
static void data_symbol_any(const struct ofdm_ctx *ctx, struct ofdm_worker *worker,
				     enum ofdm_mod mod, struct bitsink *k, float *err)
{
	data_symbol_m(ctx, worker, mod, k, err);
}

static inline void data_symbol(const struct ofdm_ctx *ctx, struct ofdm_worker *worker,
			       enum ofdm_mod mod, struct bitsink *k, float *err)
{
	if (mod == OFDM_64QAM) {
		data_symbol_64(ctx, worker, k, err);
	} else if (mod == OFDM_16QAM) {
		data_symbol_16(ctx, worker, k, err);
	} else {
		data_symbol_any(ctx, worker, mod, k, err);
	}
}

#if defined(CONFIG_APP_OFDM_ESP_DSP) && OFDM_FFT16
/* Rounded to 16 bit inline (lrintf() is a library call). */
static inline int16_t rnd16(float value)
{
	return (int16_t)(value + (value >= 0.0f ? 0.5f : -0.5f));
}

/*
 * The vector decoder's equalizer, from ctx->eq: in units where the constellation spacing is
 * 256 (a power of two, so slicing is an add, a clamp and a shift), times 2^sar for the
 * 16-bit multiply (sar 10 to 14: the slicing shift needs at least 8). Too big for that
 * (a very weak subcarrier): sar 0, the float decoder takes the frame.
 */
static void veq_build(struct ofdm_ctx *ctx)
{
	unsigned int channels = ctx->cfg.channels;

	for (unsigned int mod_index = 0; mod_index < 2U; mod_index++) {
		float factor = ctx->fscale * 128.0f / cons[mod_index ? OFDM_64QAM : OFDM_16QAM].s, fmax = 0.0f;
		int sar = 14;

		for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
			float abs_re = ctx->eq[subcarrier].re < 0.0f ? -ctx->eq[subcarrier].re : ctx->eq[subcarrier].re;
			float abs_im = ctx->eq[subcarrier].im < 0.0f ? -ctx->eq[subcarrier].im : ctx->eq[subcarrier].im;

			fmax = abs_re > fmax ? abs_re : fmax;
			fmax = abs_im > fmax ? abs_im : fmax;
		}
		fmax *= factor;
		while (sar >= 10 && fmax * (float)(1 << sar) > 30000.0f) {
			sar--;
		}
		if (sar < 10) {
			ctx->veq[mod_index].sar = 0;
			continue;
		}
		for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
			ctx->veq[mod_index].e[subcarrier][0] = rnd16(ctx->eq[subcarrier].re * factor * (float)(1 << sar));
			ctx->veq[mod_index].e[subcarrier][1] = rnd16(ctx->eq[subcarrier].im * factor * (float)(1 << sar));
		}
		ctx->veq[mod_index].sar = (int16_t)sar;
	}
}
#endif

bool ofdm_chavg;
bool ofdm_finerot = true;

/*
 * The channel does not change from frame to frame (the same cable, filters and gain); a
 * frame's own window start and carrier phase do. ctx->havg averages the pilots' response
 * over frames; each frame fits it a complex gain and a phase slope over the subcarriers
 * (its timing) against its own pilots, adds itself to the average in that frame of
 * reference, and takes the average, so turned, as its channel: 2 numbers from the pilots
 * instead of a noisy value per subcarrier. A poor fit (the gain or the path changed)
 * starts the average over. Returns false while it has too few frames (h unchanged).
 */
static bool chan_avg(struct ofdm_ctx *ctx, struct ofdm_cf *response)
{
	unsigned int channels = ctx->cfg.channels;
	struct ofdm_cf *average = ctx->havg, slope = {0.0f, 0.0f}, s = {0.0f, 0.0f}, zp = {0.0f, 0.0f};
	struct ofdm_cf phase, step, gain, gain_inv;
	float avg_energy = 0.0f, h_energy = 0.0f, theta, first_angle, blend, gain_sq;

	if (ctx->havg_n == 0U) {
		memcpy(average, response, channels * sizeof(response[0]));
		ctx->havg_n = 1;
		return false;
	}
	/* The slope: the step of h conj(av) between neighbouring subcarriers. */
	for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
		struct ofdm_cf product = {response[subcarrier].re * average[subcarrier].re + response[subcarrier].im * average[subcarrier].im,
				    response[subcarrier].im * average[subcarrier].re - response[subcarrier].re * average[subcarrier].im};

		if (subcarrier > 0U && sub_freq(channels, subcarrier) - sub_freq(channels, subcarrier - 1U) == 1) {
			slope.re += product.re * zp.re + product.im * zp.im;
			slope.im += product.im * zp.re - product.re * zp.im;
		}
		zp = product;
	}
	theta = (slope.re != 0.0f || slope.im != 0.0f) ? atan2f(slope.im, slope.re) : 0.0f;
	/* The gain: h against av turned by the slope, by least squares. */
	first_angle = -theta * (float)sub_freq(channels, 0);
	phase = (struct ofdm_cf){cosf(first_angle), sinf(first_angle)};
	step = (struct ofdm_cf){cosf(theta), -sinf(theta)};
	for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
		struct ofdm_cf product = {response[subcarrier].re * average[subcarrier].re + response[subcarrier].im * average[subcarrier].im,
				    response[subcarrier].im * average[subcarrier].re - response[subcarrier].re * average[subcarrier].im};

		product = cmul(product, phase);
		s.re += product.re;
		s.im += product.im;
		avg_energy += average[subcarrier].re * average[subcarrier].re + average[subcarrier].im * average[subcarrier].im;
		h_energy += response[subcarrier].re * response[subcarrier].re + response[subcarrier].im * response[subcarrier].im;
		if (subcarrier + 1U < channels) {
			for (int freq_step = sub_freq(channels, subcarrier + 1U) - sub_freq(channels, subcarrier); freq_step > 0; freq_step--) {
				phase = cmul(phase, step);
			}
		}
	}
	if (avg_energy <= 0.0f || h_energy <= 0.0f || s.re * s.re + s.im * s.im < 0.5f * avg_energy * h_energy) {
		/* Not the same channel any more: start over from this frame. */
		memcpy(average, response, channels * sizeof(response[0]));
		ctx->havg_n = 1;
		return false;
	}
	gain = (struct ofdm_cf){s.re / avg_energy, s.im / avg_energy};
	gain_sq = gain.re * gain.re + gain.im * gain.im;
	gain_inv = (struct ofdm_cf){gain.re / gain_sq, -gain.im / gain_sq};
	/* Up to 16 frames by count, then 1/16 of each new one. */
	blend = 1.0f / (float)(ctx->havg_n < 16U ? ctx->havg_n + 1U : 16U);
	phase = (struct ofdm_cf){cosf(-first_angle), sinf(-first_angle)};
	step = (struct ofdm_cf){step.re, -step.im};
	for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
		/* This frame's turn of the average: g exp(j th f). */
		struct ofdm_cf turn = cmul(gain, phase), turn_inv = cmul(gain_inv, (struct ofdm_cf){phase.re, -phase.im});
		struct ofdm_cf al_h = cmul(response[subcarrier], turn_inv);

		average[subcarrier].re += blend * (al_h.re - average[subcarrier].re);
		average[subcarrier].im += blend * (al_h.im - average[subcarrier].im);
		response[subcarrier] = cmul(average[subcarrier], turn);
		if (subcarrier + 1U < channels) {
			for (int freq_step = sub_freq(channels, subcarrier + 1U) - sub_freq(channels, subcarrier); freq_step > 0; freq_step--) {
				phase = cmul(phase, step);
			}
		}
	}
	if (ctx->havg_n < 0xffffU) {
		ctx->havg_n++;
	}
	return true;
}

/*
 * @p response smoothed over the neighbours (3 taps 1 2 1): a neighbour turned back by @p rho, the
 * mean phase step between subcarriers, per step of subcarrier frequency.
 */
static inline __attribute__((always_inline)) void channel_smooth(struct ofdm_ctx *ctx,
								 struct ofdm_cf *response, struct ofdm_cf rho)
{
	unsigned int channels = ctx->cfg.channels;
	struct ofdm_cf *smoothed = ctx->w0.buf, rho2;
	float magnitude = sqrtf(rho.re * rho.re + rho.im * rho.im);

	rho = magnitude > 0.0f ? (struct ofdm_cf){rho.re / magnitude, rho.im / magnitude}
			       : (struct ofdm_cf){1, 0};
	rho2 = (struct ofdm_cf){rho.re * rho.re - rho.im * rho.im, 2.0f * rho.re * rho.im};
	for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
		struct ofdm_cf acc = {2.0f * response[subcarrier].re, 2.0f * response[subcarrier].im};
		float weight = 2.0f;

		/* A neighbour df subcarriers away, turned back by rho^-df. */
		if (subcarrier > 0U) {
			struct ofdm_cf neighbour = sub_freq(channels, subcarrier) - sub_freq(channels, subcarrier - 1U) == 1
						   ? rho
						   : rho2;

			acc.re += response[subcarrier - 1].re * neighbour.re - response[subcarrier - 1].im * neighbour.im;
			acc.im += response[subcarrier - 1].re * neighbour.im + response[subcarrier - 1].im * neighbour.re;
			weight += 1.0f;
		}
		if (subcarrier + 1U < channels) {
			struct ofdm_cf neighbour = sub_freq(channels, subcarrier + 1U) - sub_freq(channels, subcarrier) == 1
						   ? rho
						   : rho2;

			acc.re += response[subcarrier + 1].re * neighbour.re + response[subcarrier + 1].im * neighbour.im;
			acc.im += response[subcarrier + 1].im * neighbour.re - response[subcarrier + 1].re * neighbour.im;
			weight += 1.0f;
		}
		/* The weight is 3 or 4 (the S3 FPU has no divide). */
		weight = weight > 3.5f ? 0.25f : 0.33333333f;
		smoothed[subcarrier] = (struct ofdm_cf){acc.re * weight, acc.im * weight};
	}
	memcpy(response, smoothed, channels * sizeof(response[0]));
}

/*
 * Channel per subcarrier from the pilots (into ctx->eq; equalizer() inverts it): each one's
 * known sign undone and its
 * window phase (rx.u) too, averaged; optionally smoothed over the neighbours
 * (3 taps 1 2 1, after taking out the phase slope between subcarriers that a
 * timing offset puts there); then conj(H) / |H|^2.
 */
ESP_SDR_CODE(EVENT, channel)
static void channel(struct ofdm_ctx *ctx, const uint32_t *words)
{
	unsigned int channels = ctx->cfg.channels, pilot_count = ctx->cfg.pilots;
	struct ofdm_cf *response = ctx->eq, rho = {0.0f, 0.0f};
	float weight = 1.0f / (float)pilot_count;

	struct ofdm_cf drift = {0.0f, 0.0f};

	float tsum = 0.0f;

	memset(response, 0, channels * sizeof(response[0]));
	for (unsigned int pilot = 0; pilot < pilot_count; pilot++) {
		struct ofdm_cf window_phase;

		take_slot(ctx, &ctx->w0, words, 1U + pilot, false);
		/* When the pilots were captured: a pilot read one period earlier counts as such. */
		tsum += ctx->w0.tslot;
		window_phase = ctx->w0.u;
		for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
			struct ofdm_cf bin = cmul(fft_out(ctx, &ctx->w0, ctx->binr[subcarrier]), window_phase);
			float sign = pn_sign(PILOT_SEED, subcarrier);

			/* Pilot p against the sum of the ones before: the phase step per slot. */
			if (pilot > 0U) {
				struct ofdm_cf q = response[subcarrier];

				drift.re += sign * (bin.re * q.re + bin.im * q.im);
				drift.im += sign * (bin.im * q.re - bin.re * q.im);
			}
			response[subcarrier].re += sign * weight * bin.re;
			response[subcarrier].im += sign * weight * bin.im;
		}
	}
	/* The sample clock drift's time reference: the channel is measured at the pilots. */
	ctx->rx.sref = tsum / (float)pilot_count;
	/*
	 * A residual carrier offset turns each pilot by the same step theta: the
	 * tracking starts undoing it, rate exp(-j theta) per slot, from the
	 * channel's reference halfway through the pilots (the average).
	 */
	{
		float theta = (drift.re != 0.0f || drift.im != 0.0f) ? atan2f(drift.im, drift.re) : 0.0f;
		float mid_angle = -0.5f * theta * (float)(pilot_count - 1U);

		ctx->w0.rate = (struct ofdm_cf){cosf(theta), -sinf(theta)};
		ctx->w0.trk = (struct ofdm_cf){cosf(mid_angle), sinf(mid_angle)};
	}
	/*
	 * The phase step between neighbouring subcarriers: a window d samples
	 * early in the prefix turns subcarrier k by -tau k d / N, the channel's
	 * delay adds to it. Kept as rx.delay for the fine timing.
	 */
	for (unsigned int subcarrier = 0; subcarrier + 1U < channels; subcarrier++) {
		if (sub_freq(channels, subcarrier + 1U) - sub_freq(channels, subcarrier) == 1) {
			rho.re += response[subcarrier + 1].re * response[subcarrier].re + response[subcarrier + 1].im * response[subcarrier].im;
			rho.im += response[subcarrier + 1].im * response[subcarrier].re - response[subcarrier + 1].re * response[subcarrier].im;
		}
	}
	ctx->rx.delay = (rho.re != 0.0f || rho.im != 0.0f)
				? -atan2f(rho.im, rho.re) * (float)ctx->rnfft / ESP_SDR_TAU_F
				: 0.0f;
	if (ofdm_chavg && chan_avg(ctx, response)) {
		return;
	}
	if (ctx->cfg.smooth) {
		channel_smooth(ctx, response, rho);
	}
}

/*
 * The channel ctx->eq holds (H, measured at a window @p shift samples earlier) as the
 * equalizer, conj(H') / |H'|^2: moving the window later by shift samples turns subcarrier
 * f by 2 pi f shift / N, and the carrier offset adds 2 pi eps shift to all of them.
 */
static void equalizer(struct ofdm_ctx *ctx, int shift)
{
	unsigned int channels = ctx->cfg.channels;
	struct ofdm_cf *response = ctx->eq, phase = {1.0f, 0.0f}, st = {1.0f, 0.0f};

	if (shift != 0) {
		float first_angle = ESP_SDR_TAU_F * (float)shift *
			   ((float)sub_freq(channels, 0) / (float)ctx->rnfft + ctx->rx.eps);
		float angle_step = ESP_SDR_TAU_F * (float)shift / (float)ctx->rnfft;

		phase = (struct ofdm_cf){cosf(first_angle), sinf(first_angle)};
		st = (struct ofdm_cf){cosf(angle_step), sinf(angle_step)};
	}
	for (unsigned int subcarrier = 0; subcarrier < channels; subcarrier++) {
		struct ofdm_cf turned = cmul(response[subcarrier], phase);
		float power = turned.re * turned.re + turned.im * turned.im, inv = power > 0.0f ? 1.0f / power : 0.0f;

		response[subcarrier] = (struct ofdm_cf){turned.re * inv, -turned.im * inv};
		if (subcarrier + 1U < channels) {
			for (int freq_step = sub_freq(channels, subcarrier + 1U) - sub_freq(channels, subcarrier); freq_step > 0; freq_step--) {
				phase = cmul(phase, st);
			}
		}
	}
#if defined(CONFIG_APP_OFDM_ESP_DSP) && OFDM_FFT16
	veq_build(ctx);
#endif
}

/* The DC level of the window: the mean of every 4th sample. */
static inline __attribute__((always_inline)) void dc_estimate(struct ofdm_rxstate *state,
							      const uint32_t *words,
							      size_t sample_count)
{
	int32_t sum_i = 0, sum_q = 0, count = 0;

	for (size_t k = 0; k < sample_count; k += 4) {
		sum_i += esp_sdr_rx_i(words[k]);
		sum_q += esp_sdr_rx_q(words[k]);
		count++;
	}
	state->dci = (sum_i + (sum_i >= 0 ? count / 2 : -count / 2)) / count;
	state->dcq = (sum_q + (sum_q >= 0 ? count / 2 : -count / 2)) / count;
}

/* The overlap: the same samples a period apart, turned by the carrier offset (into rx->cw). */
static inline __attribute__((always_inline)) void overlap_turn(struct ofdm_rxstate *state,
							       const uint32_t *words,
							       size_t sample_count, int per)
{
	int64_t corr_re = 0, corr_im = 0;
	float magnitude;

	state->cw = (struct ofdm_cf){1.0f, 0.0f};
	if ((int)sample_count <= per) {
		return;
	}
	for (int i = per; i < (int)sample_count; i++) {
		int a_i = esp_sdr_rx_i(words[i]) - state->dci, a_q = esp_sdr_rx_q(words[i]) - state->dcq;
		int b_i = esp_sdr_rx_i(words[i - per]) - state->dci;
		int b_q = esp_sdr_rx_q(words[i - per]) - state->dcq;

		corr_re += a_i * b_i + a_q * b_q;
		corr_im += a_q * b_i - a_i * b_q;
	}
	magnitude = sqrtf((float)corr_re * (float)corr_re + (float)corr_im * (float)corr_im);
	if (magnitude > 0.0f) {
		state->cw = (struct ofdm_cf){(float)corr_re / magnitude, (float)corr_im / magnitude};
	}
}

/*
 * Fine timing from the pilots: the window should sit in the middle of
 * the prefix, where a receive filter's ringing on either side clears it
 * (the preamble's plateau edge is only good to some samples). Moved,
 * and the channel measured again, if it is a sample or more off.
 */
static inline __attribute__((always_inline)) void fine_timing(struct ofdm_ctx *ctx,
							      struct ofdm_rx_info *info,
							      const uint32_t *words, int tlim)
{
	struct ofdm_rxstate *state = &ctx->rx;
	/* Later by how much more than half the prefix the window is early. */
	int shift = (int)lrintf(state->delay - (float)ctx->rcp / 2.0f);

	if (shift != 0 && shift > -(int)ctx->rcp && shift < (int)ctx->rcp &&
	    state->start + shift >= 0 && state->start + shift <= tlim) {
		state->start += shift;
		info->start = state->start;
		if (!ofdm_finerot) {
			/* Measured again at the new window. */
			ctx->w0.u = (struct ofdm_cf){1.0f, 0.0f};
			ctx->w0.wrapped = false;
			channel(ctx, words);
			shift = 0;
		}
	} else {
		shift = 0;
	}
	/* The channel turned to the new window (exactly: a whole number of samples). */
	equalizer(ctx, shift);
}

/* Header: BPSK, its bits repeated over the subcarriers and summed soft. */
static inline __attribute__((always_inline)) void header_decode(struct ofdm_ctx *ctx,
								const uint32_t *words, uint8_t *hdr)
{
	struct ofdm_rxstate *state = &ctx->rx;
	unsigned int channels = ctx->cfg.channels, header_bits = ctx->cfg.hdr_bits;
	unsigned int first_slot = 1U + ctx->cfg.pilots;

	memset(state->soft, 0, sizeof(state->soft));
	for (unsigned int symbol = 0; symbol < ctx->nhdr; symbol++) {
		struct ofdm_cf rotation;

		take_slot(ctx, &ctx->w0, words, first_slot + symbol, false);
		rotation = track_any(ctx, &ctx->w0, OFDM_BPSK);
		for (unsigned int k = 0; k < channels; k++) {
			state->soft[(symbol * channels + k) % header_bits] +=
				eq_rot(ctx, &ctx->w0, k, rotation.re, rotation.im).re;
		}
	}
	if (header_bits == 0U) {
		return;
	}
	memset(hdr, 0, (header_bits + 7U) / 8U);
	for (unsigned int k = 0; k < header_bits; k++) {
		if (state->soft[k] > 0.0f) {
			hdr[k >> 3] |= (uint8_t)(0x80U >> (k & 7U));
		}
	}
}

int ofdm_rx_begin(struct ofdm_ctx *ctx, const uint32_t *words, size_t sample_count, uint8_t *hdr,
		  struct ofdm_rx_info *info)
{
	return ofdm_rx_begin_period(ctx, words, sample_count, ctx->rlen, hdr, info);
}

ESP_SDR_CODE(EVENT, ofdm_rx_begin_period)
int ofdm_rx_begin_period(struct ofdm_ctx *ctx, const uint32_t *words, size_t sample_count,
			 size_t period, uint8_t *hdr, struct ofdm_rx_info *info)
{
	struct ofdm_rxstate *state = &ctx->rx;
	int per = (int)period, tmax = (int)sample_count - per;
	float best = 0.0f, angle = 0.0f;
	uint32_t start_time = clk(), search_time;

	int tlim = tmax;

	memset(info, 0, sizeof(*info));
	state->n = (int)sample_count;
	state->per = per;
	if ((int)sample_count >= per + (int)ctx->rnfft) {
		/*
		 * Every slot lies whole in the window or one period earlier: a start anywhere
		 * the search can still measure it will do, and so will the next copy's.
		 */
		tmax = tlim = (int)sample_count - (int)ctx->rnfft - 1;
	}
	if (tmax < 0) {
		return -1;
	}
	/* The frame repeats every rlen samples: one period (plus its prefix plateau) holds a start. */
	if (tmax > per + (int)ctx->rcp) {
		tmax = per + (int)ctx->rcp;
	}
	dc_estimate(state, words, sample_count);
	overlap_turn(state, words, sample_count, per);
	state->start = search(ctx, words, tmax, tlim, per, state->dci, state->dcq, &best, &angle);
	search_time = clk();
	info->prof[0] = search_time - start_time;
	info->metric = best;
	if (state->start < 0 || best < METRIC_MIN) {
		return -1;
	}
	/* Phase over half a symbol: half a turn per subcarrier spacing. */
	info->cfo_frac = angle / (ESP_SDR_TAU_F / 2.0f);
	info->cfo_hz = info->cfo_frac * ctx->spacing_hz;
	info->start = state->start;
	/* Cycles per receive sample. */
	state->eps = info->cfo_frac / (float)ctx->rnfft;
	rot_init(ctx, state->eps);
	state->gen++;
	/* Until channel() measures it from the pilots' capture times. */
	state->sref = 0.5f * (float)(1U + ctx->cfg.pilots);
	state->dslot = ofdm_sfo != 0 && ofdm_carrier_hz > 0.0f
			    ? (float)ofdm_sfo * info->cfo_hz / ofdm_carrier_hz * ESP_SDR_TAU_F *
				      (float)ctx->rslot / (float)ctx->rnfft
			    : 0.0f;
	angle = -ESP_SDR_TAU_F * state->eps * (float)ctx->rslot;
	state->us = (struct ofdm_cf){cosf(angle), sinf(angle)};
	ctx->w0.u = (struct ofdm_cf){1.0f, 0.0f};
	ctx->w0.wrapped = false;

	channel(ctx, words);
	fine_timing(ctx, info, words, tlim);
	header_decode(ctx, words, hdr);
	state->slot = 1U + ctx->cfg.pilots + ctx->nhdr;
	info->prof[1] = clk() - search_time;
	return 0;
}

/* Slot of payload symbol s (after the mid pilot one further). */
static inline unsigned int data_slot(const struct ofdm_ctx *ctx, unsigned int symbol)
{
	return ctx->rx.slot + symbol + (ctx->cfg.mid_pilot && symbol >= ctx->mid ? 1U : 0U);
}

void ofdm_rx_fork(const struct ofdm_ctx *ctx, struct ofdm_worker *worker, const uint32_t *words)
{
	unsigned int pilot_slot = ctx->rx.slot + ctx->mid;
	/* The window phase before the pilot's slot (take_slot() steps it once). */
	float angle = -ESP_SDR_TAU_F * ctx->rx.eps * (float)ctx->rslot * (float)(pilot_slot - 2U);
	struct ofdm_cf acc = {0.0f, 0.0f};
	float magnitude;

	worker->u = (struct ofdm_cf){cosf(angle), sinf(angle)};
	worker->wrapped = false;
	worker->rate = ctx->w0.rate;
	take_slot(ctx, worker, words, pilot_slot, false);
	/* The pilot equalized: its phase against the channel's is the one to undo. */
	for (unsigned int k = 0; k < ctx->cfg.channels; k++) {
		struct ofdm_cf point = eq_rot(ctx, worker, k, worker->u.re, worker->u.im);
		float sign = pn_sign(PILOT_SEED, k);

		acc.re += sign * point.re;
		acc.im += sign * point.im;
	}
	magnitude = sqrtf(acc.re * acc.re + acc.im * acc.im);
	worker->trk = magnitude > 0.0f ? (struct ofdm_cf){acc.re / magnitude, -acc.im / magnitude} : (struct ofdm_cf){1, 0};
}

void ofdm_rx_part(const struct ofdm_ctx *ctx, struct ofdm_worker *worker, const uint32_t *words,
		  enum ofdm_mod mod, unsigned int first_symbol, unsigned int end_symbol, uint8_t *bits, float *err)
{
	struct bitsink k = {.out = bits};

	for (unsigned int symbol = first_symbol; symbol < end_symbol; symbol++) {
		take_slot(ctx, worker, words, data_slot(ctx, symbol), true);
		data_symbol(ctx, worker, mod, &k, err);
	}
	sink_flush(&k);
}

float ofdm_rx_mer(const struct ofdm_ctx *ctx, float err)
{
	return 10.0f * log10f((float)ctx->ndata * (float)ctx->cfg.channels /
			      (err > 1e-12f ? err : 1e-12f));
}

void ofdm_rx_finish(struct ofdm_ctx *ctx, const uint32_t *words, enum ofdm_mod mod, uint8_t *bits,
		    struct ofdm_rx_info *info)
{
	float err = 0.0f;
	uint32_t start_time = clk();

	ofdm_rx_part(ctx, &ctx->w0, words, mod, 0, ctx->mid, bits, &err);
	if (ctx->mid < ctx->ndata) {
		/* On one CPU too: re-anchored on the mid pilot. */
		size_t off = (size_t)ctx->mid * ctx->cfg.channels * ofdm_mod_bits(mod) / 8U;

		ofdm_rx_fork(ctx, &ctx->w0, words);
		ofdm_rx_part(ctx, &ctx->w0, words, mod, ctx->mid, ctx->ndata, bits + off, &err);
	}
	info->prof[2] = clk() - start_time;
	info->mer_db = ofdm_rx_mer(ctx, err);
}
