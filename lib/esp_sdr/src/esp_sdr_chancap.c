/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Channelized burst capture (esp_sdr_chancap.h).
 *
 * CPU 1 runs the receive ring without decimation; its sink copies every chunk into a hand-over
 * ring in SRAM bank 2 (planar int16, the first HO_MIRROR pairs mirrored past the end so that a
 * filter window never wraps), sums the power of every 64-pair sub-block, and publishes the write
 * position. The channelizer thread on the other CPU runs two passes: the wideband gate on the
 * sub-block powers, a lookback ahead of the second pass, which channelizes a sub-block when the
 * gate is or becomes open within that lookback. Channel samples go to a lookback ring; a detector
 * per channel opens a capture from it and appends until the hang time ends or max_capture is
 * reached. Captures live in a PSRAM slab and reach the consumer on the callback thread.
 *
 * The fast path (8 channels at decimation 8, CONFIG_ESP_SDR_CHANCAP_SIMD) splits the filter bank
 * over both CPUs: the sink also computes every frame's branch sums into a sums ring
 * (esp_sdr_chancap_sums_n()), and the channelizer turns 8 frames at a time into channel samples
 * (esp_sdr_chancap_post_n()), frame-major in a frame ring that is the lookback of all channels
 * at once. Other grids run in C on the channelizer's CPU from the raw hand-over ring.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <esp_attr.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_rx.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_ring.h>
#include <esp_sdr/esp_sdr_chancap.h>
#include <esp_sdr/esp_sdr_xtensa.h>
#include <esp_sdr/util/lock.h>

#include "esp_sdr_chancap_dsp.h"
#include "esp_sdr_priv.h"

LOG_MODULE_DECLARE(esp_sdr, CONFIG_ESP_SDR_LOG_LEVEL);

/* Pins of this file: ESP_SDR_PIN_*_chancap_<name> (esp_sdr_place.h). */
#define ESP_SDR_PLACE_FILE chancap

#define FS_HZ        ESP_SDR_RING_RATE_HZ
#define CHANNELS_MAX ESP_SDR_CHANCAP_CHANNELS_MAX

/* Hand-over span in pairs (the raw ring of the C paths, the sums ring of the fast path). */
#define HO_PAIRS    8192U
#define HO_MASK     (HO_PAIRS - 1U)
#define HO_MIRROR   320U
/* Fast path: the sums ring holds HO_PAIRS of frames. */
#define SUMS_FRAMES (HO_PAIRS / 8U)
#define SUMS_MASK   (SUMS_FRAMES - 1U)
/* A fast frame's window starts this many pairs before the frame's first new pair. */
#define FAST_HIST   56U
BUILD_ASSERT(FAST_HIST <= ESP_SDR_RING_RAW_HISTORY, "chancap: the ring keeps the window's history");
#define SUB_PAIRS   64U
#define SUB_SHIFT   6U
#define HO_SUBS     (HO_PAIRS / SUB_PAIRS)
#define BLOCK_PAIRS 512U
/* Lookback: per-channel rings of the C paths (pairs in all), or frames of the fast path. */
#define LB_TOTAL    4096U
#define LB_FRAMES   (LB_TOTAL / 8U)
/*
 * Decimator bank: channels at most (a 16 MHz span holds three 5 MHz channels; the tables cost
 * about 1.5 KiB of internal RAM per channel), and the mixed history (a filter window and a
 * sub-block).
 */
#define DDC_MAX     4U
#define DDC_BUF     (CHANCAP_DDC_L + SUB_PAIRS)
/*
 * Detector block per channel: output samples (16 us at 2 MS/s, inside any lookback); its runs
 * of 8 add up their power halved, so 4 of them stay in 32 bits.
 */
#define DET_SAMPLES 32U
#define DET_RUNS    (DET_SAMPLES / 8U)
#define DET_SHIFT   1U
/*
 * Fast path: the block's power in one esp_sdr_chancap_power() call over its 32 frames,
 * fine << 5 or coarse << 15 (the sum >> 5, as the C paths' runs add up).
 */
#define DET_SF      10U
#define DET_SC      10U
/*
 * The gate pass: a sub-block's 8 frames of sums over all lanes, >> 7 (about the eighth of the
 * lanes' chancap_run8_pack() units it was).
 */
#define GATE_SHIFT  7U
/*
 * How far the channelizer pass may fall behind the newest pair: the rest of the hand-over ring
 * is the sink's slack while a block runs (it writes up to a block ahead meanwhile), and the C
 * filters' history in front of the block.
 */
#define LAG_MAX     (HO_PAIRS - 3U * BLOCK_PAIRS)
/*
 * The pass follows the gate by the lookback: with a block and a sleep of the thread (up to two
 * ticks, 3200 pairs at 10000 ticks a second) it stays inside LAG_MAX. 160 us, more than either
 * path's lookback of samples holds.
 */
#define LB_SUBS_MAX 40U
BUILD_ASSERT(LB_SUBS_MAX * SUB_PAIRS + BLOCK_PAIRS + 3200U <= LAG_MAX,
	     "chancap: lookback, block and sleep exceed the hand-over ring");
/* Ring units: short, so that a stop or a gap shows quickly and two banks suffice. */
#define UNIT_PAIRS  2048U

/* A frame-major run element: 8 lanes' I, then their Q. */
typedef int16_t frame_t[16];

/* The vector kernels' tables (esp_sdr_chancap_pie.S): 8 lanes each, 16-byte aligned. */
struct kern {
	/* Taps in window order, then a padding vector the kernel's look-ahead load reads. */
	int16_t hk[(CHANCAP_K_MAX + 1U) * 8U];
	/* esp_sdr_chancap_post_n()'s table: c1..c4, m_even, m_lo, m_hi. */
	int16_t post[7][8];
	/* A run's lane powers. */
	int16_t fine[8], coarse[8];
	/* A run transposed for the captures (lane-major, I and Q interleaved), and its scratch. */
	int16_t lanes[8][16], si[64], sq[64];
} __aligned(16);

struct capbuf;

/* A channel's state: internal RAM (bank 2), touched every run. */
struct chan {
	/* Lookback ring position of the C paths (samples written) and the capture in progress. */
	uint32_t lb_w;
	struct chancap_det det;
	struct capbuf *cap;
	uint32_t cap_n, cap_max;
	/* Output samples produced on this channel; the detector block's power so far, its runs. */
	uint64_t samples;
	uint32_t pw_run, pw_runs;
};

struct bank2 {
	union {
		struct {
			int16_t hi[HO_PAIRS + HO_MIRROR];
			int16_t hq[HO_PAIRS + HO_MIRROR];
		} raw;
		struct {
			frame_t sums[SUMS_FRAMES];
		} fast;
	} ho;
	union {
		/* Interleaved I/Q per channel, lb_samples each. */
		int16_t lb[2U * LB_TOTAL];
		frame_t frames[LB_FRAMES];
	} lb;
	/* Mean power of each sub-block (chancap_power() units), by sub-block index mod HO_SUBS. */
	uint32_t sub_power[HO_SUBS];
	/* Decimator bank: per channel the mixed pairs [pair - L, pair + SUB_PAIRS). */
	int16_t dmi[DDC_MAX][DDC_BUF], dmq[DDC_MAX][DDC_BUF];
	struct kern kern;
	struct chan ch[CHANNELS_MAX];
};
BUILD_ASSERT(sizeof(struct bank2) <= 65536U, "chancap: bank 2 overflow");
BUILD_ASSERT((HO_PAIRS & HO_MASK) == 0U && HO_MIRROR >= CHANCAP_L_MAX + 8U, "chancap: geometry");
BUILD_ASSERT(FAST_HIST + 8U == 8U * 8U, "chancap: the fast path is 8 channels, 8 taps a branch");

#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
struct chancap_sums_job {
	const int16_t *xi, *xq, *hk;
	uint32_t k, n;
	frame_t *out;
	uint32_t shift, stride;
};

struct chancap_post_job {
	const frame_t *in;
	frame_t *out;
	uint32_t n;
	const int16_t *tab;
};

struct chancap_power_job {
	const frame_t *frames;
	int16_t *fine, *coarse;
	uint32_t n, sf, sc;
};

struct chancap_transpose_job {
	const frame_t *frames;
	int16_t (*out)[16];
	int16_t *si, *sq;
};

struct chancap_mix_job {
	const int16_t *xi, *xq, *tab;
	uint32_t n;
	int16_t *mi, *mq;
};

struct chancap_fir_job {
	const int16_t *mi, *mq, *h, *hs;
	int16_t *out;
	uint32_t n, shift, d;
};

/* A decimator channel's tables for the kernels: the mixer over 128 pairs, the taps twice. */
struct ddc_kern {
	int16_t mix[CHANCAP_DDC_PMAX / 8U][24];
	int16_t h[CHANCAP_DDC_L];
	int16_t hs[CHANCAP_DDC_L + 8U];
} __aligned(16);
BUILD_ASSERT(CHANCAP_TW_SHIFT == 14, "chancap: the mix kernel shifts by 14");

void esp_sdr_chancap_sums_n(const struct chancap_sums_job *job);
void esp_sdr_chancap_post_n(const struct chancap_post_job *job);
void esp_sdr_chancap_power(const struct chancap_power_job *job);
uint32_t esp_sdr_chancap_energy(const frame_t *frames, uint32_t n, uint32_t shift);
void esp_sdr_chancap_copy(int16_t *dst, const int16_t *src, uint32_t n);
uint32_t esp_sdr_chancap_energy2(const int16_t *i, const int16_t *q, uint32_t n, uint32_t shift);
void esp_sdr_chancap_transpose8(const struct chancap_transpose_job *job);
void esp_sdr_chancap_mix(const struct chancap_mix_job *job);
void esp_sdr_chancap_ddc_fir(const struct chancap_fir_job *job);
/* The hand-over copy: @p pairs int16, 16-byte aligned ends (memcpy() would call the ROM's). */
#define HO_COPY(dst, src, pairs) esp_sdr_chancap_copy((dst), (src), (pairs))
#else
#define HO_COPY(dst, src, pairs) memcpy((dst), (src), 2U * (pairs))
#endif

/* One capture buffer in the PSRAM slab. */
struct capbuf {
	struct esp_sdr_chancap cap;
	/* The burst's peak and the channel's floor as powers: dB on the callback thread. */
	uint32_t peak_pw, noise_pw;
	uint16_t slot;
	bool used;
	int16_t iq[];
};

static ESP_SDR_DATA(BULK, slab) uint8_t slab[CONFIG_ESP_SDR_CHANCAP_SLAB_KB * 1024U] __aligned(16);

/* ---- sink side (CPU 1, ring loop, interrupts masked) ---- */

static struct {
	struct bank2 *b2;
	/* The raw ring: its pairs (a power of two) and planes. */
	uint32_t ho_pairs, ho_mask;
	int16_t *hi, *hq;
	/* Fast path: the branch sums per frame, from these taps. */
	bool fast;
	frame_t *sums;
	const int16_t *hk;
	uint32_t k;
	/* Pairs written, published with a sequence (odd while changing). */
	atomic_t seq;
	uint64_t written;
	/* Hand-over epochs: a ring gap starts a new one. */
	atomic_t epoch;
	uint64_t expect;
	/* Power of the sub-block in progress: sum of every 4th pair's I^2 + Q^2, and pairs seen. */
	uint32_t acc, acc_n;
	uint32_t gaps;
} snk;

/*
 * No wake-up from the sink: a k_sem_give() from the ring loop cost the ring thousands of
 * abandoned units a second (the scheduler lock against CPU 0, an IPI per give), and both
 * software interrupts the ring's CPU could raise instead belong to the flash stall. The
 * channelizer polls at the tick.
 */
static inline void ho_publish(uint64_t written)
{
	atomic_val_t q = atomic_get(&snk.seq);

	atomic_set(&snk.seq, q + 1);
	snk.written = written;
	atomic_set(&snk.seq, q + 2);
}

static bool ho_written(uint64_t *written)
{
	for (int tries = 0; tries < 8; tries++) {
		atomic_val_t q = atomic_get(&snk.seq);
		uint64_t written_now = snk.written;

		if ((q & 1) == 0 && atomic_get(&snk.seq) == q) {
			*written = written_now;
			return true;
		}
	}
	return false;
}

/* @p pair_count pairs into a ring of @p size pairs at pos; the first HO_MIRROR are mirrored. */
ESP_SDR_HOT(PACED_SAMPLE, ho_copy)
static void ho_copy(const int16_t *src, int16_t *dst, uint32_t pos, uint32_t pair_count,
		    uint32_t size)
{
	/* All multiples of 8 pairs: the chunks, their positions and the mirror. */
	uint32_t first = MIN(pair_count, size - pos);

	HO_COPY(dst + pos, src, first);
	if (first < pair_count) {
		HO_COPY(dst, src + first, pair_count - first);
	}
	if (pos < HO_MIRROR) {
		uint32_t mirror_pairs = MIN(pair_count, HO_MIRROR - pos);

		HO_COPY(dst + size + pos, src, mirror_pairs);
	} else if (first < pair_count) {
		HO_COPY(dst + size, src + first, MIN(pair_count - first, HO_MIRROR));
	}
}

#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
/*
 * The branch sums of the frames whose newest pair lies in [index, index + pair_count), in place:
 * a frame's window starts FAST_HIST pairs before its first new pair, in the ring's history in
 * front of i and q (ESP_SDR_RING_RAW_HISTORY).
 */
ESP_SDR_HOT(PACED_SAMPLE, sink_sums)
static void sink_sums(const int16_t *i, const int16_t *q, uint64_t index, uint32_t pair_count)
{
	uint32_t frame = (uint32_t)(index >> 3), left = pair_count / 8U;
	const int16_t *window_i = i - FAST_HIST, *window_q = q - FAST_HIST;

	while (left != 0U) {
		uint32_t frame_slot = frame & SUMS_MASK;
		/* Up to the sums ring's end. */
		uint32_t chunk_frames = MIN(left, SUMS_FRAMES - frame_slot);
		struct chancap_sums_job job = {
			.xi = window_i,
			.xq = window_q,
			.hk = snk.hk,
			.k = snk.k,
			.n = chunk_frames,
			.out = &snk.sums[frame_slot],
			.shift = CHANCAP_H_SHIFT,
			.stride = 16U,
		};

		esp_sdr_chancap_sums_n(&job);
		window_i += 8U * chunk_frames;
		window_q += 8U * chunk_frames;
		frame += chunk_frames;
		left -= chunk_frames;
	}
}
#endif

ESP_SDR_HOT(PACED_SAMPLE, sink)
static void sink(void *user, const int16_t *i, const int16_t *q, size_t pair_count, uint64_t index)
{
	struct bank2 *bank = snk.b2;
	uint32_t pos = (uint32_t)index & snk.ho_mask;

	ARG_UNUSED(user);
	if (index != snk.expect) {
		/*
		 * A ring gap: the consumer restarts from here. The sub-block in progress keeps the
		 * grid of 64 pairs (its first power is low, which never opens the gate).
		 */
		snk.gaps++;
		snk.acc = 0;
		snk.acc_n = (uint32_t)index & (SUB_PAIRS - 1U);
		atomic_inc(&snk.epoch);
	}
#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
	if (snk.fast) {
		/* No copy and no power here: the gate's power comes from the sums. */
		sink_sums(i, q, index, (uint32_t)pair_count);
		snk.expect = index + pair_count;
		ho_publish(snk.expect);
		return;
	}
#endif
	ho_copy(i, snk.hi, pos, (uint32_t)pair_count, snk.ho_pairs);
	ho_copy(q, snk.hq, pos, (uint32_t)pair_count, snk.ho_pairs);
#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
	/* Sub-block power of every pair: the pieces' sums >> 6 add up to the mean. */
	for (uint32_t k = 0; k < pair_count;) {
		uint32_t piece_pairs = MIN((uint32_t)pair_count - k, SUB_PAIRS - snk.acc_n);

		snk.acc += esp_sdr_chancap_energy2(i + k, q + k, piece_pairs, SUB_SHIFT);
		snk.acc_n += piece_pairs;
		k += piece_pairs;
		if (snk.acc_n == SUB_PAIRS) {
			uint32_t sub = (uint32_t)((index + k - 1U) >> SUB_SHIFT) & (HO_SUBS - 1U);

			bank->sub_power[sub] = snk.acc;
			snk.acc = 0;
			snk.acc_n = 0;
		}
	}
#else
	/* Sub-block power on every 4th pair: 16 per sub-block, about a cycle per pair. */
	for (uint32_t k = 0; k < pair_count; k += 4U) {
		int32_t sample_i = i[k], sample_q = q[k];

		snk.acc += (uint32_t)(sample_i * sample_i) + (uint32_t)(sample_q * sample_q);
		snk.acc_n += 4U;
		if (snk.acc_n == SUB_PAIRS) {
			uint32_t sub = (uint32_t)((index + k) >> SUB_SHIFT) & (HO_SUBS - 1U);

			bank->sub_power[sub] = snk.acc / (SUB_PAIRS / 4U);
			snk.acc = 0;
			snk.acc_n = 0;
		}
	}
#endif
	snk.expect = index + pair_count;
	ho_publish(snk.expect);
}

/* ---- run state (CPU 0 threads) ---- */

enum engine { ENGINE_PFB, ENGINE_DDC };

static struct {
	struct esp_sdr_chancap_cfg cfg;
	struct esp_sdr_chancap_plan plan;
	enum engine engine;
	/* Both CPUs and the vector kernels (8 channels, decimation 8). */
	bool fast;
	/* The decimator bank on the vector kernels (decimation 4 or 8). */
	bool ddc_fast;
	unsigned int n;
	/* Output samples per input pair: 1 / d. */
	unsigned int d;
	uint32_t rate_hz;
	/* Filter bank channel c is bin b0 + c. */
	unsigned int b0;
	struct chancap_pfb pfb;
	struct chancap_ddc ddc[DDC_MAX];
	/* C paths: a lookback ring per channel, samples (a power of two); lookback in samples. */
	uint32_t lb_samples, lb_mask, lookback;
	/* Fast path: frames written to the frame ring since the run started. */
	uint32_t lbf_w;
	/*
	 * Fast path: the channels advance together, so one count of output samples per channel
	 * and of runs in the detector's block serves them all.
	 */
	uint64_t fast_samples;
	uint32_t fast_runs;
	/* Captures open now. */
	uint32_t caps_open;
	uint32_t hang_det_blocks, max_samples;
	/* Wideband gate: sub-blocks of lookback, hang, and the detector. */
	uint32_t lb_subs, wb_hang_subs;
	struct chancap_det wb;
	/* Gate pass: next sub-block to judge; the newest open one (none: ~0). */
	uint64_t gate_sub, open_sub;
	/* Channelizer pass: next pair; whether its filters follow the stream. */
	uint64_t run_pair;
	bool running;
	/* Decimator bank: the sub-block its mixed history leads into (~0: none). */
	uint64_t ddc_next;
	/* Epoch the passes follow. */
	atomic_val_t epoch;
	/* Capture buffers. */
	struct capbuf **bufs;
	uint8_t *buf_area;
	size_t buf_size;
	uint16_t nbufs;
	uint16_t *free_list;
	uint16_t free_n;
	struct esp_sdr_chancap_stats st;
	uint64_t cyc, cyc_pairs;
/*
 * Internal RAM above the capture bank: the PSRAM copies of the captures stream through the data
 * cache and evicted it from there. Not zeroed at boot (rs_init() does); no atomics in it.
 */
} rs ESP_SDR_DATA_F(STATE, rs, NOINIT);

/* The region is not zeroed at boot: the readers of rs (stats, plan) may run before a start. */
static int rs_init(void)
{
	memset(&rs, 0, sizeof(rs));
	return 0;
}
SYS_INIT(rs_init, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT);

/* The channels' state in bank 2 (setup()). */
static struct chan *chs;
#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
/* The decimator channels' kernel tables: internal RAM above the capture bank. */
static struct ddc_kern ddck[DDC_MAX] ESP_SDR_DATA_F(TABLE, ddck, NOINIT);
#endif
/* The bench's split of the fast run: kernels and per-channel work, in cycles. */
static bool prof_on;
static uint32_t prof_kern, prof_chan;
/* The capture buffers' free list lock (internal RAM: atomics). */
static struct k_spinlock buf_lock;
/* The ring's counters of the current or last run, written by the ring loop: internal RAM. */
static struct esp_sdr_ring_stats ring_st;

/* Gates and thresholds, read at block boundaries. */
static atomic_t gates;
static atomic_t thresholds;
static atomic_t stop_req;
static atomic_t active;
static struct k_mutex lock;
static bool lock_ready;

#define GATE_WB BIT(0)
#define GATE_CH BIT(1)

/* The callback queue and threads. */
K_MSGQ_DEFINE(out_q, sizeof(struct capbuf *), CONFIG_ESP_SDR_CHANCAP_QUEUE, 4);
ESP_SDR_STACK_DEFINE(ring_stack, CONFIG_ESP_SDR_CHANCAP_RING_STACK_SIZE);
ESP_SDR_STACK_DEFINE(dsp_stack, CONFIG_ESP_SDR_CHANCAP_DSP_STACK_SIZE);
ESP_SDR_STACK_DEFINE(out_stack, CONFIG_ESP_SDR_CHANCAP_OUT_STACK_SIZE);
static struct k_thread ring_thread, dsp_thread, out_thread;

/* ---- capture buffers ---- */

static struct capbuf *buf_get(void)
{
	k_spinlock_key_t key = k_spin_lock(&buf_lock);
	struct capbuf *buffer = NULL;

	if (rs.free_n != 0U) {
		buffer = rs.bufs[rs.free_list[--rs.free_n]];
		buffer->used = true;
		rs.st.bufs_used++;
		rs.st.bufs_peak = MAX(rs.st.bufs_peak, rs.st.bufs_used);
	}
	k_spin_unlock(&buf_lock, key);
	return buffer;
}

static void buf_put(struct capbuf *buffer)
{
	k_spinlock_key_t key = k_spin_lock(&buf_lock);

	if (buffer->used) {
		buffer->used = false;
		rs.free_list[rs.free_n++] = buffer->slot;
		rs.st.bufs_used--;
	}
	k_spin_unlock(&buf_lock, key);
}

void esp_sdr_chancap_release(const struct esp_sdr_chancap *cap)
{
	struct capbuf *buffer = CONTAINER_OF(cap, struct capbuf, cap);

	buf_put(buffer);
}

/* Captures still queued never reach the consumer: their buffers go back to the free list. */
static void bufs_drain_queue(void)
{
	struct capbuf *buffer;

	while (k_msgq_get(&out_q, &buffer, K_NO_WAIT) == 0) {
		buf_put(buffer);
	}
}

static void bufs_init(size_t samples)
{
	size_t one = ROUND_UP(sizeof(struct capbuf) + 4U * samples, 16U);
	size_t list;

	rs.nbufs = (uint16_t)MIN(sizeof(slab) / one, 1024U);
	rs.buf_size = one;
	/* The pointer table and the free list at the slab's start, buffers after them. */
	list = ROUND_UP(rs.nbufs * (sizeof(struct capbuf *) + sizeof(uint16_t)), 16U);
	while (rs.nbufs != 0U && list + (size_t)rs.nbufs * one > sizeof(slab)) {
		rs.nbufs--;
	}
	rs.bufs = (struct capbuf **)slab;
	rs.free_list = (uint16_t *)(slab + rs.nbufs * sizeof(struct capbuf *));
	rs.buf_area = slab + list;
	rs.free_n = 0;
	for (uint16_t k = 0; k < rs.nbufs; k++) {
		struct capbuf *buffer = (struct capbuf *)(rs.buf_area + (size_t)k * one);

		buffer->slot = k;
		buffer->used = false;
		rs.bufs[k] = buffer;
		rs.free_list[rs.free_n++] = k;
	}
}

/* ---- the plan: engine, LO, filters ---- */

static bool is_pow2(unsigned int value)
{
	return value != 0U && (value & (value - 1U)) == 0U;
}

/* The filter bank grid fits: a power of two of bins a spacing apart, the rate 1 or 2 spacings. */
static bool plan_fits_pfb(const struct esp_sdr_chancap_cfg *cfg)
{
	return FS_HZ % cfg->spacing_hz == 0U && is_pow2(FS_HZ / cfg->spacing_hz) &&
	       FS_HZ / cfg->spacing_hz <= CHANCAP_M_MAX &&
	       (cfg->channel_rate_hz == cfg->spacing_hz ||
		cfg->channel_rate_hz == 2U * cfg->spacing_hz);
}

/* The filter bank: the channels in the middle bins, @p lo_hz out. */
static int plan_pfb(const struct esp_sdr_chancap_cfg *cfg, unsigned int channel_count,
		    int64_t *lo_hz)
{
	unsigned int bin_count = FS_HZ / cfg->spacing_hz;
	unsigned int decimation = FS_HZ / cfg->channel_rate_hz;

	if (bin_count < channel_count || bin_count < 2U) {
		return -EINVAL;
	}
	rs.engine = ENGINE_PFB;
	rs.d = decimation;
	rs.b0 = (bin_count - channel_count) / 2U;
	/* Channel c at bin b0 + c, bins at (b - m / 2 + 1 / 2) spacings above the LO. */
	*lo_hz = (int64_t)cfg->first_freq_hz -
		 ((int64_t)rs.b0 * 2 - (int64_t)bin_count + 1) * (int64_t)cfg->spacing_hz / 2;
	if (!chancap_pfb_init(&rs.pfb, bin_count, decimation, 8, true,
			      0.4f * (float)cfg->spacing_hz / (float)FS_HZ, 50.0f)) {
		return -EINVAL;
	}
	rs.plan = (struct esp_sdr_chancap_plan){.pfb = true, .m = bin_count, .d = decimation,
						.taps = rs.pfb.l,
						.delay_pairs = (rs.pfb.l - 1U) / 2U};
	rs.fast = IS_ENABLED(CONFIG_ESP_SDR_CHANCAP_SIMD) && bin_count == 8U && decimation == 8U;
	return 0;
}

/* The decimator bank: one mixer and filter per channel, for grids that do not divide fs. */
static int plan_ddc(const struct esp_sdr_chancap_cfg *cfg, unsigned int channel_count,
		    uint64_t span_hz, int64_t *lo_hz)
{
	unsigned int decimation = FS_HZ / cfg->channel_rate_hz;
	int64_t centre = (int64_t)cfg->first_freq_hz + (int64_t)span_hz / 2;
	/*
	 * The LO 1.5 MHz off the span's centre keeps its leakage off a channel, if the
	 * outer channels' pass bands (the decimator's cutoff, 0.3 of the rate) still fit.
	 */
	int64_t shift = span_hz / 2 + 1500000 + (int64_t)cfg->channel_rate_hz * 3 / 10 <=
					FS_HZ / 2U
				? 1500000
				: 0;

	if (FS_HZ % cfg->channel_rate_hz != 0U || decimation < 2U || channel_count > DDC_MAX) {
		return -EINVAL;
	}
	rs.engine = ENGINE_DDC;
	rs.d = decimation;
	*lo_hz = centre - shift;
	for (unsigned int channel = 0; channel < channel_count; channel++) {
		int64_t off = (int64_t)cfg->first_freq_hz + (int64_t)channel * cfg->spacing_hz -
			      *lo_hz;

		/* The mixer period: off / fs as num / den, den at most 128 (125 kHz steps). */
		if (off % (int64_t)(FS_HZ / CHANCAP_DDC_PMAX) != 0) {
			return -EINVAL;
		}
		if (!chancap_ddc_init(&rs.ddc[channel],
				      (int)(off / (int64_t)(FS_HZ / CHANCAP_DDC_PMAX)),
				      CHANCAP_DDC_PMAX, decimation,
				      0.3f * (float)cfg->channel_rate_hz / (float)FS_HZ, 40.0f)) {
			return -EINVAL;
		}
	}
	rs.plan = (struct esp_sdr_chancap_plan){.pfb = false, .m = channel_count, .d = decimation,
						.taps = CHANCAP_DDC_L,
						.delay_pairs = (CHANCAP_DDC_L - 1U) / 2U};
	rs.ddc_fast = IS_ENABLED(CONFIG_ESP_SDR_CHANCAP_SIMD) &&
		      (decimation == 4U || decimation == 8U);
	return 0;
}

ESP_SDR_CODE(COLD, plan)
static int plan(const struct esp_sdr_chancap_cfg *cfg)
{
	unsigned int channel_count = cfg->n_channels;
	uint64_t span_hz = (uint64_t)(channel_count - 1U) * cfg->spacing_hz;
	int64_t lo_hz;
	int ret;

	if (channel_count == 0U || channel_count > CHANNELS_MAX || cfg->spacing_hz == 0U ||
	    cfg->channel_rate_hz == 0U || cfg->cb == NULL ||
	    span_hz + cfg->channel_rate_hz > FS_HZ) {
		return -EINVAL;
	}
	rs.n = channel_count;
	rs.rate_hz = cfg->channel_rate_hz;
	ret = plan_fits_pfb(cfg) ? plan_pfb(cfg, channel_count, &lo_hz)
				 : plan_ddc(cfg, channel_count, span_hz, &lo_hz);
	if (ret != 0) {
		return ret;
	}
	/* A sub-block must hold whole runs of 8 outputs: per-channel rates of 2 MS/s and up. */
	if (SUB_PAIRS % (8U * rs.d) != 0U) {
		return -EINVAL;
	}
	if (lo_hz < (int64_t)ESP_SDR_FREQ_MIN_MHZ * 1000000 || lo_hz % 1000 != 0) {
		return -ERANGE;
	}
	rs.plan.lo_hz = (uint64_t)lo_hz;
	return 0;
}

static int tune(void)
{
	uint64_t lo_hz = rs.plan.lo_hz;
	uint32_t mhz = (uint32_t)((lo_hz + 500000U) / 1000000U);
	int32_t khz = (int32_t)((int64_t)lo_hz - (int64_t)mhz * 1000000) / 1000;

	return esp_sdr_set_lo(mhz, khz);
}

/* The kernels' tables from the bank's design (the fast path). */
static void kern_init(struct kern *kern, const struct chancap_pfb *bank)
{
	memset(kern, 0, sizeof(*kern));
	for (unsigned int tap = 0; tap < bank->k; tap++) {
		/* Window vector `tap` carries bank tap k - 1 - tap. */
		memcpy(&kern->hk[8U * tap], bank->hk[bank->k - 1U - tap], 16);
	}
	for (unsigned int i = 0; i < 8; i++) {
		int16_t twiddle_r = bank->t8r[i], twiddle_i = bank->t8i[i];
		bool lower_half = i < 4U;

		/*
		 * Stage 1 leaves [sI, eQ] and [sQ, eI]: lane i's I times c1 plus the other's times
		 * c2 is the twiddled I, with c3 and c4 the Q (esp_sdr_chancap_pie.S).
		 */
		kern->post[0][i] = lower_half ? twiddle_r : (int16_t)-twiddle_i;
		kern->post[1][i] = lower_half ? (int16_t)-twiddle_i : twiddle_r;
		kern->post[2][i] = lower_half ? twiddle_i : twiddle_r;
		kern->post[3][i] = lower_half ? twiddle_r : twiddle_i;
		kern->post[4][i] = (i & 1U) == 0U ? 1 : 0;
		kern->post[5][i] = (i == 1U || i == 3U) ? 1 : 0;
		kern->post[6][i] = (i == 5U || i == 7U) ? 1 : 0;
	}
}

#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
static void ddc_kern_init(struct ddc_kern *kern, const struct chancap_ddc *ddc)
{
	unsigned int mask = ddc->period - 1U;

	memset(kern, 0, sizeof(*kern));
	/* Vector `vector` covers pairs 8 vector to 8 vector + 7 of a 128-pair cycle: the period
	 * repeats in it.
	 */
	for (unsigned int vector = 0; vector < CHANCAP_DDC_PMAX / 8U; vector++) {
		for (unsigned int lane = 0; lane < 8; lane++) {
			unsigned int phase = (8U * vector + lane) & mask;

			kern->mix[vector][lane] = ddc->cr[phase];
			kern->mix[vector][8U + lane] = ddc->ci[phase];
			kern->mix[vector][16U + lane] = (int16_t)-ddc->ci[phase];
		}
	}
	memcpy(kern->h, ddc->h, sizeof(kern->h));
	memcpy(&kern->hs[4], ddc->h, sizeof(ddc->h));
}
#endif

static inline uint32_t us_to_samples(uint32_t time_us, uint32_t rate_hz)
{
	return (uint32_t)(((uint64_t)time_us * rate_hz + 999999U) / 1000000U);
}

/*
 * Run geometry and the sink's view, shared by a start and the bench: the bank-2 layout of the
 * engine, the lookback, the detectors' blocks, the capture length.
 */
ESP_SDR_CODE(COLD, setup)
static void setup(const struct esp_sdr_chancap_cfg *cfg)
{
	size_t words;

	snk.b2 = (struct bank2 *)esp_sdr_ring_burst_buf(&words);
	chs = snk.b2->ch;
	memset(chs, 0, sizeof(snk.b2->ch));
	rs.caps_open = 0;
	if (rs.fast) {
		/* No raw ring: the sink reads the ring's own buffer. */
		snk.ho_pairs = 1U;
		snk.sums = snk.b2->ho.fast.sums;
		snk.hk = snk.b2->kern.hk;
		snk.k = rs.pfb.k;
		kern_init(&snk.b2->kern, &rs.pfb);
	} else {
		snk.ho_pairs = HO_PAIRS;
		snk.hi = snk.b2->ho.raw.hi;
		snk.hq = snk.b2->ho.raw.hq;
	}
	snk.ho_mask = snk.ho_pairs - 1U;
	snk.fast = rs.fast;
#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
	if (rs.ddc_fast) {
		for (unsigned int channel = 0; channel < rs.n; channel++) {
			ddc_kern_init(&ddck[channel], &rs.ddc[channel]);
		}
	}
#endif
	rs.lb_samples = 1;
	while (rs.lb_samples * 2U * rs.n <= LB_TOTAL) {
		rs.lb_samples *= 2U;
	}
	rs.lb_mask = rs.lb_samples - 1U;
	/* The fast path's frame ring has the same depth per channel. */
	rs.lookback = MIN(us_to_samples(cfg->lookback_us, rs.rate_hz),
			  (rs.fast ? LB_FRAMES : rs.lb_samples) / 2U);
	rs.lb_subs = MIN(((uint64_t)cfg->lookback_us * FS_HZ / 1000000U + SUB_PAIRS - 1U) /
				 SUB_PAIRS + 1U,
			 LB_SUBS_MAX);
	rs.wb_hang_subs = (uint32_t)((uint64_t)cfg->hang_us * FS_HZ / 1000000U / SUB_PAIRS);
	rs.hang_det_blocks = us_to_samples(cfg->hang_us, rs.rate_hz) / DET_SAMPLES;
	/* Captures grow by runs of 8. */
	rs.max_samples = ROUND_UP(MAX(us_to_samples(cfg->max_capture_us, rs.rate_hz), DET_SAMPLES),
				  8U);
	bufs_init(rs.max_samples);
}

/* ---- channelizer pass ---- */

/* Pair index of output sample j (the filter window's centre). */
static inline uint64_t sample_index(uint64_t j)
{
	return j * rs.d + rs.d - 1U - rs.plan.delay_pairs;
}

static void capture_finish_(unsigned int channel, bool truncated, bool chunk)
{
	struct chan *chan = &chs[channel];
	struct capbuf *buffer = chan->cap;

	if (buffer == NULL) {
		return;
	}
	buffer->cap.n = chan->cap_n;
	buffer->cap.truncated = truncated;
	buffer->cap.chunk = chunk;
	/* The logarithms (about 3000 cycles each in software) wait for the callback thread. */
	buffer->peak_pw = chan->det.peak;
	buffer->noise_pw = chan->det.floor;
	chan->cap = NULL;
	rs.caps_open--;
	if (k_msgq_put(&out_q, &buffer, K_NO_WAIT) != 0) {
		buf_put(buffer);
		rs.st.dropped++;
		return;
	}
	rs.st.captures++;
	if (truncated) {
		rs.st.truncated++;
	}
}

/* Open a capture on channel c with the last @p back samples of its lookback. */
static void capture_open_(unsigned int channel, uint32_t back)
{
	struct chan *chan = &chs[channel];
	struct capbuf *buffer = buf_get();
	uint32_t have = rs.fast ? MIN(rs.lbf_w, LB_FRAMES - 8U) : chan->lb_w;

	if (buffer == NULL) {
		rs.st.dropped++;
		return;
	}
	/* The runs append 8 at a time: leave room for one. */
	back = MIN(back, MIN(have, rs.max_samples - 8U));
	buffer->cap.channel = (uint16_t)channel;
	buffer->cap.index = sample_index((rs.fast ? rs.fast_samples : chan->samples) - back);
	buffer->cap.sample_rate = rs.rate_hz;
	buffer->cap.iq = buffer->iq;
	chan->cap = buffer;
	rs.caps_open++;
	chan->cap_max = rs.max_samples;
	/* One 32-bit store per sample into the PSRAM buffer (iq is 4-byte aligned). */
	if (rs.fast) {
		const frame_t *frames = snk.b2->lb.frames;
		unsigned int lane = rs.b0 + channel;
		uint32_t *dst = (uint32_t *)buffer->iq;

		for (uint32_t k = 0; k < back; k++) {
			uint32_t frame = (rs.lbf_w - back + k) & (LB_FRAMES - 1U);

			dst[k] = (uint16_t)frames[frame][lane] |
				 ((uint32_t)(uint16_t)frames[frame][8U + lane] << 16);
		}
	} else {
		const uint32_t *src =
			(const uint32_t *)&snk.b2->lb.lb[2U * channel * rs.lb_samples];
		uint32_t *dst = (uint32_t *)buffer->iq;

		for (uint32_t k = 0; k < back; k++) {
			dst[k] = src[(chan->lb_w - back + k) & rs.lb_mask];
		}
	}
	chan->cap_n = back;
}

/* The capture bookkeeping, timed for the stats (cycles, the longest of each). */
static void capture_finish(unsigned int channel, bool truncated, bool chunk)
{
	uint32_t start_cycles = esp_sdr_ccount();

	capture_finish_(channel, truncated, chunk);
	rs.st.finish_max = MAX(rs.st.finish_max, esp_sdr_ccount() - start_cycles);
}

static void capture_open(unsigned int channel, uint32_t back)
{
	uint32_t start_cycles = esp_sdr_ccount();

	capture_open_(channel, back);
	rs.st.open_max = MAX(rs.st.open_max, esp_sdr_ccount() - start_cycles);
}

/* Channel c's lookback ring slot for its next run of 8 samples (runs never wrap: 8 | size). */
static inline int16_t *lb_slot(unsigned int channel)
{
	return &snk.b2->lb.lb[2U * (channel * rs.lb_samples + (chs[channel].lb_w & rs.lb_mask))];
}

/* After a run was appended: a capture at its length limit ends, or rolls over with the gate off. */
static inline void channel_limit(unsigned int channel, bool ch_gate)
{
	struct chan *chan = &chs[channel];

	if (chan->cap != NULL && chan->cap_n >= chan->cap_max) {
		if (ch_gate) {
			capture_finish(channel, true, false);
		} else {
			capture_finish(channel, false, true);
			capture_open(channel, 0);
		}
	}
}

/* A detector block of a channel is complete: its power to the detector opens or ends captures. */
static void channel_judge(unsigned int channel, bool ch_gate)
{
	struct chan *chan = &chs[channel];
	bool was = chan->det.open;
	bool open = chancap_det_update(&chan->det, chan->pw_run);

	chan->pw_run = 0;
	if (!ch_gate) {
		if (chan->cap == NULL) {
			capture_open(channel, 0);
		}
		return;
	}
	if (open && !was && chan->cap == NULL) {
		capture_open(channel, rs.lookback + DET_SAMPLES);
	} else if (!open && was) {
		capture_finish(channel, false, false);
	}
}

/* After a run of 8 samples was appended: the length limit, then the detector every DET_RUNS. */
static inline void channel_detect(unsigned int channel, uint32_t power8, bool ch_gate)
{
	struct chan *chan = &chs[channel];

	channel_limit(channel, ch_gate);
	/* A run's power8 is its sum of I^2 + Q^2 / 16: DET_RUNS halved give the mean power. */
	chan->pw_run += power8 >> DET_SHIFT;
	if (++chan->pw_runs < DET_RUNS) {
		return;
	}
	chan->pw_runs = 0;
	channel_judge(channel, ch_gate);
}

/*
 * A run of 8 samples (32 bytes, both 4-byte aligned) into a capture: memcpy() would call the
 * ROM's.
 */
static inline void copy_run(int16_t *dst, const int16_t *src)
{
	uint32_t *dst_words = (uint32_t *)dst;
	const uint32_t *src_words = (const uint32_t *)src;

	dst_words[0] = src_words[0];
	dst_words[1] = src_words[1];
	dst_words[2] = src_words[2];
	dst_words[3] = src_words[3];
	dst_words[4] = src_words[4];
	dst_words[5] = src_words[5];
	dst_words[6] = src_words[6];
	dst_words[7] = src_words[7];
}

/*
 * C paths: one run of 8 output samples of channel c, already in its lookback ring at @p iq8,
 * with their power (sum of I^2 + Q^2 over the 8, divided by 16).
 */
ESP_SDR_CODE(SAMPLE, channel_run)
static inline void channel_run(unsigned int channel, const int16_t *iq8, uint32_t power8,
			       bool ch_gate)
{
	struct chan *chan = &chs[channel];

	chan->lb_w += 8U;
	chan->samples += 8U;
	if (chan->cap != NULL) {
		copy_run(&chan->cap->iq[2U * chan->cap_n], iq8);
		chan->cap_n += 8U;
	}
	channel_detect(channel, power8, ch_gate);
}

/* The filters restart at pair @p pair: histories come from the hand-over ring. */
static void run_restart(uint64_t pair)
{
	rs.run_pair = pair;
	rs.running = true;
	rs.ddc_next = ~0ULL;
	rs.lbf_w = 0;
	rs.fast_samples = pair / rs.d;
	rs.fast_runs = 0;
	if (rs.engine == ENGINE_PFB) {
		rs.pfb.frames = pair / rs.d;
	} else {
		for (unsigned int channel = 0; channel < rs.n; channel++) {
			rs.ddc[channel].outputs = pair / rs.d;
		}
	}
	for (unsigned int channel = 0; channel < rs.n; channel++) {
		chs[channel].samples = pair / rs.d;
		chs[channel].pw_run = 0;
		chs[channel].pw_runs = 0;
		/* An interrupted capture ends; the lookback ring is stale. */
		capture_finish(channel, false, false);
		chs[channel].lb_w = 0;
	}
}

/*
 * The channelizer stops: open captures end. cut: by an overrun, a resync or a stop, so a
 * capture whose detector still saw power is truncated; else the wideband gate closed after
 * its hang, the band quiet that long, and the captures end whole (their own hang has about
 * run out too).
 */
static void run_stop(bool cut)
{
	rs.running = false;
	for (unsigned int channel = 0; channel < rs.n; channel++) {
		capture_finish(channel, cut && chs[channel].det.open,
			       !((unsigned int)atomic_get(&gates) & GATE_CH));
	}
}

#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
/* Fast path: the sub-block at @p pair is one run of 8 frames, their sums from the sink. */
ESP_SDR_CODE(SAMPLE, run_sub_fast)
static void run_sub_fast(uint64_t pair, bool ch_gate)
{
	struct bank2 *bank = snk.b2;
	struct kern *kern = &bank->kern;
	frame_t *out = &bank->lb.frames[rs.lbf_w & (LB_FRAMES - 1U)];
	struct chancap_post_job post_job = {
		.in = &bank->ho.fast.sums[(uint32_t)(pair >> 3) & SUMS_MASK],
		.out = out, .n = 8U, .tab = kern->post[0],
	};
	const unsigned int channel_count = rs.n, first_bin = rs.b0;
	struct chan *chans = chs;
	uint32_t start_cycles = prof_on ? esp_sdr_ccount() : 0U;

	/* The run starts on a multiple of 8 frames: an even frame, as the kernel expects. */
	esp_sdr_chancap_post_n(&post_job);
	rs.lbf_w += 8U;
	rs.fast_samples += 8U;
	if (rs.caps_open != 0U) {
		/* Open captures take their lanes from one transpose of the run. */
		struct chancap_transpose_job transpose_job = {
			.frames = out, .out = kern->lanes, .si = kern->si, .sq = kern->sq};

		esp_sdr_chancap_transpose8(&transpose_job);
		for (unsigned int channel = 0; channel < channel_count; channel++) {
			if (chans[channel].cap != NULL) {
				copy_run(&chans[channel].cap->iq[2U * chans[channel].cap_n],
					 kern->lanes[first_bin + channel]);
				chans[channel].cap_n += 8U;
				channel_limit(channel, ch_gate);
			}
		}
	}
	if (prof_on) {
		uint32_t now_cycles = esp_sdr_ccount();

		prof_kern += now_cycles - start_cycles;
		start_cycles = now_cycles;
	}
	if (++rs.fast_runs == DET_RUNS) {
		/*
		 * The detector block: the last DET_RUNS runs, contiguous in the frame ring (the
		 * blocks start on multiples of DET_SAMPLES frames since the restart).
		 */
		struct chancap_power_job power_job = {
			.frames = &bank->lb.frames[(rs.lbf_w - DET_SAMPLES) & (LB_FRAMES - 1U)],
			.fine = kern->fine, .coarse = kern->coarse, .n = DET_SAMPLES, .sf = DET_SF,
			.sc = DET_SC,
		};

		rs.fast_runs = 0;
		esp_sdr_chancap_power(&power_job);
		for (unsigned int channel = 0; channel < channel_count; channel++) {
			int16_t fine = kern->fine[first_bin + channel];

			chans[channel].pw_run =
				fine < 32767 ? (uint32_t)fine << 5
					     : (uint32_t)kern->coarse[first_bin + channel] << 15;
			channel_judge(channel, ch_gate);
		}
	}
	if (prof_on) {
		prof_chan += esp_sdr_ccount() - start_cycles;
	}
}

/* Fast path, the gate pass: the wideband power of the sub-block at @p sub from its sums. */
ESP_SDR_CODE(SAMPLE, gate_power_fast)
static uint32_t gate_power_fast(uint64_t sub)
{
	return esp_sdr_chancap_energy(&snk.b2->ho.fast.sums[(uint32_t)(sub << 3) & SUMS_MASK], 8U,
				      GATE_SHIFT);
}
#endif

#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
/*
 * The decimator bank on the kernels: per channel the sub-block mixed once behind its 32 pairs
 * of history (the previous sub-block's, or mixed from the ring after a jump), the filter's
 * outputs straight into the channel's lookback ring, the detector on every 32 samples.
 */
ESP_SDR_CODE(SAMPLE, run_sub_ddc_fast)
static void run_sub_ddc_fast(uint64_t pair, bool ch_gate)
{
	struct bank2 *bank = snk.b2;
	const unsigned int channel_count = rs.n, decimation = rs.d, outs = SUB_PAIRS / decimation;
	/* The sub-block starts on a multiple of 64 pairs: neither range wraps the ring. */
	uint32_t window_start = (uint32_t)(pair & HO_MASK);
	uint32_t hist = (uint32_t)((pair - CHANCAP_DDC_L) & HO_MASK);
	bool jump = pair != rs.ddc_next;

	for (unsigned int channel = 0; channel < channel_count; channel++) {
		struct chan *chan = &chs[channel];
		struct ddc_kern *kern = &ddck[channel];
		int16_t *mixed_i = bank->dmi[channel], *mixed_q = bank->dmq[channel];
		int16_t *lookback_slot = lb_slot(channel);
		unsigned int pmask = rs.ddc[channel].period - 1U;
		struct chancap_mix_job mix_job = {
			.xi = &bank->ho.raw.hi[window_start], .xq = &bank->ho.raw.hq[window_start],
			.tab = kern->mix[((uint32_t)pair & pmask) >> 3], .n = SUB_PAIRS,
			.mi = &mixed_i[CHANCAP_DDC_L], .mq = &mixed_q[CHANCAP_DDC_L],
		};
		struct chancap_fir_job fir_job = {
			.mi = mixed_i,
			.mq = mixed_q,
			.h = kern->h,
			.hs = kern->hs,
			.out = lookback_slot,
			.n = outs,
			.shift = CHANCAP_H_SHIFT,
			.d = decimation,
		};

		if (jump) {
			struct chancap_mix_job history_mix_job = {
				.xi = &bank->ho.raw.hi[hist], .xq = &bank->ho.raw.hq[hist],
				.tab = kern->mix[((uint32_t)(pair - CHANCAP_DDC_L) & pmask) >> 3],
				.n = CHANCAP_DDC_L, .mi = mixed_i, .mq = mixed_q,
			};

			esp_sdr_chancap_mix(&history_mix_job);
		} else {
			esp_sdr_chancap_copy(mixed_i, &mixed_i[SUB_PAIRS], CHANCAP_DDC_L);
			esp_sdr_chancap_copy(mixed_q, &mixed_q[SUB_PAIRS], CHANCAP_DDC_L);
		}
		esp_sdr_chancap_mix(&mix_job);
		esp_sdr_chancap_ddc_fir(&fir_job);
		/* The outputs are in the lookback ring (runs never wrap it); captures copy them. */
		for (unsigned int output = 0; output < outs; output += 8U) {
			chan->lb_w += 8U;
			chan->samples += 8U;
			if (chan->cap != NULL) {
				copy_run(&chan->cap->iq[2U * chan->cap_n],
					 &lookback_slot[2U * output]);
				chan->cap_n += 8U;
				channel_limit(channel, ch_gate);
			}
		}
		if ((chan->lb_w & (DET_SAMPLES - 1U)) == 0U) {
			/* The block's power from the ring, sum >> 5 as the C paths' runs add up. */
			const int16_t *blk =
				&bank->lb.lb[2U * (channel * rs.lb_samples +
						   ((chan->lb_w - DET_SAMPLES) & rs.lb_mask))];

			chan->pw_run =
				esp_sdr_chancap_energy((const frame_t *)blk, DET_SAMPLES / 8U, 5U);
			channel_judge(channel, ch_gate);
		}
	}
	rs.ddc_next = pair + SUB_PAIRS;
}
#endif

/*
 * C path of the decimator bank: the run of 8 outputs number @p run of a sub-block, filtered from
 * the mixed history into @p iq8. Returns the run's power sum (each sample's I^2 + Q^2 >> 4).
 * Output j's window starts at pair j d + d - L, at mixed[j d + d - pair].
 */
static ALWAYS_INLINE uint32_t ddc_filter_run(const struct chancap_ddc *ddc, const int16_t *mixed_i,
					     const int16_t *mixed_q, unsigned int run,
					     unsigned int decimation, int16_t *iq8)
{
	uint32_t power_sum = 0;

	for (unsigned int frame_in_run = 0; frame_in_run < 8; frame_in_run++) {
		unsigned int window = (run * 8U + frame_in_run) * decimation + decimation;
		int16_t out_i, out_q;

		chancap_ddc_fir(ddc, &mixed_i[window], &mixed_q[window], &out_i, &out_q);
		iq8[2U * frame_in_run] = out_i;
		iq8[2U * frame_in_run + 1U] = out_q;
		/* 8 x 2^31 would not fit: sum >> 4 per sample, as the run's power. */
		power_sum += ((uint32_t)((int32_t)out_i * out_i) +
			      (uint32_t)((int32_t)out_q * out_q)) >> 4;
	}
	return power_sum;
}

/* Channelize the sub-block at pair @p pair (64 pairs). Flash code: a thread, cached. */
ESP_SDR_CODE(SAMPLE, run_sub)
static void run_sub(uint64_t pair, bool ch_gate)
{
	struct bank2 *bank = snk.b2;

#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
	if (rs.fast) {
		run_sub_fast(pair, ch_gate);
		return;
	}
	if (rs.ddc_fast) {
		run_sub_ddc_fast(pair, ch_gate);
		return;
	}
#endif
	if (rs.engine == ENGINE_PFB) {
		const unsigned int bin_count = rs.pfb.m, decimation = rs.d, taps = rs.pfb.l;
		uint64_t frame = pair / decimation;

		/* Runs of 8 frames, transposed into the channels' lookback rings. */
		for (unsigned int run = 0; run < SUB_PAIRS / decimation / 8U; run++) {
			int16_t frames_i[8][8], frames_q[8][8], dummy[16];
			int16_t *dst[8];
			uint32_t power[8];

			for (unsigned int frame_in_run = 0; frame_in_run < 8;
			     frame_in_run++, frame++) {
				/* The window ends at pair j d + m - 1, no wrap (the mirror). */
				uint32_t window_start =
					(uint32_t)((frame * decimation + bin_count - taps) &
						   HO_MASK);

				chancap_pfb_frame(&rs.pfb, &bank->ho.raw.hi[window_start],
						  &bank->ho.raw.hq[window_start],
						  frames_i[frame_in_run], frames_q[frame_in_run]);
			}
			for (unsigned int lane = 0; lane < 8; lane++) {
				dst[lane] = (lane >= rs.b0 && lane < rs.b0 + rs.n)
						    ? lb_slot(lane - rs.b0)
						    : dummy;
			}
			chancap_run8(frames_i, frames_q, dst, power);
			for (unsigned int channel = 0; channel < rs.n; channel++) {
				channel_run(channel, dst[rs.b0 + channel],
					    chancap_run8_pack(power[rs.b0 + channel]), ch_gate);
			}
		}
	} else {
		const unsigned int decimation = rs.d;
		/* The sub-block starts on a multiple of 64 pairs: neither range wraps the ring. */
		uint32_t window_start = (uint32_t)(pair & HO_MASK);
		uint32_t hist = (uint32_t)((pair - CHANCAP_DDC_L) & HO_MASK);

		for (unsigned int channel = 0; channel < rs.n; channel++) {
			struct chancap_ddc *ddc = &rs.ddc[channel];
			int16_t *mixed_i = bank->dmi[channel], *mixed_q = bank->dmq[channel];

			/* Mix once per pair; after a jump the window's history first. */
			if (pair != rs.ddc_next) {
				chancap_ddc_mix(ddc, &bank->ho.raw.hi[hist], &bank->ho.raw.hq[hist],
						pair - CHANCAP_DDC_L, CHANCAP_DDC_L, mixed_i,
						mixed_q);
			}
			chancap_ddc_mix(ddc, &bank->ho.raw.hi[window_start],
					&bank->ho.raw.hq[window_start], pair, SUB_PAIRS,
					&mixed_i[CHANCAP_DDC_L], &mixed_q[CHANCAP_DDC_L]);
			for (unsigned int run = 0; run < SUB_PAIRS / decimation / 8U; run++) {
				int16_t *iq8 = lb_slot(channel);
				uint32_t power_sum =
					ddc_filter_run(ddc, mixed_i, mixed_q, run, decimation, iq8);

				channel_run(channel, iq8, chancap_run8_pack(power_sum), ch_gate);
			}
			/* The last L mixed pairs are the next sub-block's history. */
			memcpy(mixed_i, &mixed_i[SUB_PAIRS], 2U * CHANCAP_DDC_L);
			memcpy(mixed_q, &mixed_q[SUB_PAIRS], 2U * CHANCAP_DDC_L);
		}
		rs.ddc_next = pair + SUB_PAIRS;
	}
}

/* ---- the channelizer thread ---- */

static void apply_thresholds(void)
{
	atomic_val_t packed = atomic_get(&thresholds);
	int16_t wb_db = (int16_t)(packed & 0xffff), ch_db = (int16_t)((packed >> 16) & 0xffff);
	uint32_t hang_subs = rs.wb_hang_subs;

	if (rs.wb.open_x256 != 0U && wb_db == rs.cfg.wb_threshold_db &&
	    ch_db == rs.cfg.ch_threshold_db) {
		return;
	}
	rs.cfg.wb_threshold_db = wb_db;
	rs.cfg.ch_threshold_db = ch_db;
	/* The floors survive a threshold change. */
	{
		uint32_t floor_kept = rs.wb.floor;

		chancap_det_init(&rs.wb, wb_db, hang_subs);
		if (floor_kept != 0U) {
			rs.wb.floor = floor_kept;
			rs.wb.warmup = 0;
		}
	}
	for (unsigned int channel = 0; channel < rs.n; channel++) {
		uint32_t floor_kept = chs[channel].det.floor;

		chancap_det_init(&chs[channel].det, ch_db, rs.hang_det_blocks);
		if (floor_kept != 0U) {
			chs[channel].det.floor = floor_kept;
			chs[channel].det.warmup = 0;
		}
	}
}

/*
 * One block: the gate pass judges the sub-blocks up to the written position; the channelizer
 * pass follows lb_subs behind and runs where the gate is open or opens within the lookback.
 */
ESP_SDR_CODE(CHUNK, dsp_block)
static bool dsp_block(uint64_t written)
{
	unsigned int gate_bits = (unsigned int)atomic_get(&gates);
	bool wb_gate = (gate_bits & GATE_WB) != 0U, ch_gate = (gate_bits & GATE_CH) != 0U;
	struct bank2 *bank = snk.b2;
	uint64_t sub_end = written >> SUB_SHIFT;
	uint64_t run_end;
	uint32_t start_cycles = esp_sdr_ccount(), block_cycles;
	uint64_t run0 = rs.st.pairs_run;
	bool did = false;

	apply_thresholds();
	/* Gate pass. */
	while (rs.gate_sub < sub_end) {
		uint32_t power;

#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
		if (rs.fast) {
			/* Skipped with the gate off: its power is not needed then. */
			power = wb_gate ? gate_power_fast(rs.gate_sub) : 0U;
		} else
#endif
		{
			power = bank->sub_power[rs.gate_sub & (HO_SUBS - 1U)];
		}
		if (chancap_det_update(&rs.wb, power) || !wb_gate) {
			rs.open_sub = rs.gate_sub;
		}
		rs.gate_sub++;
	}
	/* Channelizer pass, lb_subs behind the gate, one block at most. */
	run_end = (rs.gate_sub >= rs.lb_subs ? rs.gate_sub - rs.lb_subs : 0U) << SUB_SHIFT;
	if (run_end > rs.run_pair + BLOCK_PAIRS) {
		run_end = rs.run_pair + BLOCK_PAIRS;
	}
	while (rs.run_pair < run_end) {
		bool run = rs.open_sub != ~0ULL && rs.open_sub >= (rs.run_pair >> SUB_SHIFT);

		if (run) {
			if (!rs.running) {
				run_restart(rs.run_pair);
			}
			uint32_t run_start_cycles = esp_sdr_ccount();

			run_sub(rs.run_pair, ch_gate);
			rs.st.run_max = MAX(rs.st.run_max, esp_sdr_ccount() - run_start_cycles);
			rs.st.pairs_run += SUB_PAIRS;
			did = true;
		} else if (rs.running) {
			run_stop(false);
		}
		rs.run_pair += SUB_PAIRS;
	}
	block_cycles = esp_sdr_ccount() - start_cycles;
	if (did) {
		/* Per pair channelized: the gate pass's share is included. */
		rs.cyc += block_cycles;
		rs.cyc_pairs += rs.st.pairs_run - run0;
		rs.st.block_max = MAX(rs.st.block_max, block_cycles);
	}
	return did;
}

static void dsp_resync(uint64_t written)
{
	/* Follow from the newest whole block; the passes start lb_subs apart. */
	uint64_t start = written & ~(uint64_t)(BLOCK_PAIRS - 1U);

	if (rs.running) {
		run_stop(true);
	}
	rs.gate_sub = start >> SUB_SHIFT;
	rs.run_pair = start;
	rs.open_sub = ~0ULL;
}

ESP_SDR_CODE(CHUNK, dsp_thread_fn)
static void dsp_thread_fn(void *p1, void *p2, void *p3)
{
	uint64_t written = 0;
	bool synced = false;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	bool wmac;

	/* The kernels: this thread is the vector unit's only user on its CPU. */
	esp_sdr_pie_enable();
	/*
	 * Wi-Fi started on this CPU, so its MAC interrupt is here: on busy air it took this CPU
	 * for 400 us at a time, longer than the hand-over ring's slack.
	 */
	wmac = esp_sdr_ring_wmac_hold();
	while (atomic_get(&stop_req) == 0) {
		atomic_val_t epoch_now = atomic_get(&snk.epoch);

		if (!ho_written(&written)) {
			k_sleep(K_USEC(100));
			continue;
		}
		if (epoch_now != rs.epoch || !synced) {
			rs.epoch = epoch_now;
			synced = true;
			rs.st.gaps = snk.gaps;
			dsp_resync(written);
		}
		rs.st.lag_max = (uint32_t)MAX((uint64_t)rs.st.lag_max, written - rs.run_pair);
		/*
		 * Fallen behind past the ring's slack: skip to the newest data, and let the lower
		 * threads run for a tick (the band is busier than the channelizer keeps up with).
		 */
		if (written - rs.run_pair > LAG_MAX) {
			rs.st.overruns++;
			dsp_resync(written);
			k_sleep(K_TICKS(1));
			continue;
		}
		rs.st.pairs = written;
		if (written < rs.run_pair + SUB_PAIRS + ((uint64_t)rs.lb_subs << SUB_SHIFT)) {
			/*
			 * Caught up: a sub-block of input is 4 us away; a tick's sleep (up to two
			 * ticks with the tickless kernel: the chancap images run 20000 ticks a
			 * second, so 100 us at most) lets the other threads run.
			 */
			k_sleep(K_TICKS(1));
			continue;
		}
		/* Up to a block; higher threads preempt, lower ones wait for the sleep. */
		(void)dsp_block(written);
	}
	if (rs.running) {
		run_stop(true);
	}
	esp_sdr_ring_wmac_release(wmac);
}

static void out_thread_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		struct capbuf *buffer;

		if (k_msgq_get(&out_q, &buffer, K_MSEC(20)) == 0) {
			buffer->cap.peak_db = (int16_t)lroundf(chancap_power_db(buffer->peak_pw));
			buffer->cap.noise_db = (int16_t)lroundf(chancap_power_db(buffer->noise_pw));
			rs.cfg.cb(rs.cfg.user, &buffer->cap);
		} else if (atomic_get(&stop_req) != 0) {
			break;
		}
	}
}

static void ring_thread_fn(void *p1, void *p2, void *p3)
{
	struct esp_sdr_ring_cfg cfg = {
		.decim = ESP_SDR_RING_DECIM_RAW,
		.sink = sink,
		.unit_pairs = UNIT_PAIRS,
		.spare_bank_app = true,
	};

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	while (atomic_get(&stop_req) == 0) {
		int ret;

		snk.expect = ~0ULL;
		/* The ring fills ring_st as it runs: the status shows the live counters. */
		ret = esp_sdr_ring_run(&cfg, &ring_st);
		if (ret != 0 && atomic_get(&stop_req) == 0) {
			LOG_WRN("chancap ring stopped: %d, status %d detail 0x%08x", ret,
				ring_st.status, ring_st.detail);
			k_sleep(K_MSEC(10));
		}
	}
}

/* ---- API ---- */

static void lock_init(void)
{
	if (!lock_ready) {
		k_mutex_init(&lock);
		lock_ready = true;
	}
}

int esp_sdr_chancap_start(const struct esp_sdr_chancap_cfg *cfg)
{
	int ret;

	lock_init();
	k_mutex_lock(&lock, K_FOREVER);
	if (atomic_get(&active) != 0) {
		k_mutex_unlock(&lock);
		return -EBUSY;
	}
	memset(&rs, 0, sizeof(rs));
	memset(&snk, 0, sizeof(snk));
	/* Else the status shows the last run's ring counters until the new run starts. */
	memset(&ring_st, 0, sizeof(ring_st));
	rs.cfg = *cfg;
	ret = plan(cfg);
	if (ret != 0) {
		k_mutex_unlock(&lock);
		return ret;
	}
	ret = tune();
	if (ret != 0) {
		k_mutex_unlock(&lock);
		return ret;
	}
	setup(cfg);
	if (rs.nbufs == 0U) {
		k_mutex_unlock(&lock);
		return -ENOMEM;
	}
	atomic_set(&gates, (cfg->wb_gate ? GATE_WB : 0) | (cfg->ch_gate ? GATE_CH : 0));
	atomic_set(&thresholds, ((atomic_val_t)(uint16_t)cfg->ch_threshold_db << 16) |
					(uint16_t)cfg->wb_threshold_db);
	rs.open_sub = ~0ULL;
	atomic_set(&stop_req, 0);
	k_msgq_purge(&out_q);
	atomic_set(&active, 1);

	k_thread_create(&ring_thread, ring_stack, K_KERNEL_STACK_SIZEOF(ring_stack),
			ring_thread_fn, NULL, NULL, NULL, K_PRIO_COOP(2), K_FP_REGS, K_FOREVER);
	k_thread_create(&dsp_thread, dsp_stack, K_KERNEL_STACK_SIZEOF(dsp_stack), dsp_thread_fn,
			NULL, NULL, NULL, K_PRIO_PREEMPT(CONFIG_ESP_SDR_CHANCAP_DSP_PRIORITY),
			K_FP_REGS, K_FOREVER);
	k_thread_create(&out_thread, out_stack, K_KERNEL_STACK_SIZEOF(out_stack), out_thread_fn,
			NULL, NULL, NULL, K_PRIO_PREEMPT(CONFIG_ESP_SDR_CHANCAP_DSP_PRIORITY + 1),
			K_FP_REGS, K_FOREVER);
	k_thread_name_set(&ring_thread, "chancap_ring");
	k_thread_name_set(&dsp_thread, "chancap_dsp");
	k_thread_name_set(&out_thread, "chancap_out");
#if defined(CONFIG_SCHED_CPU_MASK)
	if (arch_num_cpus() > 1) {
		k_thread_cpu_pin(&ring_thread, CONFIG_ESP_SDR_CHANCAP_RING_CPU);
		k_thread_cpu_pin(&dsp_thread, 1 - CONFIG_ESP_SDR_CHANCAP_RING_CPU);
		k_thread_cpu_pin(&out_thread, 1 - CONFIG_ESP_SDR_CHANCAP_RING_CPU);
	}
#endif
	k_thread_start(&out_thread);
	k_thread_start(&dsp_thread);
	k_thread_start(&ring_thread);
	k_mutex_unlock(&lock);
	LOG_INF("chancap: %u channels, %s m %u d %u%s, LO %llu Hz, %u buffers of %u samples",
		rs.n, rs.plan.pfb ? "pfb" : "ddc", rs.plan.m, rs.plan.d,
		rs.fast ? " (both CPUs)" : "", (unsigned long long)rs.plan.lo_hz, rs.nbufs,
		rs.max_samples);
	return 0;
}

void esp_sdr_chancap_stop(void)
{
	lock_init();
	k_mutex_lock(&lock, K_FOREVER);
	if (atomic_get(&active) != 0) {
		atomic_set(&stop_req, 1);
		esp_sdr_ring_stop();
		/*
		 * The ring thread polls the stop request; one that does not end in 2 s is wedged
		 * on its CPU. Waiting forever would hold the lock and the caller's thread (the
		 * shell): leave chancap active (start answers -EBUSY) and let a later stop retry.
		 */
		if (k_thread_join(&ring_thread, K_SECONDS(2)) != 0) {
			LOG_ERR("chancap stop: the ring thread did not end (units %u, pairs %llu)",
				ring_st.units, (unsigned long long)ring_st.pairs);
			k_mutex_unlock(&lock);
			return;
		}
		k_thread_join(&dsp_thread, K_FOREVER);
		k_thread_join(&out_thread, K_FOREVER);
		bufs_drain_queue();
		rs.st.cycles_x100 =
			rs.cyc_pairs != 0U ? (uint32_t)(rs.cyc * 100U / rs.cyc_pairs) : 0U;
		atomic_set(&active, 0);
	}
	k_mutex_unlock(&lock);
}

bool esp_sdr_chancap_active(void)
{
	return atomic_get(&active) != 0;
}

int esp_sdr_chancap_set_gates(bool wideband, bool per_channel)
{
	if (atomic_get(&active) == 0) {
		return -EINVAL;
	}
	atomic_set(&gates, (wideband ? GATE_WB : 0) | (per_channel ? GATE_CH : 0));
	return 0;
}

int esp_sdr_chancap_set_thresholds(int16_t wb_db, int16_t ch_db)
{
	if (atomic_get(&active) == 0) {
		return -EINVAL;
	}
	atomic_set(&thresholds, ((atomic_val_t)(uint16_t)ch_db << 16) | (uint16_t)wb_db);
	return 0;
}

void esp_sdr_chancap_get_stats(struct esp_sdr_chancap_stats *stats)
{
	*stats = rs.st;
	stats->ring = ring_st;
	stats->gaps = snk.gaps;
	if (atomic_get(&active) != 0 && rs.cyc_pairs != 0U) {
		stats->cycles_x100 = (uint32_t)(rs.cyc * 100U / rs.cyc_pairs);
	}
}

void esp_sdr_chancap_get_plan(struct esp_sdr_chancap_plan *plan_out)
{
	*plan_out = rs.plan;
}

/* ---- bench ---- */

static void bench_cb(void *user, const struct esp_sdr_chancap *cap)
{
	ARG_UNUSED(user);
	esp_sdr_chancap_release(cap);
}

/*
 * The sink's input as the ring hands it over: internal RAM, the stream's previous
 * ESP_SDR_RING_RAW_HISTORY pairs in front of each block.
 */
#define BENCH_H ESP_SDR_RING_RAW_HISTORY
static int16_t bench_i[BENCH_H + BLOCK_PAIRS] __aligned(16)
	ESP_SDR_DATA_F(SCRATCH, bench_i, NOINIT);
static int16_t bench_q[BENCH_H + BLOCK_PAIRS] __aligned(16)
	ESP_SDR_DATA_F(SCRATCH, bench_q, NOINIT);

/*
 * Noise-like input through the sink: the hand-over ring (and the fast path's sums) filled.
 * Returns the sink's cycles, interrupts masked around each call.
 */
static uint32_t bench_fill(uint32_t pairs)
{
	uint32_t noise_state = 12345, cyc = 0;

	memset(bench_i, 0, sizeof(bench_i));
	memset(bench_q, 0, sizeof(bench_q));
	for (uint32_t pair = 0; pair < pairs; pair += BLOCK_PAIRS) {
		unsigned int key;
		uint32_t start_cycles;

		memmove(bench_i, &bench_i[BLOCK_PAIRS], 2U * BENCH_H);
		memmove(bench_q, &bench_q[BLOCK_PAIRS], 2U * BENCH_H);
		for (uint32_t k = 0; k < BLOCK_PAIRS; k++) {
			noise_state = noise_state * 1664525U + 1013904223U;
			bench_i[BENCH_H + k] = (int16_t)((noise_state >> 16) & 0x3fffU) - 8192;
			noise_state = noise_state * 1664525U + 1013904223U;
			bench_q[BENCH_H + k] = (int16_t)((noise_state >> 16) & 0x3fffU) - 8192;
		}
		key = arch_irq_lock();
		start_cycles = esp_sdr_ccount();
		sink(NULL, &bench_i[BENCH_H], &bench_q[BENCH_H], BLOCK_PAIRS, pair);
		cyc += esp_sdr_ccount() - start_cycles;
		arch_irq_unlock(key);
	}
	return cyc;
}

#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
/*
 * Scratch of the kernel checks, in internal RAM: the post kernel's frames, their input, and the C
 * reference bank (about 2 KB: never on the caller's stack).
 */
static frame_t bench_got[8] __aligned(16) ESP_SDR_DATA_F(SCRATCH, bench_got, NOINIT);
static frame_t bench_sums8[8] __aligned(16) ESP_SDR_DATA_F(SCRATCH, bench_sums8, NOINIT);
static struct chancap_pfb bench_ref ESP_SDR_DATA(BULK, bench_ref);

/* Count a kernel against C mismatch; true for the first few, which are worth a log line. */
static bool bench_count_mismatch(struct esp_sdr_chancap_bench_result *res)
{
	return res->mismatches++ < 4U;
}

/* The first frame of the last block, @p written pairs in. */
static uint64_t bench_first_checked_frame(uint64_t written)
{
	return (written >> 3) - BLOCK_PAIRS / 8U;
}

/* The branch sums of the last block's frames (their windows still in the bench buffer). */
static void bench_check_sums(uint64_t written, struct esp_sdr_chancap_bench_result *res)
{
	struct bank2 *bank = snk.b2;
	uint64_t frame_end = written >> 3, frame_begin = bench_first_checked_frame(written);

	bench_ref = rs.pfb;
	for (uint64_t j = frame_begin; j < frame_end; j++) {
		/* Frame j's window starts FAST_HIST pairs before its first new pair. */
		uint32_t start = BENCH_H + (uint32_t)((j - frame_begin) << 3) - FAST_HIST;
		const frame_t *sums_frame = &bank->ho.fast.sums[(uint32_t)j & SUMS_MASK];
		int16_t lane_i[8], lane_q[8];

		chancap_pfb_sums(&bench_ref, &bench_i[start], &bench_q[start], lane_i, lane_q);
		for (unsigned int i = 0; i < 8; i++) {
			if ((*sums_frame)[i] == lane_i[i] && (*sums_frame)[8U + i] == lane_q[i]) {
				continue;
			}
			if (bench_count_mismatch(res)) {
				LOG_WRN("sums frame %u lane %u: kernel %d %d, C %d %d",
					(unsigned int)j, i, (*sums_frame)[i], (*sums_frame)[8U + i],
					lane_i[i], lane_q[i]);
			}
		}
	}
}

/* Post on 8 frames from an even one, into bench_got. */
static void bench_check_post(uint64_t written, struct esp_sdr_chancap_bench_result *res)
{
	struct bank2 *bank = snk.b2;
	uint64_t frame_begin = bench_first_checked_frame(written);
	struct chancap_post_job post_job = {.in = bench_sums8, .out = bench_got, .n = 8U,
					    .tab = bank->kern.post[0]};

	memcpy(bench_sums8, &bank->ho.fast.sums[(uint32_t)frame_begin & SUMS_MASK],
	       sizeof(bench_sums8));
	esp_sdr_chancap_post_n(&post_job);
	bench_ref = rs.pfb;
	bench_ref.frames = frame_begin;
	for (unsigned int frame = 0; frame < 8; frame++) {
		int16_t lane_i[8], lane_q[8], out_i[8], out_q[8];

		memcpy(lane_i, &bench_sums8[frame][0], 16);
		memcpy(lane_q, &bench_sums8[frame][8], 16);
		chancap_pfb_post(&bench_ref, lane_i, lane_q, out_i, out_q);
		for (unsigned int lane = 0; lane < 8; lane++) {
			if (bench_got[frame][lane] == out_i[lane] &&
			    bench_got[frame][8U + lane] == out_q[lane]) {
				continue;
			}
			if (bench_count_mismatch(res)) {
				LOG_WRN("post frame %u lane %u: kernel %d %d, C %d %d", frame, lane,
					bench_got[frame][lane], bench_got[frame][8U + lane],
					out_i[lane], out_q[lane]);
			}
		}
	}
}

/* The detector's power of 32 frames (of sums here), and the gate's energy; needs bench_got. */
static void bench_check_power(uint64_t written, struct esp_sdr_chancap_bench_result *res)
{
	struct bank2 *bank = snk.b2;
	const frame_t *frames = &bank->ho.fast.sums[(uint32_t)bench_first_checked_frame(written) &
						    SUMS_MASK];
	struct chancap_power_job power_job = {
		.frames = frames, .fine = bank->kern.fine, .coarse = bank->kern.coarse,
		.n = DET_SAMPLES, .sf = DET_SF, .sc = DET_SC,
	};
	int16_t ref_fine[8], ref_coarse[8];

	esp_sdr_chancap_power(&power_job);
	chancap_power_n((const int16_t(*)[16])frames, power_job.n, power_job.sf, power_job.sc,
			ref_fine, ref_coarse);
	for (unsigned int lane = 0; lane < 8; lane++) {
		if (bank->kern.fine[lane] == ref_fine[lane] &&
		    bank->kern.coarse[lane] == ref_coarse[lane]) {
			continue;
		}
		if (bench_count_mismatch(res)) {
			LOG_WRN("power lane %u: kernel %d %d, C %d %d", lane, bank->kern.fine[lane],
				bank->kern.coarse[lane], ref_fine[lane], ref_coarse[lane]);
		}
	}
	for (unsigned int pass = 0; pass < 2; pass++) {
		const frame_t *source = pass == 0U ? bench_got : frames;
		uint32_t energy_kernel = esp_sdr_chancap_energy(source, 8U, GATE_SHIFT);
		uint32_t energy_ref = chancap_energy((const int16_t(*)[16])source, 8U, GATE_SHIFT);

		if (energy_kernel != energy_ref && bench_count_mismatch(res)) {
			LOG_WRN("energy: kernel %u, C %u", energy_kernel, energy_ref);
		}
	}
}

/* The transpose of bench_got: lane c's sample f is frame f's lane c. */
static void bench_check_transpose(struct esp_sdr_chancap_bench_result *res)
{
	struct kern *kern = &snk.b2->kern;
	struct chancap_transpose_job transpose_job = {.frames = bench_got, .out = kern->lanes,
						      .si = kern->si, .sq = kern->sq};

	esp_sdr_chancap_transpose8(&transpose_job);
	for (unsigned int lane = 0; lane < 8; lane++) {
		for (unsigned int frame = 0; frame < 8; frame++) {
			if (kern->lanes[lane][2U * frame] == bench_got[frame][lane] &&
			    kern->lanes[lane][2U * frame + 1U] == bench_got[frame][8U + lane]) {
				continue;
			}
			if (bench_count_mismatch(res)) {
				LOG_WRN("transpose lane %u frame %u", lane, frame);
			}
		}
	}
}

/*
 * The fast path's kernels against the C reference on what bench_fill() left: the branch sums of
 * the last block's frames, then post, power and the transpose on 8 of them.
 */
static void bench_check_fast(uint64_t written, struct esp_sdr_chancap_bench_result *res)
{
	bench_check_sums(written, res);
	bench_check_post(written, res);
	bench_check_power(written, res);
	bench_check_transpose(res);
}

/*
 * The decimator kernels against the C reference on what bench_fill() left in the raw ring:
 * channel 0's history and sub-block mixed, then its outputs.
 */
static void bench_check_ddc(uint64_t written, struct esp_sdr_chancap_bench_result *res)
{
	struct bank2 *bank = snk.b2;
	static int16_t ref_mi[DDC_BUF] ESP_SDR_DATA_F(SCRATCH, ref_mi, NOINIT),
		ref_mq[DDC_BUF] ESP_SDR_DATA_F(SCRATCH, ref_mq, NOINIT);
	static int16_t out[2U * SUB_PAIRS / 4U] ESP_SDR_DATA_F(SCRATCH, out, NOINIT);
	const struct chancap_ddc *ddc = &rs.ddc[0];
	struct ddc_kern *kern = &ddck[0];
	int16_t *mixed_i = bank->dmi[0], *mixed_q = bank->dmq[0];
	uint64_t pair = written - BLOCK_PAIRS;
	uint32_t window_start = (uint32_t)(pair & HO_MASK),
		 hist = (uint32_t)((pair - CHANCAP_DDC_L) & HO_MASK);
	unsigned int pmask = ddc->period - 1U, outs = SUB_PAIRS / rs.d;
	struct chancap_mix_job history_mix_job = {
		.xi = &bank->ho.raw.hi[hist],
		.xq = &bank->ho.raw.hq[hist],
		.tab = kern->mix[((uint32_t)(pair - CHANCAP_DDC_L) & pmask) >> 3],
		.n = CHANCAP_DDC_L,
		.mi = mixed_i,
		.mq = mixed_q,
	};
	struct chancap_mix_job mix_job = {
		.xi = &bank->ho.raw.hi[window_start], .xq = &bank->ho.raw.hq[window_start],
		.tab = kern->mix[((uint32_t)pair & pmask) >> 3], .n = SUB_PAIRS,
		.mi = &mixed_i[CHANCAP_DDC_L], .mq = &mixed_q[CHANCAP_DDC_L],
	};
	struct chancap_fir_job fir_job = {.mi = mixed_i,
					  .mq = mixed_q,
					  .h = kern->h,
					  .hs = kern->hs,
					  .out = out,
					  .n = outs,
					  .shift = CHANCAP_H_SHIFT,
					  .d = rs.d};

	esp_sdr_chancap_mix(&history_mix_job);
	esp_sdr_chancap_mix(&mix_job);
	chancap_ddc_mix(ddc, &bank->ho.raw.hi[hist], &bank->ho.raw.hq[hist], pair - CHANCAP_DDC_L,
			DDC_BUF, ref_mi, ref_mq);
	for (unsigned int i = 0; i < DDC_BUF; i++) {
		if (mixed_i[i] != ref_mi[i] || mixed_q[i] != ref_mq[i]) {
			if (bench_count_mismatch(res)) {
				LOG_WRN("mix pair %u: kernel %d %d, C %d %d", i, mixed_i[i],
					mixed_q[i], ref_mi[i], ref_mq[i]);
			}
		}
	}
	esp_sdr_chancap_ddc_fir(&fir_job);
	for (unsigned int j = 0; j < outs; j++) {
		int16_t out_i, out_q;

		chancap_ddc_fir(ddc, &ref_mi[rs.d * j + rs.d], &ref_mq[rs.d * j + rs.d], &out_i,
				&out_q);
		if (out[2U * j] != out_i || out[2U * j + 1U] != out_q) {
			if (bench_count_mismatch(res)) {
				LOG_WRN("fir output %u: kernel %d %d, C %d %d", j, out[2U * j],
					out[2U * j + 1U], out_i, out_q);
			}
		}
	}
}

/* Each fast kernel alone, interrupts masked: cycles per call. */
static void bench_kernels(struct esp_sdr_chancap_bench_result *res)
{
	struct bank2 *bank = snk.b2;
	static frame_t out8[8] __aligned(16) ESP_SDR_DATA_F(SCRATCH, out8, NOINIT);
	/* The last block's 64 frames, from the bench buffer as the sink computes them. */
	struct chancap_sums_job sums_job = {
		.xi = &bench_i[BENCH_H - FAST_HIST],
		.xq = &bench_q[BENCH_H - FAST_HIST],
		.hk = bank->kern.hk,
		.k = rs.pfb.k,
		.n = BLOCK_PAIRS / 8U,
		.out = bank->ho.fast.sums,
		.shift = CHANCAP_H_SHIFT,
		.stride = 16U,
	};
	struct chancap_post_job post_job = {.in = bank->ho.fast.sums, .out = out8, .n = 8U,
				      .tab = bank->kern.post[0]};
	/* The detector's call: 32 frames (the sums ring's as data). */
	struct chancap_power_job power_job = {.frames = bank->ho.fast.sums, .fine = bank->kern.fine,
				       .coarse = bank->kern.coarse, .n = DET_SAMPLES, .sf = DET_SF,
				       .sc = DET_SC};
	unsigned int key = arch_irq_lock();
	uint32_t start_cycles;

	start_cycles = esp_sdr_ccount();
	for (unsigned int i = 0; i < 4; i++) {
		esp_sdr_chancap_sums_n(&sums_job);
	}
	res->sums_cyc = (esp_sdr_ccount() - start_cycles) / (4U * 64U);
	start_cycles = esp_sdr_ccount();
	for (unsigned int i = 0; i < 64; i++) {
		esp_sdr_chancap_post_n(&post_job);
	}
	res->post_cyc = (esp_sdr_ccount() - start_cycles) / 64U;
	start_cycles = esp_sdr_ccount();
	for (unsigned int i = 0; i < 64; i++) {
		esp_sdr_chancap_power(&power_job);
	}
	res->power_cyc = (esp_sdr_ccount() - start_cycles) / 64U;
	arch_irq_unlock(key);
}
#endif

/* The ring's CPU: unpack and sink, as a run has them (the fast path's sums included). */
static void bench_ring(struct esp_sdr_chancap_bench_result *res)
{
	struct esp_sdr_ring_cfg ring_cfg = {.decim = ESP_SDR_RING_DECIM_RAW, .sink = sink};
	struct esp_sdr_ring_bench_result ring_res;

	snk.expect = ~0ULL;
	if (esp_sdr_ring_bench(&ring_cfg, 4, &ring_res) != 0) {
		return;
	}
	res->ring_x100 = ring_res.cycles_x100;
	res->ring_unpack_x100 = ring_res.stage_x100[0];
	res->ring_sink_x100 = ring_res.stage_x100[1];
	res->ring_hist_x100 = ring_res.stage_x100[3];
}

/* The channelizer over the filled hand-over ring, every sub-block, timed per kernel and channel. */
static void bench_channelizer(uint32_t pairs, struct esp_sdr_chancap_bench_result *res)
{
	uint32_t run_cycles = 0;

	rs.lb_subs = 2;
	rs.run_pair = 0;
	apply_thresholds();
	prof_kern = 0;
	prof_chan = 0;
	prof_on = true;
	for (uint32_t pair = 0; pair < pairs; pair += SUB_PAIRS) {
		unsigned int key = arch_irq_lock();
		uint32_t start_cycles = esp_sdr_ccount();

		if (!rs.running) {
			run_restart(pair);
		}
		/* The data wraps in the hand-over ring: every sub-block is a valid one. */
		run_sub((uint64_t)pair, true);
		run_cycles += esp_sdr_ccount() - start_cycles;
		arch_irq_unlock(key);
	}
	prof_on = false;
	res->block_x100 = (uint32_t)((uint64_t)run_cycles * 100U / pairs);
	res->kern_x100 = (uint32_t)((uint64_t)prof_kern * 100U / pairs);
	res->chan_x100 = (uint32_t)((uint64_t)prof_chan * 100U / pairs);
}

/* The filter bank alone on the C path. */
static void bench_pfb_c(uint32_t pairs, struct esp_sdr_chancap_bench_result *res)
{
	int16_t out_i[CHANNELS_MAX], out_q[CHANNELS_MAX];
	uint32_t start_cycles = esp_sdr_ccount();
	unsigned int frames = pairs / rs.d;

	for (unsigned int j = 0; j < frames; j++) {
		uint32_t window_start =
			(uint32_t)(((uint64_t)j * rs.d + rs.pfb.m - rs.pfb.l) & HO_MASK);

		chancap_pfb_frame(&rs.pfb, &snk.b2->ho.raw.hi[window_start],
				  &snk.b2->ho.raw.hq[window_start], out_i, out_q);
	}
	res->pfb_x100 = (uint32_t)((uint64_t)(esp_sdr_ccount() - start_cycles) * 100U / pairs);
}

#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
/* One decimator channel on the kernels, as run_sub() runs it. */
static void bench_ddc_fast(uint32_t pairs, struct esp_sdr_chancap_bench_result *res)
{
	struct ddc_kern *kern = &ddck[0];
	int16_t *mixed_i = snk.b2->dmi[0], *mixed_q = snk.b2->dmq[0];
	struct chancap_mix_job mix_job = {
		.xi = snk.b2->ho.raw.hi, .xq = snk.b2->ho.raw.hq, .tab = kern->mix[0],
		.n = SUB_PAIRS, .mi = &mixed_i[CHANCAP_DDC_L], .mq = &mixed_q[CHANCAP_DDC_L],
	};
	struct chancap_fir_job fir_job = {.mi = mixed_i,
					  .mq = mixed_q,
					  .h = kern->h,
					  .hs = kern->hs,
					  .out = snk.b2->lb.lb,
					  .n = SUB_PAIRS / rs.d,
					  .shift = CHANCAP_H_SHIFT,
					  .d = rs.d};
	uint32_t start_cycles;

	bench_check_ddc(HO_PAIRS, res);
	start_cycles = esp_sdr_ccount();
	for (uint32_t pair = 0; pair < pairs; pair += SUB_PAIRS) {
		esp_sdr_chancap_copy(mixed_i, &mixed_i[SUB_PAIRS], CHANCAP_DDC_L);
		esp_sdr_chancap_copy(mixed_q, &mixed_q[SUB_PAIRS], CHANCAP_DDC_L);
		esp_sdr_chancap_mix(&mix_job);
		esp_sdr_chancap_ddc_fir(&fir_job);
	}
	res->ddc_x100 = (uint32_t)((uint64_t)(esp_sdr_ccount() - start_cycles) * 100U / pairs);
}
#endif

/* One decimator channel as run_sub() runs it on the C path: a mix per pair, a filter per output. */
static void bench_ddc_c(uint32_t pairs, struct esp_sdr_chancap_bench_result *res)
{
	static volatile int32_t ddc_sink;
	struct chancap_ddc *ddc = &rs.ddc[0];
	int16_t *mixed_i = snk.b2->dmi[0], *mixed_q = snk.b2->dmq[0];
	int16_t out_i, out_q;
	uint32_t start_cycles = esp_sdr_ccount();

	for (uint32_t pair = 0; pair < pairs; pair += SUB_PAIRS) {
		uint32_t window_start = pair & HO_MASK;

		chancap_ddc_mix(ddc, &snk.b2->ho.raw.hi[window_start],
				&snk.b2->ho.raw.hq[window_start], pair, SUB_PAIRS,
				&mixed_i[CHANCAP_DDC_L], &mixed_q[CHANCAP_DDC_L]);
		for (unsigned int window = rs.d; window <= SUB_PAIRS; window += rs.d) {
			chancap_ddc_fir(ddc, &mixed_i[window], &mixed_q[window], &out_i, &out_q);
			/* A volatile sink, or the compiler drops the arithmetic. */
			ddc_sink += out_i + out_q;
		}
		memcpy(mixed_i, &mixed_i[SUB_PAIRS], 2U * CHANCAP_DDC_L);
		memcpy(mixed_q, &mixed_q[SUB_PAIRS], 2U * CHANCAP_DDC_L);
	}
	res->ddc_x100 = (uint32_t)((uint64_t)(esp_sdr_ccount() - start_cycles) * 100U / pairs);
}

/* The engines alone, on the C paths (and the decimator's kernels). */
static void bench_engines_alone(uint32_t pairs, struct esp_sdr_chancap_bench_result *res)
{
	if (!rs.fast && rs.engine == ENGINE_PFB) {
		bench_pfb_c(pairs, res);
		return;
	}
#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
	if (rs.ddc_fast) {
		bench_ddc_fast(pairs, res);
		return;
	}
#endif
	if (rs.engine == ENGINE_DDC) {
		bench_ddc_c(pairs, res);
	}
}

ESP_SDR_CODE(COLD, esp_sdr_chancap_bench)
int esp_sdr_chancap_bench(const struct esp_sdr_chancap_cfg *cfg, uint32_t pairs,
			  struct esp_sdr_chancap_bench_result *res)
{
	struct esp_sdr_chancap_cfg bench_cfg = *cfg;
	int ret;

	lock_init();
	ESP_SDR_MUTEX_GUARD(&lock);
	if (atomic_get(&active) != 0) {
		return -EBUSY;
	}
	if (pairs == 0U || pairs % BLOCK_PAIRS != 0U) {
		return -EINVAL;
	}
	memset(&rs, 0, sizeof(rs));
	memset(&snk, 0, sizeof(snk));
	memset(res, 0, sizeof(*res));
	bench_cfg.cb = bench_cb;
	bench_cfg.user = NULL;
	rs.cfg = bench_cfg;
	ret = plan(&bench_cfg);
	if (ret != 0) {
		return ret;
	}
	setup(&bench_cfg);
	res->fast = rs.fast;
	esp_sdr_pie_enable();
	atomic_set(&gates, GATE_CH);
	atomic_set(&thresholds, ((atomic_val_t)(uint16_t)bench_cfg.ch_threshold_db << 16) |
					(uint16_t)bench_cfg.wb_threshold_db);
	bench_ring(res);
	/* The hand-over ring full of known input, then the channelizer over it, every sub-block. */
	snk.expect = ~0ULL;
	res->sink_x100 = (uint32_t)((uint64_t)bench_fill(HO_PAIRS) * 100U / HO_PAIRS);
#if defined(CONFIG_ESP_SDR_CHANCAP_SIMD)
	if (rs.fast) {
		bench_check_fast(HO_PAIRS, res);
		bench_kernels(res);
		snk.expect = ~0ULL;
		bench_fill(HO_PAIRS);
	}
#endif
	bench_channelizer(pairs, res);
	bench_engines_alone(pairs, res);
	res->kernels_match = res->mismatches == 0U;
	if (rs.running) {
		run_stop(true);
	}
	bufs_drain_queue();
	return 0;
}
