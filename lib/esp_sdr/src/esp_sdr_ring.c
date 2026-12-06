/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Continuous receive (esp_sdr_ring.h), ported from upstream esp-sdr
 * (main/common/ring_capture.c, its S3 IQ stream; rotation scheme after
 * h0m3us3r/eSpDR capture.c), reduced to one core: ring control and filter
 * slices alternate between polls of the write index.
 *
 * The dump engine writes I/Q pairs at a ring index that advances
 * continuously (mod 16384) into whichever bank is selected. Switching the
 * bank while it runs splits the stream into gapless units, one per visit:
 *  - while the engine fills bank b, bank b + 1 gets sentinels where the next
 *    unit is predicted to start and to end;
 *  - once a unit length of pairs is in bank b, the engine moves to bank b + 1;
 *  - the finished unit's first and last pair are found by binary search in
 *    the sentinel windows, and each unit must start where the previous one
 *    ended, which proves the stream gapless.
 * The CPUs cannot read the bank the engine owns, so the filter runs on
 * finished units. A unit still unfiltered when its bank comes round again is
 * abandoned: a jump in the output index.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <esp_attr.h>
#include <soc/interrupt_core0_reg.h>
#include <soc/interrupt_core1_reg.h>
#include <soc/soc.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_arb.h>
#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_ring.h>
#include <esp_sdr/esp_sdr_xtensa.h>

#include "esp_sdr_mark.h"
#include "esp_sdr_ring_geom.h"
#include "esp_sdr_priv.h"
#include "esp_sdr_prof_priv.h"

#define DUMP_WRITE_INDEX_REG 0x60033d60U

#define RING_BANKS     3U

#define RING_LATE_CFG  CONFIG_ESP_SDR_RING_LATE_PAIRS
BUILD_ASSERT(RING_LATE_CFG == 0 || (RING_LATE_CFG >= 64 && RING_LATE_CFG <= 2000),
	     "ESP_SDR_RING_LATE_PAIRS: 0 or 64 to 2000");

/*
 * Two banks: a bank gets the next unit but one while the unit before it may
 * still be filtered, so the next unit's windows (up to two units and the
 * end window ahead) must stay clear of where the previous visit began (a
 * unit and its lateness back), mod the ring.
 */
static bool geom_two_banks(const struct geom *geometry)
{
	return 3U * geometry->thr + geometry->eg + geometry->late <= RING_PAIRS;
}

extern uint32_t __esp_sdr_bank0_start[];

#if defined(CONFIG_SMP)
#include <esp_mp_stall.h>
#include <soc/system_reg.h>

/*
 * A flash operation on the other CPU parks this one with an IPI (cache off)
 * and panics if it is not acknowledged: the run keeps interrupts masked, so
 * answer it from the poll loop. The run usually fails late afterwards.
 */
static ALWAYS_INLINE bool stall_poll(void)
{
	uint32_t reg = arch_curr_cpu()->id == 0 ? SYSTEM_CPU_INTR_FROM_CPU_2_REG
						 : SYSTEM_CPU_INTR_FROM_CPU_3_REG;

	if (REG_READ(reg) == 0U) {
		return false;
	}
	esp_mp_stall_isr(NULL);
	return true;
}
#else
static ALWAYS_INLINE bool stall_poll(void)
{
	return false;
}
#endif

static atomic_t stop_req;
static atomic_t active;
/* The idle work (esp_sdr_ring_set_idle()), and the slowest recent call of it. */
struct idle_job {
	esp_sdr_ring_idle_t fn;
	void *user;
};
static struct idle_job idle_slot[2];
static struct idle_job *idle_cur; /* read once per poll: the function and its argument are a pair */

void esp_sdr_ring_set_idle(esp_sdr_ring_idle_t idle_fn, void *user)
{
	struct idle_job *job = NULL;

	if (idle_fn != NULL) {
		job = &idle_slot[idle_cur == &idle_slot[0] ? 1 : 0];
		job->fn = idle_fn;
		job->user = user;
	}
	__atomic_store_n(&idle_cur, job, __ATOMIC_SEQ_CST);
}

static inline uint32_t *bank_ptr(unsigned int bank)
{
	return __esp_sdr_bank0_start + bank * (DUMP_BANK_SIZE / sizeof(uint32_t));
}

static inline uint32_t write_index(void)
{
	return REG_READ(DUMP_WRITE_INDEX_REG) & RING_MASK;
}

static inline void select_bank(uint32_t saved, uint32_t mask)
{
	REG_WRITE(SENSITIVE_INTERNAL_SRAM_USAGE_3_REG,
		  (saved & ~SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE_M) |
			  (mask << SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE_S));
}

/* ---- sentinel windows ---- */

/* Ring indices [start_index, start_index + count) of a bank, wrapping; 128-bit stores (eSpDR). */
ESP_SDR_HOT(PACED_CHUNK, fill_sentinels)
static void fill_sentinels(unsigned int bank, unsigned int start_index, unsigned int count)
{
	start_index &= RING_MASK;
	while (count != 0U) {
		unsigned int run_pairs = MIN(RING_PAIRS - start_index, count);
		uint32_t *cursor = bank_ptr(bank) + start_index;
		unsigned int head = MIN((-start_index) & 3U, run_pairs);
		unsigned int vectors;

		for (unsigned int i = 0; i < head; i++) {
			*cursor++ = ESP_SDR_MARK;
		}
		vectors = (run_pairs - head) / 4U;
		if (vectors != 0U) {
			uint32_t mark = ESP_SDR_MARK;

			__asm__ volatile("ee.movi.32.q q6, %[v], 0\n"
					 "ee.movi.32.q q6, %[v], 1\n"
					 "ee.movi.32.q q6, %[v], 2\n"
					 "ee.movi.32.q q6, %[v], 3\n"
					 "loopnez %[n], 1f\n"
					 "ee.vst.128.ip q6, %[p], 16\n"
					 "1:"
					 : [p] "+a"(cursor)
					 : [v] "a"(mark), [n] "a"(vectors)
					 : "memory");
		}
		for (unsigned int i = head + vectors * 4U; i < run_pairs; i++) {
			*cursor++ = ESP_SDR_MARK;
		}
		count -= run_pairs;
		start_index = 0;
	}
	__asm__ volatile("memw" ::: "memory");
}

/* First written pair in [origin, origin + guard): sentinels up to the unit start. */
ESP_SDR_HOT(PACED_CHUNK, find_first)
static uint32_t find_first(unsigned int bank, unsigned int origin, unsigned int guard)
{
	return esp_sdr_mark_first(bank_ptr(bank), RING_MASK, origin, guard);
}

/* One past the last written pair in [origin, origin + guard), from the last index seen. */
ESP_SDR_HOT(PACED_CHUNK, find_end)
static uint32_t find_end(unsigned int bank, unsigned int origin, unsigned int last_index,
			     unsigned int guard)
{
	return esp_sdr_mark_end(bank_ptr(bank), RING_MASK, origin, last_index, guard);
}

/*
 * ---- two-stage decimating FIR (split I/Q arrays, vector unit) ----
 *
 * D = 8 x (D / 8), D >= 32: every window starts on a multiple of 8 samples,
 * 16-byte aligned. Stage 1: 32 taps, an 8-sample boxcar squared (double
 * zeros on every multiple of fs/8, the bands that alias onto 0 Hz) convolved
 * with an 18-tap Kaiser low pass. Stage 2: 18 D / 8 taps, rounded up to 16 (at most 256),
 * Kaiser beta 5.65 (~60 dB), pass band 0.4 and stop band 0.6 of the output
 * rate. Each stage keeps L samples of history, so the output is continuous
 * across slices and units. Scale: ring << 6, stage 1 x 16, stage 2 x 32.
 *
 * Upstream's lanes take the low field of a word as I. Receive words carry Q
 * there, so the filter works on j conj(z); swapping the outputs undoes it,
 * and its +fs/4 rotation becomes a -fs/4 one.
 */
struct fir_job {
	const int16_t *xi, *xq, *h;
	uint32_t groups, nout, step, shift;
	int16_t *oi, *oq;
	/* esp_sdr_ring_dot() only: every other output's taps and the step after it. */
	const int16_t *h2;
	uint32_t step2;
};

void esp_sdr_ring_unpack_iq10(const uint32_t *src, int16_t *di, int16_t *dq, unsigned int groups8);
void esp_sdr_ring_fir_split(const struct fir_job *job);
void esp_sdr_ring_fir8_l32(const struct fir_job *job);
void esp_sdr_ring_rot_fs4(int16_t *wi, int16_t *wq, unsigned int groups8, const int16_t *masks);
/* Sums of 4 lanes, 8 outputs a group of 32 (ESP_SDR_RING_DECIM_BOX4). */
void esp_sdr_ring_sum4(const int16_t *x, int16_t *out, unsigned int groups32, const int16_t *ones);
/* esp_sdr_ring_fir_split with the data loads fused, for an even number of tap groups. */
void esp_sdr_ring_dot(const struct fir_job *job);

#define FS1_L   32U
#define FS2_LMAX 256U
/* Two windows, a chunk, and room for the dot product's look-ahead load. */
#define FS_CAP(l, in) (2U * (l) + (in) + 16U)
#define FS1_CAP FS_CAP(FS1_L, FIR_CHUNK)
#define FS2_CAP FS_CAP(FS2_LMAX, FIR_CHUNK / 8U)
#define OUT_MAX 80U

struct fstage {
	/* Decimation, taps, samples in wi/wq, accumulator shift. */
	uint32_t d, l, n, shift;
	/*
	 * Tap sets, and the samples between their phases: the vector loads need windows on
	 * multiples of 8 samples, and windows d apart start on multiples of g = gcd(d, 8). Set p
	 * is the filter shifted by p g taps, for a window read from p g samples before its start.
	 */
	uint32_t phases, g;
	/* Input index of wi[0]; last input index of the next output. */
	uint64_t base, next_end;
	int16_t *h, *wi, *wq;
};

BUILD_ASSERT(IS_ENABLED(CONFIG_ESP_SDR_RING_FIR) || IS_ENABLED(CONFIG_ESP_SDR_RING_RAW) ||
	     IS_ENABLED(CONFIG_ESP_SDR_RING_BOX4), "ring: no decimation mode enabled");

/* Internal RAM for the vector loads: the high region above the capture bank. */
static int16_t fs1_wi[FS1_CAP] __aligned(16) ESP_SDR_DATA_F(STATE, fs1_wi, NOINIT);
static int16_t fs1_wq[FS1_CAP] __aligned(16) ESP_SDR_DATA_F(STATE, fs1_wq, NOINIT);
#if defined(CONFIG_ESP_SDR_RING_FIR) || defined(CONFIG_ESP_SDR_RING_BOX4)
/* The decimated output of a chunk (the raw path hands the window itself to the sink). */
static int16_t out_i[OUT_MAX] __aligned(16) ESP_SDR_DATA_F(SCRATCH, out_i, NOINIT);
static int16_t out_q[OUT_MAX] __aligned(16) ESP_SDR_DATA_F(SCRATCH, out_q, NOINIT);
#endif
#if defined(CONFIG_ESP_SDR_RING_FIR)
static int16_t fs1_h[FS1_L] __aligned(16) ESP_SDR_DATA_F(STATE, fs1_h, NOINIT);
static int16_t fs2_h[FS2_LMAX] __aligned(16) ESP_SDR_DATA_F(STATE, fs2_h, NOINIT);
static int16_t fs2_wi[FS2_CAP] __aligned(16) ESP_SDR_DATA_F(STATE, fs2_wi, NOINIT);
static int16_t fs2_wq[FS2_CAP] __aligned(16) ESP_SDR_DATA_F(STATE, fs2_wq, NOINIT);

static struct fstage fs1 = {.h = fs1_h, .wi = fs1_wi, .wq = fs1_wq};
static struct fstage fs2 = {.h = fs2_h, .wi = fs2_wi, .wq = fs2_wq};
#elif defined(CONFIG_ESP_SDR_RING_RAW)
/* Stage 1's window only, as the raw path's chunk buffer (box4 uses the arrays directly). */
static struct fstage fs1 = {.wi = fs1_wi, .wq = fs1_wq};
#endif
static bool fir_rot;
static const int16_t rot_masks[24] __aligned(16) ESP_SDR_DATA(TABLE, rot_masks) = {
	1, 0, -1, 0, 1, 0, -1, 0, 0, -1, 0, 1, 0, -1, 0, 1, 0, 1, 0, -1, 0, 1, 0, -1,
};

#if defined(CONFIG_ESP_SDR_RING_FIR)
static float kaiser_tap(uint32_t i, uint32_t tap_count, float cutoff)
{
	float centered = (float)i - 0.5f * (float)(tap_count - 1U);
	float sinc_arg = 2.0f * cutoff * centered;
	float sinc = esp_sdr_sincf(sinc_arg);
	float ratio = 2.0f * centered / (float)(tap_count - 1U);

	return 2.0f * cutoff * sinc * esp_sdr_bessel_i0f(5.65f * sqrtf(fmaxf(0.0f, 1.0f - ratio * ratio))) /
	       esp_sdr_bessel_i0f(5.65f);
}

static void fstage_init(struct fstage *stage, uint32_t decimation, uint32_t tap_count, uint32_t shift)
{
	float cutoff = 0.5f / (float)decimation, sum = 0.0f;
	float taps_f[FS2_LMAX];
	/* gcd(decimation, 8): the lowest set bit of decimation, at most 8. */
	const uint32_t gcd_samples = MIN(decimation & (~decimation + 1U), 8U), phases = 8U / gcd_samples;
	/* The filter's own taps: room for the last set's shift within tap_count. */
	const uint32_t own_taps = tap_count - (phases - 1U) * gcd_samples;

	/* Two sets at most (d 8 q + 4, esp_sdr_ring_dot()'s alternation), with an even group count. */
	__ASSERT_NO_MSG(phases <= 2U && phases * tap_count <= FS2_LMAX && (phases == 1U || tap_count % 16U == 0U));
	stage->d = decimation;
	stage->l = tap_count;
	stage->shift = shift;
	stage->phases = phases;
	stage->g = gcd_samples;
	if (decimation == 8U && tap_count == FS1_L) {
		float kaiser_taps[18];

		for (uint32_t i = 0; i < 18U; i++) {
			kaiser_taps[i] = kaiser_tap(i, 18U, cutoff);
		}
		for (uint32_t i = 0; i < tap_count; i++) {
			taps_f[i] = 0.0f;
		}
		for (uint32_t tri_index = 0; tri_index < 15U; tri_index++) {
			float tri = (float)(tri_index < 8U ? tri_index + 1U : 15U - tri_index);

			for (uint32_t i = 0; i < 18U; i++) {
				taps_f[tri_index + i] += tri * kaiser_taps[i];
			}
		}
	} else {
		for (uint32_t i = 0; i < own_taps; i++) {
			taps_f[i] = kaiser_tap(i, own_taps, cutoff);
		}
	}
	for (uint32_t i = 0; i < own_taps; i++) {
		sum += taps_f[i];
	}
	for (uint32_t phase = 0; phase < phases; phase++) {
		for (uint32_t i = 0; i < tap_count; i++) {
			const bool inside = i >= phase * gcd_samples && i < phase * gcd_samples + own_taps;

			stage->h[phase * tap_count + i] = inside ? (int16_t)roundf(32768.0f * taps_f[i - phase * gcd_samples] / sum) : 0;
		}
	}
}

static void fstage_reset(struct fstage *stage, uint64_t start)
{
	memset(stage->wi, 0, 2U * stage->l);
	memset(stage->wq, 0, 2U * stage->l);
	stage->n = stage->l;
	stage->base = start - stage->l;
	stage->next_end = start + stage->d - 1U;
}

/*
 * out_count outputs from windows off, off + d, ... for d = 8 q + 4 (D 32: d 4), whose starts alternate
 * between the 16-byte grid and 4 samples past it. The vector loads take the aligned address below
 * any other (every other output was the one before it again), so those windows are read from 4
 * samples before their start with tap set 1, the filter shifted by 4 taps: the kernel alternates
 * the sets, the aligned start moving 16 q bytes after a set 0 output and 16 (q + 1) after a set 1.
 */
ESP_SDR_HOT(PACED_SAMPLE, fstage_two)
static void fstage_two(const struct fstage *stage, uint32_t off, uint32_t out_count, int16_t *dst_i,
			   int16_t *dst_q)
{
	const uint32_t quot8 = stage->d / 8U, phase_offset = off & 7U;
	const int16_t *taps_set0 = stage->h, *taps_set1 = stage->h + stage->l;
	const uint32_t step_set0 = 16U * quot8, step_set1 = 16U * (quot8 + 1U);
	const struct fir_job job = {stage->wi + (off - phase_offset), stage->wq + (off - phase_offset), phase_offset == 0U ? taps_set0 : taps_set1,
				  stage->l / 8U, out_count, phase_offset == 0U ? step_set0 : step_set1, stage->shift, dst_i, dst_q,
				  phase_offset == 0U ? taps_set1 : taps_set0, phase_offset == 0U ? step_set1 : step_set0};

	esp_sdr_ring_dot(&job);
}

/* All complete outputs to dst_i/dst_q; returns their count; drops consumed history. */
ESP_SDR_HOT(PACED_SAMPLE, fstage_run)
static uint32_t fstage_run(struct fstage *stage, int16_t *dst_i, int16_t *dst_q)
{
	uint32_t out_count = 0, keep;

	if (stage->next_end < stage->base + stage->n) {
		uint32_t off;
		struct fir_job job;

		out_count = (uint32_t)(stage->base + stage->n - 1U - stage->next_end) / stage->d + 1U;
		off = (uint32_t)(stage->next_end + 1U - stage->l - stage->base);
		if (stage->phases == 1U) {
			job = (struct fir_job){stage->wi + off, stage->wq + off, stage->h, stage->l / 8U, out_count,
					     2U * stage->d, stage->shift, dst_i, dst_q, stage->h, 2U * stage->d};
			if (stage->d == 8U && stage->l == FS1_L) {
				esp_sdr_ring_fir8_l32(&job);
			} else if ((job.groups & 1U) == 0U) {
				esp_sdr_ring_dot(&job);
			} else {
				esp_sdr_ring_fir_split(&job);
			}
		} else {
			fstage_two(stage, off, out_count, dst_i, dst_q);
		}
		stage->next_end += (uint64_t)out_count * stage->d;
	}
	/*
	 * Drop consumed samples only when the rest (< L) does not overlap them,
	 * so a plain memcpy does. Without a drop n stays below 2 L.
	 */
	keep = (uint32_t)(stage->next_end + 1U - stage->l - stage->base);
	if (keep != 0U && keep >= stage->n - keep) {
		memcpy(stage->wi, stage->wi + keep, 2U * (stage->n - keep));
		memcpy(stage->wq, stage->wq + keep, 2U * (stage->n - keep));
		stage->base += keep;
		stage->n -= keep;
	}
	return out_count;
}
#endif /* CONFIG_ESP_SDR_RING_FIR */

#if defined(CONFIG_ESP_SDR_RING_FIR) || defined(CONFIG_ESP_SDR_RING_RAW)
/* One ring word into stage 1 (the unaligned head and tail of a chunk). */
ESP_SDR_HOT(PACED_SAMPLE, fir_scalar)
static void fir_scalar(uint32_t word)
{
	int16_t i = (int16_t)(((int32_t)(word << 22) >> 22) * 64);
	int16_t q = (int16_t)(((int32_t)(word << 12) >> 22) * 64);

	if (fir_rot) {
		/* z j^n */
		switch ((uint32_t)(fs1.base + fs1.n) & 3U) {
		case 1: {
			int16_t saved_i = i;

			i = (int16_t)-q;
			q = saved_i;
			break;
		}
		case 2:
			i = (int16_t)-i;
			q = (int16_t)-q;
			break;
		case 3: {
			int16_t saved_i = i;

			i = q;
			q = (int16_t)-saved_i;
			break;
		}
		default:
			break;
		}
	}
	fs1.wi[fs1.n] = i;
	fs1.wq[fs1.n] = q;
	fs1.n++;
}

/* A chunk of ring pairs into stage 1: scalar up to a group of 8, vector groups, scalar tail. */
static ALWAYS_INLINE void stage1_load(const uint32_t *bank_words, uint32_t start, uint32_t take)
{
	uint32_t done = 0, groups;

	while ((fs1.n & 7U) != 0U && done < take) {
		fir_scalar(bank_words[start + done++]);
	}
	/* The unpack reads 16 bytes ahead: never past the bank's end. */
	groups = (take - done) / 8U;
	if (start + done + 8U * groups + 4U > RING_PAIRS) {
		groups = groups != 0U ? groups - 1U : 0U;
	}
	if (groups != 0U) {
		esp_sdr_ring_unpack_iq10(bank_words + start + done, fs1.wi + fs1.n, fs1.wq + fs1.n,
					 groups);
		if (fir_rot) {
			esp_sdr_ring_rot_fs4(fs1.wi + fs1.n, fs1.wq + fs1.n, groups, rot_masks);
		}
		fs1.n += 8U * groups;
		done += 8U * groups;
	}
	while (done < take) {
		fir_scalar(bank_words[start + done++]);
	}
}
#endif

/* Run state, reset by esp_sdr_ring_run(). */
struct unit {
	uint32_t bank, first, count, pos;
	/* Ring pair index of the unit's first pair. */
	uint64_t index;
	bool started;
};

static struct {
	const struct esp_sdr_ring_cfg *cfg;
	struct esp_sdr_ring_stats *st;
	uint32_t log2d;
	/* Pair index the filter continues from (~0: none, realign). */
	uint64_t next_pair;
	/* Output index of the next sample. */
	uint64_t out_index;
	/* Finished units waiting for the filter, oldest first. */
	struct unit q[RING_BANKS - 1U];
	unsigned int q_len;
	/*
	 * The slowest recent filter slice (cycles): a slower one raises it at once, and it gives
	 * up 1/16 every default unit length of input (768 us at 16 MS/s, decay_pairs counts), at
	 * the same pace whatever the unit length. As the slowest of the whole run, one slice slowed
	 * by the other CPU's PSRAM traffic at the start (the S3's display drawing) kept the filter
	 * from slices it had time for, and with about 10 % to spare it then dropped part of every
	 * unit for good.
	 */
	uint32_t slice_cost, decay_pairs, idle_cost;
	uint64_t fir_cycles, fir_pairs;
	/* The interrupt key of the run, for the windows in irq_window(). */
	unsigned int irq_key;
	struct geom g;
	/* Banks in the rotation; burst_ok: the spare bank is for bursts. */
	unsigned int nbanks;
	bool burst_ok;
	/* Slowest waveform slice seen. */
	uint32_t gen_cost;
} rs ESP_SDR_DATA_F(STATE, rs, NOINIT); /* cleared at each run or bench start */

/*
 * The run's position for other CPUs (esp_sdr_ring_now()): pair index @c index
 * sits at ring position @c pos, renewed once per unit (the write index wraps
 * after 16384 pairs). @c seq is odd while it changes, and 0 outside a run
 * and before unit 0 is located.
 */
static struct {
	atomic_t seq;
	uint64_t index;
	uint32_t pos;
} now_ref;

static void now_publish(uint64_t index, uint32_t pos)
{
	atomic_val_t q = atomic_get(&now_ref.seq);

	atomic_set(&now_ref.seq, q + 1);
	now_ref.index = index;
	now_ref.pos = pos;
	atomic_set(&now_ref.seq, q + 2);
}

bool esp_sdr_ring_now(uint64_t *pair)
{
	for (int tries = 0; tries < 8; tries++) {
		atomic_val_t q = atomic_get(&now_ref.seq);
		uint64_t index = now_ref.index;
		uint32_t pos = now_ref.pos;
		uint32_t write_pos = write_index();

		if (q == 0) {
			return false;
		}
		if ((q & 1) == 0 && atomic_get(&now_ref.seq) == q) {
			*pair = index + ((write_pos - pos) & RING_MASK);
			return true;
		}
	}
	return false;
}

/*
 * Interrupts pending on this CPU run in a short window between polls. The
 * kernel timer arms the comparator of whichever CPU sets the next timeout:
 * if that is this one, masking it for the run would stall every timeout in
 * the system (the other CPU idles with its comparator a counter wrap away).
 * IPIs get through the same way. From a cooperative thread nothing preempts
 * the run at the end of an interrupt.
 */
static ALWAYS_INLINE bool irq_window(uint32_t *lines)
{
	uint32_t pend, enabled;

	__asm__ volatile("rsr.interrupt %0" : "=r"(pend));
	__asm__ volatile("rsr.intenable %0" : "=r"(enabled));
	if ((pend & enabled) == 0U) {
		return false;
	}
	*lines = pend & enabled;
	arch_irq_unlock(rs.irq_key);
	(void)arch_irq_lock();
	return true;
}

/*
 * The Wi-Fi MAC interrupt (CPU line 0, reserved for it by the HAL) fires for
 * any packet the receiver decodes, hundreds of times a second on busy air,
 * and its handler is far too long for the ring's windows: units were
 * abandoned until the run failed. The line stays disabled on this CPU for
 * the run and the interrupt is served when it ends, as before the windows
 * existed (the MAC does not need serving while the ring owns the radio).
 *
 * Only on the CPU the matrix routes the MAC source to that line: another
 * CPU's line 0 may be something else. With the driver's interrupt on core 0
 * (apps/multiapp) the ring's CPU 1 has the scheduler's cross-CPU interrupt on
 * line 0, and the other CPU waits for it with interrupts off (flash
 * operations, scheduling): holding it hung the chip (2026-11-24). An unrouted
 * MAC source reads the matrix default (16), so a boot without Wi-Fi holds
 * nothing.
 */
static bool wmac_was_enabled;

static ALWAYS_INLINE uint32_t wmac_line_mask(void)
{
	uint32_t map = arch_curr_cpu()->id == 0 ? REG_READ(INTERRUPT_CORE0_MAC_INTR_MAP_REG)
						: REG_READ(INTERRUPT_CORE1_MAC_INTR_MAP_REG);

	return (map & INTERRUPT_CORE0_MAC_INTR_MAP) == ETS_WMAC_INUM ? BIT(ETS_WMAC_INUM) : 0U;
}

static ALWAYS_INLINE void wmac_irq_hold(void)
{
	uint32_t enabled, line = wmac_line_mask();

	__asm__ volatile("rsr.intenable %0" : "=r"(enabled));
	wmac_was_enabled = (enabled & line) != 0U;
	enabled &= ~line;
	__asm__ volatile("wsr.intenable %0\n\trsync" : : "r"(enabled) : "memory");
}

static ALWAYS_INLINE void wmac_irq_release(void)
{
	uint32_t enabled;

	/* Only our bit: a window's handler may have changed others. */
	__asm__ volatile("rsr.intenable %0" : "=r"(enabled));
	if (wmac_was_enabled) {
		enabled |= BIT(ETS_WMAC_INUM);
	}
	__asm__ volatile("wsr.intenable %0\n\trsync" : : "r"(enabled) : "memory");
}

bool esp_sdr_ring_wmac_hold(void)
{
	unsigned int key = arch_irq_lock();
	uint32_t enabled, line = wmac_line_mask();
	bool was;

	__asm__ volatile("rsr.intenable %0" : "=r"(enabled));
	was = (enabled & line) != 0U;
	enabled &= ~line;
	__asm__ volatile("wsr.intenable %0\n\trsync" : : "r"(enabled) : "memory");
	arch_irq_unlock(key);
	return was;
}

void esp_sdr_ring_wmac_release(bool was_enabled)
{
	unsigned int key = arch_irq_lock();
	uint32_t enabled;

	if (was_enabled) {
		__asm__ volatile("rsr.intenable %0" : "=r"(enabled));
		enabled |= BIT(ETS_WMAC_INUM);
		__asm__ volatile("wsr.intenable %0\n\trsync" : : "r"(enabled) : "memory");
	}
	arch_irq_unlock(key);
}

/* Per-stage cycles for esp_sdr_ring_bench(): unpack, stage 1, stage 2, sink. */
static bool prof;
static uint32_t prof_cyc[4];
#define PROF(k, t) do { if (prof) { uint32_t t1_ = esp_sdr_ccount(); prof_cyc[k] += t1_ - (t); (t) = t1_; } } while (0)

/* A run of outputs to the sink: the profiler samples just before the call. */
static ALWAYS_INLINE void sink_emit(const int16_t *dst_i, const int16_t *dst_q, uint32_t count)
{
	cpu_prof_tick();
	rs.cfg->sink(rs.cfg->user, dst_i, dst_q, count, rs.out_index);
	rs.out_index += count;
	rs.st->samples += count;
}

#if defined(CONFIG_ESP_SDR_RING_BOX4)
/* Boxcar-of-4 state (ESP_SDR_RING_DECIM_BOX4): partial sums and the pair phase. */
static struct {
	int32_t ai, aq;
	uint32_t ph;
} b4;

static inline void b4_reset(void)
{
	b4.ai = 0;
	b4.aq = 0;
	b4.ph = 0;
}

/*
 * ESP_SDR_RING_DECIM_BOX4: the -fs/4 mix as swaps and signs ((-j)^n, n the
 * pair index, so phase 0 sits on the decimation grid), summed over 4 pairs:
 * the lanes split by index mod 4 with PIE's unzip and added as vectors
 * (esp_sdr_ring_sum4). Summed lane by lane it cost about 14 cycles per pair,
 * over the budget at 16 MS/s once a sink runs too; cfg->subsample takes only
 * the phase-0 pairs for about 1 cycle.
 */
static const int16_t sum4_ones[8] __aligned(16) ESP_SDR_DATA(TABLE, sum4_ones) = {
	1, 1, 1, 1, 1, 1, 1, 1};

/*
 * Phase-0 pairs only: there the -fs/4 mix is 1. Same full scale as
 * the sums. Locals throughout: the build does not assume strict
 * aliasing, so every store would reload the run state.
 */
static ALWAYS_INLINE void box4_feed_subsampled(const uint32_t *words, uint32_t pair_count)
{
	const esp_sdr_ring_sink_t sink = rs.cfg->sink;
	void *const user = rs.cfg->user;
	uint32_t skip = (4U - b4.ph) & 3U, remaining;
	uint64_t out_pos = rs.out_index;

	if (skip >= pair_count) {
		b4.ph = (b4.ph + pair_count) & 3U;
		return;
	}
	words += skip;
	pair_count -= skip;
	/* Pairs 0, 4, 8, ... of those left; the next one is pair_count & 3 past the last. */
	remaining = (pair_count + 3U) / 4U;
	b4.ph = pair_count & 3U;
	while (remaining != 0U) {
		uint32_t chunk = MIN(remaining, OUT_MAX);
		int16_t *dst_i = out_i, *dst_q = out_q;

		for (uint32_t k = 0; k < chunk; k++) {
			uint32_t word = words[4U * k];

			dst_i[k] = (int16_t)(((int32_t)(word << 12) >> 22) * 16);
			dst_q[k] = (int16_t)(((int32_t)(word << 22) >> 22) * 16);
		}
		cpu_prof_tick();
		sink(user, out_i, out_q, chunk, out_pos);
		out_pos += chunk;
		words += 4U * chunk;
		remaining -= chunk;
	}
	rs.st->samples += out_pos - rs.out_index;
	rs.out_index = out_pos;
}

/*
 * 8 outputs a vector where they start a vector of out_i: the rest, and a
 * start off that grid, lane by lane. Advances the lane k and the queue.
 */
static ALWAYS_INLINE void box4_sum_step(uint32_t lane_count, uint32_t *k, uint32_t *queued)
{
	uint32_t blocks = MIN(lane_count - *k, OUT_MAX - *queued) / 8U;

	if ((*k & 7U) == 0U && (*queued & 7U) == 0U && blocks != 0U) {
		esp_sdr_ring_sum4(&fs1_wq[4U * *k], &out_i[*queued], blocks, sum4_ones);
		esp_sdr_ring_sum4(&fs1_wi[4U * *k], &out_q[*queued], blocks, sum4_ones);
		*k += 8U * blocks;
		*queued += 8U * blocks;
	} else {
		const int16_t *lanes_i = &fs1_wi[4U * *k], *lanes_q = &fs1_wq[4U * *k];
		/* Lanes hold value << 6; the output scale is 4 x the sum. */
		int32_t sum_i = lanes_q[0] + lanes_q[1] + lanes_q[2] + lanes_q[3];
		int32_t sum_q = lanes_i[0] + lanes_i[1] + lanes_i[2] + lanes_i[3];

		out_i[*queued] = (int16_t)(sum_i >> 4);
		out_q[*queued] = (int16_t)(sum_q >> 4);
		(*k)++;
		(*queued)++;
	}
}

/*
 * Vector unpack and rotation (the FIR path's kernels, lanes
 * swapped: lane i carries Q), then sums of 4 lanes. On the
 * decimation grid only, so lane 0 is pair phase 0.
 */
static ALWAYS_INLINE void box4_feed_groups(const uint32_t *words, uint32_t groups,
					   uint32_t *queued)
{
	uint32_t stamp_cycles = prof ? esp_sdr_ccount() : 0U;

	esp_sdr_ring_unpack_iq10(words, fs1_wi, fs1_wq, groups);
	if (fir_rot) {
		esp_sdr_ring_rot_fs4(fs1_wi, fs1_wq, groups, rot_masks);
	}
	PROF(0, stamp_cycles);
	/* Outputs left from the pair-by-pair path: out to the sink, back on the grid. */
	if ((*queued & 7U) != 0U && groups >= 4U) {
		sink_emit(out_i, out_q, *queued);
		*queued = 0;
	}
	for (uint32_t k = 0; k < 2U * groups;) {
		box4_sum_step(2U * groups, &k, queued);
		if (*queued == OUT_MAX) {
			sink_emit(out_i, out_q, *queued);
			*queued = 0;
		}
	}
	PROF(1, stamp_cycles);
}

/* Up to 4 pairs into the partial sums: all at once at phase 0, else one by one. */
static ALWAYS_INLINE void box4_accumulate(const uint32_t **words, uint32_t *pair_count)
{
	if (b4.ph == 0U && *pair_count >= 4U) {
		const uint32_t *quad = *words;
		int32_t i_pair0 = esp_sdr_rx_i(quad[0]), q_pair0 = esp_sdr_rx_q(quad[0]);
		int32_t i_pair1 = esp_sdr_rx_i(quad[1]), q_pair1 = esp_sdr_rx_q(quad[1]);
		int32_t i_pair2 = esp_sdr_rx_i(quad[2]), q_pair2 = esp_sdr_rx_q(quad[2]);
		int32_t i_pair3 = esp_sdr_rx_i(quad[3]), q_pair3 = esp_sdr_rx_q(quad[3]);

		if (fir_rot) {
			/* (-j)^n: 1, -j, -1, j */
			b4.ai = i_pair0 + q_pair1 - i_pair2 - q_pair3;
			b4.aq = q_pair0 - i_pair1 - q_pair2 + i_pair3;
		} else {
			b4.ai = i_pair0 + i_pair1 + i_pair2 + i_pair3;
			b4.aq = q_pair0 + q_pair1 + q_pair2 + q_pair3;
		}
		*words += 4;
		*pair_count -= 4U;
		b4.ph = 4U;
		return;
	}
	int32_t i = esp_sdr_rx_i(**words), q = esp_sdr_rx_q(**words);

	if (!fir_rot || b4.ph == 0U) {
		b4.ai += i;
		b4.aq += q;
	} else if (b4.ph == 1U) {
		b4.ai += q;
		b4.aq -= i;
	} else if (b4.ph == 2U) {
		b4.ai -= i;
		b4.aq -= q;
	} else {
		b4.ai -= q;
		b4.aq += i;
	}
	(*words)++;
	(*pair_count)--;
	b4.ph++;
}

/* A finished sum of 4 becomes an output; a full queue goes to the sink. */
static ALWAYS_INLINE void box4_close_output(uint32_t *queued)
{
	if (b4.ph != 4U) {
		return;
	}
	/* 4 x 10 bit to +-8192 (ESP_SDR_RING_BOX4_FULL_SCALE). */
	out_i[*queued] = (int16_t)(b4.ai * 4);
	out_q[*queued] = (int16_t)(b4.aq * 4);
	b4_reset();
	if (++*queued == OUT_MAX) {
		sink_emit(out_i, out_q, *queued);
		*queued = 0;
	}
}

ESP_SDR_HOT(PACED_SAMPLE, box4_feed)
static void box4_feed(const uint32_t *bank_words, uint32_t start, uint32_t pair_count)
{
	const uint32_t *words = bank_words + start;
	uint32_t queued = 0;

	if (rs.cfg->subsample) {
		box4_feed_subsampled(words, pair_count);
		return;
	}

	while (pair_count != 0U) {
		uint32_t groups = MIN(pair_count, FIR_CHUNK) / 8U;

		/* The unpack reads 16 bytes ahead: never past the bank's end. */
		if (groups != 0U && (uint32_t)(words - bank_words) + 8U * groups + 4U > RING_PAIRS) {
			groups--;
		}
		if (b4.ph == 0U && groups != 0U) {
			box4_feed_groups(words, groups, &queued);
			words += 8U * groups;
			pair_count -= 8U * groups;
			continue;
		}
		box4_accumulate(&words, &pair_count);
		box4_close_output(&queued);
	}
	if (queued != 0U) {
		sink_emit(out_i, out_q, queued);
	}
}
#endif /* CONFIG_ESP_SDR_RING_BOX4 */

#if defined(CONFIG_ESP_SDR_RING_RAW)
/* The history in front of the sink's pairs, in raw_hist; at most ESP_SDR_RING_RAW_HISTORY. */
static uint32_t raw_hist;
/* History, a remainder below 8, a chunk, raw_move()'s rounding: stage 1's window holds it all. */
BUILD_ASSERT(ESP_SDR_RING_RAW_HISTORY + 8U + FIR_CHUNK <= FS1_CAP, "ring: raw window too small");

/*
 * count_i16 int16 forward, dst below src (they may overlap), both 4-byte aligned; reads and writes up to
 * the next 4-byte boundary. Not memmove(): that is the ROM's, at about 12 cycles a byte, 6 per
 * pair here.
 */
ESP_SDR_HOT(PACED_SAMPLE, raw_move)
static inline void raw_move(int16_t *dst, const int16_t *src, uint32_t count_i16)
{
	uint32_t *dst_words = (uint32_t *)dst;
	const uint32_t *src_words = (const uint32_t *)src;

	for (uint32_t k = (count_i16 + 1U) / 2U; k != 0U; k--) {
		*dst_words++ = *src_words++;
		/* Keeps the compiler from making the loop a memmove() call. */
		__asm__ volatile("" ::: "memory");
	}
}

/* Stage 1's window as the chunk buffer; wi[0] stays 8-aligned to the pair index for the mix. */
static void raw_reset(uint64_t start)
{
	fs1.n = 0;
	fs1.base = start;
	raw_hist = 0;
}

/*
 * pair_count contiguous ring pairs from position start (no wrap), unpacked, to the sink in whole groups of 8;
 * the rest (fewer than 8) waits in the window for the next chunk. The last
 * ESP_SDR_RING_RAW_HISTORY pairs stay in front of the next chunk, for a sink that filters in
 * place.
 */
ESP_SDR_HOT(PACED_SAMPLE, raw_feed)
static void raw_feed(const uint32_t *bank_words, uint32_t start, uint32_t pair_count)
{
	while (pair_count != 0U) {
		uint32_t take = MIN(pair_count, FIR_CHUNK), ready;
		uint32_t stamp_cycles = prof ? esp_sdr_ccount() : 0U;

		stage1_load(bank_words, start, take);
		PROF(0, stamp_cycles);
		ready = (fs1.n - raw_hist) & ~7U;
		if (ready != 0U) {
			/* Keep the history (a multiple of 8, so wi stays aligned) and the remainder. */
			uint32_t keep = MIN(raw_hist + ready, ESP_SDR_RING_RAW_HISTORY);
			uint32_t drop = raw_hist + ready - keep;

			/* Lanes swapped as in the FIR path: wq holds I. */
			cpu_prof_tick();
			rs.cfg->sink(rs.cfg->user, fs1.wq + raw_hist, fs1.wi + raw_hist, ready,
				     rs.out_index);
			/* Stage 1's slot (unused in raw mode): the sink alone, the history after. */
			PROF(1, stamp_cycles);
			rs.out_index += ready;
			rs.st->samples += ready;
			raw_move(fs1.wi, fs1.wi + drop, fs1.n - drop);
			raw_move(fs1.wq, fs1.wq + drop, fs1.n - drop);
			fs1.base += drop;
			fs1.n -= drop;
			raw_hist = keep;
		}
		PROF(3, stamp_cycles);
		start += take;
		pair_count -= take;
	}
}
#endif /* CONFIG_ESP_SDR_RING_RAW */

/* pair_count contiguous ring pairs from position start (no wrap) through both stages. */
ESP_SDR_HOT(PACED_SAMPLE, fir_feed)
static void fir_feed(const uint32_t *bank_words, uint32_t start, uint32_t pair_count)
{
#if defined(CONFIG_ESP_SDR_RING_RAW)
	if (rs.log2d == 0U) {
		raw_feed(bank_words, start, pair_count);
		return;
	}
#endif
#if defined(CONFIG_ESP_SDR_RING_BOX4)
	if (rs.log2d == 2U) {
		box4_feed(bank_words, start, pair_count);
		return;
	}
#endif
#if defined(CONFIG_ESP_SDR_RING_FIR)
	while (pair_count != 0U) {
		uint32_t take = MIN(pair_count, FIR_CHUNK), out_count;
		uint32_t stamp_cycles = prof ? esp_sdr_ccount() : 0U;

		stage1_load(bank_words, start, take);
		PROF(0, stamp_cycles);
		fs2.n += fstage_run(&fs1, fs2.wi + fs2.n, fs2.wq + fs2.n);
		PROF(1, stamp_cycles);
		out_count = fstage_run(&fs2, out_i, out_q);
		PROF(2, stamp_cycles);
		if (out_count != 0U) {
			/* Undo the I/Q swap of the lanes (see above). */
			sink_emit(out_q, out_i, out_count);
		}
		PROF(3, stamp_cycles);
		start += take;
		pair_count -= take;
	}
#else
	ARG_UNUSED(bank_words);
	ARG_UNUSED(start);
	ARG_UNUSED(pair_count);
#endif
}

/* A decimation the image supports: a power of two (2^l) of an enabled mode. */
static bool decim_ok(unsigned int decim, unsigned int log2_decim)
{
	if ((1U << log2_decim) != decim) {
		return false;
	}
	if (IS_ENABLED(CONFIG_ESP_SDR_RING_BOX4) && decim == ESP_SDR_RING_DECIM_BOX4) {
		return true;
	}
	if (IS_ENABLED(CONFIG_ESP_SDR_RING_RAW) && decim == ESP_SDR_RING_DECIM_RAW) {
		return true;
	}
	return IS_ENABLED(CONFIG_ESP_SDR_RING_FIR) && decim >= ESP_SDR_RING_DECIM_MIN &&
	       decim <= ESP_SDR_RING_DECIM_MAX;
}

static void fir_setup(unsigned int decim)
{

#if defined(CONFIG_ESP_SDR_RING_RAW)
	if (decim == ESP_SDR_RING_DECIM_RAW) {
		raw_reset(0);
		return;
	}
#endif
#if defined(CONFIG_ESP_SDR_RING_BOX4)
	if (decim == ESP_SDR_RING_DECIM_BOX4) {
		b4_reset();
		return;
	}
#endif
#if defined(CONFIG_ESP_SDR_RING_FIR)
	{
		/* An even number of 8-tap groups: the fused kernel (esp_sdr_ring_dot()). */
		uint32_t decim2 = decim / 8U, taps2 = MIN((18U * decim2 + 15U) & ~15U, FS2_LMAX);

		fstage_init(&fs1, 8U, FS1_L, 17U);
		fstage_init(&fs2, decim2, taps2, 14U);
	}
#endif
}

ESP_SDR_HOT(PACED_CHUNK, unit_abandon)
static void unit_abandon(struct unit *unit)
{
	rs.st->lost_pairs += unit->count - unit->pos;
	rs.st->abandoned++;
	rs.next_pair = ~0ULL;
}

ESP_SDR_HOT(PACED_CHUNK, queue_pop)
static void queue_pop(void)
{
	rs.q_len--;
	for (unsigned int k = 0; k < rs.q_len; k++) {
		rs.q[k] = rs.q[k + 1U];
	}
}

/* The bank is about to be overwritten: drop what it still holds. */
ESP_SDR_HOT(PACED_CHUNK, release_bank)
static void release_bank(unsigned int bank)
{
	for (unsigned int k = 0; k < rs.q_len;) {
		if (rs.q[k].bank == bank) {
			unit_abandon(&rs.q[k]);
			rs.q_len--;
			for (unsigned int j = k; j < rs.q_len; j++) {
				rs.q[j] = rs.q[j + 1U];
			}
		} else {
			k++;
		}
	}
}

static inline bool bank_idle(unsigned int bank)
{
	for (unsigned int k = 0; k < rs.q_len; k++) {
		if (rs.q[k].bank == bank) {
			return false;
		}
	}
	return true;
}

/* A unit that does not continue the filtered stream restarts it on the decimation grid. */
ESP_SDR_HOT(PACED_CHUNK, unit_begin)
static bool unit_begin(struct unit *unit)
{
	/* Raw: on the vector groups' grid of 8, for the mix's phase. */
	uint32_t dec = MAX(1U << rs.log2d, 8U);

	unit->started = true;
	if (unit->index == rs.next_pair) {
		return true;
	}
	uint64_t skip = (dec - (unit->index & (dec - 1U))) & (dec - 1U);

	if (skip >= unit->count) {
		rs.next_pair = ~0ULL;
		return false;
	}
	unit->first = (unit->first + (uint32_t)skip) & RING_MASK;
	unit->count -= (uint32_t)skip;
	unit->index += skip;
	rs.out_index = unit->index >> rs.log2d;
#if defined(CONFIG_ESP_SDR_RING_RAW)
	if (rs.log2d == 0U) {
		raw_reset(unit->index);
		return true;
	}
#endif
#if defined(CONFIG_ESP_SDR_RING_BOX4)
	if (rs.log2d == 2U) {
		b4_reset();
		return true;
	}
#endif
#if defined(CONFIG_ESP_SDR_RING_FIR)
	fstage_reset(&fs1, unit->index);
	fstage_reset(&fs2, unit->index / 8U);
#endif
	return true;
}

/* Filter up to max_pairs pairs of the oldest unit; returns whether work remains. */
ESP_SDR_HOT(PACED_CHUNK, fir_slice)
static bool fir_slice(uint32_t max_pairs)
{
	struct unit *unit;
	const uint32_t *bank_words;
	uint32_t ring_start;

	if (rs.q_len == 0U) {
		return false;
	}
	unit = &rs.q[0];
	if (!unit->started && !unit_begin(unit)) {
		queue_pop();
		return rs.q_len != 0U;
	}
	bank_words = bank_ptr(unit->bank);
	max_pairs = MIN(max_pairs, unit->count - unit->pos);
	ring_start = (unit->first + unit->pos) & RING_MASK;
	for (uint32_t k = 0; k < max_pairs;) {
		uint32_t pos = (ring_start + k) & RING_MASK, run_pairs = MIN(max_pairs - k, RING_PAIRS - pos);

		fir_feed(bank_words, pos, run_pairs);
		k += run_pairs;
	}
	unit->pos += max_pairs;
	if (unit->pos >= unit->count) {
		rs.next_pair = unit->index + unit->count;
		queue_pop();
	}
	return rs.q_len != 0U;
}

static void unit_accept(unsigned int bank, uint32_t first, uint32_t count, uint64_t index)
{
	if (rs.q_len == ARRAY_SIZE(rs.q)) {
		unit_abandon(&rs.q[0]);
		queue_pop();
	}
	rs.q[rs.q_len++] = (struct unit){.bank = bank, .first = first, .count = count, .index = index};
}

static inline void fail(enum esp_sdr_ring_status code, uint32_t detail)
{
	if (rs.st->status == ESP_SDR_RING_OK) {
		rs.st->status = code;
		rs.st->detail = detail;
	}
}

/* Prepare next_bank for the unit after the one now expected at the index expected. */
ESP_SDR_HOT(PACED_CHUNK, prepare)
static void prepare(unsigned int next_bank, uint32_t expected, uint32_t *start_probe, uint32_t *end_probe)
{
	/* Two banks: next_bank still holds the unit before, released at the switch. */
	if (rs.nbanks == RING_BANKS) {
		release_bank(next_bank);
	}
	start_probe[next_bank] = (expected + rs.g.thr) & RING_MASK;
	end_probe[next_bank] = (start_probe[next_bank] + rs.g.thr) & RING_MASK;
	fill_sentinels(next_bank, start_probe[next_bank], rs.g.sg);
	fill_sentinels(next_bank, end_probe[next_bank], rs.g.eg);
}

/*
 * ---- bursts (esp_sdr_ring_burst_*()) ----
 *
 * CPU 0 arms, fires or cancels through burst_state; the run (CPU 1) builds
 * the waveform between polls, stops at the first unit boundary at or after
 * the end pair, hands the last unit on, turns the front end to TX, plays
 * the spare bank once at the fire pair, turns back to RX and restarts.
 */
enum { BURST_IDLE, BURST_ARMED, BURST_FIRE, BURST_CANCEL };
#define BURST_BANK 2U
/* Waveform words per slice between polls (about 1700 cycles with slot copies). */
#define GEN_SLICE  400U

static atomic_t burst_state;
/* Above the banks (not zeroed at boot; internal RAM below them is short). */
static struct {
	uint64_t end_pair, limit_pair, at_pair;
	esp_sdr_ring_gen_t gen;
	void *user;
	uint32_t from, words;
} burst ESP_SDR_DATA_F(STATE, burst, NOINIT);
static struct esp_sdr_ring_burst_stats bst ESP_SDR_DATA_F(STATE, bst, NOINIT);

/* For a debugger after a hang: 1 run starts, 2 engine started, 3 first unit, 4 window ended, 5 loop left. */
volatile uint32_t esp_sdr_ring_step;

uint32_t *esp_sdr_ring_burst_buf(size_t *words)
{
	if (esp_sdr_bank2_reserved) {
		*words = 0;
		return NULL;
	}
	*words = ESP_SDR_SAMPLES_MAX;
	return bank_ptr(BURST_BANK);
}

int esp_sdr_ring_burst_arm(uint64_t end_pair, uint64_t limit_pair, esp_sdr_ring_gen_t gen,
			   void *user, uint32_t from, uint32_t words)
{
	if (words > ESP_SDR_SAMPLES_MAX || words < ESP_SDR_SAMPLES_MIN || from > words ||
	    gen == NULL) {
		return -EINVAL;
	}
	if (!rs.burst_ok || !esp_sdr_ring_active() || atomic_get(&burst_state) != BURST_IDLE) {
		return -EBUSY;
	}
	burst.end_pair = end_pair;
	burst.limit_pair = limit_pair;
	burst.gen = gen;
	burst.user = user;
	burst.from = from;
	burst.words = words;
	/* Atomic after the fields: the run reads them once it sees the state. */
	return atomic_cas(&burst_state, BURST_IDLE, BURST_ARMED) ? 0 : -EBUSY;
}

bool esp_sdr_ring_burst_fire(uint64_t at_pair)
{
	burst.at_pair = at_pair;
	return atomic_cas(&burst_state, BURST_ARMED, BURST_FIRE);
}

void esp_sdr_ring_burst_cancel(void)
{
	(void)atomic_cas(&burst_state, BURST_ARMED, BURST_CANCEL);
}

bool esp_sdr_ring_burst_busy(void)
{
	return atomic_get(&burst_state) != BURST_IDLE;
}

void esp_sdr_ring_burst_get_stats(struct esp_sdr_ring_burst_stats *stats)
{
	*stats = bst;
}

/* One waveform slice; returns whether more is left. */
ESP_SDR_CODE(PACED_EVENT, gen_slice)
static __attribute__((noinline)) bool gen_slice(uint32_t *pos, uint32_t max_words)
{
	max_words = MIN(max_words, burst.words - *pos);
	if (max_words != 0U) {
		burst.gen(burst.user, bank_ptr(BURST_BANK) + *pos, *pos, max_words);
		*pos += max_words;
	}
	return *pos < burst.words;
}

/* The pair index now, counted from the capture stop (stop_pair at stop_cycles). */
static ALWAYS_INLINE uint64_t burst_pair_now(uint64_t stop_pair, uint32_t stop_cycles,
					     uint32_t cycles_per_pair)
{
	return stop_pair + (esp_sdr_ccount() - stop_cycles) / cycles_per_pair;
}

/*
 * The verdict wait; the profiler samples here only, the fire spin and the DAC wait are
 * timed. Returns BURST_FIRE or BURST_CANCEL.
 */
static ALWAYS_INLINE atomic_val_t burst_wait_verdict(uint64_t stop_pair, uint32_t stop_cycles,
						     uint32_t cycles_per_pair)
{
	atomic_val_t state;
	uint32_t lines;

	for (;;) {
		uint32_t poll_cycles = esp_sdr_ccount();

		cpu_prof_tick();
		(void)stall_poll();
		(void)irq_window(&lines);
		bst.window_max_cyc = MAX(bst.window_max_cyc, esp_sdr_ccount() - poll_cycles);
		state = atomic_get(&burst_state);
		if (state == BURST_FIRE || state == BURST_CANCEL) {
			return state;
		}
		if (burst_pair_now(stop_pair, stop_cycles, cycles_per_pair) > burst.limit_pair &&
		    atomic_cas(&burst_state, BURST_ARMED, BURST_CANCEL)) {
			bst.timeouts++;
			return BURST_CANCEL;
		}
	}
}

/* The burst is fired: spin to the fire pair, play the bank once and time it. */
static ALWAYS_INLINE void burst_play(uint32_t cycles_per_pair, uint32_t saved, uint64_t stop_pair,
				     uint32_t stop_cycles, uint32_t dac_ctrl)
{
	const uint64_t fire_pair = burst.at_pair;
	uint32_t fire_cycles;
	int32_t fire_offset_pairs;

	bst.seen_last_pairs =
		(int32_t)(burst_pair_now(stop_pair, stop_cycles, cycles_per_pair) - burst.end_pair);
	bst.seen_max_pairs = MAX(bst.seen_max_pairs, bst.seen_last_pairs);
	if (burst_pair_now(stop_pair, stop_cycles, cycles_per_pair) > burst.limit_pair) {
		bst.skipped++;
		return;
	}
	/* Spin to the fire pair, unless it has passed. */
	if (fire_pair > stop_pair) {
		fire_cycles = stop_cycles + (uint32_t)(fire_pair - stop_pair) * cycles_per_pair;
		while ((int32_t)(fire_cycles - esp_sdr_ccount()) > 0) {
		}
	}
	select_bank(saved, BIT(BURST_BANK));
	REG_WRITE(DAC_TRIG_REG, 0);
	REG_WRITE(DAC_TRIG_REG, dac_ctrl);
	REG_WRITE(DAC_TRIG_REG, dac_ctrl | DUMP_CTRL_TRIGGER);
	REG_WRITE(DAC_TRIG_REG, dac_ctrl);
	fire_cycles = esp_sdr_ccount();
	fire_offset_pairs =
		(int32_t)(stop_pair + (fire_cycles - stop_cycles) / cycles_per_pair - burst.end_pair);
	bst.fired++;
	/* More than 2 us after the fire pair: the front end or the verdict was late. */
	if ((int64_t)(stop_pair + (fire_cycles - stop_cycles) / cycles_per_pair) -
		    (int64_t)fire_pair > 32) {
		bst.late++;
		/* The fire was waiting when the front end got ready. */
		if (bst.seen_last_pairs - bst.ready_last_pairs < 16) {
			bst.late_tx++;
		}
	}
	bst.fire_last_pairs = fire_offset_pairs;
	bst.fire_min_pairs = bst.fired == 1U ? fire_offset_pairs
					     : MIN(bst.fire_min_pairs, fire_offset_pairs);
	bst.fire_max_pairs = bst.fired == 1U ? fire_offset_pairs
					     : MAX(bst.fire_max_pairs, fire_offset_pairs);
	/* One pass at 40 MS/s: 6 cycles per word at 240 MHz, plus a margin. */
	while ((REG_READ(DAC_TRIG_REG) & DUMP_CTRL_DONE) == 0U &&
	       esp_sdr_ccount() - fire_cycles < 7U * burst.words + 24000U) {
	}
	bst.dac_last_cyc = (REG_READ(DAC_TRIG_REG) & DUMP_CTRL_DONE) != 0U
				   ? esp_sdr_ccount() - fire_cycles
				   : 0U;
	REG_WRITE(DAC_TRIG_REG, 0);
}

/*
 * The capture has stopped at pair stop_pair (cycle stop_cycles): play the burst if
 * it is fired in time, and leave the front end in RX.
 */
/* Not in IRAM (internal RAM is short): only its spin to the fire pair is timed, from the cache. */
ESP_SDR_CODE(PACED_EVENT, burst_run)
static __attribute__((noinline, optimize("O3"))) void
burst_run(uint32_t cycles_per_pair, uint32_t saved, uint64_t stop_pair, uint32_t stop_cycles,
	  uint32_t *gen_pos)
{
	const uint32_t dac_ctrl = DUMP_CTRL_RUN | FIELD_PREP(DUMP_CTRL_COUNT, burst.words);
	atomic_val_t state;

	/* The last unit to the PHY first: its verdict runs meanwhile on the other CPU. */
	while (fir_slice(rs.g.slice)) {
	}
	bst.gen_left_max = MAX(bst.gen_left_max, burst.words - *gen_pos);
	while (gen_slice(gen_pos, ESP_SDR_SAMPLES_MAX)) {
	}
	/* The capture side's control register clear, as for any DAC session. */
	REG_WRITE(DUMP_CTRL_REG, 0);
	/*
	 * No settle wait: a fire due earlier starts the preamble (eight symbols,
	 * 128 us; a receiver needs about half) while the front end still settles.
	 */
	esp_sdr_tx_front_end();
	bst.ready_last_pairs =
		(int32_t)(burst_pair_now(stop_pair, stop_cycles, cycles_per_pair) - burst.end_pair);
	bst.ready_max_pairs = MAX(bst.ready_max_pairs, bst.ready_last_pairs);
	state = burst_wait_verdict(stop_pair, stop_cycles, cycles_per_pair);
	if (state == BURST_FIRE) {
		burst_play(cycles_per_pair, saved, stop_pair, stop_cycles, dac_ctrl);
	} else {
		bst.cancelled++;
	}
	REG_WRITE(DUMP_CTRL_REG, 0);
	esp_sdr_rx_resume();
}

/*
 * A burst the run has not taken yet: armed, or already fired or cancelled
 * before the run saw it armed. Returns whether it is now the run's.
 */
ESP_SDR_CODE(PACED_EVENT, burst_pickup)
static __attribute__((noinline)) bool burst_pickup(uint64_t index, uint32_t *gen_pos)
{
	if (atomic_get(&burst_state) == BURST_CANCEL) {
		bst.cancelled++;
		atomic_set(&burst_state, BURST_IDLE);
		return false;
	}
	*gen_pos = burst.from;
	if (index > burst.end_pair) {
		bst.arm_late++;
	}
	return true;
}

/* Fresh sentinels in every bank of the rotation and the engine running into bank 0. */
ESP_SDR_CODE(PACED_EVENT, engine_start)
static __attribute__((noinline)) void engine_start(uint32_t ctrl, uint32_t saved, uint32_t *epoch, uint32_t *write_start)
{
	for (unsigned int k = 0; k < rs.nbanks; k++) {
		fill_sentinels(k, 0, RING_PAIRS);
	}
	REG_WRITE(DUMP_CTRL_REG, 0);
	REG_WRITE(DUMP_CONFIG_REG, DUMP_CONFIG_IQ);
	REG_WRITE(DUMP_CTRL_REG, ctrl);
	select_bank(saved, BIT(0));
	REG_WRITE(DUMP_CTRL_REG, ctrl | DUMP_CTRL_RUN);
	*epoch = esp_sdr_ccount();
	*write_start = write_index();
}

/*
 * What the steps of ring_loop() share. Only its inlined steps see its address, so the
 * compiler keeps the fields in registers as it did the locals. The epoch and first write
 * index come out of engine_start() through locals. The waveform position
 * is one of ring_loop()'s locals instead, reached through gen_pos: copying it around each
 * waveform slice cost a store, a load and another store per slice.
 */
struct loop_ctx {
	struct esp_sdr_ring_stats *stats;
	uint32_t cycles_per_pair, max_age_cycles, settle_cycles, prep_pairs, dump_ctrl, saved_usage;
	struct geom g;
	unsigned int nbanks, bank, next_bank;
	uint32_t *start_probe, *end_probe;
	uint32_t *gen_pos;
	uint32_t epoch_cycles, write_start, expected, write_pos, written;
	uint64_t index;
	bool prepared, fresh, armed, stop, stop_checked, burst_stop, window_ended;
};

static ALWAYS_INLINE void loop_start_engine(struct loop_ctx *ctx)
{
	uint32_t epoch_cycles, write_start;

	engine_start(ctx->dump_ctrl, ctx->saved_usage, &epoch_cycles, &write_start);
	ctx->epoch_cycles = epoch_cycles;
	ctx->write_start = write_start;
}

/* Decided mid-unit: only the index read sits before the switch. */
static ALWAYS_INLINE void poll_check_stop(struct loop_ctx *ctx)
{
	ctx->stop_checked = true;
	ctx->stop = atomic_get(&stop_req) != 0;
#if defined(CONFIG_ESP_SDR_ARB)
	/* The window's deadline or Wi-Fi's wake ends the run like a stop. */
	if (!ctx->stop && esp_sdr_arb_window_over()) {
		ctx->stop = true;
		ctx->window_ended = true;
		esp_sdr_ring_step = 4U;
	}
#endif
}

/* One filter slice if the slowest recent one still fits; returns whether it ran. */
static ALWAYS_INLINE bool poll_filter_slice(struct loop_ctx *ctx, int32_t limit_pairs)
{
	uint32_t start_cycles, slice_cycles, left_pairs;

	if (rs.q_len == 0U ||
	    (int32_t)(ctx->written + rs.slice_cost / ctx->cycles_per_pair + 256U) >= limit_pairs) {
		return false;
	}
	start_cycles = esp_sdr_ccount();
	left_pairs = rs.q[0].count - rs.q[0].pos;
	fir_slice(ctx->g.slice);
	slice_cycles = esp_sdr_ccount() - start_cycles;
	rs.fir_cycles += slice_cycles;
	rs.fir_pairs += MIN(left_pairs, ctx->g.slice);
	rs.slice_cost = MAX(rs.slice_cost, slice_cycles);
	ctx->stats->slice_max = MAX(ctx->stats->slice_max, slice_cycles);
	return true;
}

/* An armed burst's waveform slice, after picking up a new arm; returns whether it ran. */
static ALWAYS_INLINE bool poll_waveform_slice(struct loop_ctx *ctx, int32_t limit_pairs)
{
	uint32_t start_cycles, slice_cycles;

	if (rs.burst_ok && !ctx->armed && atomic_get(&burst_state) != BURST_IDLE) {
		ctx->armed = burst_pickup(ctx->index, ctx->gen_pos);
	}
	if (!ctx->armed || *ctx->gen_pos >= burst.words ||
	    (int32_t)(ctx->written + rs.gen_cost / ctx->cycles_per_pair + 64U) >= limit_pairs) {
		return false;
	}
	start_cycles = esp_sdr_ccount();
	(void)gen_slice(ctx->gen_pos, GEN_SLICE);
	slice_cycles = esp_sdr_ccount() - start_cycles;
	rs.gen_cost = MAX(rs.gen_cost, slice_cycles);
	bst.gen_slice_max_cyc = MAX(bst.gen_slice_max_cyc, slice_cycles);
	return true;
}

/* The idle work, if its slowest call still fits; returns whether it did something. */
static ALWAYS_INLINE bool poll_idle_job(struct loop_ctx *ctx, int32_t limit_pairs)
{
	const struct idle_job *job = __atomic_load_n(&idle_cur, __ATOMIC_SEQ_CST);
	uint32_t start_cycles, call_cycles;
	bool did;

	if (job == NULL ||
	    (int32_t)(ctx->written + rs.idle_cost / ctx->cycles_per_pair + 64U) >= limit_pairs) {
		return false;
	}
	start_cycles = esp_sdr_ccount();
	did = job->fn(job->user);
	call_cycles = esp_sdr_ccount() - start_cycles;
	/* Never decays (the floor is the first guess), and a call that did nothing is timed too. */
	rs.idle_cost = MAX(rs.idle_cost, call_cycles);
	if (did) {
		ctx->stats->idle_job_cycles += call_cycles;
	}
	return did;
}

/* The work between two polls: a slice of the filter, the waveform or the idle job, if one fits. */
static ALWAYS_INLINE void poll_work(struct loop_ctx *ctx, uint32_t iter_cycles)
{
	const uint32_t thr = ctx->g.thr;
	/* A slice only if the slowest recent one still fits. */
	const int32_t limit_pairs = ctx->prepared ? (int32_t)(thr + ctx->g.late / 2U)
						 : (int32_t)thr - (int32_t)(ctx->prep_pairs + ctx->g.late);

	if (poll_filter_slice(ctx, limit_pairs) || poll_waveform_slice(ctx, limit_pairs) ||
	    poll_idle_job(ctx, limit_pairs)) {
		return;
	}
	/* Nothing done this time round: the CPU had nothing to do (idle_cycles). */
	ctx->stats->idle_cycles += esp_sdr_ccount() - iter_cycles;
}

/* One poll of the write index; returns whether the unit is complete (or the run failed). */
static ALWAYS_INLINE bool poll_once(struct loop_ctx *ctx)
{
	const uint32_t iter_cycles = esp_sdr_ccount();
	uint32_t lines;

	cpu_prof_tick();
	if (stall_poll()) {
		ctx->stats->stalls++;
	}
	if (irq_window(&lines)) {
		ctx->stats->irq_windows++;
		ctx->stats->irq_lines |= lines;
	}
	ctx->write_pos = write_index();
	ctx->written = (ctx->write_pos - ctx->expected) & RING_MASK;
	if (esp_sdr_ccount() - ctx->epoch_cycles > ctx->max_age_cycles) {
		fail(ESP_SDR_RING_AGE, esp_sdr_ccount() - ctx->epoch_cycles);
		return true;
	}
	if (ctx->written >= ctx->g.thr) {
		if (!ctx->prepared) {
			/* A slice ran past the preparation deadline. */
			prepare(ctx->next_bank, ctx->expected, ctx->start_probe, ctx->end_probe);
			ctx->prepared = true;
			ctx->write_pos = write_index();
			ctx->written = (ctx->write_pos - ctx->expected) & RING_MASK;
		}
		return true;
	}
	if (!ctx->stop_checked && ctx->written >= ctx->g.thr / 2U) {
		poll_check_stop(ctx);
		return false;
	}
	if (!ctx->prepared && (bank_idle(ctx->next_bank) ||
			      ctx->written + ctx->prep_pairs + ctx->g.late >= ctx->g.thr)) {
		prepare(ctx->next_bank, ctx->expected, ctx->start_probe, ctx->end_probe);
		ctx->prepared = true;
		return false;
	}
	poll_work(ctx, iter_cycles);
	return false;
}

/* A unit is complete: how late it is, and what an armed burst makes of it. */
static ALWAYS_INLINE bool unit_check(struct loop_ctx *ctx)
{
	uint32_t late_pairs;

	if (ctx->stats->status != ESP_SDR_RING_OK) {
		return false;
	}
	late_pairs = ctx->written - ctx->g.thr;
	ctx->stats->late_max = MAX(ctx->stats->late_max, late_pairs);
	ctx->stats->late_hist[esp_sdr_ring_late_bin(late_pairs)]++;
	if (late_pairs > ctx->g.late) {
		fail(ESP_SDR_RING_LATE, ctx->written);
		return false;
	}
	/* An armed burst whose frame ends in this unit stops it; a cancelled one is dropped. */
	if (!ctx->armed) {
		return true;
	}
	if (atomic_get(&burst_state) == BURST_CANCEL) {
		ctx->armed = false;
		bst.cancelled++;
		atomic_set(&burst_state, BURST_IDLE);
	} else {
		ctx->burst_stop = ctx->index + ctx->written >= burst.end_pair;
	}
	return true;
}

/*
 * Stop or switch the engine to the next bank, then wait for the last words to land.
 * Returns the cycle count at the switch.
 */
static ALWAYS_INLINE uint32_t unit_switch(struct loop_ctx *ctx)
{
	uint32_t switch_cycles;

	if (ctx->stop || ctx->burst_stop) {
		REG_WRITE(DUMP_CTRL_REG, ctx->dump_ctrl);
		select_bank(ctx->saved_usage, 0);
	} else {
		if (ctx->nbanks < RING_BANKS) {
			/* Two banks: the unit before must be done before the engine takes its bank. */
			release_bank(ctx->next_bank);
		}
		select_bank(ctx->saved_usage, BIT(ctx->next_bank));
		ctx->epoch_cycles = esp_sdr_ccount();
	}
	switch_cycles = esp_sdr_ccount();
	while (esp_sdr_ccount() - switch_cycles < ctx->settle_cycles) {
	}
	return switch_cycles;
}

/* Locate the finished unit exactly; false (with the failure noted) if it does not fit. */
static ALWAYS_INLINE bool unit_locate(struct loop_ctx *ctx, uint32_t *first_out, uint32_t *end_out)
{
	const struct geom *geometry = &ctx->g;
	uint32_t first, end, count;

	if (ctx->fresh) {
		first = find_first(ctx->bank, (ctx->write_start - 1024U) & RING_MASK, geometry->sg0);
		end = find_end(ctx->bank, ctx->write_pos, ctx->write_pos, UNIT0_END_WIN);
	} else {
		first = find_first(ctx->bank, ctx->start_probe[ctx->bank], geometry->sg);
		end = find_end(ctx->bank, ctx->end_probe[ctx->bank], ctx->write_pos, geometry->eg);
	}
	if (first == ESP_SDR_MARK_NOT_FOUND || (!ctx->fresh && first != ctx->expected)) {
		fail(ESP_SDR_RING_START, (first & 0xffffU) | (ctx->expected << 16));
		return false;
	}
	if (end == ESP_SDR_MARK_NOT_FOUND) {
		fail(ESP_SDR_RING_END, ctx->write_pos);
		return false;
	}
	count = (end - first) & RING_MASK;
	if (count < (!ctx->fresh ? geometry->thr : geometry->min0) || count > geometry->thr + geometry->late + 64U) {
		fail(ESP_SDR_RING_LENGTH, count);
		return false;
	}
	*first_out = first;
	*end_out = end;
	return true;
}

/* Take the located unit into the queue and move on to the next bank. */
static ALWAYS_INLINE bool unit_close(struct loop_ctx *ctx)
{
	struct esp_sdr_ring_stats *stats = ctx->stats;
	uint32_t first, end, count;

	if (!unit_locate(ctx, &first, &end)) {
		return false;
	}
	count = (end - first) & RING_MASK;
	unit_accept(ctx->bank, first, count, ctx->index);
	if (stats->units == 0U) {
		esp_sdr_ring_step = 3U;
	}
	stats->units++;
	rs.decay_pairs += count;
	if (rs.decay_pairs >= ESP_SDR_RING_UNIT_DEFAULT) {
		rs.decay_pairs -= ESP_SDR_RING_UNIT_DEFAULT;
		rs.slice_cost -= rs.slice_cost / 16U;
	}
	ctx->index += count;
	ctx->expected = end;
	ctx->bank = ctx->next_bank;
	ctx->prepared = false;
	ctx->fresh = false;
	return true;
}

/*
 * The engine stopped for a burst at cycle stop_cycles: play it, then restart the capture
 * unless the run is over. Returns whether the run ends.
 */
static ALWAYS_INLINE bool unit_burst(struct loop_ctx *ctx, uint32_t stop_cycles)
{
	uint32_t restart_cycles;

	bst.stop_last_pairs = (int32_t)(ctx->index - burst.end_pair);
	atomic_set(&now_ref.seq, 0);
	burst_run(ctx->cycles_per_pair, ctx->saved_usage, ctx->index, stop_cycles, ctx->gen_pos);
	ctx->armed = false;
	atomic_set(&burst_state, BURST_IDLE);
	if (ctx->stop) {
		return true;
	}
	loop_start_engine(ctx);
	restart_cycles = esp_sdr_ccount();
	/* The pair index keeps counting real time across the gap. */
	ctx->index += (restart_cycles - stop_cycles) / ctx->cycles_per_pair;
	bst.rx_back_last_pairs = (int32_t)(ctx->index - burst.end_pair);
	ctx->expected = (ctx->write_start - 256U) & RING_MASK;
	ctx->bank = 0;
	ctx->fresh = true;
	return false;
}

/*
 * The forced gain gets lost now and then, after transmissions (see
 * esp_sdr_rx_gain_refresh()). A re-force takes 14 to 51 us, too long for the
 * slack of short units (chancap's 128 us dropped a few pairs at every one, 50 a
 * second): every 20 ms with bursts, every second in a run that only receives.
 */
static ALWAYS_INLINE void unit_refresh_gain(struct esp_sdr_ring_stats *stats)
{
	if (rs.cfg->no_gain_refresh) {
		/* The caller never transmits: nothing loses the gain. */
		return;
	}
	if (rs.burst_ok ? esp_sdr_rx_gain_refresh()
			: esp_sdr_rx_gain_refresh_after(SDR_GAIN_REFRESH_RX_ONLY_MS)) {
		stats->gain_refreshed++;
	}
}

/* The run's setup: its timing constants and geometry (the engine starts in loop_start_engine()). */
static ALWAYS_INLINE void loop_init(struct loop_ctx *ctx, uint32_t *start_probe, uint32_t *end_probe,
				      uint32_t *gen_pos)
{
	ctx->cycles_per_pair = sys_clock_hw_cycles_per_sec() / ESP_SDR_RING_RATE_HZ;
	ctx->max_age_cycles = (RING_PAIRS - 128U) * ctx->cycles_per_pair;
	ctx->settle_cycles = 16U * ctx->cycles_per_pair;
	ctx->prep_pairs = 20000U / ctx->cycles_per_pair + 1024U;
	ctx->g = rs.g;
	ctx->dump_ctrl = DUMP_CTRL_CIRCULAR | DUMP_CTRL_16MSPS;
	ctx->saved_usage = REG_READ(SENSITIVE_INTERNAL_SRAM_USAGE_3_REG);
	ctx->nbanks = rs.nbanks;
	ctx->bank = 0;
	ctx->start_probe = start_probe;
	ctx->end_probe = end_probe;
	ctx->stats = rs.st;
	ctx->gen_pos = gen_pos;
	ctx->index = 0;
	ctx->prepared = false;
	ctx->fresh = true;
	ctx->armed = false;
	ctx->window_ended = false;
}

/* Engine stopped (normally or by a failure): all banks are the CPU's. */
static ALWAYS_INLINE void loop_finish(struct loop_ctx *ctx, uint64_t start_cycles64)
{
	struct esp_sdr_ring_stats *stats = ctx->stats;

	atomic_set(&now_ref.seq, 0);
	REG_WRITE(DUMP_CTRL_REG, 0);
	REG_WRITE(SENSITIVE_INTERNAL_SRAM_USAGE_3_REG, ctx->saved_usage);
	/* No more bursts: an arm during the drain below would outlive the run. */
	atomic_set(&active, 0);
	if (atomic_get(&burst_state) != BURST_IDLE) {
		bst.cancelled++;
		atomic_set(&burst_state, BURST_IDLE);
	}
	stats->elapsed_us = k_cyc_to_us_floor64(k_cycle_get_64() - start_cycles64);
	stats->pairs = ctx->index;
#if defined(CONFIG_ESP_SDR_ARB)
	if (ctx->window_ended && stats->status == ESP_SDR_RING_OK) {
		stats->status = ESP_SDR_RING_WINDOW;
	}
#endif
	while (fir_slice(4096U)) {
	}
}

ESP_SDR_HOT(PACED_CHUNK, ring_loop)
static void ring_loop(void)
{
	uint32_t start_probe[RING_BANKS] = {0}, end_probe[RING_BANKS] = {0};
	uint32_t gen_pos = 0;
	struct loop_ctx ctx;
	uint64_t t_start;

	loop_init(&ctx, start_probe, end_probe, &gen_pos);
	t_start = k_cycle_get_64();
	loop_start_engine(&ctx);
	esp_sdr_ring_step = 2U;
	/* Unit 0 starts near the first write index; its exact start is found after the switch. */
	ctx.expected = (ctx.write_start - 256U) & RING_MASK;

	for (;;) {
		uint32_t switch_cycles;

		ctx.next_bank = (ctx.bank + 1U) % ctx.nbanks;
		ctx.stop = false;
		ctx.stop_checked = false;
		ctx.burst_stop = false;

		/* 1. Poll, with filter and waveform slices between polls. */
		while (!poll_once(&ctx)) {
		}
		if (!unit_check(&ctx)) {
			break;
		}
		/* 2. Stop or switch. */
		switch_cycles = unit_switch(&ctx);
		/* 3. Locate the finished unit exactly. */
		if (!unit_close(&ctx)) {
			break;
		}
		if (ctx.burst_stop) {
			if (unit_burst(&ctx, switch_cycles)) {
				break;
			}
			continue;
		}
		/* The unit just closed ends where the next one is expected. */
		now_publish(ctx.index, ctx.expected);
		if (ctx.stop) {
			break;
		}
		unit_refresh_gain(ctx.stats);
	}
	loop_finish(&ctx, t_start);
}

/* The exponent of a decimation: the smallest power of two that reaches it. */
static unsigned int decim_log2(unsigned int decim)
{
	unsigned int log2_decim = 0;

	while ((1U << log2_decim) < decim) {
		log2_decim++;
	}
	return log2_decim;
}

/* Reset the run state, the statistics and the burst state for a run of cfg. */
static void run_init_state(const struct esp_sdr_ring_cfg *cfg, struct esp_sdr_ring_stats *stats,
			   unsigned int decim, unsigned int log2_decim)
{
	memset(stats, 0, sizeof(*stats));
	memset(&rs, 0, sizeof(rs));
	(void)geom_init(&rs.g, cfg->unit_pairs, RING_LATE_CFG);
	rs.nbanks = (cfg->spare_bank || cfg->spare_bank_app) ? RING_BANKS - 1U : RING_BANKS;
	rs.burst_ok = cfg->spare_bank && !cfg->spare_bank_app;
	memset(&bst, 0, sizeof(bst));
	/* An arm that slipped in as the previous run ended carries its pair numbers. */
	if (atomic_get(&burst_state) != BURST_IDLE) {
		bst.cancelled++;
		atomic_set(&burst_state, BURST_IDLE);
	}
	rs.gen_cost = 2000U;
	rs.cfg = cfg;
	rs.st = stats;
	rs.log2d = log2_decim;
	rs.next_pair = ~0ULL;
	/* About 8 cycles per pair until the slices have been timed. */
	rs.slice_cost = 8U * rs.g.slice;
	rs.idle_cost = 4000U; /* a floor: about 128 samples of the FE job at 2 MS/s plus slack */
	fir_rot = cfg->shift_fs4;
	fir_setup(decim);
	atomic_set(&stop_req, 0);
	atomic_set(&active, 1);
}

int esp_sdr_ring_run(const struct esp_sdr_ring_cfg *cfg, struct esp_sdr_ring_stats *stats)
{
	struct geom g_check;
	struct esp_sdr_ring_cfg own;
	unsigned int decim = cfg->decim, log2_decim, key;
	int ret = 0;

	if (esp_sdr_bank2_reserved) {
		/* Bank 2 is the application's: banks 0 and 1 only, whatever the caller asked. */
		own = *cfg;
		own.spare_bank = false;
		own.spare_bank_app = true;
		if (own.unit_pairs == 0U) {
			own.unit_pairs = 2048U;
		}
		cfg = &own;
	}

	log2_decim = decim_log2(decim);
	if (!decim_ok(decim, log2_decim) ||
	    cfg->sink == NULL || geom_init(&g_check, cfg->unit_pairs, RING_LATE_CFG) != 0 ||
	    ((cfg->spare_bank || cfg->spare_bank_app) && !geom_two_banks(&g_check))) {
		return -EINVAL;
	}
	if ((uintptr_t)__esp_sdr_bank0_start != DUMP_BANK0_ADDR) {
		return -ENOMEM;
	}

	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	if (!esp_sdr_ready) {
		k_mutex_unlock(&esp_sdr_lock);
		return -EAGAIN;
	}
	/* The arbiter's claim, whatever the passive setting: the run masks the Wi-Fi interrupt. */
	ret = esp_sdr_arb_gate(false);
	if (ret != 0) {
		k_mutex_unlock(&esp_sdr_lock);
		return ret;
	}
	run_init_state(cfg, stats, decim, log2_decim);

	esp_sdr_pie_enable();
	/* Local mask only: irq_lock() would take the global SMP lock for the run. */
	key = arch_irq_lock();
	rs.irq_key = key;
	wmac_irq_hold();
	esp_sdr_ring_step = 1U;
	ring_loop();
	esp_sdr_ring_step = 5U;
	wmac_irq_release();
	arch_irq_unlock(key);

	stats->cycles_x100 =
		rs.fir_pairs != 0U ? (uint32_t)(rs.fir_cycles * 100U / rs.fir_pairs) : 0U;
	atomic_set(&active, 0);
	k_mutex_unlock(&esp_sdr_lock);
	if (stats->status != ESP_SDR_RING_OK && stats->status != ESP_SDR_RING_WINDOW) {
		ret = -EIO;
	}
	return ret;
}

int esp_sdr_ring_bench(const struct esp_sdr_ring_cfg *cfg, unsigned int units,
		       struct esp_sdr_ring_bench_result *res)
{
	struct esp_sdr_ring_stats local_stats = {0};
	unsigned int decim = cfg->decim, log2_decim, key;
	uint32_t *bank_words = bank_ptr(0), start_cycles, total;

	log2_decim = decim_log2(decim);
	if (!decim_ok(decim, log2_decim) ||
	    cfg->sink == NULL || units == 0U) {
		return -EINVAL;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	/* Noise-like words in bank 0, which the CPUs own outside a run. */
	for (uint32_t k = 0, lcg_state = 1; k < RING_PAIRS; k++) {
		lcg_state = lcg_state * 1664525U + 1013904223U;
		bank_words[k] = lcg_state & 0xfffffU;
	}
	memset(&rs, 0, sizeof(rs));
	(void)geom_init(&rs.g, 0, RING_LATE_CFG);
	rs.nbanks = RING_BANKS;
	rs.cfg = cfg;
	rs.st = &local_stats;
	rs.log2d = log2_decim;
	rs.next_pair = ~0ULL;
	fir_rot = cfg->shift_fs4;
	fir_setup(decim);
	memset(prof_cyc, 0, sizeof(prof_cyc));
	esp_sdr_pie_enable();
	key = arch_irq_lock();
	prof = true;
	start_cycles = esp_sdr_ccount();
	for (unsigned int unit_no = 0; unit_no < units; unit_no++) {
		unit_accept(0, (unit_no * rs.g.thr) & RING_MASK, rs.g.thr, (uint64_t)unit_no * rs.g.thr);
		while (fir_slice(SLICE_PAIRS)) {
		}
	}
	total = esp_sdr_ccount() - start_cycles;
	prof = false;
	arch_irq_unlock(key);
	k_mutex_unlock(&esp_sdr_lock);

	res->pairs = units * rs.g.thr;
	res->cycles_x100 = (uint32_t)((uint64_t)total * 100U / res->pairs);
	for (int k = 0; k < 4; k++) {
		res->stage_x100[k] = (uint32_t)((uint64_t)prof_cyc[k] * 100U / res->pairs);
	}
	res->samples = (uint32_t)local_stats.samples;
	return 0;
}

void esp_sdr_ring_stop(void)
{
	atomic_set(&stop_req, 1);
}

bool esp_sdr_ring_active(void)
{
	return atomic_get(&active) != 0;
}

/*
 * Bank 0 is the CPUs' again: no run is active (loop_finish() clears the dump engine and restores
 * the SRAM usage register before it clears the flag) and the register's MAC dump field does not
 * select bank 0, so an engine that was left running or an interrupted restore shows too.
 */
bool esp_sdr_ring_bank0_free(void)
{
	uint32_t usage = REG_READ(SENSITIVE_INTERNAL_SRAM_USAGE_3_REG);

	return atomic_get(&active) == 0 &&
	       ((usage & SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE_M) >>
		SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE_S & BIT(0)) == 0U;
}
