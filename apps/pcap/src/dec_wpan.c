/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The IEEE 802.15.4 decoder of apps/pcap (decode.h): a closed burst at 4 MS/s, one at 2 MS/s
 * (the channel mode's) read at 4 MS/s, or the band between two neighbouring channels of the bank
 * recombined from both (doc/modem/burst-gating.md), streamed through a receiver of the software O-QPSK
 * PHY (lib/ieee802154/ieee154_phy.c). Every frame
 * comes out once, with its FCS verdict (bad ones only when asked), its first preamble sample (of
 * a pair: an index into lo), a carrier offset estimate, its mean power and the 802.15.4 channel
 * of the frequency it was decoded on. Plain C, no Zephyr: tests/unit/pcap_wpan runs it on
 * native_sim.
 */

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/ieee154_phy.h>

#include "dec_util.h"
#include "decode.h"

/* The only rate the PHY runs at: 2 samples a chip. */
#define WPAN_RATE_HZ 4000000U
/*
 * The channel mode's rate, the C6's boxcar over one chip: every other sample of the PHY's rate
 * interpolated on the way in (cubic midpoints). The PHY decodes that, from any offset of the
 * boxcar to the chips, down to the SNR it needs at 4 MS/s (some 6 dB).
 */
#define WPAN_HALF_HZ 2000000U

/* Frames of the two-neighbour combination (or of an interpolated burst) fed at a time. */
#define CHUNK_FRAMES 1024U

/*
 * The carrier offset is estimated over the frame's first CFO_SPAN samples inside the stream
 * (the SHR is 640 of them, every frame at least 1408), given at least CFO_MIN.
 */
#define CFO_SPAN 2048U
#define CFO_MIN  256U

/* The 2.4 GHz grid: 2405 MHz + 5 MHz (c - 11), c = 11 .. 26, a frequency within +-100 kHz. */
#define CHAN_BASE_HZ 2405000000LL
#define CHAN_STEP_HZ 5000000LL
#define CHAN_TOL_HZ  100000LL
#define CHAN_FIRST   11
#define CHAN_COUNT   16

/* What dec_wpan_scratch() asks for. */
struct scratch {
	struct ieee154_phy_rx rx;
	/* A chunk of the combination, being fed to the receiver. */
	int16_t chunk[2U * CHUNK_FRAMES];
	/* A frame's samples for its estimates (of a pair: recombined). */
	int16_t span[2U * CFO_SPAN];
	/* The packet going out, and a bad one held back for a good copy of it. */
	struct dec_wpan_pkt pkt, held;
};

/*
 * The stream a receiver is fed: one burst (hi NULL), or the combination of lo and hi over the
 * frames both hold, from absolute frame base_m, n frames. Sample 0 of the stream is sample
 * start_in_lo of lo (0 for one burst), where the packets' start counts from. half: lo is at
 * WPAN_HALF_HZ, the stream twice its samples at WPAN_RATE_HZ.
 */
struct stream {
	const struct burst *lo, *hi;
	uint64_t base_m;
	uint32_t n;
	int32_t start_in_lo;
	bool half;
};

struct ctx {
	struct stream st;
	struct scratch *s;
	dec_wpan_emit emit;
	void *user;
	int count;
	uint8_t channel;
	bool combined;
	/* s->held waits for the other phase tracker's verdict on the frame ending at held_end. */
	bool held;
	uint32_t held_end;
	uint8_t *preamble_run;
};

static inline int16_t sat16(int32_t value)
{
	return (int16_t)(value > INT16_MAX ? INT16_MAX : (value < INT16_MIN ? INT16_MIN : value));
}

/*
 * The band centred between channels k (@p lower) and k + 1 (@p upper) at the same 4 MS/s,
 * @p frame_count frames from absolute frame index m = @p first_frame (doc/modem/burst-gating.md):
 * z[m] = lower[m] exp(-j pi m / 2) + upper[m] exp(+j pi m / 2), the factors by m mod 4 being
 * 1, -j, -1, j for lower and 1, j, -1, -j for upper, saturated to int16.
 * Both bursts must hold the frames. Not static: the unit test checks the convention on tones.
 */
void dec_wpan_combine(const struct burst *lower, const struct burst *upper, uint64_t first_frame,
		      uint32_t frame_count, int16_t *out)
{
	const int16_t *lower_iq = lower->iq + 2U * (uint32_t)(first_frame - lower->m0);
	const int16_t *upper_iq = upper->iq + 2U * (uint32_t)(first_frame - upper->m0);
	unsigned int phase = (unsigned int)(first_frame & 3U);

	for (uint32_t i = 0; i < frame_count; i++, lower_iq += 2, upper_iq += 2, out += 2) {
		int32_t lower_i = lower_iq[0], lower_q = lower_iq[1], upper_i = upper_iq[0],
			upper_q = upper_iq[1], sum_i, sum_q;

		switch (phase) {
		case 0:
			sum_i = lower_i + upper_i;
			sum_q = lower_q + upper_q;
			break;
		case 1: /* -j lo = (aq, -ai), j hi = (-bq, bi) */
			sum_i = lower_q - upper_q;
			sum_q = upper_i - lower_i;
			break;
		case 2:
			sum_i = -lower_i - upper_i;
			sum_q = -lower_q - upper_q;
			break;
		default: /* j lo = (-aq, ai), -j hi = (bq, -bi) */
			sum_i = upper_q - lower_q;
			sum_q = lower_i - upper_i;
			break;
		}
		out[0] = sat16(sum_i);
		out[1] = sat16(sum_q);
		phase = (phase + 1U) & 3U;
	}
}

/*
 * Samples [from, from + count) at WPAN_RATE_HZ of burst @p burst at WPAN_HALF_HZ: the even ones its
 * own, the odd ones the cubic midpoints (9 (x[s] + x[s + 1]) - x[s - 1] - x[s + 2]) / 16 (s the
 * source index), the burst zero beyond its ends.
 */
static void interpolate(const struct burst *burst, uint32_t from, uint32_t count, int16_t *out)
{
	const int16_t *samples = burst->iq;
	const uint32_t burst_samples = burst->n;

	for (uint32_t i = from; i < from + count; i++, out += 2) {
		uint32_t source_index = i / 2U;

		if ((i & 1U) == 0U) {
			out[0] = samples[2U * source_index];
			out[1] = samples[2U * source_index + 1U];
			continue;
		}
		for (uint32_t component = 0; component < 2U; component++) {
			int32_t at_index = samples[2U * source_index + component];
			int32_t at_next = source_index + 1U < burst_samples
						  ? samples[2U * (source_index + 1U) + component]
						  : 0;
			int32_t at_prev = source_index > 0U
						  ? samples[2U * (source_index - 1U) + component]
						  : 0;
			int32_t at_after = source_index + 2U < burst_samples
						   ? samples[2U * (source_index + 2U) + component]
						   : 0;

			out[component] =
				sat16((9 * (at_index + at_next) - at_prev - at_after) / 16);
		}
	}
}

/*
 * Samples [from, from + count) of the stream: in the burst itself, or interpolated or
 * recombined into buf.
 */
static const int16_t *stream_get(const struct stream *stream, uint32_t from, uint32_t count,
				 int16_t *buf)
{
	if (stream->half) {
		interpolate(stream->lo, from, count, buf);
		return buf;
	}
	if (stream->hi == NULL) {
		return stream->lo->iq + 2U * from;
	}
	dec_wpan_combine(stream->lo, stream->hi, stream->base_m + from, count, buf);
	return buf;
}

/* Sum of I^2 + Q^2 over count interleaved samples. */
static uint64_t power_sum(const int16_t *iq_pairs, uint32_t count)
{
	uint64_t acc = 0;

	for (uint32_t i = 0; i < count; i++) {
		int32_t i_value = iq_pairs[2U * i], q_value = iq_pairs[2U * i + 1U];

		acc += (uint32_t)(i_value * i_value) + (uint32_t)(q_value * q_value);
	}
	return acc;
}

/* Mean I^2 + Q^2 over the stream's samples [from, to), CFO_SPAN at a time. */
static float stream_power(const struct stream *stream, struct scratch *scratch, uint32_t from,
			  uint32_t to_sample)
{
	uint64_t acc = 0;

	if (to_sample <= from) {
		return 0.0f;
	}
	for (uint32_t position = from; position < to_sample; position += CFO_SPAN) {
		uint32_t cnt = to_sample - position < CFO_SPAN ? to_sample - position : CFO_SPAN;

		acc += power_sum(stream_get(stream, position, cnt, scratch->span), cnt);
	}
	return (float)acc / (float)(to_sample - from);
}

/*
 * Carrier offset, Hz, of O-QPSK samples at 2 a chip (ieee154_dsp_cfo() in float, as the P4's FPU
 * computes it): x[n] conj(x[n - 2]) turns by +-90 degrees a chip (MSK) plus tau f T, T = 0.5 us;
 * its square loses the sign and its mean points at 180 degrees + 2 tau f T, whatever the chips.
 * The mean is removed first (carrier feedthrough sits at the channel's centre). Unambiguous
 * within +-500 kHz.
 */
static int32_t cfo_estimate(const int16_t *iq_pairs, uint32_t sample_count)
{
	int64_t sum_i = 0, sum_q = 0;
	float square_re = 0.0f, square_im = 0.0f, mean_i, mean_q;

	if (sample_count < 3U) {
		return 0;
	}
	for (uint32_t k = 0; k < sample_count; k++) {
		sum_i += iq_pairs[2U * k];
		sum_q += iq_pairs[2U * k + 1U];
	}
	mean_i = (float)sum_i / (float)sample_count;
	mean_q = (float)sum_q / (float)sample_count;
	for (uint32_t k = 2; k < sample_count; k++) {
		float cur_i = (float)iq_pairs[2U * k] - mean_i,
		      cur_q = (float)iq_pairs[2U * k + 1U] - mean_q;
		float lag_i = (float)iq_pairs[2U * k - 4U] - mean_i,
		      lag_q = (float)iq_pairs[2U * k - 3U] - mean_q;
		/* z = x conj(y), scaled so that the sums of its square stay in float's range. */
		float prod_re = (cur_i * lag_i + cur_q * lag_q) * (1.0f / 32768.0f);
		float prod_im = (cur_q * lag_i - cur_i * lag_q) * (1.0f / 32768.0f);

		square_re += prod_re * prod_re - prod_im * prod_im;
		square_im += 2.0f * prod_re * prod_im;
	}
	if (square_re == 0.0f && square_im == 0.0f) {
		return 0;
	}
	/* arg(-S) = 2 tau f T */
	return (int32_t)lrintf(atan2f(-square_im, -square_re) / (ESP_SDR_TAU_F * 1e-6f));
}

/* Chip j (0, 1, ... from the first preamble chip) of a frame as +-1: SHR, PHR, then the PSDU. */
static int chip_pm(const uint8_t *psdu, uint8_t len, uint32_t j)
{
	uint32_t byte_index = j / 64U;
	uint8_t byte_value =
		byte_index < 4U
			? 0x00U
			: (byte_index == 4U ? 0xA7U
					    : (byte_index == 5U ? len : psdu[byte_index - 6U]));
	uint32_t symbol_chips =
		ieee154_phy_chips((j % 64U) < 32U ? (byte_value & 0xFU) : (byte_value >> 4));

	return ((symbol_chips >> (31U - j % 32U)) & 1U) != 0U ? 1 : -1;
}

/*
 * The same at 2 MS/s, the C6's boxcar over each chip, aided by the frame's chips: the phase
 * from sample to sample over the frame (sample @p first on its first chip), less what the chips
 * turn (O-QPSK as MSK: chip j turns the phase by (-1)^(j + 1) c[j] c[j - 1] 90 degrees), over
 * the samples. Each step stays within +-180 degrees whatever the boxcar's offset to the chips,
 * for an offset within +-250 kHz.
 */
static int32_t cfo_estimate_half(const struct burst *burst, uint32_t first, const uint8_t *psdu,
				 uint8_t len)
{
	const uint32_t nchips = (6U + len) * 64U;
	uint32_t end = first + nchips < burst->n ? first + nchips : burst->n;
	int64_t meas = 0, chips = 0;

	if (end < first + 2U + CFO_MIN / 2U) {
		return 0;
	}
	for (uint32_t k = first + 2U; k < end; k++) {
		const int16_t *pair = &burst->iq[2U * k];

		meas += dec_step(pair[-2], pair[-1], pair[0], pair[1]);
		/* A binary angle: 90 degrees are 16384. */
		chips += ((k - first) & 1U ? 16384 : -16384) * chip_pm(psdu, len, k - first) *
			 chip_pm(psdu, len, k - first - 1U);
	}
	return (int32_t)lrintf(dec_angle_hz((float)(meas - chips) / (float)(end - first - 2U),
					    (float)WPAN_HALF_HZ));
}

/* The packet of a frame the receiver just completed, its estimates from the stream. */
static void describe(struct ctx *ctx, struct dec_wpan_pkt *pkt, const uint8_t *psdu, uint8_t len,
		     int lqi, bool fcs_ok, uint32_t end)
{
	const struct stream *stream = &ctx->st;
	/* Position 0 of the receiver is sample 0 of the stream. */
	int32_t start = (int32_t)ieee154_phy_rx_frame_start_i(&ctx->s->rx);
	uint32_t from = start < 0 ? 0U : (uint32_t)start;
	uint32_t to_sample = end < stream->n ? end : stream->n;

	memset(pkt, 0, sizeof(*pkt));
	pkt->len = len;
	memcpy(pkt->psdu, psdu, len);
	pkt->fcs_ok = fcs_ok;
	pkt->lqi = (uint8_t)(lqi < 0 ? 0 : (lqi > 255 ? 255 : lqi));
	pkt->start = (stream->half ? start / 2 : start) + stream->start_in_lo;
	pkt->channel = ctx->channel;
	pkt->combined = ctx->combined;
	if (to_sample > from) {
		uint32_t cnt = to_sample - from < CFO_SPAN ? to_sample - from : CFO_SPAN;

		if (stream->half) {
			pkt->offset_hz = cfo_estimate_half(stream->lo, from / 2U, psdu, len);
		} else if (cnt >= CFO_MIN) {
			pkt->offset_hz =
				cfo_estimate(stream_get(stream, from, cnt, ctx->s->span), cnt);
		}
		pkt->power = stream_power(stream, ctx->s, from, to_sample);
	}
}

static void put(struct ctx *ctx, const struct dec_wpan_pkt *pkt)
{
	ctx->count++;
	ctx->emit(pkt, ctx->user);
}

/*
 * A frame from the receiver. One whose FCS failed is held back: the other phase tracker may
 * still complete the same frame (an end within IEEE154_PHY_DUP_SAMPLES) with a good FCS, and that
 * copy replaces it. Anything later, or the end of the stream, lets it go.
 */
static void frame(struct ctx *ctx, const uint8_t *psdu, uint8_t len, int lqi, bool fcs_ok)
{
	struct scratch *scratch = ctx->s;
	uint32_t end = ieee154_phy_rx_position_i(&scratch->rx);

	if (ctx->held) {
		if ((int32_t)(end - ctx->held_end) <= IEEE154_PHY_DUP_SAMPLES) {
			if (fcs_ok) {
				ctx->held = false;
				describe(ctx, &scratch->pkt, psdu, len, lqi, true, end);
				put(ctx, &scratch->pkt);
			}
			return;
		}
		ctx->held = false;
		put(ctx, &scratch->held);
	}
	if (fcs_ok) {
		describe(ctx, &scratch->pkt, psdu, len, lqi, true, end);
		put(ctx, &scratch->pkt);
	} else {
		describe(ctx, &scratch->held, psdu, len, lqi, false, end);
		ctx->held = true;
		ctx->held_end = end;
	}
}

static void on_good(const uint8_t *psdu, uint8_t len, int lqi, void *user)
{
	frame(user, psdu, len, lqi, true);
}

static void on_any(const uint8_t *psdu, uint8_t len, int lqi, bool fcs_ok, void *user)
{
	frame(user, psdu, len, lqi, fcs_ok);
}

/*
 * A fresh receiver for the stream, delivering good frames or all of them. The PHY's chip tables
 * are built on the first run (the decoders run on one thread; ieee154_phy_init() writes the same
 * values whenever it runs).
 */
static void receiver_start(struct ctx *ctx, bool keep_bad)
{
	static bool tables;

	if (!tables) {
		ieee154_phy_init();
		tables = true;
	}
	ieee154_phy_rx_init(&ctx->s->rx);
	if (keep_bad) {
		ieee154_phy_set_all_cb_i(&ctx->s->rx, on_any, ctx);
	} else {
		ieee154_phy_set_rx_cb_i(&ctx->s->rx, on_good, ctx);
	}
}

/* The stream is over: a frame still held back goes out. */
static int receiver_end(struct ctx *ctx)
{
	if (ctx->held) {
		ctx->held = false;
		put(ctx, &ctx->s->held);
	}
	if (ctx->preamble_run != NULL) {
		*ctx->preamble_run = ieee154_phy_rx_preamble_run_i(&ctx->s->rx);
	}
	return ctx->count;
}

static int check_scratch(void *scratch, size_t scratch_len)
{
	if (scratch == NULL || scratch_len < sizeof(struct scratch)) {
		return -ENOMEM;
	}
	if (((uintptr_t)scratch & (sizeof(void *) - 1U)) != 0U) {
		return -EINVAL;
	}
	return 0;
}

size_t dec_wpan_scratch(uint32_t sample_count)
{
	(void)sample_count;
	return sizeof(struct scratch);
}

int dec_wpan_run(const struct burst *burst, const struct dec_wpan_cfg *cfg, void *scratch,
		 size_t scratch_len, dec_wpan_emit emit, void *user)
{
	struct ctx ctx;
	int ret;

	if (burst == NULL || cfg == NULL || emit == NULL) {
		return -EINVAL;
	}
	if (burst->rate_hz != WPAN_RATE_HZ && burst->rate_hz != WPAN_HALF_HZ) {
		return -ENOTSUP;
	}
	ret = check_scratch(scratch, scratch_len);
	if (ret != 0) {
		return ret;
	}
	if (burst->n == 0U || burst->iq == NULL) {
		return 0;
	}
	memset(&ctx, 0, sizeof(ctx));
	ctx.st.lo = burst;
	ctx.st.base_m = burst->m0;
	ctx.st.n = burst->n;
	ctx.st.half = burst->rate_hz == WPAN_HALF_HZ;
	ctx.s = scratch;
	ctx.emit = emit;
	ctx.user = user;
	ctx.preamble_run = cfg->preamble_run;
	ctx.channel = (uint8_t)dec_wpan_channel(burst->freq_hz);
	receiver_start(&ctx, cfg->keep_bad);
	if (!ctx.st.half) {
		ieee154_phy_rx_block_i(&ctx.s->rx, burst->iq, burst->n);
		return receiver_end(&ctx);
	}
	ctx.st.n = 2U * burst->n;
	for (uint32_t off = 0; off < ctx.st.n; off += CHUNK_FRAMES) {
		uint32_t cnt = ctx.st.n - off < CHUNK_FRAMES ? ctx.st.n - off : CHUNK_FRAMES;

		interpolate(burst, off, cnt, ctx.s->chunk);
		ieee154_phy_rx_block_i(&ctx.s->rx, ctx.s->chunk, cnt);
	}
	return receiver_end(&ctx);
}

int dec_wpan_run_pair(const struct burst *lower, const struct burst *upper,
		      const struct dec_wpan_cfg *cfg, void *scratch, size_t scratch_len,
		      dec_wpan_emit emit, void *user)
{
	struct ctx ctx;
	uint64_t from, to_frame;
	int ret;

	if (lower == NULL || upper == NULL || cfg == NULL || emit == NULL) {
		return -EINVAL;
	}
	/* Neighbours on the bank's grid; the last channel and channel 0 are neighbours too. */
	if (lower->channels != upper->channels ||
	    !(lower->chan + 1U == upper->chan ||
	      (lower->chan + 1U == lower->channels && upper->chan == 0U))) {
		return -EINVAL;
	}
	if (lower->rate_hz != WPAN_RATE_HZ || upper->rate_hz != WPAN_RATE_HZ) {
		return -ENOTSUP;
	}
	ret = check_scratch(scratch, scratch_len);
	if (ret != 0) {
		return ret;
	}
	if (lower->n == 0U || upper->n == 0U || lower->iq == NULL || upper->iq == NULL) {
		return 0;
	}
	from = lower->m0 > upper->m0 ? lower->m0 : upper->m0;
	to_frame = lower->m0 + lower->n < upper->m0 + upper->n ? lower->m0 + lower->n
							       : upper->m0 + upper->n;
	if (to_frame <= from) {
		return 0;
	}
	memset(&ctx, 0, sizeof(ctx));
	ctx.st.lo = lower;
	ctx.st.hi = upper;
	ctx.st.base_m = from;
	ctx.st.n = (uint32_t)(to_frame - from);
	ctx.st.start_in_lo = (int32_t)(from - lower->m0);
	ctx.s = scratch;
	ctx.emit = emit;
	ctx.user = user;
	ctx.preamble_run = cfg->preamble_run;
	ctx.channel = (uint8_t)dec_wpan_channel((lower->freq_hz + upper->freq_hz) / 2U);
	ctx.combined = true;
	receiver_start(&ctx, cfg->keep_bad);
	for (uint32_t off = 0; off < ctx.st.n; off += CHUNK_FRAMES) {
		uint32_t cnt = ctx.st.n - off < CHUNK_FRAMES ? ctx.st.n - off : CHUNK_FRAMES;

		dec_wpan_combine(lower, upper, from + off, cnt, ctx.s->chunk);
		ieee154_phy_rx_block_i(&ctx.s->rx, ctx.s->chunk, cnt);
	}
	return receiver_end(&ctx);
}

int dec_wpan_channel(uint64_t freq_hz)
{
	int64_t from_base_hz = (int64_t)freq_hz - CHAN_BASE_HZ, k, off;

	if (from_base_hz < -CHAN_TOL_HZ) {
		return 0;
	}
	k = (from_base_hz + CHAN_STEP_HZ / 2) / CHAN_STEP_HZ;
	if (k >= CHAN_COUNT) {
		return 0;
	}
	off = from_base_hz - k * CHAN_STEP_HZ;
	if (off < -CHAN_TOL_HZ || off > CHAN_TOL_HZ) {
		return 0;
	}
	return CHAN_FIRST + (int)k;
}

uint64_t dec_wpan_freq(int channel)
{
	if (channel < CHAN_FIRST || channel >= CHAN_FIRST + CHAN_COUNT) {
		return 0;
	}
	return (uint64_t)(CHAN_BASE_HZ + CHAN_STEP_HZ * (channel - CHAN_FIRST));
}
