/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The stream thread and the survey (doc/modem/burst-gating.md, "Survey assembler"). The radio's blocks
 * come here: in the survey the C6's gapless segment blocks go through the fixed-point channelizer
 * and burst detector (include/zsdr/zsdr_pfbq.h, PIE on the P4: this is the one thread that
 * uses it, pinned to its core), each channel's opening is assembled into a burst (burst.h) until it
 * closes, a signal that opens BURST_WIDE_MIN or more adjacent channels at once is kept as one
 * wideband burst without samples, and the C6's width records are joined into wideband runs; in the
 * channel mode the blocks go to narrow.c. Closed bursts go to the decoder.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "app.h"
#include <zsdr/zsdr_pfbq.h>
#include <zsdr/zsdr_seg.h>
#include "radio.h"

LOG_MODULE_REGISTER(survey, LOG_LEVEL_INF);

#define STREAM_STACK 4096
#define STREAM_PRIO  5
/* Working memory of the filterbank and the detector: every supported M fits (M 80 needs some
 * 42 KB, M 20 some 11 KB).
 */
#define CHAN_MEM     (64U * 1024U)
/* Output scale: a full-scale carrier (512 raw units) in its channel gives 16384. */
#define CHAN_GAIN    32.0f
/* No block for this long: the stream stopped, its last quad and block go out. */
#define IDLE_MS      20
/* Blocks waiting for the thread (radio pool slots). */
#define BLOCK_Q      12
/* Frames one take may hand over (a detector event holds two blocks of 16 frames at most). */
#define TAKE_MAX     64U
/* Width records closer than this (pairs at 80 MS/s) join one run. */
#define WIDE_JOIN    1600U
/*
 * A hole in the C6's stream this long (pairs at 80 MS/s, half as many at 40: two 10 us
 * windows) ends every open burst there; a shorter one is zero filled (a burst's samples keep
 * their time). Without that, a channel the detector keeps open over the hole would fill its
 * burst with zeros.
 */
#define HOLE_PAIRS   1600U

K_MSGQ_DEFINE(block_q, sizeof(uint8_t *), BLOCK_Q, 4);
static K_THREAD_STACK_DEFINE(stream_stack, STREAM_STACK);
static struct k_thread stream_thread;
static uint8_t chan_mem[CHAN_MEM] __aligned(16);

enum cmd {
	CMD_NONE,
	CMD_SURVEY,
	CMD_NARROW,
	CMD_STOP,
};

/* A channel: the burst it assembles, the frame after its last sample, why it waits. */
struct chan_st {
	struct burst *b;
	uint64_t next;
	/* Cut (no buffer, or full): nothing more until it closes. In a wideband run. */
	bool skip, wide;
	bool loud_set;
	/* Its burst ended at a hole while the detector kept it open: the next samples start one. */
	bool resume;
};

static struct {
	/* The command for the thread, its argument, the thread's answer. */
	atomic_t cmd;
	uint64_t arg_hz;
	uint32_t arg_rate;
	int result;
	struct k_sem done;
	/* What runs: 0, CMD_SURVEY or CMD_NARROW. */
	int mode;

	struct zsdr_pfbq pfb;
	struct zsdr_detq det;
	struct zsdr_seg_track track;
	uint16_t m;
	/* The C6's rate: 80 MS/s over decim (1, or 2 at 40 MS/s). */
	uint32_t decim;
	uint32_t rate_hz, spacing_hz;
	/* The channels kept: the host's mask (app_cfg.mask) on this bank's channel numbers. */
	uint32_t mask[3];
	uint64_t centre_hz;
	float ratio;
	bool anchored;
	uint8_t gain;
	uint32_t decided;
	struct chan_st ch[ZSDR_PFB_M_MAX];
	/* The wideband run in progress: its span in frequency order, first and last frame, power. */
	struct {
		bool on;
		uint16_t lo, hi;
		uint64_t first, last;
		float power, floor;
	} wide;
	/* The C6's width records being joined. */
	struct wide_run wr;
	bool wr_on;
} sv;

/* ---- channels in frequency order ---- */

/* Channel k's offset from the centre in channel spacings: k up to M / 2 above, the rest below. */
static int chan_offset(unsigned int k)
{
	return k <= sv.m / 2U ? (int)k : (int)k - (int)sv.m;
}

/* Position in frequency order (0 is the lowest channel) and back. */
static unsigned int chan_pos(unsigned int k)
{
	return (unsigned int)(chan_offset(k) + (int)sv.m / 2 - 1);
}

static unsigned int pos_chan(unsigned int position)
{
	int offset = (int)position - ((int)sv.m / 2 - 1);

	return offset >= 0 ? (unsigned int)offset : (unsigned int)(offset + (int)sv.m);
}

static uint64_t chan_hz(unsigned int k)
{
	return (uint64_t)((int64_t)sv.centre_hz + (int64_t)chan_offset(k) * sv.spacing_hz);
}

/* ---- bursts ---- */

static void queue(struct chan_st *chan)
{
	struct burst *burst = chan->b;

	chan->b = NULL;
	if (burst == NULL) {
		return;
	}
	/* Only quiet frames (a channel resumed after a hole that never got loud again): nothing. */
	if (!chan->loud_set) {
		burst_put(burst);
		return;
	}
	if (burst->n == 0U || decoder_put(burst) != 0) {
		app_stats.bursts_lost += burst->n != 0U ? 1U : 0U;
		burst_put(burst);
		return;
	}
	app_stats.bursts++;
}

static void open_burst(unsigned int k, const struct zsdr_detq_ev *event)
{
	struct chan_st *chan = &sv.ch[k];
	struct burst *burst = burst_get();

	if (burst == NULL) {
		app_stats.bursts_lost++;
		chan->skip = true;
		return;
	}
	burst->chan = (uint16_t)k;
	burst->channels = sv.m;
	burst->rate_hz = sv.rate_hz;
	burst->freq_hz = chan_hz(k);
	burst->floor = event->floor;
	burst->gain = sv.gain;
	chan->b = burst;
	chan->skip = false;
	chan->loud_set = false;
	/* A neighbour open as well: this may be the skirt of a wider signal, or that its. */
	for (int direction = -1; direction <= 1; direction += 2) {
		unsigned int position = chan_pos(k);

		if ((direction < 0 && position == 0U) || (direction > 0 && position + 1U >= sv.m)) {
			continue;
		}
		struct chan_st *neighbour =
			&sv.ch[pos_chan((unsigned int)((int)position + direction))];

		if (neighbour->b != NULL) {
			neighbour->b->flags |= BURST_F_NEIGHBOUR;
			burst->flags |= BURST_F_NEIGHBOUR;
		}
	}
}

/* Words, four at a time: the P4's memcpy() is the ROM's, some 5.5 cycles a byte. */
static void copy_words(uint32_t *dst, const uint32_t *src, uint32_t word_count)
{
	for (; word_count >= 4U; word_count -= 4U, dst += 4, src += 4) {
		uint32_t word0 = src[0], word1 = src[1], word2 = src[2], word3 = src[3];

		dst[0] = word0;
		dst[1] = word1;
		dst[2] = word2;
		dst[3] = word3;
	}
	for (; word_count > 0U; word_count--) {
		*dst++ = *src++;
	}
}

static void zero_words(uint32_t *dst, uint32_t word_count)
{
	for (; word_count > 0U; word_count--) {
		*dst++ = 0U;
	}
}

/*
 * Samples of a frame run from frame @p first_frame into the channel's burst, a gap before it zero
 * filled.
 */
static bool append(struct chan_st *chan, const int16_t *iq_pairs, uint32_t sample_count,
		   uint64_t first_frame)
{
	struct burst *burst = chan->b;

	if (burst->n == 0U) {
		burst->m0 = first_frame;
		chan->next = first_frame;
	}
	if (first_frame > chan->next) {
		uint64_t gap = first_frame - chan->next;

		if (burst->n + gap > BURST_MAX_SAMPLES) {
			return false;
		}
		zero_words((uint32_t *)burst->iq + burst->n, (uint32_t)gap);
		burst->n += (uint32_t)gap;
		burst->flags |= BURST_F_TRANSIENT;
	} else if (first_frame < chan->next) {
		/* Frames already taken (cannot happen with the detector's own order): skip them. */
		uint64_t back = chan->next - first_frame;

		if (back >= sample_count) {
			return true;
		}
		iq_pairs += 2U * back;
		sample_count -= (uint32_t)back;
	}
	sample_count = MIN(sample_count, BURST_MAX_SAMPLES - burst->n);
	copy_words((uint32_t *)burst->iq + burst->n, (const uint32_t *)iq_pairs, sample_count);
	burst->n += sample_count;
	chan->next = burst->m0 + burst->n;
	return burst->n < BURST_MAX_SAMPLES;
}

/* A channel to send at a block's end (zsdr_detq_cb): its frames into its burst. */
static void det_cb(const struct zsdr_detq *detq, const struct zsdr_detq_ev *event, void *user)
{
	static int16_t take[2U * TAKE_MAX] __aligned(4);
	struct chan_st *chan = &sv.ch[event->chan];
	uint32_t pos = 0, take_flags, before;
	uint64_t first_frame;
	unsigned int take_samples;

	ARG_UNUSED(user);
	if (event->chan >= sv.m || (sv.mask[event->chan / 32U] & BIT(event->chan % 32U)) == 0U) {
		return;
	}
	if (chan->wide) {
		return;
	}
	if ((event->flags & ZSDR_DET_OPEN) != 0U) {
		queue(chan);
		open_burst(event->chan, event);
	} else if (chan->resume && chan->b == NULL && !chan->skip) {
		open_burst(event->chan, event);
	}
	chan->resume = false;
	if (chan->skip || chan->b == NULL) {
		if ((event->flags & ZSDR_DET_CLOSE) != 0U) {
			chan->skip = false;
		}
		return;
	}
	before = chan->b->n;
	while (pos < 4U * event->n) {
		take_samples = zsdr_detq_take(detq, event, &pos, take, TAKE_MAX, &first_frame,
					      &take_flags);
		if (take_samples == 0U) {
			break;
		}
		if ((take_flags & ZSDR_PFB_COMPLETE) == 0U) {
			chan->b->flags |= BURST_F_TRANSIENT;
		}
		if (!append(chan, take, take_samples, first_frame)) {
			/* Full: what it has goes, the rest of the opening is skipped. */
			chan->b->flags |= BURST_F_TRUNCATED;
			queue(chan);
			chan->skip = (event->flags & ZSDR_DET_CLOSE) == 0U;
			return;
		}
	}
	if (event->power > event->floor * sv.ratio) {
		if (!chan->loud_set) {
			chan->b->loud_from = before;
			chan->loud_set = true;
		}
		chan->b->loud_to = chan->b->n;
	}
	chan->b->power = MAX(chan->b->power, event->power);
	chan->b->floor = event->floor;
	if ((event->flags & ZSDR_DET_CLOSE) != 0U) {
		queue(chan);
	}
}

/* ---- wideband: several adjacent channels open together ---- */

static void wide_emit(void)
{
	struct burst *burst;

	sv.wide.on = false;
	for (unsigned int position = 0; position < sv.m; position++) {
		struct chan_st *chan = &sv.ch[pos_chan(position)];

		if (chan->wide) {
			chan->wide = false;
			/* Still open: nothing of it until it closes and opens again. */
			chan->skip = true;
		}
	}
	burst = burst_get();
	if (burst == NULL) {
		app_stats.bursts_lost++;
		return;
	}
	burst->chan = (uint16_t)pos_chan(sv.wide.lo);
	burst->channels = sv.m;
	burst->rate_hz = sv.rate_hz;
	burst->wide_lo = (uint16_t)pos_chan(sv.wide.lo);
	burst->wide_hi = (uint16_t)pos_chan(sv.wide.hi);
	burst->freq_hz = (chan_hz(burst->wide_lo) + chan_hz(burst->wide_hi)) / 2U;
	burst->m0 = sv.wide.first;
	burst->loud_to = (uint32_t)MIN(sv.wide.last - sv.wide.first, UINT32_MAX);
	burst->power = sv.wide.power;
	burst->floor = sv.wide.floor;
	burst->gain = sv.gain;
	burst->flags = BURST_F_WIDEBAND;
	if (decoder_put(burst) != 0) {
		app_stats.bursts_lost++;
		burst_put(burst);
		return;
	}
	app_stats.bursts_wide++;
}

/* After a decided block: the longest run of open channels in frequency order. */
static void wide_scan(uint64_t start)
{
	const uint8_t *open = zsdr_detq_open(&sv.det);
	const float *powers = zsdr_detq_power(&sv.det), *floors = zsdr_detq_floor(&sv.det);
	unsigned int best_lo = 0, best_n = 0, run_lo = 0, run_n = 0;

	for (unsigned int position = 0; position < sv.m; position++) {
		if (open[pos_chan(position)] != 0U) {
			if (run_n++ == 0U) {
				run_lo = position;
			}
			if (run_n > best_n) {
				best_n = run_n;
				best_lo = run_lo;
			}
		} else {
			run_n = 0;
		}
	}
	if (best_n < BURST_WIDE_MIN) {
		if (sv.wide.on) {
			wide_emit();
		}
		return;
	}
	if (!sv.wide.on) {
		sv.wide.on = true;
		sv.wide.lo = (uint16_t)best_lo;
		sv.wide.hi = (uint16_t)(best_lo + best_n - 1U);
		sv.wide.first = start;
		sv.wide.power = 0.0f;
		sv.wide.floor = 0.0f;
	} else {
		sv.wide.lo = (uint16_t)MIN(sv.wide.lo, best_lo);
		sv.wide.hi = (uint16_t)MAX(sv.wide.hi, best_lo + best_n - 1U);
	}
	sv.wide.last = start + sv.det.b;
	for (unsigned int position = best_lo; position < best_lo + best_n; position++) {
		unsigned int k = pos_chan(position);
		struct chan_st *chan = &sv.ch[k];

		sv.wide.power = MAX(sv.wide.power, powers[k]);
		sv.wide.floor = MAX(sv.wide.floor, floors[k]);
		if (!chan->wide) {
			chan->wide = true;
			/* Its samples are of a wider signal: not a burst of its own. */
			if (chan->b != NULL) {
				burst_put(chan->b);
				chan->b = NULL;
			}
		}
	}
}

static void quad_cb(uint64_t first_frame, const int16_t *iq_pairs, uint8_t valid, uint8_t complete,
		    void *user)
{
	uint64_t start;
	uint32_t decided;

	ARG_UNUSED(user);
	zsdr_detq_quad(&sv.det, first_frame, iq_pairs, valid, complete, det_cb, NULL);
	decided = zsdr_detq_decided(&sv.det, &start);
	if (decided != sv.decided) {
		sv.decided = decided;
		wide_scan(start);
	}
}

/* ---- the C6's width records ---- */

static void wr_flush(void)
{
	if (!sv.wr_on) {
		return;
	}
	sv.wr_on = false;
	if (decoder_put_wide(&sv.wr) != 0) {
		app_stats.bursts_lost++;
		return;
	}
	app_stats.bursts_wide++;
}

static void wide_record(const struct zsdr_seg *seg)
{
	struct zsdr_seg_wide rec;
	float mag;

	memcpy(&rec, seg->iq, sizeof(rec));
	app_stats.c6_wide++;
	if (sv.wr_on && seg->index > sv.wr.end + WIDE_JOIN / sv.decim) {
		wr_flush();
	}
	if (!sv.wr_on) {
		sv.wr = (struct wide_run){.centre_hz = sv.centre_hz, .index = seg->index,
					  .gain = seg->gain, .power_dbfs_x10 = INT16_MIN};
		sv.wr_on = true;
	}
	sv.wr.end = seg->index + sys_le16_to_cpu(rec.span);
	mag = sqrtf((float)rec.r1_i * rec.r1_i + (float)rec.r1_q * rec.r1_q);
	if (mag > 0.0f) {
		sv.wr.r1_i += rec.r1_i / mag;
		sv.wr.r1_q += rec.r1_q / mag;
	}
	sv.wr.power_dbfs_x10 = MAX(sv.wr.power_dbfs_x10, seg->power_dbfs_x10);
	sv.wr.records++;
}

/* ---- segments ---- */

/*
 * A hole before the next segment: what the bank and the detector still hold goes out, then
 * every open burst ends here; channels the detector keeps open start a new burst with their
 * next samples.
 */
static void hole(void)
{
	(void)zsdr_pfbq_flush(&sv.pfb, quad_cb, NULL);
	zsdr_detq_flush(&sv.det, det_cb, NULL);
	if (sv.wide.on) {
		wide_emit();
	}
	for (unsigned int k = 0; k < sv.m; k++) {
		struct chan_st *chan = &sv.ch[k];

		if (chan->b != NULL) {
			chan->b->flags |= BURST_F_HOLE;
			queue(chan);
			chan->resume = true;
		}
	}
}

static int seg_cb(const struct zsdr_seg *seg, void *user)
{
	uint64_t gap;

	ARG_UNUSED(user);
	if (!sv.anchored) {
		/* The C6's axis: 80 MS/s, 12.5 ns a pair (25 at 40 MS/s). */
		timebase_anchor(seg->index * 25U * sv.decim / 2U);
		sv.anchored = true;
	}
	if ((seg->flags & ZSDR_SEG_WIDE) != 0U) {
		if (seg->pairs == ZSDR_SEG_WIDE_PAIRS) {
			wide_record(seg);
		}
		return 0;
	}
	app_stats.pairs += seg->pairs;
	sv.gain = seg->gain;
	if ((seg->flags & ZSDR_SEG_DROPPED) != 0U) {
		for (unsigned int k = 0; k < sv.m; k++) {
			if (sv.ch[k].b != NULL) {
				sv.ch[k].b->flags |= BURST_F_DROPPED;
			}
		}
	}
	gap = zsdr_seg_track_gap(&sv.track, seg);
	if (gap == ZSDR_SEG_GAP_BACK) {
		/* A segment that goes back (a restart of the radio) starts the filterbank anew. */
		hole();
		zsdr_pfbq_reset(&sv.pfb);
	} else if (gap != ZSDR_SEG_GAP_START && gap >= HOLE_PAIRS / sv.decim) {
		hole();
	}
	(void)zsdr_pfbq_push(&sv.pfb, seg->index, seg->iq, seg->pairs, seg->shift, seg->dc_i,
			     seg->dc_q, quad_cb, NULL);
	return 0;
}

/* ---- the thread ---- */

/* The survey's bank at @p in_rate_hz: M, the C6's decimation, the configurations, their memory. */
struct bank {
	uint16_t m;
	uint32_t decim;
	struct zsdr_pfbq_cfg pc;
	struct zsdr_detq_cfg dc;
	size_t pn, dn;
};

/*
 * @p in_rate_hz: the C6's rate, 80 or 40 MS/s. At 40 the bank runs half the channels the host
 * asked for: their spacing and rate stay what the decoders expect. 0, -EINVAL for a bank the
 * filterbank does not have (16 channels at 40 MS/s), -ENOMEM.
 */
static int bank_get(uint32_t in_rate_hz, struct bank *bank)
{
	bank->decim = in_rate_hz == ZSDR_PROTO_GAPLESS_RATE_HZ / 2U ? 2U : 1U;
	bank->m = app_cfg.channels / bank->decim;
	bank->pc = (struct zsdr_pfbq_cfg){.channels = bank->m, .quads = ZSDR_DETQ_QUADS(16U),
				       .gain = CHAN_GAIN};
	bank->dc = (struct zsdr_detq_cfg){.channels = bank->m, .open_ratio = app_cfg.open_ratio};
	if ((in_rate_hz != ZSDR_PROTO_GAPLESS_RATE_HZ && bank->decim == 1U) ||
	    bank->m * bank->decim != app_cfg.channels) {
		return -EINVAL;
	}
	bank->pn = zsdr_pfbq_mem_size(&bank->pc);
	bank->dn = zsdr_detq_mem_size(&bank->dc);
	if (bank->pn == 0U || bank->dn == 0U) {
		return -EINVAL;
	}
	return ROUND_UP(bank->pn, 16U) + bank->dn > sizeof(chan_mem) ? -ENOMEM : 0;
}

int survey_check(uint32_t in_rate_hz)
{
	struct bank bank;

	return bank_get(in_rate_hz, &bank);
}

static int survey_setup(uint64_t centre_hz, uint32_t in_rate_hz)
{
	struct bank bank;
	int ret = bank_get(in_rate_hz, &bank);
	const uint16_t channel_count = bank.m;
	const uint32_t decim = bank.decim;
	const struct zsdr_pfbq_cfg pfbq_cfg = bank.pc;
	const struct zsdr_detq_cfg detq_cfg = bank.dc;
	const size_t pfbq_bytes = bank.pn, detq_bytes = bank.dn;

	if (ret != 0) {
		LOG_ERR("channelizer of %u channels at %u MS/s: %d", app_cfg.channels,
			in_rate_hz / 1000000U, ret);
		return ret;
	}
	if (zsdr_pfbq_init(&sv.pfb, &pfbq_cfg, chan_mem, pfbq_bytes) != 0 ||
	    zsdr_detq_init(&sv.det, &detq_cfg, chan_mem + ROUND_UP(pfbq_bytes, 16U), detq_bytes) !=
		    0) {
		return -EINVAL;
	}
	zsdr_seg_track_reset(&sv.track);
	memset(sv.ch, 0, sizeof(sv.ch));
	memset(&sv.wide, 0, sizeof(sv.wide));
	sv.wr_on = false;
	sv.m = channel_count;
	sv.decim = decim;
	sv.spacing_hz = in_rate_hz / sv.m;
	/*
	 * Host bit k is the channel k spacings up (k up to channels / 2) or channels - k down. At
	 * 40 MS/s the bin at +-20 MHz holds both edges (the C6 drops samples without a filter):
	 * left out.
	 */
	memset(sv.mask, 0, sizeof(sv.mask));
	for (unsigned int chan_index = 0; chan_index < sv.m; chan_index++) {
		int off = chan_offset(chan_index);
		unsigned int host_bit =
			off >= 0 ? (unsigned int)off : (unsigned int)(off + app_cfg.channels);

		if ((app_cfg.mask[host_bit / 32U] & BIT(host_bit % 32U)) != 0U &&
		    !(decim > 1U && chan_index == sv.m / 2U)) {
			sv.mask[chan_index / 32U] |= BIT(chan_index % 32U);
		}
	}
	sv.rate_hz = 2U * sv.spacing_hz;
	sv.centre_hz = centre_hz;
	sv.ratio = app_cfg.open_ratio > 1.0f ? app_cfg.open_ratio : 4.0f;
	sv.anchored = false;
	sv.decided = 0;
	sv.gain = ZSDR_SEG_GAIN_AUTO;
	LOG_INF("survey at %u kHz, %u MS/s: %u channels of %u kHz (%u + %u bytes)",
		(unsigned int)(centre_hz / 1000U), in_rate_hz / 1000000U, sv.m,
		sv.spacing_hz / 1000U, (unsigned int)pfbq_bytes, (unsigned int)detq_bytes);
	return 0;
}

/* The stream stopped or the survey ends: what waits goes out; @p cut: open bursts end here. */
static void survey_flush(bool cut)
{
	(void)zsdr_pfbq_flush(&sv.pfb, quad_cb, NULL);
	zsdr_detq_flush(&sv.det, det_cb, NULL);
	wr_flush();
	if (!cut) {
		return;
	}
	if (sv.wide.on) {
		wide_emit();
	}
	for (unsigned int k = 0; k < sv.m; k++) {
		if (sv.ch[k].b != NULL) {
			sv.ch[k].b->flags |= BURST_F_CUT;
			queue(&sv.ch[k]);
		}
		sv.ch[k].skip = false;
		sv.ch[k].wide = false;
	}
}

static void handle_cmd(void)
{
	int command = (int)atomic_set(&sv.cmd, CMD_NONE);

	if (command == CMD_NONE) {
		return;
	}
	if (sv.mode == CMD_SURVEY) {
		survey_flush(true);
	} else if (sv.mode == CMD_NARROW) {
		narrow_stop();
	}
	sv.mode = 0;
	sv.result = 0;
	if (command == CMD_SURVEY) {
		sv.result = survey_setup(sv.arg_hz, sv.arg_rate);
		sv.mode = sv.result == 0 ? CMD_SURVEY : 0;
	} else if (command == CMD_NARROW) {
		sv.result = narrow_start(sv.arg_hz, sv.arg_rate);
		sv.mode = sv.result == 0 ? CMD_NARROW : 0;
	}
	k_sem_give(&sv.done);
}

static void stream_fn(void *p1, void *p2, void *p3)
{
	uint8_t *blk;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		int got = k_msgq_get(&block_q, &blk, K_MSEC(IDLE_MS));

		handle_cmd();
		if (got != 0) {
			if (sv.mode == CMD_SURVEY) {
				survey_flush(false);
			}
			continue;
		}
		if (sv.mode == CMD_SURVEY) {
			uint64_t start_cycles = zsdr_pfbq_cycles();

			if (zsdr_seg_parse(blk, ZSDR_BLOCK_BYTES, seg_cb, NULL) < 0) {
				app_stats.other_blocks++;
			} else {
				app_stats.seg_blocks++;
			}
			app_stats.chan_cycles += zsdr_pfbq_cycles() - start_cycles;
		} else if (sv.mode == CMD_NARROW) {
			narrow_block(blk);
		}
		radio_block_free(blk);
	}
}

/* The radio's blocks (radio.h's sink): to the thread, dropped when it lags. */
static void on_block(uint8_t *blk)
{
	if (k_msgq_put(&block_q, &blk, K_NO_WAIT) != 0) {
		app_stats.seg_dropped++;
		radio_block_free(blk);
	}
}

static int run_cmd(enum cmd command, uint64_t freq_hz, uint32_t rate)
{
	k_sem_reset(&sv.done);
	sv.arg_hz = freq_hz;
	sv.arg_rate = rate;
	atomic_set(&sv.cmd, command);
	/* The thread takes a command at least every IDLE_MS. */
	if (k_sem_take(&sv.done, K_MSEC(2000)) != 0) {
		return -ETIMEDOUT;
	}
	return sv.result;
}

int survey_start(uint64_t centre_hz, uint32_t in_rate_hz)
{
	return run_cmd(CMD_SURVEY, centre_hz, in_rate_hz);
}

int stream_narrow(uint64_t freq_hz, uint32_t rate_hz)
{
	return run_cmd(CMD_NARROW, freq_hz, rate_hz);
}

void survey_stop(void)
{
	(void)run_cmd(CMD_STOP, 0, 0);
}

void survey_block(uint8_t *blk)
{
	on_block(blk);
}

/* PIE is switched on per core and its registers are not saved on a context switch: with two
 * cores the stream thread never moves, and threads nobody pins stay on CPU 0.
 */
BUILD_ASSERT(!IS_ENABLED(CONFIG_SMP) || IS_ENABLED(CONFIG_SCHED_CPU_MASK_PIN_ONLY),
	     "the PIE stream thread must not move between cores");

static int stream_init(void)
{
	k_sem_init(&sv.done, 0, 1);
	k_thread_create(&stream_thread, stream_stack, K_THREAD_STACK_SIZEOF(stream_stack),
			stream_fn, NULL, NULL, NULL, STREAM_PRIO, 0, K_FOREVER);
	k_thread_name_set(&stream_thread, "stream");
#if defined(CONFIG_SMP)
	if (k_thread_cpu_pin(&stream_thread, CONFIG_APP_PCAP_STREAM_CPU) != 0) {
		LOG_ERR("stream thread not pinned");
	}
#endif
	k_thread_start(&stream_thread);
	return 0;
}
SYS_INIT(stream_init, APPLICATION, 10);
