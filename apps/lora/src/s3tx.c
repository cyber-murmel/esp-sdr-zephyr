/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The S3 as a LoRa transmitter: lib/lora's waveform generator (lora_tx_render()) feeds the esp-sdr
 * gapless ring at 5 MS/s (40 MS/s / 8, interpolated to the DAC). One frame is one transmission:
 * the stream starts, the ring is primed with zeros, the frame follows, then zeros, and the stream
 * stops, so the radio is back to receive between frames.
 *
 * Safety: the S3 transmits only at a gain step of at most CONFIG_APP_LORA_TX_GAIN_MAX (default
 * 0, the weakest). Every frame sets the step explicitly, reads it back and refuses to go on when
 * it differs or exceeds the limit.
 *
 * The renderer runs in the shell's thread at a raised priority (no extra stack: internal RAM is
 * full on the XIAO), not pinned; the DAC's leading filler is on CPU 1, and the live receiver is off.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_tx.h>
#include <esp_sdr/lora_tx.h>
#include <esp_sdr/util/cycles.h>

#include "app_shell.h"
#include "s3tx.h"

#define U(x) ((unsigned int)(x))

/* The input rate of the stream: 40 MS/s over 8, one of the integer divisors of the DAC rate. */
#define TX_RATE_HZ 5000000U
#define TX_RATE_KHZ (TX_RATE_HZ / 1000U)
/* Samples rendered and written at a time. */
#define TX_CHUNK_SAMPLES 512U
/* The player starts once the ring holds its prebuffer: write that and a chunk of zeros first, so
 * the frame does not start while the transmitter ramps up.
 */
#define TX_LEAD_SAMPLES (TX_RATE_KHZ * (CONFIG_ESP_SDR_TX_DAC_PREBUF_MS + 1U) + TX_CHUNK_SAMPLES)
/* Zeros after the frame, 1 ms. */
#define TX_TAIL_SAMPLES TX_RATE_KHZ
/* Input queued ahead of the air at most: half the ring, so a late renderer never laps it. A small ring
 * cannot spare that: the DAC's filler reads up to one block (16380 outputs, 2048 inputs at x8)
 * ahead of the air, and the queue must not lap it, so then the ring less two blocks and a chunk.
 */
#define TX_RING_HALF (CONFIG_ESP_SDR_TX_DAC_RING_SAMPLES / 2U)
#define TX_RING_LESS_FILL (CONFIG_ESP_SDR_TX_DAC_RING_SAMPLES - 2U * 2048U - TX_CHUNK_SAMPLES)
#define TX_QUEUE_MAX_SAMPLES MAX(TX_RING_HALF, TX_RING_LESS_FILL)
/* No progress for this long: the player does not run. */
#define TX_STALL_MS 2000
/* The player starts the front end before the first sample and the banks flush after the last. */
#define TX_PLAYOUT_SLACK_MS 1000
#define TX_FLUSH_MS 3
/* Above the shell's own priority, below the DAC's fillers (5 by default, a smaller number runs first). */
#define TX_PRIORITY K_PRIO_PREEMPT(6)
/* The DAC takes the top 10 bits of an int16: one DAC step is 64 of them. */
#define INT16_PER_DAC_STEP 64
#define DAC_PEAK_MAX 511
#define DAC_PEAK_DEFAULT 100
#define PAYLOAD_SHELL_MAX 120U
#define PAYLOAD_MAX 255U

#define PRERENDER_SAMPLES (CONFIG_APP_LORA_TX_PRERENDER_KB * 1024U / sizeof(struct esp_sdr_iq16))

BUILD_ASSERT(TX_LEAD_SAMPLES < TX_QUEUE_MAX_SAMPLES,
	     "the ring is too small for the prebuffer: ESP_SDR_TX_DAC_RING_SAMPLES or ..._PREBUF_MS");
BUILD_ASSERT(CONFIG_APP_LORA_TX_GAIN_MAX >= 0, "gain limit");

/* The generator's state (5.2 kB, read at every sample but small enough for the data cache), the
 * chunk and the pre-rendered frame are in the PSRAM: internal RAM has no room beside the receiver.
 */
ESP_SDR_BUF_DEFINE(BULK, struct lora_tx_state, tx_state, [1], 16, NOINIT);
ESP_SDR_BUF_DEFINE(BULK, struct esp_sdr_iq16, tx_chunk, [TX_CHUNK_SAMPLES], 16, NOINIT);
ESP_SDR_BUF_DEFINE(BULK, struct esp_sdr_iq16, tx_frame_buf, [MAX(PRERENDER_SAMPLES, 1U)], 16,
		   NOINIT);

/* What `slora tx cfg` and `opt` set. */
struct s3tx_settings {
	uint32_t channel_khz;
	/* The bandwidth as `slora sx` takes it: 203, 406, 812 or 1625. */
	uint32_t bw_arg;
	uint8_t sf;
	uint8_t cr;
	int gain;
	bool invert;
	int32_t cfo_hz;
	uint8_t sync;
	/* Peak of the DAC words, of 511. */
	int dac_peak;
};

/* What the channel and the settings make of the radio. */
struct s3tx_plan {
	uint32_t lo_mhz;
	int32_t if_hz;
	uint32_t bw_hz;
};

/* One frame on its way: rendered ahead (prerendered) or at the pace of the ring. */
struct s3tx_frame {
	size_t total_samples;
	size_t pos;
	bool prerendered;
};

struct s3tx_result {
	size_t samples;
	uint32_t late;
	uint32_t dropped;
	bool prerendered;
};

/* The TX LO's PLL residual (LO minus the whole MHz asked), latched when a frame has played
 * out, before the stop: the getter is overwritten by every later retune (the RX LO after the frame).
 * Not valid before a frame, nor after a start or playout that failed. */
static int32_t s3tx_lo_residual_hz;
static bool s3tx_lo_residual_valid;

static struct s3tx_settings s3tx = {
	.channel_khz = CONFIG_APP_SX_FREQ_MHZ * 1000U,
	.bw_arg = 812,
	.sf = 7,
	.cr = 1,
	.gain = 0,
	.sync = LORA_TX_SYNC_DEFAULT,
	.dac_peak = DAC_PEAK_DEFAULT,
};

static atomic_t s3tx_active;
static int saved_priority;

bool lora_s3tx_busy(void)
{
	return atomic_get(&s3tx_active) != 0;
}

/* ---- Settings and plan ---- */

static uint32_t s3tx_bw_hz(uint32_t bw_arg)
{
	switch (bw_arg) {
	case 203:
		return 203125U;
	case 406:
		return 406250U;
	case 812:
		return 812500U;
	case 1625:
		return 1625000U;
	default:
		return 0U;
	}
}

/*
 * The LO is the whole MHz one below the channel's, so the channel sits 1 to 2 MHz above it
 * (CCW rotation of I + jQ is above the LO), clear of the LO leakage and inside 0.45 of the rate.
 */
static int s3tx_make_plan(const struct shell *sh, const struct s3tx_settings *set,
			  struct s3tx_plan *plan)
{
	uint32_t half_bw_khz = set->bw_arg / 2U;
	int64_t edge_hz;

	/* The whole channel inside the 2400 to 2483.5 MHz ISM band, as `slora sx` checks. */
	if (set->channel_khz < 2400000U + half_bw_khz + 1U ||
	    set->channel_khz + half_bw_khz + 1U > 2483500U) {
		shell_error(sh, "channel outside 2400 to 2483.5 MHz");
		return -EINVAL;
	}
	plan->bw_hz = s3tx_bw_hz(set->bw_arg);
	plan->lo_mhz = set->channel_khz / 1000U - 1U;
	plan->if_hz = (int32_t)(set->channel_khz * 1000U - plan->lo_mhz * 1000000U);
	/* The LO leak and the image (LO - IF, mirrored channel) must stay in the band too. */
	if (2U * plan->lo_mhz * 1000U < set->channel_khz + 2400000U + half_bw_khz + 1U) {
		shell_error(sh, "LO %u MHz puts the image below 2400 MHz: a higher channel",
			    U(plan->lo_mhz));
		return -EINVAL;
	}
	edge_hz = llabs((long long)plan->if_hz + set->cfo_hz) + plan->bw_hz / 2U;
	if (edge_hz * 100 >= (int64_t)45 * TX_RATE_HZ) {
		shell_error(sh, "if %d + cfo %d Hz and bw %u Hz reach 0.45 of the %u Hz rate: a "
				"channel closer above a whole MHz, or a smaller cfo or bandwidth",
			    plan->if_hz, set->cfo_hz, U(plan->bw_hz), U(TX_RATE_HZ));
		return -EINVAL;
	}
	return 0;
}

static void s3tx_fill_cfg(const struct s3tx_settings *set, const struct s3tx_plan *plan,
			  struct lora_tx_cfg *cfg)
{
	lora_tx_cfg_defaults(cfg);
	cfg->sf = set->sf;
	cfg->cr = set->cr;
	cfg->crc = true;
	cfg->iq_invert = set->invert;
	cfg->sync = set->sync;
	cfg->preamble = (uint16_t)MIN(CONFIG_APP_SX_PREAMBLE, UINT16_MAX);
	cfg->bw_hz = plan->bw_hz;
	cfg->fs_hz = TX_RATE_HZ;
	cfg->if_hz = plan->if_hz;
	cfg->cfo_hz = set->cfo_hz;
	cfg->amp = (int16_t)(set->dac_peak * INT16_PER_DAC_STEP);
}

/* ---- The radio ---- */

/* The transmit step: at most the configured limit, set and read back, before every frame. */
static int s3tx_apply_gain(const struct shell *sh)
{
	int ret;

	if (s3tx.gain < 0 || s3tx.gain > CONFIG_APP_LORA_TX_GAIN_MAX) {
		shell_error(sh, "tx gain %d above the limit %d (CONFIG_APP_LORA_TX_GAIN_MAX)", s3tx.gain,
			    CONFIG_APP_LORA_TX_GAIN_MAX);
		return -EPERM;
	}
	ret = esp_sdr_tx_set_gain(s3tx.gain);
	if (ret != 0) {
		shell_error(sh, "tx gain %d refused: %d", s3tx.gain, ret);
		return ret;
	}
	if (esp_sdr_tx_get_gain() != s3tx.gain) {
		shell_error(sh, "tx gain reads back %d, not %d", esp_sdr_tx_get_gain(), s3tx.gain);
		return -EIO;
	}
	return 0;
}

/* The stream on the plan's LO, at the checked gain, which is read again once the stream runs. */
static int s3tx_start_stream(const struct shell *sh, const struct s3tx_plan *plan)
{
	int ret = s3tx_apply_gain(sh);

	if (ret != 0) {
		return ret;
	}
	/* The receiver may have left a kHz offset on the LO; the whole MHz is the transmit LO. */
	ret = esp_sdr_set_freq_offset(0);
	if (ret != 0 && ret != -ERANGE) {
		shell_error(sh, "lo offset failed: %d", ret);
		return ret;
	}
	s3tx_lo_residual_valid = false;
	ret = esp_sdr_tx_start((uint64_t)plan->lo_mhz * 1000000U, TX_RATE_HZ);
	if (ret != 0) {
		if (ret == -EBUSY) {
			shell_error(sh, "tx start refused: the receiver or the player is busy");
		} else {
			shell_error(sh, "tx start failed: %d (LO %u MHz)", ret, U(plan->lo_mhz));
		}
		return ret;
	}
	if (esp_sdr_tx_get_gain() != s3tx.gain || esp_sdr_tx_get_gain() > CONFIG_APP_LORA_TX_GAIN_MAX) {
		(void)esp_sdr_tx_stop();
		shell_error(sh, "tx gain changed to %d at the start: stopped", esp_sdr_tx_get_gain());
		return -EIO;
	}
	return 0;
}

/* ---- The ring ---- */

/* One chunk into the ring once it has room; a player that does not run is an error. */
static int s3tx_write_paced(const struct esp_sdr_iq16 *samples, size_t count)
{
	int64_t stall_deadline_ms = k_uptime_get() + TX_STALL_MS;
	int taken;

	while (esp_sdr_tx_dac_queued() >= TX_QUEUE_MAX_SAMPLES) {
		if (k_uptime_get() > stall_deadline_ms) {
			return -ETIMEDOUT;
		}
		k_usleep(300);
	}
	taken = esp_sdr_tx_write(samples, count);
	return taken < 0 ? taken : 0;
}

static int s3tx_write_zeros(size_t count)
{
	int ret = 0;

	memset(tx_chunk, 0, sizeof(tx_chunk));
	for (size_t done = 0; ret == 0 && done < count; done += TX_CHUNK_SAMPLES) {
		ret = s3tx_write_paced(tx_chunk, MIN(count - done, (size_t)TX_CHUNK_SAMPLES));
	}
	return ret;
}

/* The next samples of the frame: a slice of the pre-rendered one, or rendered into the chunk. */
static size_t s3tx_next_chunk(struct s3tx_frame *frame, const struct esp_sdr_iq16 **chunk)
{
	size_t room = MIN(frame->total_samples - frame->pos, (size_t)TX_CHUNK_SAMPLES);
	size_t got;

	if (frame->prerendered) {
		*chunk = &tx_frame_buf[frame->pos];
		got = room;
	} else {
		got = lora_tx_render(&tx_state[0], tx_chunk, room);
		*chunk = tx_chunk;
	}
	frame->pos += got;
	return got;
}

static void s3tx_collect_stats(const struct s3tx_frame *frame, struct s3tx_result *result)
{
	struct esp_sdr_tx_dac_stats dac;

	/* Before the stream runs dry: the zeros after the tail are not under-runs of the frame. */
	esp_sdr_tx_dac_get_stats(&dac);
	result->samples = frame->total_samples;
	/* Every restart also counts as an error: count it once. */
	result->late = dac.underruns + dac.restarts;
	result->dropped = (uint32_t)dac.dropped;
	result->prerendered = frame->prerendered;
}

/* Lead of zeros, the frame, tail of zeros. */
static int s3tx_feed(struct s3tx_frame *frame, struct s3tx_result *result)
{
	int ret = s3tx_write_zeros(TX_LEAD_SAMPLES);

	while (ret == 0 && frame->pos < frame->total_samples) {
		const struct esp_sdr_iq16 *chunk;
		size_t chunk_samples = s3tx_next_chunk(frame, &chunk);

		ret = chunk_samples == 0U ? -EIO : s3tx_write_paced(chunk, chunk_samples);
	}
	if (ret == 0) {
		ret = s3tx_write_zeros(TX_TAIL_SAMPLES);
	}
	s3tx_collect_stats(frame, result);
	return ret;
}

static int s3tx_wait_playout(const struct s3tx_frame *frame)
{
	int64_t deadline_ms = k_uptime_get() + frame->total_samples / TX_RATE_KHZ + TX_PLAYOUT_SLACK_MS;

	while (esp_sdr_tx_dac_queued() > 0U) {
		if (k_uptime_get() > deadline_ms) {
			return -ETIMEDOUT;
		}
		k_usleep(500);
	}
	/* The last blocks still sit in the DAC's two banks. */
	k_msleep(TX_FLUSH_MS);
	return 0;
}

/* Encode and, if it fits the buffer, render the whole frame before the radio is on. */
static int s3tx_prepare_frame(const struct lora_tx_cfg *cfg, const uint8_t *payload, size_t len,
			      struct s3tx_frame *frame)
{
	int total = lora_tx_init(&tx_state[0], cfg, payload, len);

	if (total < 0) {
		return total;
	}
	frame->total_samples = (size_t)total;
	frame->pos = 0;
	frame->prerendered = false;
	if ((size_t)total > PRERENDER_SAMPLES) {
		return 0;
	}
	if (lora_tx_render(&tx_state[0], tx_frame_buf, (size_t)total) != (size_t)total) {
		return -EIO;
	}
	frame->prerendered = true;
	return 0;
}

/* One frame, one transmission. */
static int s3tx_transmit(const struct shell *sh, const uint8_t *payload, size_t len,
			 struct s3tx_result *result)
{
	struct s3tx_plan plan;
	struct lora_tx_cfg cfg;
	struct s3tx_frame frame;
	int ret = s3tx_make_plan(sh, &s3tx, &plan);

	if (ret != 0) {
		return ret;
	}
	s3tx_fill_cfg(&s3tx, &plan, &cfg);
	ret = s3tx_prepare_frame(&cfg, payload, len, &frame);
	if (ret != 0) {
		shell_error(sh, "frame refused: %d", ret);
		return ret;
	}
	ret = s3tx_start_stream(sh, &plan);
	if (ret != 0) {
		return ret;
	}
	ret = s3tx_feed(&frame, result);
	if (ret == 0) {
		ret = s3tx_wait_playout(&frame);
	}
	if (ret == 0) {
		/* After the player's retune (temperature model), before the stop hands the LO back. */
		s3tx_lo_residual_hz = esp_sdr_get_lo_residual_hz();
		s3tx_lo_residual_valid = true;
	}
	(void)esp_sdr_tx_stop();
	return ret;
}

/* ---- Claiming the transmitter ---- */

static int s3tx_claim(const struct shell *sh)
{
	if (lora_app_rx_running()) {
		shell_error(sh, "the live receiver runs: slora rx stop");
		return -EBUSY;
	}
	if (!atomic_cas(&s3tx_active, 0, 1)) {
		shell_error(sh, "the transmitter is busy");
		return -EBUSY;
	}
	saved_priority = k_thread_priority_get(k_current_get());
	if (saved_priority > TX_PRIORITY) {
		k_thread_priority_set(k_current_get(), TX_PRIORITY);
	}
	return 0;
}

static void s3tx_release(void)
{
	k_thread_priority_set(k_current_get(), saved_priority);
	atomic_set(&s3tx_active, 0);
}

/* The radio up and the transmitter claimed; release with s3tx_release() and the receiver's LO back. */
static int s3tx_claim_radio(const struct shell *sh)
{
	int ret = s3tx_claim(sh);

	if (ret != 0) {
		return ret;
	}
	ret = lora_app_radio_up(sh);
	if (ret != 0) {
		s3tx_release();
	}
	return ret;
}

static void s3tx_release_radio(const struct shell *sh)
{
	(void)lora_app_radio_restore(sh);
	s3tx_release();
}

/* ---- Shell ---- */

/* Print one transmission's line. */
static void s3tx_print_result(const struct shell *sh, unsigned int seq, int ret,
			      const struct s3tx_result *result)
{
	if (ret != 0) {
		shell_print(sh, "TX %u fail err=%d", seq, ret);
		return;
	}
	shell_print(sh, "TX %u ok samples=%u late=%u drop=%u pre=%u", seq, U(result->samples),
		    U(result->late), U(result->dropped), result->prerendered);
}

/* slora tx cfg <MHz> <sf 5..12> <bw 203|406|812|1625> <cr 1..4> */
static int cmd_cfg(const struct shell *sh, size_t argc, char **argv)
{
	struct s3tx_settings next = s3tx;
	struct s3tx_plan plan;
	long spreading_factor, bandwidth, coding_rate;

	ARG_UNUSED(argc);
	if (parse_khz(sh, argv[1], &next.channel_khz) != 0 ||
	    app_shell_long(sh, argv[2], 5, 12, &spreading_factor) != 0 ||
	    app_shell_long(sh, argv[3], 1, 2000, &bandwidth) != 0 ||
	    app_shell_long(sh, argv[4], 1, 4, &coding_rate) != 0) {
		return -EINVAL;
	}
	next.sf = (uint8_t)spreading_factor;
	next.bw_arg = (uint32_t)bandwidth;
	next.cr = (uint8_t)coding_rate;
	if (s3tx_bw_hz(next.bw_arg) == 0U) {
		shell_error(sh, "bad bandwidth: %ld (203, 406, 812 or 1625 kHz)", bandwidth);
		return -EINVAL;
	}
	if (s3tx_make_plan(sh, &next, &plan) != 0) {
		return -EINVAL;
	}
	s3tx = next;
	return 0;
}

/* slora tx opt <gain> <inv 0|1> <cfo_hz> <sync> <amp 1..511> */
static int cmd_opt(const struct shell *sh, size_t argc, char **argv)
{
	struct s3tx_settings next = s3tx;
	struct s3tx_plan plan;
	long gain, invert, cfo_hz, sync, dac_peak;

	ARG_UNUSED(argc);
	if (app_shell_long(sh, argv[1], 0, 255, &gain) != 0 ||
	    app_shell_long(sh, argv[2], 0, 1, &invert) != 0 ||
	    app_shell_long(sh, argv[3], -1000000, 1000000, &cfo_hz) != 0 ||
	    app_shell_long(sh, argv[4], 0, 255, &sync) != 0 ||
	    app_shell_long(sh, argv[5], 1, DAC_PEAK_MAX, &dac_peak) != 0) {
		return -EINVAL;
	}
	if (gain > CONFIG_APP_LORA_TX_GAIN_MAX) {
		shell_error(sh, "tx gain %ld above the limit %d (CONFIG_APP_LORA_TX_GAIN_MAX)", gain,
			    CONFIG_APP_LORA_TX_GAIN_MAX);
		return -EPERM;
	}
	next.gain = (int)gain;
	next.invert = invert != 0;
	next.cfo_hz = (int32_t)cfo_hz;
	next.sync = (uint8_t)sync;
	next.dac_peak = (int)dac_peak;
	if (s3tx_make_plan(sh, &next, &plan) != 0) {
		return -EINVAL;
	}
	s3tx = next;
	return 0;
}

/* residual_hz: the TX LO's offset from the whole MHz asked for, latched at the end of the last
 * transmission (`none` before the first one or after a failed one; `lora_cap.py txcal` subtracts it). */
static int cmd_show(const struct shell *sh, size_t argc, char **argv)
{
	struct s3tx_plan plan = {0};
	int ret = s3tx_make_plan(sh, &s3tx, &plan);

	char residual[12] = "none";

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (s3tx_lo_residual_valid) {
		snprintk(residual, sizeof(residual), "%d", (int)s3tx_lo_residual_hz);
	}
	shell_print(sh, "tx: ch_khz=%u sf=%u bw=%u cr=%u pre=%u crc=1 sync=0x%02x inv=%u cfo=%d",
		    U(s3tx.channel_khz), s3tx.sf, U(s3tx.bw_arg), s3tx.cr,
		    U(MIN(CONFIG_APP_SX_PREAMBLE, UINT16_MAX)), s3tx.sync, s3tx.invert, (int)s3tx.cfo_hz);
	shell_print(sh, "tx: lo_mhz=%u if_hz=%d fs_hz=%u gain=%d gain_max=%d amp=%d amp_i16=%d "
			"prerender_samples=%u ring=%u valid=%u residual_hz=%s",
		    U(plan.lo_mhz), (int)plan.if_hz, U(TX_RATE_HZ), s3tx.gain,
		    CONFIG_APP_LORA_TX_GAIN_MAX, s3tx.dac_peak, s3tx.dac_peak * INT16_PER_DAC_STEP,
		    U(PRERENDER_SAMPLES), U(CONFIG_ESP_SDR_TX_DAC_RING_SAMPLES), ret == 0,
		    residual);
	return 0;
}

/* Transmit the payload and print the line; the radio is claimed and returned here. */
static int s3tx_send_one(const struct shell *sh, const uint8_t *payload, size_t len)
{
	struct s3tx_result result = {0};
	int ret = s3tx_claim_radio(sh);

	if (ret != 0) {
		return ret;
	}
	ret = s3tx_transmit(sh, payload, len, &result);
	s3tx_release_radio(sh);
	s3tx_print_result(sh, len > 0U ? payload[0] : 0U, ret, &result);
	return ret;
}

/* slora tx send <hex> */
static int cmd_send(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t payload[PAYLOAD_SHELL_MAX];
	size_t hex_length = strlen(argv[1]);

	ARG_UNUSED(argc);
	if (hex_length == 0U || (hex_length & 1U) != 0U || hex_length / 2U > sizeof(payload) ||
	    hex2bin(argv[1], hex_length, payload, sizeof(payload)) != hex_length / 2U) {
		shell_error(sh, "bad payload: even number of hex digits, 1 to %u bytes",
			    U(sizeof(payload)));
		return -EINVAL;
	}
	return s3tx_send_one(sh, payload, hex_length / 2U);
}

/* Frames of the sequence number (mod 256) and the counting fill, over one claim of the radio. */
static int s3tx_send_series(const struct shell *sh, long count, long len, long gap_ms,
			    long *sent, uint32_t *late_total)
{
	uint8_t payload[PAYLOAD_MAX];
	int ret = s3tx_claim_radio(sh);

	if (ret != 0) {
		return ret;
	}
	for (long i = 0; ret == 0 && i < count; i++) {
		struct s3tx_result result = {0};

		payload[0] = (uint8_t)i;
		for (long k = 1; k < len; k++) {
			payload[k] = (uint8_t)k;
		}
		ret = s3tx_transmit(sh, payload, (size_t)len, &result);
		s3tx_print_result(sh, (uint8_t)i, ret, &result);
		*sent += ret == 0 ? 1 : 0;
		*late_total += result.late + result.dropped;
		if (ret == 0 && gap_ms > 0 && i + 1 < count) {
			k_msleep(gap_ms);
		}
	}
	s3tx_release_radio(sh);
	return ret;
}

/* slora tx sendn <n> <len> <gap_ms> */
static int cmd_sendn(const struct shell *sh, size_t argc, char **argv)
{
	long count, len, gap_ms, sent = 0;
	uint32_t late_total = 0;
	int ret;

	ARG_UNUSED(argc);
	if (app_shell_long(sh, argv[1], 1, 1000, &count) != 0 ||
	    app_shell_long(sh, argv[2], 1, PAYLOAD_MAX, &len) != 0 ||
	    app_shell_long(sh, argv[3], 0, 60000, &gap_ms) != 0) {
		return -EINVAL;
	}
	ret = s3tx_send_series(sh, count, len, gap_ms, &sent, &late_total);
	shell_print(sh, "TXN sent=%ld of %ld len=%ld late_or_dropped=%u ret=%d", sent, count, len,
		    U(late_total), ret);
	return ret;
}

/* Render one frame into the chunk, timing the renderer alone. */
static int s3tx_bench_frame(const struct lora_tx_cfg *cfg, const uint8_t *payload, size_t len,
			    uint64_t *cycles, uint64_t *samples)
{
	size_t rendered;
	int ret = lora_tx_init(&tx_state[0], cfg, payload, len);

	if (ret < 0) {
		return ret;
	}
	do {
		uint32_t start_cycles = esp_sdr_cycles();

		rendered = lora_tx_render(&tx_state[0], tx_chunk, TX_CHUNK_SAMPLES);
		*cycles += (uint32_t)(esp_sdr_cycles() - start_cycles);
		*samples += rendered;
	} while (rendered == TX_CHUNK_SAMPLES);
	return 0;
}

/* slora tx bench: one second of samples through lora_tx_render(), no RF */
static int cmd_bench(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t payload[PAYLOAD_SHELL_MAX];
	struct s3tx_plan plan;
	struct lora_tx_cfg cfg;
	uint64_t cycles = 0, samples = 0;
	uint32_t budget_cycles = sys_clock_hw_cycles_per_sec() / TX_RATE_HZ;
	uint32_t frames = 0;
	int ret;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	for (size_t k = 0; k < sizeof(payload); k++) {
		payload[k] = (uint8_t)k;
	}
	if (s3tx_make_plan(sh, &s3tx, &plan) != 0 || s3tx_claim(sh) != 0) {
		return -EINVAL;
	}
	s3tx_fill_cfg(&s3tx, &plan, &cfg);
	for (ret = 0; ret == 0 && samples < TX_RATE_HZ; frames++) {
		ret = s3tx_bench_frame(&cfg, payload, sizeof(payload), &cycles, &samples);
	}
	s3tx_release();
	if (ret != 0 || samples == 0U) {
		shell_error(sh, "bench: frame refused: %d", ret);
		return ret != 0 ? ret : -EIO;
	}
	shell_print(sh, "bench: frames=%u samples=%u cycles_per_sample_x100=%u budget_cycles=%u "
			"load_pct=%u", U(frames), U(samples), U(cycles * 100U / samples),
		    U(budget_cycles), U(cycles * 100U / samples / budget_cycles));
	return 0;
}

/* The DAC player's statistics of the last frame: why samples came late. */
static int cmd_dac(const struct shell *sh, size_t argc, char **argv)
{
	struct esp_sdr_tx_dac_stats dac;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	esp_sdr_tx_dac_get_stats(&dac);
	shell_print(sh, "dac: played=%u dropped=%u underruns=%u overruns=%u switches=%u errors=%u "
			"restarts=%u interp=%u elapsed_us=%u simd=%u/%u",
		    U(dac.played), U(dac.dropped), U(dac.underruns), U(dac.overruns),
		    U(dac.switches), U(dac.errors), U(dac.restarts), U(dac.interp),
		    U(dac.elapsed_us), dac.simd, dac.simd8);
	shell_print(sh, "dac: fill_us=%u/%u blocks=%u/%u cpu=%u/%u fill_us_max=%u slack_us_min=%d "
			"wake_late_us_max=%u idle_us_max=%u switch_us_max=%u start_margin_us=%d",
		    U(dac.fill_us[0]), U(dac.fill_us[1]), U(dac.fill_blocks[0]),
		    U(dac.fill_blocks[1]), U(dac.fill_cpu[0]), U(dac.fill_cpu[1]),
		    U(dac.fill_us_max), (int)dac.slack_us_min, U(dac.wake_late_us_max),
		    U(dac.idle_us_max), U(dac.switch_us_max), (int)dac.start_margin_us);
	return 0;
}

static const struct shell_static_entry s3tx_entries[] = {
	SHELL_CMD_ARG(cfg, NULL, "<MHz> <sf 5..12> <bw 203|406|812|1625> <cr 1..4>", cmd_cfg, 5, 0),
	SHELL_CMD_ARG(opt, NULL, "<gain> <inv 0|1> <cfo_hz> <sync> <amp 1..511>", cmd_opt, 6, 0),
	SHELL_CMD(show, NULL, "The transmitter's settings", cmd_show),
	SHELL_CMD_ARG(send, NULL, "<hex>: one frame, up to 120 bytes", cmd_send, 2, 0),
	SHELL_CMD_ARG(sendn, NULL, "<n> <len> <gap_ms>: n frames, byte 0 is the sequence", cmd_sendn,
		      4, 0),
	SHELL_CMD(bench, NULL, "Cycles per sample of the renderer, no RF", cmd_bench),
	SHELL_CMD(dac, NULL, "The DAC player's statistics of the last frame", cmd_dac),
	SHELL_SUBCMD_SET_END};

const union shell_cmd_entry lora_s3tx_cmds = {.entry = s3tx_entries};
