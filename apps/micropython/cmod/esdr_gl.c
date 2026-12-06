/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The gapless stream's channelizer (esdr_gl.h). The parser hands each segment block to
 * gl_block(), which copies it into a pool (or drops it when the thread is behind); the thread
 * pushes its segments through esdr_pfbq and esdr_detq, adds every decided block's channel
 * powers to the running sums and turns the detector's openings and closings into bursts.
 * MicroPython takes the sums and the bursts (esdr_radio.c), and rows of the bursts' spectrum
 * (esdr_gl_spectrum()): loud blocks of a channel in a burst (up to GL_SPEC_PER_BLOCK channels a
 * block, taking turns) are transformed over their frames (a Hann window, GL_BLOCK points), the
 * central GL_SPEC_BINS bins (the channel's passband) summed over the burst; when the burst
 * ends, and when the row is taken, its mean goes into the row's peak hold at the channel's
 * place in the band. The rest of the row reads each channel's floor with a little noise: the
 * gaps in time and frequency look quiet, the bursts stand out.
 *
 * The thread runs the P4's PIE kernels (esdr_pfbq_pie.S); no other thread here uses PIE, whose
 * state is in no thread context. With two CPUs (the WHY2025 badge) it runs on CPU 1, away from
 * MicroPython, the link's threads and USB (CPU 0), and switches PIE on there itself.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_place.h>

#include "esdr_defs.h"
#include "esdr_gl.h"
#include <esp_sdr/esdr_pfbq.h>
#include <esp_sdr/esdr_proto.h>
#include "esdr_remote.h"
#include <esp_sdr/esdr_seg.h>

/* The radio empties its staging ring at the link's rate (up to 16 blocks at once). */
#define GL_POOL  24U
/* Segment, bank, detector, burst spectrum: some 1.4 KiB at most (gapless_stats()). */
#define GL_STACK 3072
/* Above MicroPython (10): the radio's link budget bounds the work (esdr_radio.c's default). */
#define GL_PRIO  9
#if defined(CONFIG_SMP)
/* Pin-only: the threads nobody pins (MicroPython, the link, USB) stay on CPU 0. */
#define GL_CPU 1
BUILD_ASSERT(IS_ENABLED(CONFIG_SCHED_CPU_MASK_PIN_ONLY),
	     "the PIE thread must not move between cores, nor others onto its core");
#endif
/* No block for this long: the stream stopped, its last quad and block decide. */
#define GL_IDLE_MS 20
/* Detector blocks of 16 frames; output at 32 times the raw units (as the bridge's). */
#define GL_BLOCK 16U
#define GL_GAIN  32.0f
/* A full-scale carrier (512 raw units) at the output, dB: 20 log10(512 * 32). */
#define GL_FS_DB 84.2884f
/*
 * A hole in the stream longer than 0.5 ms ends every burst: the radio kept nothing there, so
 * nothing was loud (the detector itself sees no quiet blocks in a hole and would keep the
 * channel open across it). Shorter holes come from the radio's budget inside a long burst (its
 * threshold servo rising past it for a while), as do holes it dropped kept windows in (its
 * staging ring was full: the next segment says so; the link drains the ring within
 * milliseconds): a hole after drops ends bursts only past 5 ms.
 */
#define GL_HOLE_PAIRS      40000U
#define GL_DROP_HOLE_PAIRS 400000U
/* Spectrum bins a channel: the passband, half of a block's transform (2x oversampled). */
#define GL_SPEC_BINS (GL_BLOCK / 2U)
/* Transforms a block at most (some 400 cycles each); more loud channels take turns. */
#define GL_SPEC_PER_BLOCK 8U
/* Without a row taken for this long, the blocks are not transformed. */
#define GL_SPEC_IDLE_MS 1000U
/* A Hann bin over a channel's floor (noise over half the transform's bins): 1.5 / 8, dB. */
#define GL_BIN_DB (-7.27f)
/* The fill's noise: up to this many dB either side of the floor. */
#define GL_FILL_DB 1.5f

static uint8_t pool[GL_POOL][ESDR_BLOCK_BYTES] __aligned(16) ESP_SDR_DATA(BULK, pool);
K_MSGQ_DEFINE(gl_free, sizeof(uint8_t), GL_POOL, 1);
K_MSGQ_DEFINE(gl_full, sizeof(uint8_t), GL_POOL, 1);

/*
 * The bank and the detector, for up to 80 channels: in PSRAM, as the pool (the SRAM is LVGL's);
 * their working set of some 40 KiB stays in the cache.
 */
static uint8_t mem[48U * 1024U] __aligned(16) ESP_SDR_DATA(BULK, mem);

/* Held by the thread while it works on a block, by start and stop while they change things. */
static K_MUTEX_DEFINE(gl_lock);

static struct {
	struct esdr_pfbq pfb;
	struct esdr_detq det;
	struct esdr_seg_track track;
	unsigned int m;
	uint32_t rate_hz;
	bool run, have_ref;
	uint32_t decided;
	/* The first frame seen (bursts' start times count from it). */
	uint64_t m_ref;
	/* Per channel while in a burst: the first block's first frame, the end of its last loud
	 * block, its loudest block. */
	uint64_t start[ESDR_PFB_M_MAX], end[ESDR_PFB_M_MAX];
	float peak[ESDR_PFB_M_MAX];
	bool in_burst[ESDR_PFB_M_MAX];
	/* The frame after the last quad, to see holes; the segment being pushed follows drops. */
	uint64_t next_m;
	bool have_next, after_drops;
	/* Pairs of the block in hand (into acc.st under acc_lock with the block). */
	uint64_t pairs;
} gl;

/*
 * The spectrum, under gl_lock: the transform's window and twiddles (W16^e, e = 0 .. 9); the
 * block whose loud channels take turns (its first frame, loud ones so far, the turn's stride
 * and phase); per channel the current burst's bin sums (output units squared, before the
 * window's normalization) and its blocks; the row's peak hold (GL_SPEC_BINS per channel,
 * channel order, the lowest bin first) and the channels that have one. In PSRAM, as the bank.
 */
static struct {
	float win[GL_BLOCK], cos[10], sin[10], norm;
	uint64_t blk;
	uint32_t idx, stride, phase;
	float sum[ESDR_PFB_M_MAX][GL_SPEC_BINS];
	uint32_t n[ESDR_PFB_M_MAX];
	float row[ESDR_PFB_M_MAX][GL_SPEC_BINS];
	bool has[ESDR_PFB_M_MAX];
	/* A reader took a row lately (k_uptime_get_32() of the last one); the fill's noise. */
	bool live, want;
	uint32_t seen, seed;
} spec ESP_SDR_DATA(BULK, spec);

/* What MicroPython takes, under acc_lock: running sums since its last look, the bursts. */
static struct k_spinlock acc_lock;
static struct {
	uint32_t n;
	float sum[ESDR_PFB_M_MAX], big[ESDR_PFB_M_MAX], floor[ESDR_PFB_M_MAX];
	uint32_t open[ESDR_PFB_M_MAX];
	struct esdr_gl_burst burst[ESDR_GL_BURSTS];
	unsigned int first, count;
	struct esdr_gl_stats st;
} acc;

K_THREAD_STACK_DEFINE(gl_stack, GL_STACK);
static struct k_thread gl_thread;
static bool started;

static inline float db(float power)
{
	return 10.0f * log10f(power + 1e-12f) - GL_FS_DB;
}

/* Words, four at a time: the P4's memcpy() is the ROM's, some 5.5 cycles a byte. */
__attribute__((optimize("no-tree-loop-distribute-patterns")))
static void copy_block(uint32_t *dst, const uint32_t *src)
{
	for (size_t i = 0; i < ESDR_BLOCK_BYTES / 4U; i += 4U) {
		uint32_t word0 = src[i], word1 = src[i + 1U], word2 = src[i + 2U],
			 word3 = src[i + 3U];

		dst[i] = word0;
		dst[i + 1U] = word1;
		dst[i + 2U] = word2;
		dst[i + 3U] = word3;
	}
}

/* The parser's hook (esdr_remote_gl_hook()): into a free pool slot, else dropped. */
static void gl_block(const uint8_t *blk)
{
	uint8_t i;

	if (k_msgq_get(&gl_free, &i, K_NO_WAIT) != 0) {
		acc.st.dropped++;
		return;
	}
	copy_block((uint32_t *)(void *)pool[i], (const uint32_t *)(const void *)blk);
	(void)k_msgq_put(&gl_full, &i, K_NO_WAIT);
}

BUILD_ASSERT(GL_BLOCK == 16U && GL_SPEC_BINS == ESDR_GL_SPEC_BINS, "spec_dft() and the bins");

static void spec_init(void)
{
	float window_sum = 0.0f;

	for (unsigned int sample = 0; sample < GL_BLOCK; sample++) {
		spec.win[sample] =
			0.5f - 0.5f * cosf(ESP_SDR_TAU_F * ((float)sample + 0.5f) / GL_BLOCK);
		window_sum += spec.win[sample];
	}
	for (unsigned int angle_index = 0; angle_index < ARRAY_SIZE(spec.cos); angle_index++) {
		spec.cos[angle_index] = cosf(ESP_SDR_TAU_F * (float)angle_index / GL_BLOCK);
		spec.sin[angle_index] = sinf(ESP_SDR_TAU_F * (float)angle_index / GL_BLOCK);
	}
	/* A carrier of amplitude a at a bin's centre reads a^2. */
	spec.norm = 1.0f / (window_sum * window_sum);
	memset(spec.sum, 0, sizeof(spec.sum));
	memset(spec.n, 0, sizeof(spec.n));
	memset(spec.row, 0, sizeof(spec.row));
	memset(spec.has, 0, sizeof(spec.has));
	spec.blk = UINT64_MAX;
	spec.live = false;
	spec.want = false;
	spec.seed = 0x2545f491U;
}

/*
 * The passband of one block of channel @p k (GL_BLOCK frames, I then Q): windowed, the bins
 * -4 .. 3 of its 16-point transform, X[b] = sum x[t] e^(-j tau b t / 16), their powers added
 * to the burst's sums. Row-column, 4 x 4 (t = 4 t1 + t2, b = b1 + 4 b2): four 4-point
 * transforms over t1, the twiddles W16^(t2 b1), then of the second pass only b2 = 0 (bins
 * 0 .. 3) and b2 = 3 (bins 12 .. 15, that is -4 .. -1).
 */
static void spec_dft(unsigned int k, const int16_t *iq_samples)
{
	float x_re[GL_BLOCK], x_im[GL_BLOCK], stage_re[4][4], stage_im[4][4];
	float *const sum = spec.sum[k];

	for (unsigned int sample = 0; sample < GL_BLOCK; sample++) {
		x_re[sample] = (float)iq_samples[2U * sample] * spec.win[sample];
		x_im[sample] = (float)iq_samples[2U * sample + 1U] * spec.win[sample];
	}
	for (unsigned int group = 0; group < 4U; group++) {
		const float s02r = x_re[group] + x_re[group + 8U],
			    s02i = x_im[group] + x_im[group + 8U];
		const float d02r = x_re[group] - x_re[group + 8U],
			    d02i = x_im[group] - x_im[group + 8U];
		const float s13r = x_re[group + 4U] + x_re[group + 12U],
			    s13i = x_im[group + 4U] + x_im[group + 12U];
		const float d13r = x_re[group + 4U] - x_re[group + 12U],
			    d13i = x_im[group + 4U] - x_im[group + 12U];

		stage_re[group][0] = s02r + s13r;
		stage_im[group][0] = s02i + s13i;
		/* d02 - j d13, d02 + j d13 */
		stage_re[group][1] = d02r + d13i;
		stage_im[group][1] = d02i - d13r;
		stage_re[group][2] = s02r - s13r;
		stage_im[group][2] = s02i - s13i;
		stage_re[group][3] = d02r - d13i;
		stage_im[group][3] = d02i + d13r;
	}
	for (unsigned int group = 1; group < 4U; group++) {
		for (unsigned int bin = 1; bin < 4U; bin++) {
			const float twiddle_cos = spec.cos[group * bin],
				    twiddle_sin = spec.sin[group * bin];
			const float in_re = stage_re[group][bin], i = stage_im[group][bin];

			/* (r + j i)(c - j sn) */
			stage_re[group][bin] = in_re * twiddle_cos + i * twiddle_sin;
			stage_im[group][bin] = i * twiddle_cos - in_re * twiddle_sin;
		}
	}
	for (unsigned int bin = 0; bin < 4U; bin++) {
		const float s02r = stage_re[0][bin] + stage_re[2][bin],
			    s02i = stage_im[0][bin] + stage_im[2][bin];
		const float d02r = stage_re[0][bin] - stage_re[2][bin],
			    d02i = stage_im[0][bin] - stage_im[2][bin];
		const float s13r = stage_re[1][bin] + stage_re[3][bin],
			    s13i = stage_im[1][bin] + stage_im[3][bin];
		const float d13r = stage_re[1][bin] - stage_re[3][bin],
			    d13i = stage_im[1][bin] - stage_im[3][bin];
		/* X[b1] = s02 + s13; X[b1 + 12] = d02 + j d13 */
		const float pos_re = s02r + s13r, pos_im = s02i + s13i;
		const float neg_re = d02r - d13i, neg_im = d02i + d13r;

		sum[bin] += neg_re * neg_re + neg_im * neg_im;
		sum[bin + 4U] += pos_re * pos_re + pos_im * pos_im;
	}
	spec.n[k]++;
}

/*
 * A loud block of channel @p k in a burst, from the detector's callback: transformed if it is
 * the channel's turn. The first one of a block counts the block's loud channels; one in
 * stride of them in callback order, from a phase that moves every block, is transformed.
 */
static void spec_block(const struct esdr_detq *detector, unsigned int k)
{
	int16_t iq[2U * GL_BLOCK] __aligned(4);

	if (detector->cur_start != spec.blk) {
		const float *powers = esdr_detq_power(detector),
			    *floors = esdr_detq_floor(detector);
		unsigned int loud = 0;

		for (unsigned int channel = 0; channel < gl.m; channel++) {
			loud += powers[channel] > floors[channel] * detector->ratio;
		}
		spec.blk = detector->cur_start;
		spec.idx = 0;
		spec.stride = MAX(1U, DIV_ROUND_UP(loud, GL_SPEC_PER_BLOCK));
		spec.phase++;
	}
	if ((spec.idx++ + spec.phase) % spec.stride == 0U && esdr_detq_block(detector, k, iq)) {
		spec_dft(k, iq);
	}
}

/* Channel @p k's burst so far, its mean, into the row's peak hold. */
static void spec_fold(unsigned int k)
{
	float scale;

	if (spec.n[k] == 0U) {
		return;
	}
	scale = spec.norm / (float)spec.n[k];
	for (unsigned int i = 0; i < GL_SPEC_BINS; i++) {
		spec.row[k][i] = MAX(spec.row[k][i], spec.sum[k][i] * scale);
		spec.sum[k][i] = 0.0f;
	}
	spec.n[k] = 0;
	spec.has[k] = true;
}

static void push_burst(unsigned int k, uint64_t from, uint64_t to_block, float peak)
{
	const float frame_s = (float)(gl.m / 2U) / (float)gl.rate_hz;
	const int off = (int)k - (k > gl.m / 2U ? (int)gl.m : 0);
	struct esdr_gl_burst burst = {
		.offset_hz = (float)off * (float)gl.rate_hz / (float)gl.m,
		.start_s = (float)(int64_t)(from - gl.m_ref) * frame_s,
		.length_s = (float)(to_block - from) * frame_s,
		.peak_db = db(peak),
	};
	k_spinlock_key_t key = k_spin_lock(&acc_lock);

	if (acc.count == ESDR_GL_BURSTS) {
		acc.first = (acc.first + 1U) % ESDR_GL_BURSTS;
		acc.count--;
		acc.st.bursts_lost++;
	}
	acc.burst[(acc.first + acc.count++) % ESDR_GL_BURSTS] = burst;
	acc.st.bursts++;
	k_spin_unlock(&acc_lock, key);
}

/*
 * A channel with frames to send, at the end of the block that starts at d->cur_start: a burst
 * runs from the block that opened it to the end of its last loud block (not the hang after it,
 * nor a stretch the radio kept nothing of).
 */
static void det_cb(const struct esdr_detq *detector, const struct esdr_detq_ev *event, void *user)
{
	const unsigned int k = event->chan;
	const bool loud = event->power > event->floor * detector->ratio;

	ARG_UNUSED(user);
	if ((event->flags & ESDR_DET_OPEN) != 0U || (!gl.in_burst[k] && loud)) {
		/* Opened, or loud again after a hole ended the burst while it stayed open. */
		gl.start[k] = detector->cur_start;
		gl.end[k] = detector->cur_start + detector->b;
		gl.peak[k] = event->power;
		gl.in_burst[k] = true;
	} else if (loud) {
		gl.end[k] = detector->cur_start + detector->b;
		gl.peak[k] = MAX(gl.peak[k], event->power);
	}
	if (loud && spec.live) {
		spec_block(detector, k);
	}
	if ((event->flags & ESDR_DET_CLOSE) != 0U && gl.in_burst[k]) {
		push_burst(k, gl.start[k], gl.end[k], gl.peak[k]);
		spec_fold(k);
		gl.in_burst[k] = false;
	}
}

/* A hole in the stream before frame @p m_start: the bursts end at their last loud block. */
static void hole(uint64_t m_start)
{
	const uint64_t pairs = m_start > gl.next_m ? (m_start - gl.next_m) * (gl.m / 2U) : 0U;

	if (gl.have_next &&
	    pairs > (gl.after_drops ? GL_DROP_HOLE_PAIRS : GL_HOLE_PAIRS)) {
		for (unsigned int k = 0; k < gl.m; k++) {
			if (gl.in_burst[k]) {
				push_burst(k, gl.start[k], gl.end[k], gl.peak[k]);
				spec_fold(k);
				gl.in_burst[k] = false;
			}
		}
	}
	gl.next_m = m_start + ESDR_PFBQ_FRAMES;
	gl.have_next = true;
}

/* A block decided since the last look: its powers, the floors, who is open, into the sums. */
static void account(void)
{
	uint32_t decided = esdr_detq_decided(&gl.det, NULL);
	const float *powers, *floors;
	const uint8_t *opens;
	k_spinlock_key_t key;

	if (decided == gl.decided) {
		return;
	}
	gl.decided = decided;
	powers = esdr_detq_power(&gl.det);
	floors = esdr_detq_floor(&gl.det);
	opens = esdr_detq_open(&gl.det);
	key = k_spin_lock(&acc_lock);
	acc.n++;
	for (unsigned int k = 0; k < gl.m; k++) {
		acc.sum[k] += powers[k];
		acc.big[k] = MAX(acc.big[k], powers[k]);
		acc.floor[k] = floors[k];
		acc.open[k] += opens[k];
	}
	k_spin_unlock(&acc_lock, key);
}

static void quad_cb(uint64_t m_start, const int16_t *iq_samples, uint8_t valid, uint8_t complete,
		    void *user)
{
	ARG_UNUSED(user);
	/* After the detector: a quad in a new block decides the block before it first. */
	esdr_detq_quad(&gl.det, m_start, iq_samples, valid, complete, det_cb, NULL);
	account();
	hole(m_start);
}

static int seg_cb(const struct esdr_seg *seg, void *user)
{
	ARG_UNUSED(user);
	/* A segment that goes back (the radio started again) starts the bank anew. */
	if (esdr_seg_track_gap(&gl.track, seg) == ESDR_SEG_GAP_BACK) {
		esdr_pfbq_reset(&gl.pfb);
	}
	if (!gl.have_ref) {
		gl.m_ref = seg->index / (gl.m / 2U);
		gl.have_ref = true;
	}
	gl.pairs += seg->pairs;
	gl.after_drops = (seg->flags & ESDR_SEG_DROPPED) != 0U;
	(void)esdr_pfbq_push(&gl.pfb, seg->index, seg->iq, seg->pairs, seg->shift, seg->dc_i,
			     seg->dc_q, quad_cb, NULL);
	return 0;
}

static void gl_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	/* The bank was set up on MicroPython's CPU: PIE on on this one. */
	esdr_pfbq_core_init();
	for (;;) {
		uint8_t i;

		if (k_msgq_get(&gl_full, &i, K_MSEC(GL_IDLE_MS)) != 0) {
			k_mutex_lock(&gl_lock, K_FOREVER);
			if (gl.run) {
				(void)esdr_pfbq_flush(&gl.pfb, quad_cb, NULL);
				esdr_detq_flush(&gl.det, det_cb, NULL);
				account();
			}
			k_mutex_unlock(&gl_lock);
			continue;
		}
		k_mutex_lock(&gl_lock, K_FOREVER);
		if (gl.run) {
			uint64_t start_cycles = esdr_pfbq_cycles();
			k_spinlock_key_t key;

			spec.live = spec.want && k_uptime_get_32() - spec.seen < GL_SPEC_IDLE_MS;

			gl.pairs = 0U;
			(void)esdr_seg_parse(pool[i], ESDR_BLOCK_BYTES, seg_cb, NULL);
			/* MicroPython reads them on the other CPU: whole, under the lock. */
			key = k_spin_lock(&acc_lock);
			acc.st.blocks++;
			acc.st.pairs += gl.pairs;
			acc.st.cycles += esdr_pfbq_cycles() - start_cycles;
			k_spin_unlock(&acc_lock, key);
		}
		k_mutex_unlock(&gl_lock);
		(void)k_msgq_put(&gl_free, &i, K_NO_WAIT);
	}
}

int esdr_gl_start(unsigned int channels, uint32_t rate_hz, float open_db)
{
	const struct esdr_pfbq_cfg pfb_cfg = {
		.channels = (uint16_t)channels,
		.quads = ESDR_DETQ_QUADS(GL_BLOCK),
		.gain = GL_GAIN,
	};
	const struct esdr_detq_cfg det_cfg = {
		.channels = (uint16_t)channels,
		.block = GL_BLOCK,
		.open_ratio = powf(10.0f, open_db / 10.0f),
	};
	size_t pfb_bytes = esdr_pfbq_mem_size(&pfb_cfg), det_bytes = esdr_detq_mem_size(&det_cfg);
	k_spinlock_key_t key;
	int ret;

	if (pfb_bytes == 0U || det_bytes == 0U ||
	    ROUND_UP(pfb_bytes, 16U) + det_bytes > sizeof(mem) || !(open_db > 0.0f)) {
		return -EINVAL;
	}
	esdr_gl_stop();
	if (!started) {
		for (uint8_t i = 0; i < GL_POOL; i++) {
			(void)k_msgq_put(&gl_free, &i, K_NO_WAIT);
		}
		k_thread_create(&gl_thread, gl_stack, K_THREAD_STACK_SIZEOF(gl_stack), gl_fn, NULL,
				NULL, NULL, GL_PRIO, 0, K_FOREVER);
		k_thread_name_set(&gl_thread, "channelizer");
#if defined(CONFIG_SMP)
		/* Not runnable yet (K_FOREVER): the pin takes. */
		ret = k_thread_cpu_pin(&gl_thread, GL_CPU);
		__ASSERT(ret == 0, "channelizer to CPU %d: %d", GL_CPU, ret);
#endif
		k_thread_start(&gl_thread);
		started = true;
	}
	k_mutex_lock(&gl_lock, K_FOREVER);
	ret = esdr_pfbq_init(&gl.pfb, &pfb_cfg, mem, pfb_bytes);
	if (ret == 0) {
		ret = esdr_detq_init(&gl.det, &det_cfg, mem + ROUND_UP(pfb_bytes, 16U), det_bytes);
	}
	if (ret == 0) {
		gl.m = channels;
		gl.rate_hz = rate_hz;
		gl.decided = 0;
		gl.have_ref = false;
		gl.have_next = false;
		memset(gl.in_burst, 0, sizeof(gl.in_burst));
		spec_init();
		esdr_seg_track_reset(&gl.track);
		key = k_spin_lock(&acc_lock);
		memset(&acc, 0, sizeof(acc));
		k_spin_unlock(&acc_lock, key);
		gl.run = true;
	}
	k_mutex_unlock(&gl_lock);
	if (ret == 0) {
		esdr_remote_gl_hook(gl_block);
	}
	return ret;
}

void esdr_gl_stop(void)
{
	esdr_remote_gl_hook(NULL);
	k_mutex_lock(&gl_lock, K_FOREVER);
	gl.run = false;
	k_mutex_unlock(&gl_lock);
}

unsigned int esdr_gl_channels(void)
{
	return gl.m;
}

uint32_t esdr_gl_power(float *power, float *floor, float *peak, float *open)
{
	const unsigned int channels = gl.m;
	float sum[ESDR_PFB_M_MAX], big[ESDR_PFB_M_MAX], floors[ESDR_PFB_M_MAX];
	uint32_t opens[ESDR_PFB_M_MAX], count;
	/* Copied and cleared under the lock, turned into dB outside it. */
	k_spinlock_key_t key = k_spin_lock(&acc_lock);

	count = acc.n;
	memcpy(sum, acc.sum, sizeof(sum));
	memcpy(big, acc.big, sizeof(big));
	memcpy(floors, acc.floor, sizeof(floors));
	memcpy(opens, acc.open, sizeof(opens));
	memset(acc.sum, 0, sizeof(acc.sum));
	memset(acc.big, 0, sizeof(acc.big));
	memset(acc.open, 0, sizeof(acc.open));
	acc.n = 0;
	k_spin_unlock(&acc_lock, key);
	for (unsigned int i = 0; i < channels; i++) {
		unsigned int k = (i + channels / 2U) % channels;

		if (power != NULL) {
			power[i] = count != 0U ? db(sum[k] / (float)count) : -200.0f;
		}
		if (floor != NULL) {
			floor[i] = db(floors[k]);
		}
		if (peak != NULL) {
			peak[i] = count != 0U ? db(big[k]) : -200.0f;
		}
		if (open != NULL) {
			open[i] = count != 0U ? (float)opens[k] / (float)count : 0.0f;
		}
	}
	return count;
}

unsigned int esdr_gl_bursts(struct esdr_gl_burst *out, unsigned int max)
{
	k_spinlock_key_t key = k_spin_lock(&acc_lock);
	unsigned int count = MIN(max, acc.count);

	for (unsigned int i = 0; i < count; i++) {
		out[i] = acc.burst[(acc.first + i) % ESDR_GL_BURSTS];
	}
	acc.first = (acc.first + count) % ESDR_GL_BURSTS;
	acc.count -= count;
	k_spin_unlock(&acc_lock, key);
	return count;
}

void esdr_gl_stats(struct esdr_gl_stats *stats)
{
	k_spinlock_key_t key = k_spin_lock(&acc_lock);
	size_t unused = 0;

	*stats = acc.st;
	k_spin_unlock(&acc_lock, key);
	if (started && k_thread_stack_space_get(&gl_thread, &unused) == 0) {
		stats->stack_free = (uint32_t)unused;
	}
}

/* Uniform in [-1, 1) (xorshift32). */
static float jitter(void)
{
	uint32_t state = spec.seed;

	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	spec.seed = state;
	return (float)(int32_t)state * (1.0f / 2147483648.0f);
}

int esdr_gl_spectrum(float *out, unsigned int max)
{
	float floors[ESDR_PFB_M_MAX], sorted[ESDR_PFB_M_MAX], fallback = -200.0f;
	unsigned int channels, bin_count, known_count = 0;

	k_mutex_lock(&gl_lock, K_FOREVER);
	channels = gl.m;
	bin_count = channels * GL_SPEC_BINS;
	if (!gl.run || max < bin_count) {
		k_mutex_unlock(&gl_lock);
		return !gl.run ? -ENODEV : -EINVAL;
	}
	spec.want = true;
	spec.seen = k_uptime_get_32();
	memcpy(floors, esdr_detq_floor(&gl.det), channels * sizeof(float));
	for (unsigned int k = 0; k < channels; k++) {
		spec_fold(k);
	}
	/*
	 * Bin j sits at (j - n / 2) fs / n: channel i in display order (channel (i + M / 2) mod M,
	 * at (i - M / 2) fs / M) holds bins 8 i - 4 .. 8 i + 3, the lowest channel's lower half at
	 * the top (fs / 2 and -fs / 2 are one frequency).
	 */
	for (unsigned int j = 0; j < bin_count; j++) {
		const unsigned int i = ((j + GL_SPEC_BINS / 2U) / GL_SPEC_BINS) % channels;
		const unsigned int k = (i + channels / 2U) % channels;

		out[j] = spec.has[k] ? spec.row[k][(j + GL_SPEC_BINS / 2U) % GL_SPEC_BINS] : 0.0f;
	}
	memset(spec.row, 0, sizeof(spec.row));
	memset(spec.has, 0, sizeof(spec.has));
	k_mutex_unlock(&gl_lock);

	/* Channels still learning take the median floor of the others. */
	for (unsigned int k = 0; k < channels; k++) {
		if (floors[k] > 0.0f) {
			unsigned int slot = known_count++;

			while (slot > 0U && sorted[slot - 1U] > floors[k]) {
				sorted[slot] = sorted[slot - 1U];
				slot--;
			}
			sorted[slot] = floors[k];
		}
	}
	if (known_count > 0U) {
		fallback = db(sorted[known_count / 2U]) + GL_BIN_DB;
	}
	for (unsigned int k = 0; k < channels; k++) {
		floors[k] = floors[k] > 0.0f ? db(floors[k]) + GL_BIN_DB : fallback;
	}
	for (unsigned int j = 0; j < bin_count; j++) {
		const unsigned int k =
			(((j + GL_SPEC_BINS / 2U) / GL_SPEC_BINS) % channels + channels / 2U) %
			channels;
		const float fill = floors[k] + GL_FILL_DB * 0.5f * (jitter() + jitter());

		out[j] = out[j] > 0.0f ? MAX(db(out[j]), fill) : fill;
	}
	return (int)bin_count;
}
