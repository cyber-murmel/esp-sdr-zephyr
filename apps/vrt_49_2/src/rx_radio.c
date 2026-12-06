/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * From the receive-only predecessor of this app (radio.c, via the phase 0 spike): the ring consumer is a thread that exists only
 * while the receive mode does (its stack and the staging cells are in TCM group 1, which a transmit run
 * zeroes), started and ended by the mode owner (mode.c). The rest is as there.
 *
 * The radio and the ring consumer, after apps/osmosdr (src/hs/main.c): the diag16 ring at the requested rate,
 * its nodes copied into the staging cells (vrt_cells.h) for the sender. The settings come from
 * the commands (rx_ctl.c); a change replans the stream, which restarts the ring.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_diag16.h>
#include <esp_sdr/esp_sdr_rx.h>

#include "mode.h"
#include "sum_pie.h"
#include "vrt_app.h"
#include "vrt_pkt.h"

LOG_MODULE_DECLARE(vrt, LOG_LEVEL_INF);

extern bool esp_sdr_ready;

BUILD_ASSERT(ESP_SDR_DIAG16_PAYLOAD % 4U == 0U, "whole words in a node");

/* 160 MHz over an even whole number: what esp_sdr_diag16_run() takes at 8+8 bit, as a list for the table and for the check of
 * CONFIG_APP_VRT_RATE_HZ below. */
#define RATES_8_8(X)                                                                                                   \
	X(40000000U) X(20000000U) X(16000000U) X(10000000U) X(8000000U) X(5000000U) X(4000000U) X(3200000U)           \
	X(2500000U) X(2000000U) X(1600000U) X(1250000U) X(1000000U) X(800000U) X(640000U)
#define RATE_ELEM(r)    (r),
#define RATE_IS_BOOT(r) || (CONFIG_APP_VRT_RATE_HZ == (r))

/* the rates the receive mode takes; 80 MS/s (4+4 bit) in an image that has the mode */
static const uint32_t rates_hz[] = {
#if defined(CONFIG_APP_VRT_RX80)
	VRT_RATE_4BIT_HZ,
#endif
	RATES_8_8(RATE_ELEM)};

/*
 * The rate at boot must be one of them: a rate the radio refuses would be asked for again and again (80 MS/s in an image
 * without the mode, or any other number the library does not take).
 */
BUILD_ASSERT((IS_ENABLED(CONFIG_APP_VRT_RX80) && CONFIG_APP_VRT_RATE_HZ == VRT_RATE_4BIT_HZ) RATES_8_8(RATE_IS_BOOT),
	     "CONFIG_APP_VRT_RATE_HZ is not a rate of this image: 160 MHz over an even number up to 40 MS/s, and 80 MS/s only "
	     "with CONFIG_APP_VRT_RX80");
#define FREQ_MIN_HZ 2200000000ULL
#define FREQ_MAX_HZ 2900000000ULL
#define BW_MIN_MHZ  13U
#define POLL_MS     100
#define WAKE_NODES  4U

static struct k_spinlock lock;
static struct {
	uint64_t freq_hz;
	int gain;
	uint32_t rate_hz;
	bool on;
	uint8_t epoch;
} want = {
	.freq_hz = 2412000000ULL,
	.gain = ESP_SDR_RX_GAIN_AUTO,
	.rate_hz = CONFIG_APP_VRT_RATE_HZ,
};
static struct {
	uint64_t freq_hz;
	int gain;
	uint32_t rate_hz;
	bool valid;
} have;
/* what the radio is tuned to, and for which wanted frequency */
static struct {
	uint64_t plan_hz;
	uint64_t want_hz;
} tuned;
static int tune_ret;
static int last_tune_err, last_ring_err;
static uint32_t backoff_ms = POLL_MS;
static int gain_max;
static K_SEM_DEFINE(kick, 0, 1);
static atomic_t want_gen, change_count;
static atomic_val_t run_gen;

/* The consumer's. */
static uint64_t index_base;
static bool run_first;
static uint32_t run_rate, run_gain_idx;
/* the run is 80 MS/s (its first nodes wait for the check, vfy_step()) */
static bool run_wide;
/* log2 of the bytes of a sample at the run's rate (vrt_bytes_per_sample()): the ring's byte index to the sample index */
static unsigned int run_shift;
/* the cycle count when the start was asked for, to time it until the first node */
static uint32_t run_t0;
static uint8_t run_epoch;
static uint64_t run_freq;
/* Bumped each time the stream is asked for after it was off; a run that follows the same epoch as
 * the last one is a continuation (retune) and says so with sample loss.
 */
static atomic_t sub_epoch;
static atomic_val_t last_run_epoch = -1;
static uint32_t nodes, ring_skips;
struct radio_prof prof;

/*
 * What the ring's starts did (radio_start_get()): written by the radio thread, read by the shell, under the lock. A start
 * is refused when the library says no before the first node came (at 80 MS/s: no clean edge of the GPIO synchroniser,
 * -EIO, which on some boots goes away on its own); radio_run() then tries again.
 */
static struct radio_start st;
/* the settings generation the refusals in st.refused_run were counted for, and the one a give-up is for */
static atomic_val_t refused_gen = -1, failed_gen = -1;

#define CELL_STRIDE 1472U
BUILD_ASSERT(CELL_STRIDE % 16U == 0U, "PIE loads 16 byte blocks of a cell (sum_pie.S)");
BUILD_ASSERT(IS_POWER_OF_TWO(CONFIG_APP_VRT_CELLS), "the cell counters wrap at 2^32");
/* the receive mode's data (esp_sdr_place.h, RXMODE): group 1 in this layout, made afresh at each start */
static uint8_t cell_mem[CONFIG_APP_VRT_CELLS][CELL_STRIDE] __aligned(64) ESP_SDR_DATA_F(RXMODE, cell_mem, NOINIT);
static struct vrt_cell_meta cell_meta[CONFIG_APP_VRT_CELLS] ESP_SDR_DATA_F(RXMODE, cell_meta, NOINIT);
ESP_SDR_STACK_DEFINE_C(RXMODE, radio_stack, 4096);
static struct k_thread radio_thread ESP_SDR_DATA_F2(RXMODE, radio_thread, NOINIT, ATOMIC);
struct vrt_cells cells;

static uint64_t boot_index(uint32_t rate)
{
	uint64_t cycles = k_cycle_get_64();
	uint32_t cycles_per_sec = sys_clock_hw_cycles_per_sec();

	/* seconds since boot, exactly, from the cycle counter, then the rate takes over */
	return (cycles / cycles_per_sec) * rate + (cycles % cycles_per_sec) * rate / cycles_per_sec;
}

bool radio_rate_ok(uint32_t rate_hz)
{
	for (size_t k = 0; k < ARRAY_SIZE(rates_hz); k++) {
		if (rates_hz[k] == rate_hz) {
			return true;
		}
	}
	return false;
}

uint8_t radio_epoch(void)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	uint8_t epoch = want.epoch;

	k_spin_unlock(&lock, key);
	return epoch;
}

bool radio_freq_ok(uint64_t freq_hz)
{
	return freq_hz >= FREQ_MIN_HZ && freq_hz <= FREQ_MAX_HZ;
}

bool radio_agc(void)
{
	return want.gain == ESP_SDR_RX_GAIN_AUTO;
}

int radio_gain_max(void)
{
	return gain_max;
}

static void replan(void)
{
	atomic_inc(&want_gen);
	atomic_inc(&change_count);
	esp_sdr_diag16_stop();
	k_sem_give(&kick);
}

void radio_replan(void)
{
	replan();
}

int radio_set_freq(uint64_t freq_hz)
{
	k_spinlock_key_t key;
	bool same;

	if (freq_hz < FREQ_MIN_HZ || freq_hz > FREQ_MAX_HZ) {
		return -EINVAL;
	}
	key = k_spin_lock(&lock);
	same = !vrt_set_u64(&want.freq_hz, freq_hz, &want.epoch);
	k_spin_unlock(&lock, key);
	if (!same) {
		replan();
	}
	return 0;
}

int radio_set_gain(int gain)
{
	k_spinlock_key_t key;
	bool same;

	if (gain != ESP_SDR_RX_GAIN_AUTO && (gain < 0 || gain > gain_max)) {
		return -EINVAL;
	}
	key = k_spin_lock(&lock);
	same = !vrt_set_int(&want.gain, gain, &want.epoch);
	k_spin_unlock(&lock, key);
	if (!same) {
		replan();
	}
	return 0;
}

int radio_set_rate(uint32_t rate_hz)
{
	k_spinlock_key_t key;
	bool same;

	if (!radio_rate_ok(rate_hz)) {
		return -EINVAL;
	}
	key = k_spin_lock(&lock);
	same = !vrt_set_u32(&want.rate_hz, rate_hz, &want.epoch);
	k_spin_unlock(&lock, key);
	if (!same) {
		replan();
	}
	return 0;
}

void radio_enable(bool enabled)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	bool same = want.on == enabled;

	want.on = enabled;
	k_spin_unlock(&lock, key);
	if (!same) {
		if (enabled) {
			atomic_inc(&sub_epoch);
		}
		replan();
	}
}

void radio_get(struct radio_state *state)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	state->freq_hz = want.freq_hz;
	state->gain = want.gain;
	state->rate_hz = want.rate_hz;
	state->on = want.on;
	state->epoch = want.epoch;
	k_spin_unlock(&lock, key);
}

/* The centre, 0 unless the radio is tuned for want_hz (a retune may still be under way). */
uint64_t radio_center_hz(uint64_t want_hz)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	uint64_t freq_hz = tuned.want_hz == want_hz ? tuned.plan_hz : 0U;

	k_spin_unlock(&lock, key);
	return freq_hz != 0U ? (uint64_t)((int64_t)freq_hz + esp_sdr_get_lo_residual_hz()) : 0U;
}

uint32_t radio_ring_skips(void)
{
	return ring_skips;
}

void radio_errors(int *tune, int *ring)
{
	*tune = last_tune_err;
	*ring = last_ring_err;
}

void radio_prof_take(struct radio_prof *profile)
{
	*profile = prof;
	memset(&prof, 0, sizeof(prof));
}

uint32_t radio_nodes(void)
{
	return nodes;
}

uint32_t radio_change_count(void)
{
	return (uint32_t)atomic_get(&change_count);
}

static void radio_bandwidth(uint32_t rate_hz)
{
	uint32_t min_mhz, max_mhz;

	esp_sdr_rx_bandwidth_range(&min_mhz, &max_mhz);
	(void)esp_sdr_rx_set_bandwidth(CLAMP(MAX(rate_hz / 1000000U, BW_MIN_MHZ), min_mhz, max_mhz));
}

static int radio_apply(const struct radio_state *state)
{
	if (!have.valid || state->freq_hz != have.freq_hz) {
		uint32_t mhz = (uint32_t)((state->freq_hz + 500000U) / 1000000U);
		int32_t rest = (int32_t)((int64_t)state->freq_hz - (int64_t)mhz * 1000000);
		int32_t khz = (rest + (rest < 0 ? -500 : 500)) / 1000;
		k_spinlock_key_t key;

		tune_ret = esp_sdr_set_lo(mhz, khz);
		if (tune_ret != 0) {
			LOG_ERR("%u MHz: %d, no stream", mhz, tune_ret);
		}
		key = k_spin_lock(&lock);
		tuned.plan_hz = tune_ret != 0 ? 0U :
				(uint64_t)((int64_t)mhz * 1000000 + (int64_t)khz * 1000);
		tuned.want_hz = state->freq_hz;
		k_spin_unlock(&lock, key);
	}
	if (!have.valid || state->gain != have.gain) {
		(void)esp_sdr_rx_set_gain(state->gain);
	}
	if (!have.valid || state->rate_hz != have.rate_hz) {
		radio_bandwidth(state->rate_hz);
	}
	have.freq_hz = state->freq_hz;
	have.gain = state->gain;
	have.rate_hz = state->rate_hz;
	/* a failed tune is not recorded as done: the next try tunes again */
	have.valid = tune_ret == 0;
	last_tune_err = tune_ret;
	return tune_ret;
}

#if defined(CONFIG_APP_VRT_RX80)
/* The wanted rate is 80 MS/s: what `vrt edge` and `vrt lsb` restart the ring for (they mean nothing at another rate). */
static bool radio_rate_is_80(void)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	const bool is_80 = want.rate_hz == VRT_RATE_4BIT_HZ;

	k_spin_unlock(&lock, key);
	return is_80;
}

/* Diagnosis (`vrt edge`): the edge to take at the starts. */
static atomic_t force_edge;
/* `vrt lsb N`: the window pinned by hand (0: none, the policy of vrt_lsb_policy() decides) */
static atomic_t lsb_pin;
BUILD_ASSERT(VRT_LSB_MIN == ESP_SDR_DIAG16_LSB_MIN && VRT_LSB_MAX == ESP_SDR_DIAG16_LSB_MAX &&
	     VRT_LSB_AUTO == ESP_SDR_DIAG16_LSB_AUTO, "the windows of vrt_pkt.h are the library's");

void radio_force_edge(unsigned int edge)
{
	if (edge <= ESP_SDR_DIAG16_SYNC_POS && (unsigned int)atomic_set(&force_edge, (atomic_val_t)edge) != edge && radio_rate_is_80()) {
		/* a ring that runs at 80 MS/s starts again now, with it; at another rate the next 80 MS/s start takes it */
		replan();
	}
}

/* `vrt lsb auto|2..6`: pin the window of the 4 bit items, or let the policy choose it; the ring starts again at once if it changes. */
int radio_set_lsb(int lsb)
{
	const atomic_val_t value = lsb == VRT_LSB_AUTO ? 0 : lsb;

	if (lsb != VRT_LSB_AUTO && (lsb < VRT_LSB_MIN || lsb > VRT_LSB_MAX)) {
		return -EINVAL;
	}
	if (atomic_set(&lsb_pin, value) != value && radio_rate_is_80()) {
		/* a ring that runs at 80 MS/s starts again now; at another rate the pin waits for the next 80 MS/s start */
		replan();
	}
	return 0;
}
#endif

static uint32_t isqrt32(uint32_t value)
{
	uint32_t root = 0U;

	for (uint32_t bit = 1U << 30; bit != 0U; bit >>= 2) {
		if (value >= root + bit) {
			value -= root + bit;
			root = (root >> 1) + bit;
		} else {
			root >>= 1;
		}
	}
	return root;
}

/*
 * Diagnosis (`vrt level 1`): at every 80 MS/s start, what the first node of the run looks like in the window the library
 * chose: the histograms of the nibbles of I and of Q, so the mean (the DC), the spread and the share at the window's ends
 * (-8 and 7), in the window's steps, and the same times 2^lsb in the receiver's 10 bit counts. A window that is too
 * low shows as many samples at the ends (a value beyond wraps, so the spread of a window that is too small is not
 * the signal's), one that is too high as a small spread. From the data of the run itself: it takes no burst and
 * owns no memory (esp_sdr_diag16_ring_burst() cannot run on this thread, whose stack is in group 1).
 */
static atomic_t level_on;

int radio_level_log(bool enabled)
{
	atomic_set(&level_on, enabled);
	return 0;
}

static void level_study(const struct esp_sdr_diag16_mode *mode, const uint8_t *node, size_t count)
{
	struct radio_level level = {.gain = esp_sdr_rx_get_gain(), .lsb = mode->lsb};
	uint32_t hist[2][16] = {0};
	int64_t sum[2], squares[2];

	for (size_t k = 0; k < count; k++) {
		hist[0][node[k] >> 4]++;
		hist[1][node[k] & 15U]++;
	}
	for (int channel = 0; channel < 2; channel++) {
		sum[channel] = 0;
		squares[channel] = 0;
		for (int value = 0; value < 16; value++) {
			const int signed_value = value > 7 ? value - 16 : value;

			sum[channel] += (int64_t)signed_value * (int64_t)hist[channel][value];
			squares[channel] += (int64_t)signed_value * signed_value * (int64_t)hist[channel][value];
		}
	}
	for (int channel = 0; channel < 2; channel++) {
		/* in 1/100 of a step of the window: the mean, the spread about it, and the ends' share in 1/1000 */
		const int32_t mean = (int32_t)(sum[channel] * 100 / (int64_t)count);
		const int64_t var100 = squares[channel] * 10000 / (int64_t)count - (int64_t)mean * mean;
		const uint32_t deviation = isqrt32((uint32_t)MAX(var100, 0));
		const uint16_t ends = (uint16_t)((hist[channel][7] + hist[channel][8]) * 1000U / count);

		if (channel == 0) {
			level.mean_i = (int16_t)mean;
			level.sd_i = (uint16_t)deviation;
			level.ends_i = ends;
		} else {
			level.mean_q = (int16_t)mean;
			level.sd_q = (uint16_t)deviation;
			level.ends_q = ends;
		}
	}
	level.valid = true;
	{
		k_spinlock_key_t key = k_spin_lock(&lock);

		st.lvl = level;
		k_spin_unlock(&lock, key);
	}
	LOG_INF("level: gain %d, lsb %u (library), per 1/100 of a window step: I mean %d sd %u ends %u/1000, Q mean %d sd %u "
		"ends %u/1000; in counts: I sd %u mean %d, Q sd %u mean %d", level.gain, level.lsb, level.mean_i, level.sd_i, level.ends_i,
		level.mean_q, level.sd_q, level.ends_q, (level.sd_i << level.lsb) / 100U, (level.mean_i * (1 << level.lsb)) / 100,
		(level.sd_q << level.lsb) / 100U, (level.mean_q * (1 << level.lsb)) / 100);
}

static const char *lsb_src_name(enum vrt_lsb_src src)
{
	return src == VRT_LSB_FROM_AGC ? "fixed for the AGC" : src == VRT_LSB_FROM_PIN ? "pinned by vrt lsb" :
		"the level's estimate plus one step";
}

/* The first node of a start came: the refusals before it are over, and what the library found is the run's. */
static void start_flowing(const uint8_t *node)
{
	struct esp_sdr_diag16_mode mode = {0};
	const bool wide = esp_sdr_diag16_mode_get(&mode);
	k_spinlock_key_t key = k_spin_lock(&lock);

	st.flowing = true;
	st.failed = false;
	st.refused_run = 0U;
	st.wide4 = wide;
	st.md = mode;
	st.start_us = k_cyc_to_us_floor32(k_cycle_get_32() - run_t0);
	k_spin_unlock(&lock, key);
	if (wide) {
		LOG_INF("ring: 80 MS/s running: sync edge %u, lsb %u (%s), start %u us", mode.sync_edge, mode.lsb,
			lsb_src_name(st.lsb_src), k_cyc_to_us_floor32(k_cycle_get_32() - run_t0));
	}
	if (wide && mode.sync_edge != 0U && atomic_get(&level_on) != 0) {
		level_study(&mode, node, ESP_SDR_DIAG16_PAYLOAD);
	}
}

static void ring_sink(void *user, uint8_t *node, uint64_t index)
{
	ARG_UNUSED(user);
	/* esp_sdr_diag16_run() clears a stop requested just before it starts: this ends that run. */
	if (atomic_get(&want_gen) != run_gen) {
		esp_sdr_diag16_stop();
	}
	if (run_first) {
		if (run_wide) {
			/*
			 * 80 MS/s: the first nodes are dropped until the check of the run against the engine has answered (rx_verify.c);
			 * a run that is not the engine's is ended here, and stream_run() says so.
			 */
			switch (vfy_step()) {
			case VFY_WAIT:
				return;
			case VFY_STOP:
				esp_sdr_diag16_stop();
				return;
			default:
				break;
			}
		}
		run_first = false;
		mode_stamp(MODE_T_RX_NODE);
		/* the time of the first sample, now that the phase search (the edge test) is over */
		index_base = boot_index(run_rate) - (index >> run_shift);
		vrt_cells_start(&cells, rxs_payload_bytes(), run_rate, run_freq, (int)run_gain_idx, run_epoch,
				rx_cells_sum_wanted(), atomic_get(&sub_epoch) == last_run_epoch);
		last_run_epoch = atomic_get(&sub_epoch);
		start_flowing(node + ESP_SDR_DIAG16_HOLE);
	}
	uint32_t start_cycles = k_cycle_get_32();

	nodes++;
	/* index counts bytes, two to a sample (one at 80 MS/s); the time axis is the sample index */
	if (vrt_cells_push(&cells, node + ESP_SDR_DIAG16_HOLE, ESP_SDR_DIAG16_PAYLOAD,
			   index_base + (index >> run_shift)) != 0) {
		return;
	}
	/* copy first, ask after: a consumer held off long enough has copied what the DMA wrote */
	if (!esp_sdr_diag16_node_valid(index)) {
		vrt_cells_abort(&cells);
		return;
	}
	vrt_cells_commit(&cells);
	{
		uint32_t delta_cycles = k_cycle_get_32() - start_cycles;

		prof.node_total += delta_cycles;
		prof.node_n++;
		prof.node_max = MAX(prof.node_max, delta_cycles);
	}
	rxs_kick();
}

static void radio_run(void);

static void radio_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	radio_run();
}

/* A line of the log a failed start used to write at every try, at most one in this many ms (the rest are counted in st). */
#define FAIL_LOG_MS 10000
static int64_t fail_log_ms;
static uint32_t fail_log_skipped;

static bool fail_log_due(uint32_t *skipped)
{
	int64_t now = k_uptime_get();

	if (fail_log_ms != 0 && now - fail_log_ms < FAIL_LOG_MS) {
		fail_log_skipped++;
		return false;
	}
	fail_log_ms = now;
	*skipped = fail_log_skipped;
	fail_log_skipped = 0U;
	return true;
}

/*
 * Test hook (`vrt refuse N`): the next N starts at 80 MS/s are refused as the library refuses them (-EIO, no node), without
 * trying: N below CONFIG_APP_VRT_RX80_TRIES shows the retries, N at or above it the give-up and the failure context.
 */
static atomic_t fake_refuse;

void radio_fake_refuse(unsigned int count)
{
	atomic_set(&fake_refuse, (atomic_val_t)count);
}

/* The status of a start that is about to run: nothing of an earlier start's level or mode is this one's. */
static void run_begin_status(uint32_t rate_hz, bool wide, enum vrt_lsb_src lsb_src)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	st.tries++;
	st.flowing = false;
	st.rate_hz = rate_hz;
	st.wide4 = wide;
	st.md = (struct esp_sdr_diag16_mode){0};
	st.lsb_src = lsb_src;
	/* the level of an earlier start is not this one's (`vrt level` fills it at the first node, 80 MS/s only) */
	st.lvl = (struct radio_level){0};
	k_spin_unlock(&lock, key);
}

static void run_end_status(int ret, bool flowed, const struct esp_sdr_diag16_mode *mode, uint32_t start_cycles)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	st.last_ret = ret;
	if (!flowed) {
		/* refused: what the library found before it said no is what the status shows */
		st.md = *mode;
		st.start_us = k_cyc_to_us_floor32(k_cycle_get_32() - start_cycles);
	}
	k_spin_unlock(&lock, key);
}

static void run_log_outcome(uint32_t rate_hz, const struct esp_sdr_diag16_cfg *cfg,
			    const struct esp_sdr_diag16_stats *stats, int ret, bool flowed, bool verify_refused,
			    unsigned int wrong_edge)
{
	uint32_t skipped = 0U;

	if (flowed || ret == 0) {
		if (ret != 0) {
			LOG_ERR("ring: %d", ret);
		}
		if (cfg->dc_correct && stats->dc_ret != 0) {
			LOG_WRN("ring: DC servo: %d", stats->dc_ret);
		}
		LOG_INF("ring stopped: %u S/s, %llu bytes, %s %u, skips %u, %d ppm/100", rate_hz, stats->bytes,
			cfg->wide4 ? "bursts" : "phase slips", stats->phase_tries, stats->skips, stats->ppm_x100);
	} else if (verify_refused) {
		/* the line of the check's own says what it found (rx_verify.c); this one says what is done about it */
		LOG_WRN("ring: %u S/s start %u refused: the live ring is not the engine's; the %s edge is tried first", rate_hz,
			st.tries, wrong_edge == ESP_SDR_DIAG16_SYNC_POS ? "falling" : "rising");
	} else if (fail_log_due(&skipped)) {
		/* a refused start is tried again: its lines are not repeated at every try (the counts are in the status) */
		LOG_ERR("ring: %u S/s refused (%d), windows %u clean %u dirty %u lost %u, %u more refusals not logged",
			rate_hz, ret, stats->mode.windows, stats->mode.windows_ok, stats->mode.windows_dirty,
			stats->mode.windows_lost, skipped);
	}
}

/* The settings of the run that is starting, for the shell and the packets. */
static void run_note_settings(const struct radio_state *state, bool wide)
{
	run_rate = state->rate_hz;
	run_wide = wide;
	run_shift = vrt_bytes_per_sample(state->rate_hz) - 1U;
	run_gain_idx = (uint32_t)state->gain;
	/* the epoch the settings of this run were snapshot with (radio_get(), one lock) */
	run_epoch = state->epoch;
	run_freq = radio_center_hz(state->freq_hz);
	if (run_freq == 0U) {
		run_freq = state->freq_hz;
	}
	index_base = boot_index(state->rate_hz);
	run_first = true;
}

/* One start of the ring at the wanted rate, and its run: the library's result. */
static int stream_run(const struct radio_state *state, bool *flowed)
{
	const bool wide = state->rate_hz == VRT_RATE_4BIT_HZ;
	struct esp_sdr_diag16_cfg cfg = {
		.rate_hz = state->rate_hz,
		.wake_nodes = WAKE_NODES,
		/* Only a fixed gain has the one setting of the DC DACs to find; the 4+4 bit mode has no DC servo. */
		.dc_correct = !wide && state->gain != ESP_SDR_RX_GAIN_AUTO,
		.phase_required = true,
		.sink = ring_sink,
		.wide4 = wide,
		.lsb = ESP_SDR_DIAG16_LSB_AUTO,
	};
	enum vrt_lsb_src lsb_src = VRT_LSB_FROM_LEVEL;
#if defined(CONFIG_APP_VRT_RX80)
	/* diagnosis (`vrt edge`): the edge taken without the test, 0 looks for the clean one */
	cfg.force_edge = wide ? (uint8_t)atomic_get(&force_edge) : 0U;
	if (wide) {
		/*
		 * 80 MS/s, 4+4 bit: the window of the 4 bits by the policy (vrt_pkt.h): fixed with the AGC, the level's choice
		 * plus a step with a fixed gain, or pinned by `vrt lsb`
		 */
		int lsb;
		unsigned int margin;

		lsb_src = vrt_lsb_policy(state->gain == ESP_SDR_RX_GAIN_AUTO, (int)atomic_get(&lsb_pin),
					 CONFIG_APP_VRT_RX80_LSB_AGC, &lsb, &margin);
		cfg.lsb = (int8_t)lsb;
		cfg.lsb_margin = (uint8_t)margin;
	}
#endif
	struct esp_sdr_diag16_stats stats = {0};
	unsigned int wrong_edge = 0U;
	bool verify_refused = false;
	uint32_t start_cycles;
	int ret;

	run_note_settings(state, wide);
	run_begin_status(state->rate_hz, wide, lsb_src);
	start_cycles = k_cycle_get_32();
	run_t0 = start_cycles;
	vfy_arm(wide);
	if (wide && atomic_get(&fake_refuse) > 0) {
		(void)atomic_dec(&fake_refuse);
		ret = -EIO;
	} else {
		ret = esp_sdr_diag16_run(&cfg, &stats);
	}
	/* the check of the run (80 MS/s) is over with it, and its verdict, if it was wrong, makes the start a refused one */
	vfy_settle();
	if (wide && vfy_take_wrong(&wrong_edge)) {
		/* the next start tries the other edge first: the one that ran is the one the library remembers as clean */
		esp_sdr_diag16_edge_first(wrong_edge == ESP_SDR_DIAG16_SYNC_POS ? ESP_SDR_DIAG16_SYNC_NEG :
					  ESP_SDR_DIAG16_SYNC_POS);
		if (ret == 0) {
			ret = -EIO;
		}
		verify_refused = true;
#if defined(CONFIG_APP_VRT_RX80)
		/* an edge forced by `vrt edge` that the check finds wrong is dropped: the next start looks for the clean one */
		if (cfg.force_edge != 0U && atomic_cas(&force_edge, (atomic_val_t)cfg.force_edge, 0)) {
			LOG_WRN("ring: the edge %u that `vrt edge` forced is wrong: the starts look for the clean one again", cfg.force_edge);
		}
#endif
	}
	ring_skips += stats.skips;
	last_ring_err = ret;
	*flowed = !run_first;
	run_end_status(ret, *flowed, &stats.mode, start_cycles);
	run_log_outcome(state->rate_hz, &cfg, &stats, ret, *flowed, verify_refused, wrong_edge);
	return ret;
}

/* The receive mode's start: the cells afresh (the transmit run left the group as it liked), the thread. */
int radio_threads_start(void)
{
	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
	gain_max = esp_sdr_rx_gain_max();
	(void)vfy_init();
	vrt_cells_init(&cells, &cell_mem[0][0], cell_meta, CONFIG_APP_VRT_CELLS, CELL_STRIDE);
	memset(&radio_thread, 0, sizeof(radio_thread));
	/* a transmit run in between may have moved the radio (RF runs): tune and set the gain again */
	have.valid = false;
	atomic_set(&want_gen, 0);
	run_gen = 0;
	refused_gen = failed_gen = -1;
	{
		k_spinlock_key_t key = k_spin_lock(&lock);

		/* the totals since boot stay; what belongs to the last thread's run goes */
		st.flowing = st.failed = false;
		st.refused_run = 0U;
		k_spin_unlock(&lock, key);
	}
	k_sem_reset(&kick);
	k_thread_create(&radio_thread, radio_stack, K_THREAD_STACK_SIZEOF(radio_stack), radio_entry, NULL,
			NULL, NULL, K_PRIO_PREEMPT(0), 0, K_FOREVER);
	k_thread_name_set(&radio_thread, "vrt_radio");
#if defined(CONFIG_SMP) && defined(CONFIG_SCHED_CPU_MASK)
	if (CONFIG_APP_VRT_RX_CPU >= 0 && arch_num_cpus() > 1) {
		(void)k_thread_cpu_pin(&radio_thread, CONFIG_APP_VRT_RX_CPU);
	}
#endif
	k_thread_start(&radio_thread);
	return 0;
}

/* The thread ends once the ring has stopped (vrt_rx_quit is set, the radio is off): 0, or -EBUSY. */
int radio_threads_stop(void)
{
	k_sem_give(&kick);
	return k_thread_join(&radio_thread, K_SECONDS(3)) == 0 ? 0 : -EBUSY;
}

/*
 * A start of the ring that gave no node: the thread's next step, as the wait before it tries again (ms), or 0 for
 * "gives up".
 *
 * 8+8 bit rates keep their old behaviour, every 50 ms for ever. At 80 MS/s the library's edge test fails on about 6 of 90
 * boots (-EIO, no clean edge of the GPIO synchroniser), up to 7 starts in a row (measured on one board), and then
 * finds one: the thread tries CONFIG_APP_VRT_RX80_TRIES starts in all, CONFIG_APP_VRT_RX80_RETRY_MS apart (the
 * library's own test takes 27 ms, 135 ms with the second edge, and the check of the run 27 to 37 ms more), which is above
 * the longest run seen. Then it gives up for these settings: a
 * start that fails that often is not marginal, and trying for ever would only spin the CPU and hide the
 * failure; a change of a setting, a new subscriber or a mode switch tries again. -EINVAL and -ENOTSUP are the
 * configuration's: no second try.
 */
static uint32_t refused_start(const struct radio_state *state, atomic_val_t gen, int ret)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	uint32_t wait = 50U;
	bool giveup = false;

	if (refused_gen != gen) {
		refused_gen = gen;
		st.refused_run = 0U;
	}
	st.refused++;
	st.refused_run++;
	st.refused_max = MAX(st.refused_max, st.refused_run);
#if defined(CONFIG_APP_VRT_RX80)
	if (state->rate_hz == VRT_RATE_4BIT_HZ) {
		wait = CONFIG_APP_VRT_RX80_RETRY_MS;
		giveup = ret == -EINVAL || ret == -ENOTSUP || st.refused_run >= CONFIG_APP_VRT_RX80_TRIES;
	}
#endif
	if (giveup) {
		st.failed = true;
		st.giveups++;
		st.fail_epoch = run_epoch;
		st.fail_gain = (int)run_gain_idx;
		st.fail_freq = run_freq;
		st.fail_rate = state->rate_hz;
		failed_gen = gen;
		wait = 0U;
	}
	k_spin_unlock(&lock, key);
	if (giveup) {
		LOG_ERR("ring: %u S/s did not start after %u tries (%d): off until a setting, the subscriber or the mode changes",
			state->rate_hz, st.refused_run, ret);
		rxs_kick();
	}
	return wait;
}

static void radio_run(void)
{
	for (;;) {
		struct radio_state state;
		atomic_val_t gen;
		bool flowed;
		int ret;

		if (atomic_get(&vrt_rx_quit) != 0) {
			return;
		}
		k_sem_reset(&kick);
		gen = atomic_get(&want_gen);
		radio_get(&state);
		if (!state.on) {
			(void)k_sem_take(&kick, K_MSEC(POLL_MS));
			continue;
		}
		if (gen == failed_gen) {
			/* the start gave up for these settings: nothing changes until a setting, the subscriber or the mode does */
			(void)k_sem_take(&kick, K_MSEC(POLL_MS));
			continue;
		}
		if (radio_apply(&state) != 0) {
			/* it cannot tune: try again, ever less often, until a request changes it */
			(void)k_sem_take(&kick, K_MSEC(backoff_ms));
			backoff_ms = MIN(backoff_ms * 2U, 2000U);
			continue;
		}
		backoff_ms = POLL_MS;
		if (atomic_get(&want_gen) != gen) {
			continue;
		}
		run_gen = gen;
		ret = stream_run(&state, &flowed);
		if (ret != 0) {
			/* no clean phase, no data: not a busy loop of attempts */
			uint32_t wait = flowed ? 50U : refused_start(&state, gen, ret);

			if (wait != 0U) {
				(void)k_sem_take(&kick, K_MSEC(wait));
			}
		}
	}
}

bool radio_failed(struct radio_fail *failure)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	bool failed = st.failed;

	failure->rate_hz = st.fail_rate;
	failure->freq_hz = st.fail_freq;
	failure->gain = st.fail_gain;
	failure->epoch = st.fail_epoch;
	failure->seq = st.giveups;
	k_spin_unlock(&lock, key);
	failure->index = failed ? boot_index(failure->rate_hz) : 0U;
	return failed;
}

void radio_start_get(struct radio_start *start)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	*start = st;
	k_spin_unlock(&lock, key);
#if defined(CONFIG_APP_VRT_RX80)
	start->force_edge = (uint8_t)atomic_get(&force_edge);
	start->lsb_pin = (uint8_t)atomic_get(&lsb_pin);
#endif
	vfy_get(&start->vfy);
}

void radio_print(const struct shell *sh)
{
	struct radio_prof profile;
	int tx_errors, rx_errors;

	radio_errors(&tx_errors, &rx_errors);
	radio_prof_take(&profile);
	shell_print(sh, "rx ring: nodes %u, skipped runs %u, cells: gaps %u, nodes dropped %u (ring errors: tune %d ring %d); "
		    "sink cycles per node: %u mean, %u worst (%u nodes since the last look)", nodes, ring_skips,
		    cells.gaps, cells.dropped_nodes, tx_errors, rx_errors, profile.node_n != 0U ? profile.node_total / profile.node_n : 0U,
		    profile.node_max, profile.node_n);
}

void radio_start_print(const struct shell *sh)
{
	struct radio_start start;
	const char *edge;

	radio_start_get(&start);
	if (start.tries == 0U) {
		shell_print(sh, "  ring: not started yet");
		return;
	}
	edge = start.md.sync_edge == ESP_SDR_DIAG16_SYNC_NEG ? "falling" : start.md.sync_edge == ESP_SDR_DIAG16_SYNC_POS ? "rising" : "none";
	shell_print(sh, "  ring: %s, %u S/s, %s", start.wide4 ? "4+4 bit items, one byte a sample" : "8+8 bit items",
		    start.rate_hz, start.failed ? "NOT RUNNING: the start gave up, until a setting, the subscriber or the mode changes" :
		    start.flowing ? "running" : "starting");
	if (start.wide4 && start.md.sync_edge != 0U) {
		shell_print(sh, "  ring 4+4: sync edge %s, lsb %u (%s; bits [%u:%u] of 10), last start %u us: windows %u "
				"clean %u dirty %u lost %u, other edge wrong samples %u, burst error %d", edge, start.md.lsb,
			    lsb_src_name(start.lsb_src), start.md.lsb + 3U, start.md.lsb, start.start_us, start.md.windows,
			    start.md.windows_ok, start.md.windows_dirty, start.md.windows_lost, start.md.other_bad, start.md.burst_err);
	} else if (start.wide4) {
		shell_print(sh, "  ring 4+4: no clean sync edge in the last start (%u us): windows %u clean %u dirty %u lost %u, "
				"wrong samples of the other edge %u, burst error %d", start.start_us, start.md.windows, start.md.windows_ok,
			    start.md.windows_dirty, start.md.windows_lost, start.md.other_bad, start.md.burst_err);
	}
	if (start.wide4) {
		const struct radio_vfy *verify = &start.vfy;

		switch (verify->verdict) {
		case VFY_YES:
			shell_print(sh, "  ring 4+4 check of the run against the engine: verified YES (%u try compared, %u skipped, %u us "
					"from the request, %u of them before the thread ran)", verify->tried, verify->skipped, verify->us, verify->wake_us);
			break;
		case VFY_WRONG:
			shell_print(sh, "  ring 4+4 check of the run against the engine: verified NO, %u of %u samples wrong at best (%u "
					"tries compared, %u skipped): that start was refused, the other edge is tried first", verify->bad,
				    ESP_SDR_DIAG16_VERIFY_REF, verify->tried, verify->skipped);
			break;
		case VFY_SKIPPED:
			shell_print(sh, "  ring 4+4 check of the run against the engine: SKIPPED, no verdict (result %d, %u tries compared, %u "
					"skipped by the timing, burst error %d): the run goes on unchecked", verify->ret, verify->tried, verify->skipped,
				    verify->burst_err);
			break;
		case VFY_PENDING:
			shell_print(sh, "  ring 4+4 check of the run against the engine: asked for, no answer yet");
			break;
		default:
			shell_print(sh, "  ring 4+4 check of the run against the engine: %s", verify->enabled ? "none in this run" :
				    "not in this image (CONFIG_APP_VRT_RX80_VERIFY): the half duplex start does not check the run");
			break;
		}
		shell_print(sh, "  ring 4+4 library's own start check: verified %d (never in this layout); checks since boot: %u made, "
				"%u wrong (those starts refused), %u without a verdict, %u answers discarded (late or after their run)",
			    start.md.verified, verify->checked, verify->wrong, verify->unverified, verify->late);
	}
	if (start.lsb_pin != 0U && start.lsb_src != VRT_LSB_FROM_PIN) {
		shell_print(sh, "  ring 4+4: the window is pinned to lsb %u (vrt lsb): from the next 80 MS/s start", start.lsb_pin);
	}
	if (start.force_edge != 0U) {
		shell_print(sh, "  ring 4+4: the %s edge is FORCED (vrt edge, a diagnosis): the start does not test it",
			    start.force_edge == ESP_SDR_DIAG16_SYNC_NEG ? "falling" : "rising");
	}
	if (start.lvl.valid) {
		shell_print(sh, "  level of the last start's first node: gain %d, lsb %u, in 1/100 of a window step: I mean %d sd %u, Q "
				"mean %d sd %u; at the window's ends %u and %u in 1/1000", start.lvl.gain, start.lvl.lsb, start.lvl.mean_i,
			    start.lvl.sd_i, start.lvl.mean_q, start.lvl.sd_q, start.lvl.ends_i, start.lvl.ends_q);
	}
	shell_print(sh, "  ring starts since boot: %u tried, %u refused (%u in a row now, %u the most), %u gave up; last "
			"result %d", start.tries, start.refused, start.refused_run, start.refused_max, start.giveups, start.last_ret);
}
