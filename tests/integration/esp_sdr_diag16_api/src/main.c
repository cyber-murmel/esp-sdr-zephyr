/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The S31's gapless ring on a real board: the configuration's checks, a run's byte count against
 * the clock, no gaps, the hole left alone, and the sampling phase: at this gain, on a quiet band, a
 * large sample cannot be real, and noise crosses zero all the time, which is what shows a bad phase:
 * a sign taken from the next sample makes a crossing a large sample, up to thousands in a node.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_diag16.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_rx.h>
#if defined(CONFIG_ESP_SDR_S31_HDX)
#include <esp_sdr/esp_sdr_hdx.h>
#endif
#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
#include <hal/gpio_ll.h>
#include <soc/hp_sys_clkrst_struct.h>
#endif

#define HOLE_FILL 0xa5U
/* The noise here is some 1.3 steps rms. */
#define QUIET_GAIN 54
#define LARGE     32
/* Look at one node in this many: enough to catch a phase, at any rate. */
#define SCAN_MASK 15U
/* A real spike on a quiet band; a bad phase makes tens of thousands in a run. */
#define LARGE_MAX 400U

struct check {
	uint64_t expect;
	uint32_t gaps;
	uint32_t nodes;
	uint32_t scanned;
	uint32_t large;
	uint32_t hole_bad;
	/* A node a sink gets is finished and still whole, by the API that tells. */
	uint32_t node_bad;
	/* The hole is the sink's: filled here, it must read the same a lap later. */
	uint8_t *marked;
	uint64_t marked_at;
};

static struct check c;

static void sink(void *user, uint8_t *node, uint64_t index)
{
	struct check *ck = user;
	uint64_t nr = index / ESP_SDR_DIAG16_PAYLOAD;

	if (esp_sdr_diag16_produced() < index + ESP_SDR_DIAG16_PAYLOAD ||
	    !esp_sdr_diag16_node_valid(index)) {
		ck->node_bad++;
	}
	if (index != ck->expect) {
		ck->gaps++;
	}
	ck->expect = index + ESP_SDR_DIAG16_PAYLOAD;
	ck->nodes++;
	if (ck->marked == node) {
		/* The DMA has been through this node again since. */
		for (unsigned int j = 0; j < ESP_SDR_DIAG16_HOLE; j++) {
			if (node[j] != HOLE_FILL) {
				ck->hole_bad++;
				break;
			}
		}
		ck->marked = NULL;
	}
	if (ck->marked == NULL) {
		memset(node, HOLE_FILL, ESP_SDR_DIAG16_HOLE);
		ck->marked = node;
		ck->marked_at = nr;
	}
	if ((nr & SCAN_MASK) == 0U) {
		const int8_t *s = (const int8_t *)(node + ESP_SDR_DIAG16_HOLE);

		for (size_t j = 0; j < ESP_SDR_DIAG16_PAYLOAD; j++) {
			if (abs(s[j]) >= LARGE) {
				ck->large++;
			}
		}
		ck->scanned++;
	}
}

static int run(uint32_t rate, uint32_t seconds, struct esp_sdr_diag16_stats *s)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = rate,
		.seconds = seconds,
		.sink = sink,
		.user = &c,
	};

	memset(&c, 0, sizeof(c));
	return esp_sdr_diag16_run(&cfg, s);
}

static void *suite_setup(void)
{
	zassert_ok(esp_sdr_init(), "esp_sdr_init() failed");
	/* Away from Wi-Fi: real signals must not look like a bad phase. */
	zassert_ok(esp_sdr_set_freq(2350), "set_freq(2350) failed");
	return NULL;
}

#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
/*
 * A second thread for the tests that need one (a loop on the other core, a caller of esp_sdr_diag16_ring_burst()
 * that is not the run's): its record and stack in the image's group 3, not .bss (the half duplex layout's group 0
 * has no room), 4 KiB because the interrupt frames of the busy loop's core overran 1 KiB and the ring died, and
 * one in the receive mode's data for the call that must refuse such a stack. Every test ends it, a failed one
 * too (the suite's after hook): a loop that outlives its test runs under the next.
 */
#define AUX_STACK 4096
ESP_SDR_STACK_DEFINE(aux_stack, AUX_STACK);
static struct k_thread aux_thread ESP_SDR_DATA_F2(SCRATCH, aux_thread, NOINIT, ATOMIC);
static bool aux_started;
static volatile bool aux_stop;
#if defined(CONFIG_ESP_SDR_S31_HDX)
/*
 * A plain buffer, not a stack object: those are aligned more than the library's start-up buffer (64), which the
 * linker then puts after them, and that buffer has to be the first of the receive mode's data (tcm_groups.py
 * --hdx). The kernel stack's guard wants it aligned to 128, so the buffer is rounded up to that when it is used
 * (aux_rx_stack()).
 */
#define AUX_RX_STACK 2048
static uint8_t aux_rx_stack_mem[K_KERNEL_STACK_RESERVED + AUX_RX_STACK + 128]
	ESP_SDR_DATA_F(RXMODE, aux_rx_stack_mem, NOINIT) __aligned(32);

static k_thread_stack_t *aux_rx_stack(void)
{
	return (k_thread_stack_t *)ROUND_UP((uintptr_t)aux_rx_stack_mem, 128U);
}
#endif

static void aux_start(k_thread_stack_t *stack, size_t size, k_thread_entry_t entry, int prio, int cpu)
{
	aux_stop = false;
	k_thread_create(&aux_thread, stack, size, entry, NULL, NULL, NULL, prio, 0, K_FOREVER);
#if defined(CONFIG_SMP)
	if (cpu >= 0) {
		zassert_ok(k_thread_cpu_pin(&aux_thread, cpu));
	}
#else
	ARG_UNUSED(cpu);
#endif
	aux_started = true;
	k_thread_start(&aux_thread);
}

static void __maybe_unused aux_end(void)
{
	aux_stop = true;
	if (aux_started) {
		zassert_ok(k_thread_join(&aux_thread, K_SECONDS(2)));
		aux_started = false;
	}
}

static void suite_after(void *fixture)
{
	ARG_UNUSED(fixture);
	aux_stop = true;
	if (aux_started) {
		(void)k_thread_join(&aux_thread, K_SECONDS(2));
		aux_started = false;
	}
}
#define SUITE_AFTER suite_after
#else
#define SUITE_AFTER NULL
#endif

ZTEST_SUITE(esp_sdr_diag16_api, NULL, suite_setup, NULL, SUITE_AFTER, NULL);

ZTEST(esp_sdr_diag16_api, test_bad_configs)
{
	static const int8_t reserved[ESP_SDR_DIAG16_PINS] = {
		29, 21, 22, 23, 24, 25, 47, 48, 36, 37, 38, 39, 40, 42, 43, 44,
	};
	struct esp_sdr_diag16_cfg cfg = {.rate_hz = 20000000U, .seconds = 1U, .sink = sink};

	zassert_equal(esp_sdr_diag16_run(NULL, NULL), -EINVAL);
	cfg.sink = NULL;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "a sink is required");
	cfg.sink = sink;
	cfg.rate_hz = 80000000U;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "above the ring's top rate");
	cfg.rate_hz = 3000000U;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "no divider of 160 MHz");
	cfg.rate_hz = 32000000U;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "an odd divider of 160 MHz");
	cfg.rate_hz = 500000U;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "too large a divider");
	cfg.rate_hz = 20000000U;
	cfg.wake_nodes = CONFIG_ESP_SDR_DIAG16_RING_KB / 4U / 2U + 1U;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "waking too rarely to keep up");
	cfg.wake_nodes = 0U;
	cfg.pins = reserved;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "GPIO 29 is not bonded");
}

static void check_rate(uint32_t rate)
{
	struct esp_sdr_diag16_stats s = {0};
	uint64_t want = (uint64_t)rate * 2U * 2U;
	int ret;

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	ret = run(rate, 2U, &s);
	zassert_ok(ret, "%u S/s: run failed (%d)", rate, ret);
	zassert_false(s.phase_bad, "%u S/s: no clean sampling phase", rate);
	zassert_false(s.overrun, "%u S/s: the interrupt fell behind", rate);
	zassert_equal(s.skips, 0, "%u S/s: the consumer fell behind %u times", rate, s.skips);
	zassert_equal(c.gaps, 0, "%u S/s: the sink saw %u gaps", rate, c.gaps);
	zassert_equal(s.byte_rate, rate * 2U);
	/* A second's worth off at most: the phase check and the stop come on top of the two. */
	zassert_true(s.bytes + rate * 2U >= want, "%u S/s: only %llu bytes", rate, s.bytes);
	zassert_true(abs(s.ppm_x100) < 10000, "%u S/s: %d ppm/100 against the timer", rate,
		     s.ppm_x100);
	zassert_equal(c.hole_bad, 0, "%u S/s: the DMA wrote into the hole", rate);
	zassert_equal(c.node_bad, 0, "%u S/s: %u nodes unfinished or stale by the API", rate,
		      c.node_bad);
	zassert_true(c.scanned > 0U, "%u S/s: nothing to look at", rate);
	zassert_true(c.large <= LARGE_MAX, "%u S/s: %u large samples of %u nodes, %u slips", rate,
		     c.large, c.scanned, s.phase_tries);
}

ZTEST(esp_sdr_diag16_api, test_40_msps)
{
	check_rate(40000000U);
}

ZTEST(esp_sdr_diag16_api, test_20_msps)
{
	check_rate(20000000U);
}

ZTEST(esp_sdr_diag16_api, test_10_msps)
{
	check_rate(10000000U);
}

ZTEST(esp_sdr_diag16_api, test_5_msps)
{
	check_rate(5000000U);
}

#if defined(CONFIG_ESP_SDR_S31_HDX)
extern uint8_t __esp_sdr_hdx_start[];
extern uint8_t __esp_sdr_ring_start[];

/*
 * The half duplex layout's invariant: nothing a ring run needs outlives a transmit run. A transmit run
 * plays and zeroes TCM groups 1 and 2 (the receive mode's data and the ring); the next run must rebuild its
 * descriptors and slab pool, and leave the guard of group 3's foot and the part of group 1 above the
 * receive data alone.
 */
ZTEST(esp_sdr_diag16_api, test_half_duplex_survives_a_transmit_run)
{
	const uintptr_t g1 = (uintptr_t)__esp_sdr_hdx_start;
	const uintptr_t g2_end = (uintptr_t)__esp_sdr_ring_start + CONFIG_ESP_SDR_DIAG16_RING_KB * 1024U;

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	esp_sdr_hdx_guard_arm();
	esp_sdr_hdx_free_arm();
	check_rate(20000000U);
	zassert_equal(esp_sdr_hdx_free_check("first run"), 0U, "the first run wrote above the receive data");
	zassert_equal(esp_sdr_hdx_guard_check("first run"), 0U, "the first run wrote to the foot of group 3");

	/* what a transmit run leaves in both groups */
	for (uintptr_t a = g1; a < g2_end; a += 4U) {
		*(volatile uint32_t *)a = 0x5a5a5a5aU ^ (uint32_t)a;
	}

	esp_sdr_hdx_free_arm();
	check_rate(20000000U);
	zassert_equal(esp_sdr_hdx_free_check("after the transmit run"), 0U,
		      "the run after a transmit run wrote above the receive data");
	zassert_equal(esp_sdr_hdx_guard_check("after the transmit run"), 0U,
		      "the run after a transmit run wrote to the foot of group 3");
	/* the check disarmed: a transmit run's overwriting is not reported by a later one */
	for (uintptr_t a = g1; a < g2_end; a += 4U) {
		*(volatile uint32_t *)a = 0U;
	}
	zassert_equal(esp_sdr_hdx_free_check("no arming"), 0U);
}
#endif

#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
/*
 * 80 MS/s, a byte a sample (cfg.wide4). The start tests both synchroniser edges against dump engine bursts
 * and keeps the clean one; this checks what it reports, the run (80 MB/s, no gap, no overflow, no DMA
 * error), and the run itself against a burst of the engine taken while it goes (esp_sdr_diag16_ring_burst(),
 * which in the half duplex layout takes it in TCM group 1, at the start of the receive mode's data, between
 * two descriptor accesses of the ring's DMA).
 */
#define W4_RATE      80000000U
#define W4_SECONDS   3U
#define W4_NREF      768U
/* the tries of the start's check of the run, the ones the timing spoilt included (W4_VATTEMPTS in esp_sdr_diag16.c) */
#define W4_VATTEMPTS 10U
#define W4_SNAP_NODES 8U
#define W4_PROBE     64U
#define W4_DMA_ERR   0x7cU

struct w4_check {
	uint64_t expect;
	uint32_t gaps, nodes, node_bad, flat, bursts;
	/* From the call of the start to the sink's first node, in us (w4_t0). */
	uint32_t first_us;
	/* Bit changes between neighbouring samples of the nodes after a burst and of the ones half a lap away, and how many nodes. */
	uint32_t act_after, act_away, n_after, n_away;
	/* The window of the run. */
	uint8_t lsb;
	/* The burst taken at one node and the stream's nodes that follow it, searched after the run. */
	bool looked;
	int burst_ret;
	/* Calls that saw no descriptor change of the DMA in time (-EAGAIN, half duplex), and the node count of the one that took it. */
	uint32_t eagain, looked_at;
	unsigned int snap_n;
	uint64_t snap_index;
};

static struct w4_check wc;
/* the cycle count at the call of the start that w4_sink() times its first node from */
static uint32_t w4_t0;

/*
 * Not in the image's .bss: in the half duplex layout group 0 is the image's alone, and these live as long as a run:
 * the receive mode's data (group 1, after the library's own; ordinary memory elsewhere).
 */
/*
 * One buffer for the burst's words, its bytes and the stream's nodes: what esp_sdr_diag16_ring_verify() takes as scratch (the
 * three parts are the ones it lays out in it, ESP_SDR_DIAG16_VERIFY_SCRATCH), which the tests of the burst beside the ring use
 * apart from it. (In the capture bank layouts the image's data is TCM, which has no room for another 36 KB.)
 */
static uint8_t w4_scratch[ESP_SDR_DIAG16_VERIFY_SCRATCH] __aligned(4) ESP_SDR_DATA_F(RXMODE, w4_scratch, NOINIT);
#define w4_words ((uint32_t *)w4_scratch)
#define w4_ref   (w4_scratch + W4_NREF * sizeof(uint32_t))
#define w4_snap  (w4_ref + W4_NREF)
#define W4_SNAP_BYTES (W4_SNAP_NODES * ESP_SDR_DIAG16_PAYLOAD)
BUILD_ASSERT(W4_NREF == ESP_SDR_DIAG16_VERIFY_REF && W4_SNAP_NODES == ESP_SDR_DIAG16_VERIFY_NODES,
	     "the tests' parts are the verify scratch's");

/*
 * A burst, as a byte of the window, and the node the sink is at; the following nodes are copied as they come.
 * No descriptor change of the DMA within the 120 us the call waits (-EAGAIN, half duplex) is asked again at the
 * next node; a burst that ran too long for the ring's DMA (-ETIME) or any other error fails the test.
 */
static void w4_look(struct w4_check *ck, const uint8_t *node, uint64_t index)
{
	struct esp_sdr_diag16_mode m;
	int ret = esp_sdr_diag16_ring_burst(w4_words, W4_NREF);

	if (ret == -EAGAIN) {
		ck->eagain++;
		return;
	}
	ck->looked = true;
	ck->burst_ret = ret;
	ck->looked_at = ck->nodes;
	if (ret != 0) {
		return;
	}
	(void)esp_sdr_diag16_mode_get(&m);
	for (size_t k = 0; k < W4_NREF; k++) {
		w4_ref[k] = (uint8_t)(((((w4_words[k] >> 10) >> m.lsb) & 15U) << 4) |
				      ((w4_words[k] >> m.lsb) & 15U));
	}
	memcpy(w4_snap, node + ESP_SDR_DIAG16_HOLE, ESP_SDR_DIAG16_PAYLOAD);
	ck->snap_index = index;
	ck->snap_n = 1U;
}

/*
 * 1 for a node whose first 256 samples are one byte. Noise is never that, at a window that sees it: from lsb 3
 * on it stays within a step or two of zero and can be.
 */
static unsigned int w4_flat(const struct w4_check *ck, const uint8_t *s)
{
	unsigned int same = 0U;

	for (unsigned int j = 1U; j < 256U; j++) {
		same += s[j] == s[0];
	}
	return ck->lsb <= 2U && same == 255U ? 1U : 0U;
}

static void w4_sink(void *user, uint8_t *node, uint64_t index)
{
	struct w4_check *ck = user;
	const uint8_t *s = node + ESP_SDR_DIAG16_HOLE;

	if (index != ck->expect) {
		ck->gaps++;
	}
	ck->expect = index + ESP_SDR_DIAG16_PAYLOAD;
	if (esp_sdr_diag16_produced() < index + ESP_SDR_DIAG16_PAYLOAD ||
	    !esp_sdr_diag16_node_valid(index)) {
		ck->node_bad++;
	}
	if (ck->nodes++ == 0U) {
		struct esp_sdr_diag16_mode m;

		ck->first_us = k_cyc_to_us_floor32(k_cycle_get_32() - w4_t0);

		(void)esp_sdr_diag16_mode_get(&m);
		ck->lsb = m.lsb;
	}
	ck->flat += w4_flat(ck, s);
	if (ck->snap_n != 0U && ck->snap_n < W4_SNAP_NODES &&
	    index == ck->snap_index + (uint64_t)ck->snap_n * ESP_SDR_DIAG16_PAYLOAD) {
		memcpy(w4_snap + ck->snap_n * ESP_SDR_DIAG16_PAYLOAD, s, ESP_SDR_DIAG16_PAYLOAD);
		ck->snap_n++;
	}
	if (!ck->looked && ck->nodes >= 200U) {
		w4_look(ck, node, index);
	}
}

static inline uint32_t load32(const uint8_t *p)
{
	uint32_t v;

	memcpy(&v, p, sizeof(v));
	return v;
}

/* The burst in the copied nodes: where (-1 if nowhere) and how many of its samples differ. */
static int w4_find_burst(uint32_t *bad)
{
	uint32_t best = UINT32_MAX;
	int at = -1;

	for (size_t o = 0; o + W4_NREF <= W4_SNAP_BYTES && best != 0U; o++) {
		uint32_t e = 0U;

		for (size_t k = 0; k < W4_PROBE && e <= best; k += 4U) {
			e += (uint32_t)__builtin_popcount(load32(w4_snap + o + k) ^ load32(w4_ref + k));
		}
		if (e < best) {
			best = e;
			at = (int)o;
		}
	}
	if ((uint64_t)best * 100U > (uint64_t)W4_PROBE * 8U * 35U) {
		return -1;
	}
	*bad = 0U;
	for (size_t k = 0; k < W4_NREF; k++) {
		*bad += w4_snap[(size_t)at + k] != w4_ref[k];
	}
	return at;
}

/*
 * A start that finds no clean edge (-EIO) is refused by design: on some boots the clean edge shows wrong samples
 * now and then (6 of some 90 boots on the one board, doc/samples/rings.md), and an application starts again. So
 * does the test, twice at most, and says so, with what the start found, when (the board's uptime) and how hot
 * the chip is, for what it might correlate with. The retries of the whole suite are counted: above
 * W4_RETRIES_MAX test_zy_start_summary fails, the board having no clean edge for a while.
 */
#define W4_RETRIES     2U
#define W4_RETRIES_MAX 4U
static unsigned int w4_starts, w4_retried;

static void w4_log_start(const char *what, int ret, const struct esp_sdr_diag16_stats *s)
{
	const struct esp_sdr_diag16_mode *m = &s->mode;
	int16_t dc = 0;
	int tret = esp_sdr_get_temp_dc(&dc);

	w4_starts++;
	TC_PRINT("80 MS/s %s (%d) at %lld ms, die %d.%d C%s: edge %u windows %u ok %u dirty %u lost %u, edge 1: %u wrong %u dirty "
		 "%u lost, edge 2: %u wrong %u dirty %u lost, burst err %d, verified %d, verify_bad %u, ring bursts %u late %u "
		 "own %u us, verify skipped %u, first node %u us after the call\n",
		 what, ret, k_uptime_get(), tret == 0 ? dc / 10 : 0, tret == 0 ? abs(dc) % 10 : 0,
		 tret == 0 ? "" : " (not read)", m->sync_edge, m->windows, m->windows_ok, m->windows_dirty,
		 m->windows_lost, m->edge_bad[0], m->edge_dirty[0], m->edge_lost[0], m->edge_bad[1],
		 m->edge_dirty[1], m->edge_lost[1], m->burst_err, m->verified, m->verify_bad, m->bursts,
		 m->bursts_late, m->burst_own_us_max, m->verify_skipped, wc.first_us);
}

static int w4_run_cfg(const struct esp_sdr_diag16_cfg *cfg, struct esp_sdr_diag16_stats *s)
{
	int ret;

	for (unsigned int t = 0;; t++) {
		memset(cfg->user, 0, sizeof(wc));
		w4_t0 = k_cycle_get_32();
		ret = esp_sdr_diag16_run(cfg, s);
		if (ret != -EIO || t == W4_RETRIES) {
			w4_log_start(ret == 0 ? "start" : "start failed", ret, s);
			return ret;
		}
		w4_retried++;
		w4_log_start("start refused, again", ret, s);
	}
}

static int w4_run(uint32_t seconds, int lsb, struct esp_sdr_diag16_stats *s)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = W4_RATE,
		.wide4 = true,
		.lsb = (int8_t)lsb,
		.seconds = seconds,
		.sink = w4_sink,
		.user = &wc,
	};

	return w4_run_cfg(&cfg, s);
}

static void w4_check_run(const struct esp_sdr_diag16_stats *s, int ret, uint32_t seconds)
{
	uint64_t want = (uint64_t)W4_RATE * seconds;

	zassert_ok(ret, "80 MS/s: run failed (%d)", ret);
	zassert_true(s->mode.sync_edge == ESP_SDR_DIAG16_SYNC_NEG ||
			     s->mode.sync_edge == ESP_SDR_DIAG16_SYNC_POS,
		     "80 MS/s: no sync edge reported (%u)", s->mode.sync_edge);
	zassert_true(s->mode.lsb >= ESP_SDR_DIAG16_LSB_MIN && s->mode.lsb <= ESP_SDR_DIAG16_LSB_MAX,
		     "80 MS/s: lsb %u", s->mode.lsb);
	zassert_true(s->mode.windows_ok >= 3U, "80 MS/s: only %u clean bursts", s->mode.windows_ok);
	/*
	 * Where there is a capture bank the start checked the run against a burst; half duplex has none to spare.
	 * A reference of one byte (no bit of the window changes) verifies nothing and is no refusal either; the
	 * receiver's noise changes the bits of every window on cb1, so it is only held back from the windows at
	 * bit 4 and up, where it could be.
	 */
	if (IS_ENABLED(CONFIG_ESP_SDR_S31_HDX)) {
		zassert_false(s->mode.verified, "80 MS/s: half duplex checks no run at its start");
	} else if (s->mode.lsb <= 3U) {
		zassert_true(s->mode.verified, "80 MS/s: run not checked at its start (window at %u, %u skipped)",
			     s->mode.lsb, s->mode.verify_skipped);
	}
	zassert_false(s->overrun, "80 MS/s: the interrupt fell behind");
	zassert_equal(s->skips, 0, "80 MS/s: the consumer fell behind %u times", s->skips);
	zassert_equal(s->dma_raw & W4_DMA_ERR, 0U, "80 MS/s: DMA status 0x%x", s->dma_raw);
	zassert_equal(wc.gaps, 0, "80 MS/s: the sink saw %u gaps", wc.gaps);
	zassert_equal(wc.node_bad, 0, "80 MS/s: %u nodes unfinished or stale by the API", wc.node_bad);
	zassert_equal(wc.flat, 0, "80 MS/s: %u nodes that are one byte", wc.flat);
	zassert_equal(s->byte_rate, W4_RATE, "80 MS/s: byte rate %u", s->byte_rate);
	/* A second's worth off at most: the edge test and the stop come on top. */
	zassert_true(s->bytes + W4_RATE >= want, "80 MS/s: only %llu bytes", s->bytes);
	zassert_true(abs(s->ppm_x100) < 10000, "80 MS/s: %d ppm/100 against the timer", s->ppm_x100);
	zassert_true(wc.nodes > want / ESP_SDR_DIAG16_PAYLOAD / 2U, "80 MS/s: %u nodes", wc.nodes);
}

ZTEST(esp_sdr_diag16_api, test_80_msps_wide4)
{
	struct esp_sdr_diag16_stats s = {0};
	struct esp_sdr_diag16_mode m;
	int ret;

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	ret = w4_run(W4_SECONDS, ESP_SDR_DIAG16_LSB_AUTO, &s);
	TC_PRINT("80 MS/s: edge %u lsb %u (auto %d) windows %u clean %u dirty %u lost %u other_bad %u "
		 "ref at %u..%u start %d (0.1 us) bytes %llu ppm/100 %d dma 0x%x\n",
		 s.mode.sync_edge, s.mode.lsb, s.mode.lsb_auto, s.mode.windows, s.mode.windows_ok,
		 s.mode.windows_dirty, s.mode.windows_lost, s.mode.other_bad, s.mode.ref_at_min,
		 s.mode.ref_at_max, s.mode.start_x10us_max, s.bytes, s.ppm_x100, s.dma_raw);
	w4_check_run(&s, ret, W4_SECONDS);
	zassert_true(s.mode.lsb_auto);
	zassert_true(esp_sdr_diag16_mode_get(&m));
	zassert_equal(m.sync_edge, s.mode.sync_edge);
	/* The run itself against a burst of the engine, taken while it went. */
	{
		uint32_t bad = 0U;
		int at;

		zassert_true(wc.looked, "80 MS/s: no burst taken (%u refused by the DMA's place)", wc.eagain);
		zassert_ok(wc.burst_ret, "80 MS/s: the burst failed (%d)", wc.burst_ret);
		zassert_equal(wc.snap_n, W4_SNAP_NODES, "80 MS/s: %u of %u nodes copied", wc.snap_n,
			      W4_SNAP_NODES);
		at = w4_find_burst(&bad);
		TC_PRINT("80 MS/s: burst at node %u after %u refused, found at %d, %u of %u samples differ\n",
			 wc.looked_at, wc.eagain, at, bad, W4_NREF);
		zassert_true(at >= 0, "80 MS/s: the burst is not in the stream");
		zassert_equal(bad, 0U, "80 MS/s: %u samples differ from the burst", bad);
	}
}

/* A set window, and every start: the same edge each time, no gap, the window as asked. */
ZTEST(esp_sdr_diag16_api, test_80_msps_every_start)
{
	uint8_t edge = 0U;

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	for (unsigned int k = 0; k < 6U; k++) {
		struct esp_sdr_diag16_stats s = {0};
		int lsb = ESP_SDR_DIAG16_LSB_MIN + (int)(k % 5U);
		int ret = w4_run(1U, lsb, &s);

		TC_PRINT("80 MS/s start %u: edge %u lsb %u windows %u other_bad %u\n", k,
			 s.mode.sync_edge, s.mode.lsb, s.mode.windows, s.mode.other_bad);
		w4_check_run(&s, ret, 1U);
		zassert_equal(s.mode.lsb, lsb, "start %u: lsb %u asked %d", k, s.mode.lsb, lsb);
		zassert_false(s.mode.lsb_auto);
		if (k == 0U) {
			edge = s.mode.sync_edge;
		}
		zassert_equal(s.mode.sync_edge, edge, "start %u: the clean edge changed", k);
	}
}

ZTEST(esp_sdr_diag16_api, test_80_msps_bad_configs)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = W4_RATE, .wide4 = true, .lsb = ESP_SDR_DIAG16_LSB_AUTO, .seconds = 1U,
		.sink = w4_sink, .user = &wc,
	};

	/* 80 MS/s only with wide4, and wide4 only at 80 */
	cfg.wide4 = false;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL);
	cfg.wide4 = true;
	cfg.rate_hz = 40000000U;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL);
	cfg.rate_hz = W4_RATE;
	cfg.lsb = 0;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL);
	cfg.lsb = ESP_SDR_DIAG16_LSB_MAX + 1;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL);
	cfg.lsb = ESP_SDR_DIAG16_LSB_AUTO;
	cfg.dc_correct = true;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL);
}

/*
 * A burst of the engine beside the ring (esp_sdr_diag16_ring_burst()) every lap of the ring (32 nodes, 1.6 ms)
 * for the run's 3 s: the ring must not notice. In the half duplex layout the burst owns the group the ring's
 * descriptors are in for its length, and the ring dies if that covers one of the DMA's descriptor accesses.
 */
static void burst_sink(void *user, uint8_t *node, uint64_t index)
{
	struct w4_check *ck = user;
	const uint8_t *s = node + ESP_SDR_DIAG16_HOLE;
	const unsigned int lap = ck->nodes % 32U;

	if (index != ck->expect) {
		ck->gaps++;
	}
	ck->expect = index + ESP_SDR_DIAG16_PAYLOAD;
	if (ck->nodes == 0U) {
		struct esp_sdr_diag16_mode m;

		(void)esp_sdr_diag16_mode_get(&m);
		ck->lsb = m.lsb;
	}
	/*
	 * What the ring carries after a burst is what it carried before: no node a byte throughout, and no step
	 * in the activity of the samples (a gain transient of the receiver, the engine left stopped).
	 */
	ck->flat += w4_flat(ck, s);
	if ((lap >= 1U && lap <= 3U) || (lap >= 15U && lap <= 17U)) {
		uint32_t act = 0U;

		for (unsigned int j = 1U; j < 256U; j++) {
			act += (uint32_t)__builtin_popcount((unsigned int)(s[j] ^ s[j - 1U]));
		}
		if (lap <= 3U) {
			ck->act_after += act;
			ck->n_after++;
		} else {
			ck->act_away += act;
			ck->n_away++;
		}
	}
	if (++ck->nodes % 32U == 0U) {
		int ret = esp_sdr_diag16_ring_burst(w4_words, W4_NREF);

		if (ret == 0) {
			ck->bursts++;
		} else if (ret == -EAGAIN) {
			ck->eagain++;
		} else {
			ck->burst_ret = ret;
		}
	}
}

static void bursts_beside_the_ring(void)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = W4_RATE,
		.wide4 = true,
		.lsb = ESP_SDR_DIAG16_LSB_AUTO,
		.seconds = W4_SECONDS,
		.sink = burst_sink,
		.user = &wc,
	};
	struct esp_sdr_diag16_stats s = {0};
	uint32_t strays = 0U;
	int ret;

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	/*
	 * A canary: the 32 KB of the scratch that this test does not use (the stream's nodes of w4_look(), which burst_sink() does
	 * not call), which in the half duplex layout lie in the first 64 KB of group 1, where an engine that was given the group
	 * while it still ran wrote words of its own at its circular index (a burst's start, the DIAG_RING_WORDS of the ring's setting).
	 */
	memset(w4_snap, 0xa5, W4_SNAP_BYTES);
	ret = w4_run_cfg(&cfg, &s);
	for (size_t k = 0; k < W4_SNAP_BYTES; k++) {
		strays += w4_snap[k] != 0xa5U;
	}
	TC_PRINT("80 MS/s bursts: %u bytes of the canary in group 1 changed by %u bursts\n", strays, wc.bursts);
	TC_PRINT("80 MS/s bursts: %u taken, %u refused, last error %d, nodes %u, gaps %u, bytes %llu, "
		 "%u late, longest %u us\n", wc.bursts, wc.eagain, wc.burst_ret, wc.nodes, wc.gaps, s.bytes,
		 s.mode.bursts_late, s.mode.burst_own_us_max);
	zassert_ok(ret, "the ring did not survive the bursts (%d)", ret);
	zassert_equal(strays, 0U, "the bursts wrote %u bytes of their own where nothing of theirs belongs", strays);
	zassert_ok(wc.burst_ret);
	zassert_equal(wc.gaps, 0U);
	zassert_equal(s.skips, 0U);
	zassert_false(s.overrun);
	zassert_equal(s.dma_raw & W4_DMA_ERR, 0U, "DMA status 0x%x", s.dma_raw);
	zassert_true(s.bytes + W4_RATE >= (uint64_t)W4_RATE * W4_SECONDS, "only %llu bytes", s.bytes);
	zassert_true(wc.bursts >= wc.nodes / 32U * 9U / 10U, "%u of %u laps took a burst", wc.bursts,
		     wc.nodes / 32U);
	zassert_equal(wc.flat, 0U, "%u nodes that are one byte", wc.flat);
	/* Per node the same, within a factor of two (where the window sees noise at all). */
	if (wc.n_after > 100U && wc.n_away > 100U && wc.act_away / wc.n_away > 100U) {
		const uint32_t a = wc.act_after / wc.n_after, b = wc.act_away / wc.n_away;

		TC_PRINT("80 MS/s bursts: activity per node %u after a burst, %u away from one\n", a, b);
		zassert_true(a * 2U > b && b * 2U > a, "the samples after a burst differ from the others: %u and %u", a, b);
	}
	zassert_equal(s.mode.bursts_late, 0U, "%u bursts ran too long for the DMA", s.mode.bursts_late);
}

ZTEST(esp_sdr_diag16_api, test_80_msps_bursts_beside_the_ring)
{
	bursts_beside_the_ring();
}

#if defined(CONFIG_SMP)
/*
 * With the other core busy (loads and stores in the memory the CPUs share with the DMA, as a consumer's
 * copy would): the edge test's bursts, the starts, and the burst beside the ring, for which the other core is
 * stopped and let go again each time, all as with it idle.
 */
static volatile uint32_t busy_sum;
static uint32_t busy_mem[2048] ESP_SDR_DATA_F(SCRATCH, busy_mem, NOINIT);

static void busy_fn(void *a, void *b, void *c)
{
	uint32_t sum = 0U;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	while (!aux_stop) {
		for (unsigned int k = 0; k < ARRAY_SIZE(busy_mem); k++) {
			busy_mem[k] += sum + k;
			sum ^= busy_mem[(k * 7U) % ARRAY_SIZE(busy_mem)];
		}
		busy_sum = sum;
	}
}

ZTEST(esp_sdr_diag16_api, test_80_msps_with_the_other_core_busy)
{
	struct esp_sdr_diag16_stats s = {0};
	uint8_t edge = 0U;

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	aux_start(aux_stack, K_KERNEL_STACK_SIZEOF(aux_stack), busy_fn, K_PRIO_PREEMPT(10), 1);
	k_msleep(10);
	for (unsigned int k = 0; k < 6U; k++) {
		int ret = w4_run(1U, ESP_SDR_DIAG16_LSB_MIN + (int)(k % 5U), &s);

		TC_PRINT("80 MS/s start %u, other core busy: edge %u lsb %u windows %u ok %u dirty %u lost %u "
			 "other_bad %u ref at %u..%u start %d (0.1 us)\n", k, s.mode.sync_edge, s.mode.lsb,
			 s.mode.windows, s.mode.windows_ok, s.mode.windows_dirty, s.mode.windows_lost,
			 s.mode.other_bad, s.mode.ref_at_min, s.mode.ref_at_max, s.mode.start_x10us_max);
		w4_check_run(&s, ret, 1U);
		if (k == 0U) {
			edge = s.mode.sync_edge;
		}
		zassert_equal(s.mode.sync_edge, edge, "start %u: the clean edge changed", k);
	}
	bursts_beside_the_ring();
	aux_end();
}
#endif

#if defined(CONFIG_ESP_SDR_S31_HDX)
/* The library's DAC reader calls (esp_sdr_priv.h), as apps/vrt_49_2's transmit path without RF has them. */
int esp_sdr_s31_dac_start(unsigned int rate_code, uint32_t ctrl, uint32_t *t0);
void esp_sdr_s31_dac_stop(void);

#define DAC_RATE_20 3U
#define DAC_RUN     BIT(31)
#define DAC_LOOP    BIT(19)
#define DAC_WORDS   32768U

/*
 * Receive, transmit, receive: the transmit run is the half duplex image's with the chain off (so no RF): both
 * groups zeroed, the DAC reader playing group 2 for 30 ms, then the ring again. Every start tests the edge
 * again, the one that was clean last first: the edge must be the same after the transmit run (the library
 * does not keep it: a start always tests, and finds the last edge in 3 windows when it is still the clean one).
 * With the chain on the PLL and the LO may move, which this cannot show.
 */
ZTEST(esp_sdr_diag16_api, test_80_msps_edge_across_a_transmit_run)
{
	const uintptr_t g1 = (uintptr_t)__esp_sdr_hdx_start;
	const uintptr_t g2_end = (uintptr_t)__esp_sdr_ring_start + CONFIG_ESP_SDR_DIAG16_RING_KB * 1024U;
	struct esp_sdr_diag16_stats s = {0};
	uint8_t edge;

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	zassert_ok(w4_run(1U, ESP_SDR_DIAG16_LSB_AUTO, &s));
	edge = s.mode.sync_edge;
	for (unsigned int k = 0; k < 6U; k++) {
		uint32_t t0;

		memset((void *)g1, 0, g2_end - g1);
		zassert_ok(esp_sdr_s31_dac_start(DAC_RATE_20, DAC_RUN | DAC_LOOP | DAC_WORDS, &t0));
		k_msleep(30);
		esp_sdr_s31_dac_stop();
		zassert_ok(w4_run(1U, ESP_SDR_DIAG16_LSB_AUTO, &s), "receive %u after a transmit run", k);
		TC_PRINT("80 MS/s after transmit %u: edge %u (was %u) windows %u ok %u dirty %u lost %u other_bad %u\n",
			 k, s.mode.sync_edge, edge, s.mode.windows, s.mode.windows_ok, s.mode.windows_dirty,
			 s.mode.windows_lost, s.mode.other_bad);
		w4_check_run(&s, 0, 1U);
		zassert_equal(s.mode.sync_edge, edge, "transmit run %u: the clean edge changed", k);
	}
}
#endif

/* 8+8 after 80 MS/s: the synchronisers and the IO MUX clock are back as they were. */
ZTEST(esp_sdr_diag16_api, test_8_8_after_wide4)
{
	struct esp_sdr_diag16_stats s = {0};
	struct esp_sdr_diag16_mode m;

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	zassert_ok(w4_run(1U, ESP_SDR_DIAG16_LSB_AUTO, &s));
	check_rate(40000000U);
	zassert_false(esp_sdr_diag16_mode_get(&m), "an 8+8 run reports no wide4 mode");
	zassert_equal(m.sync_edge, 0U);
}

#if DT_NODE_HAS_PROP(DT_PATH(zephyr_user), esp_sdr_diag_pads)
static const int8_t def_pins[ESP_SDR_DIAG16_PINS] = DT_PROP(DT_PATH(zephyr_user), esp_sdr_diag_pads);
#else
static const int8_t def_pins[ESP_SDR_DIAG16_PINS] = {
	20, 21, 22, 23, 24, 25, 47, 48, 36, 37, 38, 39, 40, 42, 43, 44,
};
#endif

/*
 * What a start may touch of the pads and the clock and must give back: the synchroniser stages of every pad
 * and the IO MUX clock's register.
 */
struct pads_snap {
	uint8_t sync[ESP_SDR_DIAG16_PINS][2];
	uint32_t iomux;
};

static void pads_snap_take(const int8_t *pins, struct pads_snap *p)
{
	for (unsigned int k = 0; k < ESP_SDR_DIAG16_PINS; k++) {
		p->sync[k][0] = (uint8_t)GPIO.pin[pins[k]].sync1_bypass;
		p->sync[k][1] = (uint8_t)GPIO.pin[pins[k]].sync2_bypass;
	}
	p->iomux = HP_SYS_CLKRST.iomux_ctrl0.val;
}

static void pads_snap_same(const int8_t *pins, const struct pads_snap *was, const char *what)
{
	struct pads_snap now;

	pads_snap_take(pins, &now);
	for (unsigned int k = 0; k < ESP_SDR_DIAG16_PINS; k++) {
		zassert_equal(now.sync[k][0], was->sync[k][0], "%s: pad %d's first synchroniser stage changed", what,
			      pins[k]);
		zassert_equal(now.sync[k][1], was->sync[k][1], "%s: pad %d's second synchroniser stage changed", what,
			      pins[k]);
	}
	zassert_equal(now.iomux, was->iomux, "%s: the IO MUX clock register changed (0x%x, was 0x%x)", what, now.iomux,
		      was->iomux);
}

/*
 * A pad twice in the list would be two lines on one pad, and a start would save, and so restore, what it had
 * written itself: refused, with 8+8 as well.
 */
ZTEST(esp_sdr_diag16_api, test_duplicate_pins_are_refused)
{
	int8_t pins[ESP_SDR_DIAG16_PINS];
	struct pads_snap was;
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = W4_RATE, .wide4 = true, .lsb = ESP_SDR_DIAG16_LSB_AUTO, .seconds = 1U, .sink = w4_sink,
		.user = &wc, .pins = pins,
	};

	memcpy(pins, def_pins, sizeof(pins));
	pads_snap_take(pins, &was);
	pins[1] = pins[0];
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "two pads one, 80 MS/s");
	cfg.rate_hz = 20000000U;
	cfg.wide4 = false;
	cfg.sink = sink;
	cfg.user = &c;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "two pads one, 8+8");
	pins[1] = def_pins[1];
	pins[15] = pins[0];
	cfg.wide4 = true;
	cfg.rate_hz = W4_RATE;
	cfg.sink = w4_sink;
	cfg.user = &wc;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "the first and the last the same");
	/* nothing of those starts is left: the refusal comes before a pad is touched */
	pads_snap_same(def_pins, &was, "after the refused duplicates");
	check_rate(20000000U);
}

/*
 * A reference that is one byte throughout (no bit of the window changes) shows nothing: the start goes through,
 * whether verified or not, and says which. Not reachable on cb1: with the window at bit 6 and gain 0 to 10 the
 * receiver's noise still changes the window's bits (the start's own window test needs that, too), so this
 * guards the start at the least sensitive window and prints what the check made of it.
 */
ZTEST(esp_sdr_diag16_api, test_80_msps_quiet_window_is_no_refusal)
{
	struct esp_sdr_diag16_stats s = {0};
	int ret;

	zassert_ok(esp_sdr_rx_set_gain(10));
	ret = w4_run(1U, ESP_SDR_DIAG16_LSB_MAX, &s);
	w4_log_start("start at a quiet window", ret, &s);
	zassert_ok(ret, "a quiet window refused the start (%d)", ret);
	zassert_equal(s.mode.lsb, ESP_SDR_DIAG16_LSB_MAX);
	zassert_equal(s.mode.verify_bad, 0U);
	TC_PRINT("80 MS/s: window at bit %u, gain 10: verified %d, %u tries skipped\n", s.mode.lsb, s.mode.verified,
		 s.mode.verify_skipped);
}

/* A forced edge that is none, or one without wide4, is refused. */
ZTEST(esp_sdr_diag16_api, test_bad_forced_edges_are_refused)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = W4_RATE, .wide4 = true, .lsb = ESP_SDR_DIAG16_LSB_AUTO, .seconds = 1U, .sink = w4_sink,
		.user = &wc, .force_edge = 3U,
	};

	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "an edge that is none");
	cfg.force_edge = ESP_SDR_DIAG16_SYNC_POS;
	cfg.wide4 = false;
	cfg.rate_hz = 20000000U;
	cfg.sink = sink;
	cfg.user = &c;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "an edge forced without wide4");
	check_rate(20000000U);
}

/*
 * cfg.lsb_margin: windows above the level's choice, with lsb auto, the sum capped at the highest window. A margin of 4 is
 * the highest whatever the level chose (it is 2 at the least), one of 1 is one above a choice that is at least 2; the other
 * way round is a bad configuration: a margin with a fixed lsb, or without wide4.
 */
ZTEST(esp_sdr_diag16_api, test_80_msps_lsb_margin)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = W4_RATE,
		.wide4 = true,
		.lsb = ESP_SDR_DIAG16_LSB_AUTO,
		.lsb_margin = 4U,
		.seconds = 1U,
		.sink = w4_sink,
		.user = &wc,
	};
	struct esp_sdr_diag16_stats s = {0};

	zassert_ok(esp_sdr_rx_set_gain(71));
	zassert_ok(w4_run_cfg(&cfg, &s));
	zassert_true(s.mode.lsb_auto);
	zassert_equal(s.mode.lsb, ESP_SDR_DIAG16_LSB_MAX, "a margin of 4 over the level's choice");
	cfg.lsb_margin = 1U;
	zassert_ok(w4_run_cfg(&cfg, &s));
	zassert_true(s.mode.lsb >= ESP_SDR_DIAG16_LSB_MIN + 1 && s.mode.lsb <= ESP_SDR_DIAG16_LSB_MAX, "lsb %u", s.mode.lsb);
	cfg.lsb = 3;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "a margin with a fixed window");
	cfg.lsb = ESP_SDR_DIAG16_LSB_AUTO;
	cfg.wide4 = false;
	cfg.rate_hz = 20000000U;
	zassert_equal(esp_sdr_diag16_run(&cfg, NULL), -EINVAL, "a margin without wide4");
	check_rate(20000000U);
}

/* A start with an edge forced; the clean one is tried again like any start (w4_run_cfg()) where the board has none for a while. */
static int forced_run(unsigned int edge, bool retry, struct esp_sdr_diag16_stats *s)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = W4_RATE,
		.wide4 = true,
		.lsb = ESP_SDR_DIAG16_LSB_MIN,
		.seconds = 1U,
		.sink = w4_sink,
		.user = &wc,
		.force_edge = (uint8_t)edge,
	};
	int ret;

	for (unsigned int t = 0;; t++) {
		memset(&wc, 0, sizeof(wc));
		ret = esp_sdr_diag16_run(&cfg, s);
		if (!retry || ret != -EIO || t == W4_RETRIES) {
			return ret;
		}
		w4_retried++;
		w4_log_start("start with the clean edge forced, refused, again", ret, s);
	}
}

/*
 * What the start with the wrong edge forced did, where there is a capture bank: refused with -EIO, which leaves
 * no mode (mode_get(), the stats' edge) and has wrong samples in verify_bad; or, when the timing spoilt every try
 * of the check (verify_skipped at W4_VATTEMPTS, a warning in the log), it went through unverified, which is no pass
 * either and is printed. Anything else, a start that went through with some tries not spoilt included, fails.
 * Returns true when it was refused.
 */
static bool wrong_edge_refused(int ret, const struct esp_sdr_diag16_stats *s)
{
	struct esp_sdr_diag16_mode m;

	if (ret == 0) {
		zassert_false(s->mode.verified, "the wrong edge was verified");
		zassert_true(s->mode.verify_skipped >= W4_VATTEMPTS, "the wrong edge went through, and only %u of the %u tries "
			     "were spoilt", s->mode.verify_skipped, W4_VATTEMPTS);
		TC_PRINT("80 MS/s the wrong edge went through unverified: all %u tries of the check were spoilt\n",
			 s->mode.verify_skipped);
		return false;
	}
	zassert_equal(ret, -EIO, "the wrong edge forced: %d", ret);
	zassert_false(esp_sdr_diag16_mode_get(&m), "a refused start reports a mode");
	zassert_equal(m.sync_edge, 0U);
	zassert_equal(s->mode.sync_edge, 0U);
	zassert_false(s->mode.verified);
	zassert_true(s->mode.verify_bad > 0U, "a refusal by the check with no wrong sample");
	return true;
}

/*
 * The edge forced (cfg.force_edge, a test hook), at the gain where all 8 lines of the window at bit 2 change on the
 * receiver's noise alone (the receiver on, the transmitter not). The clean edge forced: a run as any, checked
 * against a burst of the engine, and equal to the engine in the live burst too. The other one:
 * - where there is a capture bank the start's check finds it out (wrong_edge_refused()), and the start after it
 *   is as the one before (the edge found first is the clean one, in its first 3 windows);
 * - half duplex has no check at the start: the run goes, and the burst beside the ring (what that mode has) shows
 *   how wrong it is: the numbers are printed, 3 runs of each edge.
 */
ZTEST(esp_sdr_diag16_api, test_80_msps_forced_edge)
{
	struct esp_sdr_diag16_stats s = {0};
	struct esp_sdr_diag16_mode m;
	unsigned int right, wrong, retried;
	uint32_t bad;
	int ret, at;

	zassert_ok(esp_sdr_rx_set_gain(71));
	zassert_ok(w4_run(1U, ESP_SDR_DIAG16_LSB_MIN, &s));
	right = s.mode.sync_edge;
	wrong = right == ESP_SDR_DIAG16_SYNC_POS ? ESP_SDR_DIAG16_SYNC_NEG : ESP_SDR_DIAG16_SYNC_POS;

	for (unsigned int k = 0; k < 3U; k++) {
		ret = forced_run(right, true, &s);
		w4_log_start("start with the clean edge forced", ret, &s);
		zassert_ok(ret, "the clean edge forced: %d", ret);
		zassert_equal(s.mode.sync_edge, right);
		zassert_equal(s.mode.windows, 0U, "a forced edge has no windows");
		zassert_true(esp_sdr_diag16_mode_get(&m));
		zassert_equal(m.sync_edge, right);
		zassert_true(wc.looked, "no burst taken");
		zassert_ok(wc.burst_ret);
		if (!IS_ENABLED(CONFIG_ESP_SDR_S31_HDX) && s.mode.verify_skipped == 0U) {
			zassert_true(s.mode.verified, "the clean edge forced was not verified");
		}
		at = w4_find_burst(&bad);
		TC_PRINT("80 MS/s edge %u (the clean one) forced, run %u: burst at %d, %u of %u samples differ\n", right,
			 k, at, bad, W4_NREF);
		zassert_true(at >= 0 && bad == 0U, "the clean edge differs from the engine (%d, %u)", at, bad);
	}
	for (unsigned int k = 0; k < 3U; k++) {
		ret = forced_run(wrong, false, &s);
		w4_log_start("start with the other edge forced", ret, &s);
		if (IS_ENABLED(CONFIG_ESP_SDR_S31_HDX)) {
			zassert_ok(ret, "the other edge forced starts half duplex: %d", ret);
			zassert_true(wc.looked && wc.burst_ret == 0, "no burst taken (%d)", wc.burst_ret);
			at = w4_find_burst(&bad);
			TC_PRINT("80 MS/s edge %u (the wrong one) forced, run %u: burst at %d, %u of %u samples differ "
				 "(-1: not in the stream at all)\n", wrong, k, at, bad, W4_NREF);
			zassert_true(at < 0 || bad > 0U, "the wrong edge looks like the engine");
		} else if (wrong_edge_refused(ret, &s)) {
			TC_PRINT("80 MS/s edge %u (the wrong one) forced, run %u: refused, %u samples of %u differ in the best "
				 "match\n", wrong, k, s.mode.verify_bad, W4_NREF);
		}
	}
	/* Nothing of the forced starts is left: the clean edge is the first the next start tries, and takes 3 windows. */
	retried = w4_retried;
	zassert_ok(w4_run(1U, ESP_SDR_DIAG16_LSB_MIN, &s));
	zassert_equal(s.mode.sync_edge, right);
	if (w4_retried == retried) {
		zassert_equal(s.mode.windows, 3U, "the edge found first was not tried first (%u windows)", s.mode.windows);
	}
	check_rate(20000000U);
}

#if !defined(CONFIG_ESP_SDR_S31_HDX)
/*
 * A start whose run is wrong is refused, and nothing of it is left: the wrong edge forced (a swap of two pins
 * injects nothing, and a pad twice is refused outright). The pads' synchroniser stages and the IO MUX clock are as
 * before, the mode is none, and the starts after it, 8+8 and 80 MS/s, work. Its bookkeeping: the forced start has no
 * windows, so no window is dirty or lost; the sums over both edges are the windows' (the start's windows test,
 * w4_find(), is covered by the start with the bursts failing, the last test).
 */
/* starts with the wrong edge forced that went through unverified (all tries spoilt) before the test gives up and skips */
#define REFUSED_ATTEMPTS 5U

ZTEST(esp_sdr_diag16_api, test_80_msps_refused_start)
{
	struct esp_sdr_diag16_stats s = {0};
	struct pads_snap was;
	unsigned int right, wrong;
	bool refused = false;
	int ret;

	zassert_ok(esp_sdr_rx_set_gain(71));
	zassert_ok(w4_run(1U, ESP_SDR_DIAG16_LSB_MIN, &s));
	right = s.mode.sync_edge;
	wrong = right == ESP_SDR_DIAG16_SYNC_POS ? ESP_SDR_DIAG16_SYNC_NEG : ESP_SDR_DIAG16_SYNC_POS;
	pads_snap_take(def_pins, &was);
	/* a forced start that the timing spoilt every try of the check of goes through unverified: it says nothing, again */
	for (unsigned int attempt = 0; attempt < REFUSED_ATTEMPTS && !refused; attempt++) {
		ret = forced_run(wrong, false, &s);
		w4_log_start("start with the wrong edge forced", ret, &s);
		refused = wrong_edge_refused(ret, &s);
	}
	if (!refused) {
		pads_snap_same(def_pins, &was, "after the starts that were not refused");
		TC_PRINT("80 MS/s the wrong edge forced was not refused in %u starts (the timing spoilt every try of the check "
			 "each time): skipped, not passed\n", REFUSED_ATTEMPTS);
		ztest_test_skip();
		return;
	}
	zassert_equal(s.mode.windows, 0U);
	zassert_equal(s.mode.windows_dirty, s.mode.edge_dirty[0] + s.mode.edge_dirty[1]);
	zassert_equal(s.mode.windows_lost, s.mode.edge_lost[0] + s.mode.edge_lost[1]);
	zassert_equal(s.mode.burst_err, 0, "the bursts did not fail: %d", s.mode.burst_err);
	pads_snap_same(def_pins, &was, "after the refused start");
	check_rate(20000000U);
	zassert_ok(w4_run(1U, ESP_SDR_DIAG16_LSB_MIN, &s));
	w4_check_run(&s, 0, 1U);
	pads_snap_same(def_pins, &was, "after the start that followed");
}
#endif

#if defined(CONFIG_ESP_SDR_DIAG16_RING_BURST)
static int aux_ret;
static bool aux_done, aux_rx_stack_wanted;

static void burst_caller(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	/* no descriptor change of the DMA within the call's 120 us (-EAGAIN, half duplex): at the next node */
	for (unsigned int t = 0; t < 5U; t++) {
		aux_ret = esp_sdr_diag16_ring_burst(w4_words, 16U);
		if (aux_ret != -EAGAIN) {
			break;
		}
	}
}

/* what the thread of the next caller_run() does: the burst above, or ring_verify() (below) */
static k_thread_entry_t caller_entry = burst_caller;
/* the edge caller_run() forces (0: the start finds it) and the lsb it starts at */
static unsigned int caller_force_edge;
static int caller_lsb = ESP_SDR_DIAG16_LSB_AUTO;

/* The run's sink, once, has another thread call esp_sdr_diag16_ring_burst() and ends the run. */
static void caller_sink(void *user, uint8_t *node, uint64_t index)
{
	k_thread_stack_t *stack = aux_stack;
	size_t size = K_KERNEL_STACK_SIZEOF(aux_stack);

	ARG_UNUSED(node);
	ARG_UNUSED(index);
	if (aux_done || ++((struct w4_check *)user)->nodes < 100U) {
		return;
	}
	aux_done = true;
#if defined(CONFIG_ESP_SDR_S31_HDX)
	if (aux_rx_stack_wanted) {
		stack = aux_rx_stack();
		size = AUX_RX_STACK;
	}
#endif
	aux_ret = -1000;
	aux_start(stack, size, caller_entry, K_PRIO_COOP(1), -1);
	(void)k_thread_join(&aux_thread, K_SECONDS(1));
	aux_started = false;
	esp_sdr_diag16_stop();
}

static int caller_run(bool rx_stack)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = W4_RATE,
		.wide4 = true,
		.lsb = (int8_t)caller_lsb,
		.seconds = 5U,
		.sink = caller_sink,
		.user = &wc,
		.force_edge = (uint8_t)caller_force_edge,
	};
	struct esp_sdr_diag16_stats s = {0};
	int ret;

	aux_rx_stack_wanted = rx_stack;
	for (unsigned int t = 0;; t++) {
		aux_done = false;
		aux_ret = -1000;
		memset(&wc, 0, sizeof(wc));
		ret = esp_sdr_diag16_run(&cfg, &s);
		if (ret != -EIO || t == W4_RETRIES) {
			break;
		}
		/* No clean edge for a while: once more, as w4_run_cfg() does. */
		w4_retried++;
	}
	zassert_ok(ret, "the run did not start (%d)", ret);
	return aux_ret;
}

/*
 * What esp_sdr_diag16_ring_burst() refuses: no run (nothing to check), a count of 0 or too large, no
 * buffer and, half duplex, a caller whose stack is in the receive mode's data, which the burst takes away. None
 * of them writes the engine's registers. A thread that is not the run's takes the burst (and the run's end waits for it).
 */
ZTEST(esp_sdr_diag16_api, test_ring_burst_refusals)
{
	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	zassert_equal(esp_sdr_diag16_ring_burst(w4_words, 16U), -EINVAL, "no run");
	zassert_equal(esp_sdr_diag16_ring_burst(w4_words, 0U), -EINVAL);
	zassert_equal(esp_sdr_diag16_ring_burst(NULL, 16U), -EINVAL);
	zassert_equal(esp_sdr_diag16_ring_burst(w4_words, ESP_SDR_DIAG16_BURST_MAX + 1U), -EINVAL);
	zassert_equal(caller_run(false), 0, "another thread, during a run");
#if defined(CONFIG_ESP_SDR_S31_HDX)
	zassert_equal(caller_run(true), -EINVAL, "a stack in the receive mode's data");
#endif
	/* and an 8+8 run is none to check */
	check_rate(20000000U);
	zassert_equal(esp_sdr_diag16_ring_burst(w4_words, 16U), -EINVAL, "after the run");
}

/*
 * esp_sdr_diag16_ring_verify(), the check of a running ring that the half duplex layout's start cannot make, from a thread
 * of its own (the run's sink waits for it, as an application's would not need to): the scratch is w4_scratch above, in
 * the receive mode's data in the half duplex layout (group 1, which the bursts take: only touched between them).
 */
static struct esp_sdr_diag16_verify vres;
static unsigned int hold_on, hold_off;
static bool hold_refuse;

static int test_hold(bool on, void *user)
{
	ARG_UNUSED(user);
	if (on) {
		hold_on++;
		return hold_refuse ? -EBUSY : 0;
	}
	hold_off++;
	return 0;
}

static void verify_caller(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	aux_ret = esp_sdr_diag16_ring_verify(w4_scratch, sizeof(w4_scratch), test_hold, NULL, &vres);
}

/* A run with the check from another thread: its result (aux_ret, vres) and the edge the run took (sync_edge). */
static int verify_run(unsigned int force_edge, unsigned int *sync_edge)
{
	struct esp_sdr_diag16_mode m;
	int ret;

	caller_entry = verify_caller;
	caller_force_edge = force_edge;
	caller_lsb = ESP_SDR_DIAG16_LSB_MIN;
	hold_on = hold_off = 0U;
	vres = (struct esp_sdr_diag16_verify){0};
	ret = caller_run(false);
	caller_entry = burst_caller;
	caller_force_edge = 0U;
	caller_lsb = ESP_SDR_DIAG16_LSB_AUTO;
	(void)esp_sdr_diag16_mode_get(&m);
	*sync_edge = m.sync_edge;
	return ret;
}

/*
 * The check says the run is right, tells its tries, and calls the hook around every burst (a pair each). A boot whose start the
 * check calls wrong (-EIO: the half duplex start does not refuse one, as the capture bank layouts' does) is started again on the
 * other edge, esp_sdr_diag16_edge_first(): twice at most. A hook that says no skips every try: no verdict, no error. A run
 * with the wrong edge forced is found out, in the half duplex layout, which does not refuse it at the start.
 */
ZTEST(esp_sdr_diag16_api, test_ring_verify)
{
	unsigned int edge = 0U;
	int ret = -1;

	zassert_ok(esp_sdr_rx_set_gain(71));
	for (unsigned int t = 0; t <= W4_RETRIES; t++) {
		ret = verify_run(0U, &edge);
		TC_PRINT("80 MS/s ring_verify: %d, verified %d, bad %u, tried %u skipped %u, burst err %d, hold %u/%u, edge %u\n", ret,
			 vres.verified, vres.bad, vres.tried, vres.skipped, vres.burst_err, hold_on, hold_off, edge);
		if (ret != -EIO) {
			break;
		}
		w4_retried++;
		esp_sdr_diag16_edge_first(edge == ESP_SDR_DIAG16_SYNC_POS ? ESP_SDR_DIAG16_SYNC_NEG :
					  ESP_SDR_DIAG16_SYNC_POS);
	}
	zassert_ok(ret, "the check found the run wrong at every try (%u wrong samples of %u)", vres.bad, W4_NREF);
	zassert_true(vres.verified || vres.skipped >= W4_VATTEMPTS, "no verdict although %u tries were not spoilt", vres.tried);
	zassert_true(vres.verified ? vres.tried >= 1U && vres.bad == 0U : vres.tried == 0U);
	zassert_true(hold_on >= 1U && hold_on == hold_off, "the hook: %u on, %u off", hold_on, hold_off);
	zassert_equal(vres.burst_err, 0);

	/* a hook that says no: every try is skipped, and that is no refusal */
	hold_refuse = true;
	ret = verify_run(0U, &edge);
	hold_refuse = false;
	zassert_ok(ret, "a hook that says no: %d", ret);
	zassert_false(vres.verified);
	zassert_equal(vres.tried, 0U);
	zassert_equal(vres.skipped, W4_VATTEMPTS, "%u tries skipped", vres.skipped);

#if defined(CONFIG_ESP_SDR_S31_HDX)
	{
		const unsigned int right = edge, wrong = right == ESP_SDR_DIAG16_SYNC_POS ? ESP_SDR_DIAG16_SYNC_NEG :
							ESP_SDR_DIAG16_SYNC_POS;

		ret = verify_run(wrong, &edge);
		TC_PRINT("80 MS/s ring_verify, the wrong edge %u forced: %d, verified %d, bad %u of %u, tried %u skipped %u\n",
			 wrong, ret, vres.verified, vres.bad, W4_NREF, vres.tried, vres.skipped);
		zassert_equal(edge, wrong);
		if (ret == 0 && !vres.verified) {
			TC_PRINT("80 MS/s the wrong edge was not checked (every try spoilt): skipped, not passed\n");
			ztest_test_skip();
			return;
		}
		zassert_equal(ret, -EIO, "the wrong edge forced: %d", ret);
		zassert_true(vres.bad > 0U, "a refusal with no wrong sample");
		zassert_false(vres.verified);
	}
#endif
	check_rate(20000000U);
}
#endif

/*
 * The retries of the whole suite (w4_run_cfg()): a board with no clean edge for a while fails here, not at one
 * of its tests; the numbers are printed either way.
 */
ZTEST(esp_sdr_diag16_api, test_zy_start_summary)
{
	TC_PRINT("80 MS/s summary: %u starts, %u refused and tried again (%u allowed)\n", w4_starts, w4_retried,
		 W4_RETRIES_MAX);
	zassert_true(w4_retried <= W4_RETRIES_MAX, "%u starts of %u were refused: no clean edge for a while", w4_retried,
		     w4_starts);
}

/*
 * A burst that fails (the host lent the capture bank out: esp_sdr_bank2_reserve(), for the boot) is no window:
 * every one is lost, the start is refused with the first error in burst_err. Last, for the reservation stays.
 */
ZTEST(esp_sdr_diag16_api, test_zz_start_refused_when_the_bursts_fail)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = W4_RATE,
		.wide4 = true,
		.lsb = ESP_SDR_DIAG16_LSB_AUTO,
		.seconds = 1U,
		.sink = w4_sink,
		.user = &wc,
	};
	struct esp_sdr_diag16_stats s = {0};
	struct esp_sdr_diag16_mode m;
	struct pads_snap was;
	int ret;

	pads_snap_take(def_pins, &was);
	esp_sdr_bank2_reserve();
	memset(&wc, 0, sizeof(wc));
	ret = esp_sdr_diag16_run(&cfg, &s);
	w4_log_start("start with the bursts failing", ret, &s);
	zassert_equal(ret, -EIO);
	zassert_equal(s.mode.burst_err, -EBUSY);
	zassert_false(esp_sdr_diag16_mode_get(&m));
	zassert_equal(s.mode.windows, 16U, "8 windows of each edge");
	zassert_equal(s.mode.windows_lost, 16U);
	zassert_equal(s.mode.edge_lost[0], 8U);
	zassert_equal(s.mode.edge_lost[1], 8U);
	zassert_equal(s.mode.windows_dirty, s.mode.edge_dirty[0] + s.mode.edge_dirty[1]);
	zassert_equal(s.mode.sync_edge, 0U);
	/* the windows released the pads, the synchronisers and the clock */
	pads_snap_same(def_pins, &was, "after the start with the bursts failing");
	/* 8+8 takes no burst */
	check_rate(20000000U);
}
#endif

/* Starts land on either sampling phase: every one of them must end up on the good one. */
ZTEST(esp_sdr_diag16_api, test_every_start_finds_the_phase)
{
	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	for (unsigned int k = 0; k < 12U; k++) {
		struct esp_sdr_diag16_stats s = {0};

		zassert_ok(run(40000000U, 1U, &s));
		zassert_false(s.phase_bad, "start %u: no clean sampling phase", k);
		zassert_true(c.large <= LARGE_MAX, "start %u: %u large samples, %u slips", k, c.large,
			     s.phase_tries);
	}
}

static void stopper_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	esp_sdr_diag16_stop();
}
static K_TIMER_DEFINE(stopper, stopper_fn, NULL);

ZTEST(esp_sdr_diag16_api, test_stop_ends_the_run)
{
	struct esp_sdr_diag16_stats s = {0};
	int64_t t0 = k_uptime_get();

	k_timer_start(&stopper, K_MSEC(300), K_NO_WAIT);
	zassert_ok(run(20000000U, 0U, &s));
	zassert_true(k_uptime_get() - t0 < 2000, "the run outlived its stop");
	zassert_false(esp_sdr_diag16_active());
}

/* With no run in progress a stop does nothing: the next run is not cut short by it. */
ZTEST(esp_sdr_diag16_api, test_stop_with_no_run)
{
	struct esp_sdr_diag16_stats s = {0};

	zassert_false(esp_sdr_diag16_active());
	esp_sdr_diag16_stop();
	zassert_ok(run(20000000U, 1U, &s));
	zassert_true(s.consumed > 20000000U, "the run stopped early: %llu bytes", s.consumed);
}

/* A node lasts 51 us at 40 MS/s. */
static void slow_sink(void *user, uint8_t *node, uint64_t index)
{
	ARG_UNUSED(user);
	ARG_UNUSED(node);
	ARG_UNUSED(index);
	k_busy_wait(120);
}

ZTEST(esp_sdr_diag16_api, test_slow_sink_still_ends)
{
	struct esp_sdr_diag16_cfg cfg = {.rate_hz = 40000000U, .seconds = 1U, .sink = slow_sink};
	struct esp_sdr_diag16_stats s = {0};
	int64_t t0 = k_uptime_get();

	zassert_ok(esp_sdr_diag16_run(&cfg, &s));
	zassert_true(k_uptime_get() - t0 < 5000, "the run outlived its time");
	zassert_true(s.skips > 0U, "a sink this slow must fall behind");
	zassert_true(s.skipped_nodes > 0U);

	t0 = k_uptime_get();
	cfg.seconds = 0U;
	k_timer_start(&stopper, K_MSEC(300), K_NO_WAIT);
	zassert_ok(esp_sdr_diag16_run(&cfg, &s));
	zassert_true(k_uptime_get() - t0 < 5000, "the run outlived its stop");
}

/* The burst path shares the engine with the ring. */
ZTEST(esp_sdr_diag16_api, test_burst_after_a_run)
{
	struct esp_sdr_diag16_stats s = {0};
	struct esp_sdr_rx_burst b = {0};

	zassert_ok(run(20000000U, 1U, &s));
	if (IS_ENABLED(CONFIG_ESP_SDR_S31_HDX)) {
		/* the half duplex layout has no capture bank (group 3 is the stacks'): the call refuses */
		zassert_not_equal(esp_sdr_rx_capture(ESP_SDR_RATE_80MSPS, 1024, &b), 0);
		return;
	}
	zassert_ok(esp_sdr_rx_capture(ESP_SDR_RATE_80MSPS, 1024, &b));
	zassert_equal(b.count, 1024);
}

/* A fixed gain only: the servo on the ring leaves the DC under a step. */
ZTEST(esp_sdr_diag16_api, test_dc_correct)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = 20000000U,
		.seconds = 1U,
		.dc_correct = true,
		.sink = sink,
		.user = &c,
	};
	struct esp_sdr_diag16_stats s = {0};

	zassert_ok(esp_sdr_rx_set_gain(30));
	memset(&c, 0, sizeof(c));
	zassert_ok(esp_sdr_diag16_run(&cfg, &s));
	zassert_ok(s.dc_ret, "servo: %d", s.dc_ret);
	zassert_true(abs(s.dc_after[0]) < 256 && abs(s.dc_after[1]) < 256,
		     "DC still %d %d (1/256 step)", s.dc_after[0], s.dc_after[1]);
	zassert_ok(esp_sdr_rx_set_gain(ESP_SDR_RX_GAIN_AUTO));
}

#if defined(CONFIG_ESP_SDR_DIAG16_ZEROCOPY)
#define SLAB_BYTES (ESP_SDR_DIAG16_SLAB_NODES * ESP_SDR_DIAG16_NODE)
#define HOLD_MAX   3U
#define SNAPS      HOLD_MAX

/*
 * A consumer that takes slabs as they complete and keeps them: what it holds must stay as it was
 * (the DMA runs on in the spares), a fourth must be refused for want of a spare, and what comes
 * back must be taken again.
 */
struct zc {
	uint8_t *held[HOLD_MAX];
	uint32_t held_n;
	uint32_t taken, nospare, close, stale, bad_other;
	uint32_t snaps;
	/* What a slab held, hashed the moment before it was taken (a copy would not fit the image). */
	uint8_t *snap_of[SNAPS];
	uint32_t hash_of[SNAPS];
	bool give_back;
	/* Slabs go to a thread that gives them back, as the USB completion does. */
	bool to_thread;
	/* Take a slab though the run began inside it: the sink knows only the last node's pointer. */
	bool any_slab;
	/* Take only the slab that is the ring's first memory (and so the library's fixed address once). */
	bool only_start;
	uint32_t started_mid;
	bool seen;
};

K_MSGQ_DEFINE(slab_q, sizeof(uint8_t *), 8, 4);

static struct zc z;
extern uint8_t __esp_sdr_ring_start[];

static uint32_t slab_hash(const uint8_t *p)
{
	const uint32_t *w = (const uint32_t *)p;
	uint32_t h = 2166136261U;

	for (size_t k = 0; k < SLAB_BYTES / 4U; k++) {
		h = (h ^ w[k]) * 16777619U;
		h ^= h >> 15;
	}
	return h;
}
static uint8_t *slab_first_node;

static void zc_sink(void *user, uint8_t *node, uint64_t index)
{
	unsigned int nr = esp_sdr_diag16_node_nr(index);
	uint8_t *slab;
	bool mine;
	int ret;

	ARG_UNUSED(user);
	if (!z.seen) {
		z.seen = true;
		z.started_mid += nr % ESP_SDR_DIAG16_SLAB_NODES != 0U ? 1U : 0U;
	}
	if (nr % ESP_SDR_DIAG16_SLAB_NODES == 0U) {
		slab_first_node = node;
	}
	if (nr % ESP_SDR_DIAG16_SLAB_NODES != ESP_SDR_DIAG16_SLAB_NODES - 1U) {
		return;
	}
	if (z.any_slab) {
		/* The slab's start by arithmetic: its nodes are consecutive in memory. */
		slab_first_node = node - (ESP_SDR_DIAG16_SLAB_NODES - 1U) * ESP_SDR_DIAG16_NODE;
	}
	/* A run may start inside a slab: only a slab seen from its first node counts. */
	if (slab_first_node == NULL) {
		return;
	}
	/* only_start: the ring's first memory is kept, any other slab swapped and given back at once. */
	mine = !z.only_start || (slab_first_node == __esp_sdr_ring_start && z.held_n == 0U);
	/* What the copy would have read, taken before the swap. */
	if (z.snaps < SNAPS && z.held_n == z.snaps) {
		z.hash_of[z.snaps] = slab_hash(slab_first_node);
	}
	ret = esp_sdr_diag16_slab_detach(index, &slab);
	if (ret == 0) {
		z.taken++;
		if (slab != slab_first_node) {
			z.bad_other++;
		}
		if (!mine) {
			zassert_ok(esp_sdr_diag16_slab_release(slab));
		} else if (z.to_thread) {
			/* Never blocks the sink: a full queue is a release done here. */
			if (k_msgq_put(&slab_q, &slab, K_NO_WAIT) != 0) {
				zassert_ok(esp_sdr_diag16_slab_release(slab));
			}
		} else if (z.give_back) {
			zassert_ok(esp_sdr_diag16_slab_release(slab));
		} else if (z.held_n < HOLD_MAX) {
			if (z.snaps < SNAPS && z.held_n == z.snaps) {
				z.snap_of[z.snaps++] = slab;
			}
			z.held[z.held_n++] = slab;
		}
	} else if (ret == -ENOMEM) {
		z.nospare++;
	} else if (ret == -EAGAIN) {
		z.close++;
	} else if (ret == -ESTALE) {
		z.stale++;
	} else {
		z.bad_other++;
	}
}

ZTEST(esp_sdr_diag16_api, test_slab_detach_keeps_what_it_hands_out)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = 20000000U,
		.seconds = 1U,
		.sink = zc_sink,
	};
	struct esp_sdr_diag16_stats s = {0};

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	memset(&z, 0, sizeof(z));
	slab_first_node = NULL;
	zassert_equal(esp_sdr_diag16_slabs_free(), CONFIG_ESP_SDR_DIAG16_SPARE_SLABS);
	zassert_ok(esp_sdr_diag16_run(&cfg, &s));
	zassert_equal(z.held_n, HOLD_MAX, "a consumer holds as many as there are spares");
	zassert_true(z.nospare > 0U, "the fourth must have been refused");
	zassert_equal(z.bad_other, 0U);
	zassert_equal(z.stale, 0U, "a sink this quick is never stale");
	zassert_equal(s.slab_swaps, z.taken);
	zassert_equal(s.slab_nospare, z.nospare);
	zassert_equal(esp_sdr_diag16_slabs_free(), 0U);
	/* The run is over, the ring ran on for a second: the held memory is what it was. */
	for (unsigned int k = 0; k < SNAPS; k++) {
		zassert_equal(slab_hash(z.snap_of[k]), z.hash_of[k],
			      "slab %u was written after the swap", k);
	}
	/* A restart with all three out must run, and must not touch them. */
	cfg.sink = sink;
	cfg.user = &c;
	memset(&c, 0, sizeof(c));
	zassert_ok(esp_sdr_diag16_run(&cfg, &s));
	zassert_equal(c.gaps, 0U);
	for (unsigned int k = 0; k < SNAPS; k++) {
		zassert_equal(slab_hash(z.snap_of[k]), z.hash_of[k],
			      "slab %u was written by the restart", k);
	}
	for (unsigned int k = 0; k < z.held_n; k++) {
		zassert_ok(esp_sdr_diag16_slab_release(z.held[k]));
	}
	zassert_equal(esp_sdr_diag16_slabs_free(), CONFIG_ESP_SDR_DIAG16_SPARE_SLABS);
	zassert_equal(esp_sdr_diag16_slab_release(z.held[0]), -EALREADY);
}

/* Taken and given back at once, for a second at 40 MS/s: the pool never runs dry, nothing stale. */
ZTEST(esp_sdr_diag16_api, test_slab_detach_and_release_at_speed)
{
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = 40000000U,
		.seconds = 2U,
		.sink = zc_sink,
	};
	struct esp_sdr_diag16_stats s = {0};

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	memset(&z, 0, sizeof(z));
	slab_first_node = NULL;
	z.give_back = true;
	zassert_ok(esp_sdr_diag16_run(&cfg, &s));
	/* 2 s of 80 MB/s in slabs of payload: nearly every slab of the run, not half of them. */
	zassert_true(z.taken >= 40000000U * 2U * 2U / (ESP_SDR_DIAG16_SLAB_NODES *
						       ESP_SDR_DIAG16_PAYLOAD) * 9U / 10U,
		     "only %u swaps", z.taken);
	zassert_equal(z.stale, 0U);
	zassert_equal(z.close, 0U);
	zassert_equal(z.nospare, 0U);
	zassert_equal(z.bad_other, 0U);
	zassert_equal(s.skips, 0U);
	zassert_equal(esp_sdr_diag16_slabs_free(), CONFIG_ESP_SDR_DIAG16_SPARE_SLABS);
}

/* Starts land anywhere in a slab: swapping the slab a run began in must work as any other. */
ZTEST(esp_sdr_diag16_api, test_slab_detach_after_a_start_inside_a_slab)
{
	struct esp_sdr_diag16_cfg cfg = {.rate_hz = 20000000U, .seconds = 1U, .sink = zc_sink};
	struct esp_sdr_diag16_stats s = {0};
	uint32_t mid = 0U;

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	for (unsigned int k = 0; k < 6U; k++) {
		memset(&z, 0, sizeof(z));
		z.give_back = true;
		z.any_slab = true;
		slab_first_node = NULL;
		zassert_ok(esp_sdr_diag16_run(&cfg, &s));
		mid += z.started_mid;
		zassert_equal(z.bad_other, 0U, "run %u: a slab came back from the wrong place", k);
		zassert_equal(z.stale, 0U);
		zassert_equal(z.close, 0U);
		zassert_true(z.taken > 40U, "run %u: %u swaps", k, z.taken);
		zassert_equal(esp_sdr_diag16_slabs_free(), CONFIG_ESP_SDR_DIAG16_SPARE_SLABS);
	}
	/* Not a test of the draw, only that it was drawn: a start inside a slab is 7 in 8. */
	zassert_true(mid > 0U, "no run began inside a slab");
}

#define REL_STACK 1024
static K_THREAD_STACK_DEFINE(rel_stack, REL_STACK);
static struct k_thread rel_thread;
static volatile bool rel_stop;
static volatile uint32_t rel_count, rel_bad;

static void rel_fn(void *a, void *b, void *c)
{
	uint8_t *slab;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	while (!rel_stop || k_msgq_num_used_get(&slab_q) != 0U) {
		if (k_msgq_get(&slab_q, &slab, K_MSEC(5)) == 0) {
			/* Some time out, as a transfer is. */
			k_busy_wait(300);
			rel_bad += esp_sdr_diag16_slab_release(slab) != 0 ? 1U : 0U;
			rel_count++;
		}
	}
}

/* The completion comes from another thread (and core) than the sink: the pool must hold. */
ZTEST(esp_sdr_diag16_api, test_slab_release_from_another_thread)
{
	struct esp_sdr_diag16_cfg cfg = {.rate_hz = 20000000U, .seconds = 2U, .sink = zc_sink};
	struct esp_sdr_diag16_stats s = {0};

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	memset(&z, 0, sizeof(z));
	z.to_thread = true;
	slab_first_node = NULL;
	rel_stop = false;
	rel_count = rel_bad = 0U;
	k_thread_create(&rel_thread, rel_stack, K_THREAD_STACK_SIZEOF(rel_stack), rel_fn, NULL, NULL,
			NULL, K_PRIO_PREEMPT(2), 0, K_NO_WAIT);
	zassert_ok(esp_sdr_diag16_run(&cfg, &s));
	rel_stop = true;
	zassert_ok(k_thread_join(&rel_thread, K_SECONDS(2)));
	zassert_equal(rel_bad, 0U, "a release was refused");
	zassert_true(z.taken > 100U, "only %u swaps", z.taken);
	zassert_equal(z.bad_other, 0U);
	zassert_equal(z.stale, 0U);
	zassert_equal(esp_sdr_diag16_slabs_free(), CONFIG_ESP_SDR_DIAG16_SPARE_SLABS,
		      "a slab was lost between the threads");
}

#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
/*
 * The wide4 start's edge test writes 14 KB of stream and reference bytes into the ring's memory while the
 * ring is idle. A consumer's slab is not the ring's: with the ring's first memory held, a test that wrote at
 * the ring's start address would write into it. What a start may use is the slab in ring position 0.
 */
ZTEST(esp_sdr_diag16_api, test_wide4_start_leaves_a_held_slab_alone)
{
	struct esp_sdr_diag16_cfg cfg = {.rate_hz = 20000000U, .seconds = 1U, .sink = zc_sink};
	struct esp_sdr_diag16_stats s = {0};
	uint32_t *p;
	uint32_t before;

	zassert_ok(esp_sdr_rx_set_gain(QUIET_GAIN));
	/*
	 * A consumer takes the slab that is the ring's first memory and keeps it: where it is in the ring
	 * depends on the swaps before (or whether it is in the ring at all: swaps put the lowest free slab
	 * in), so the other slabs are swapped and given back until it shows.
	 */
	zassert_equal(esp_sdr_diag16_slabs_free(), CONFIG_ESP_SDR_DIAG16_SPARE_SLABS);
	memset(&z, 0, sizeof(z));
	slab_first_node = NULL;
	z.only_start = true;
	z.any_slab = true;
	zassert_ok(esp_sdr_diag16_run(&cfg, &s));
	zassert_equal(z.held_n, 1U, "the ring's first memory was not taken (%u swaps)", z.taken);
	zassert_equal(z.held[0], __esp_sdr_ring_start);
	p = (uint32_t *)z.held[0];
	for (size_t k = 0; k < SLAB_BYTES / 4U; k++) {
		p[k] = 0x3c5a0000U ^ (uint32_t)k * 2654435761U;
	}
	before = slab_hash(z.held[0]);

	/* Starts of the 80 MS/s mode, which test their edges in the ring's memory. */
	for (unsigned int k = 0; k < 3U; k++) {
		zassert_ok(w4_run(1U, ESP_SDR_DIAG16_LSB_AUTO, &s), "start %u", k);
		zassert_equal(wc.gaps, 0U);
		zassert_equal(slab_hash(z.held[0]), before, "start %u wrote into the held slab", k);
	}
	zassert_ok(esp_sdr_diag16_slab_release(z.held[0]));
	zassert_equal(esp_sdr_diag16_slabs_free(), CONFIG_ESP_SDR_DIAG16_SPARE_SLABS);
}
#endif
#endif
