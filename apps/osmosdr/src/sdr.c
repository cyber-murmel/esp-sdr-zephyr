/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The SDR behind the USB function: settings from the vendor requests, the
 * receive stream and the throughput tests.
 *
 * Receive: a cooperative worker thread pinned to CPU 1 runs
 * esp_sdr_ring_run(), which masks that CPU's interrupts except for short
 * windows in which pending ones run; its sink packs the
 * decimated samples into blocks (fine tuning NCO, 8 or 16 bit items). A
 * thread on CPU 0 hands full blocks to bulk IN. Blocks are used strictly in
 * order: prod (filled) >= sub (queued on USB) >= done (completed). With no
 * block free the sink drops samples and flags the next block. A settings
 * change stops the run, applies them and starts a new one; the sample index
 * keeps counting real time across the restart, so the host sees the hole.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_ring.h>
#include <esp_sdr/esp_sdr_tx.h>
#include <esp_sdr/esp_sdr_place.h>

#include <esp_sdr/esdr_cal.h>
#include <esp_sdr/esdr_dev.h>
#include <esp_sdr/esdr_proto.h>
#include <esp_sdr/esdr_req.h>
#include "sdr.h"
#include "usb_sdr.h"

LOG_MODULE_REGISTER(sdr, LOG_LEVEL_INF);

#define RX_CPU  1
#define USB_CPU 0

/* LO below the centre with offset tuning: the ring's -fs/4 mix. */
#define OFFSET_HZ (ESP_SDR_RING_RATE_HZ / 4U)

/* Internal RAM for the USB DMA: what fits above the capture bank, the rest in DRAM. */
#define BLOCKS      CONFIG_APP_RX_BLOCKS
#define HIGH_BLOCKS MIN(BLOCKS, CONFIG_APP_RX_HIGH_BLOCKS)
/* Pins of this file: ESP_SDR_PIN_*_osmosdr_<name> (esp_sdr_place.h, ../place.h). */
#define ESP_SDR_PLACE_FILE osmosdr

ESP_SDR_BUF_DEFINE(STATE, uint8_t, blocks_high, [HIGH_BLOCKS][ESDR_BLOCK_BYTES], 16, NOINIT);
#if BLOCKS > HIGH_BLOCKS
static uint8_t blocks_low[BLOCKS - HIGH_BLOCKS][ESDR_BLOCK_BYTES] __aligned(16);
#endif

static inline uint8_t *block(uint32_t k)
{
	k %= BLOCKS;
#if BLOCKS > HIGH_BLOCKS
	if (k >= HIGH_BLOCKS) {
		return blocks_low[k - HIGH_BLOCKS];
	}
#endif
	return blocks_high[k];
}

/* The OUT test sinks into receive blocks: the modes exclude each other. */
#define OUT_BUFS 2

static struct k_spinlock lock;
static struct sdr_settings want = {
	.mode = ESDR_MODE_OFF,
	.bits = 8,
	.options = ESDR_OPT_OFFSET_TUNING,
	.rx_gain = ESDR_GAIN_AUTO,
	.dgain = ESDR_DGAIN_DEFAULT,
	.freq_hz = (uint64_t)CONFIG_APP_FREQ_MHZ * 1000000U,
	.rate_hz = ESP_SDR_RING_RATE_HZ / ESP_SDR_RING_DECIM_MIN,
	/* Set in sdr_init() from CONFIG_APP_RX_BW_MHZ. */
};
static uint32_t want_gen;
/* The settings sdr_init() made, for ESDR_REQ_RESET. */
static struct sdr_settings want_start;

/* Kconfig cannot express the gap: 1 to 12 MHz is below esp_sdr_rx_bandwidth_range(). */
BUILD_ASSERT(CONFIG_APP_RX_BW_MHZ <= 0 || CONFIG_APP_RX_BW_MHZ >= 13,
	     "CONFIG_APP_RX_BW_MHZ: -1, 0 or 13 to 69");

/* What the radio runs with (worker thread only). */
static struct sdr_settings cur;
static uint64_t cur_center_hz;
static uint32_t cur_lo_mhz;
static int32_t cur_lo_khz;

static struct esdr_stats stats;
/* Lateness histogram of all ring runs (not on the wire: sdr status). */
static uint32_t late_hist[ESP_SDR_RING_LATE_BINS];

static K_SEM_DEFINE(rx_wake, 0, 1);
static K_SEM_DEFINE(usb_wake, 0, 1);

/* Block pipeline, see above. */
static atomic_t prod, sub, done;

/* Sink state (worker thread, inside the run). */
static struct {
	uint8_t *blk;
	uint32_t fill, samples, max_samples;
	uint16_t flags;
	bool bits16, bits4;
	/* Digital gain as a left shift. */
	uint32_t shl;
	/* Expected index of the next sample, and the offset onto the stream's time axis. */
	uint64_t expect, base;
	/* Fine tuning: rotation per sample and the running phasor. */
	bool nco;
	float rc, rs, pc, ps;
	uint32_t renorm;
} snk;

/*
 * Transmit: OUT buffers (the receive blocks, idle meanwhile) go back to the
 * host only while the DAC backlog is short, which paces the host. Parked
 * buffers wait in a ring: pushed by the OUT completion, popped by the USB
 * thread.
 */
static atomic_t tx_on;
static uint8_t *tx_park[BLOCKS + 1];
static atomic_t tx_park_w, tx_park_r;
static uint32_t tx_limit;
static struct {
	bool bits16, nco;
	float rc, rs, pc, ps;
	uint32_t renorm;
	/* Bytes of a sample split across transfers. */
	uint8_t carry[4];
	uint32_t carry_len;
} txs;
/* Converted samples on their way to the DAC stream. */
static struct esp_sdr_iq16 tx_conv[256] ESP_SDR_DATA_F(SCRATCH, tx_conv, NOINIT);

static void snapshot(struct sdr_settings *settings, uint32_t *gen)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	*settings = want;
	if (gen != NULL) {
		*gen = want_gen;
	}
	k_spin_unlock(&lock, key);
}

static uint32_t current_gen(void)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	uint32_t generation = want_gen;

	k_spin_unlock(&lock, key);
	return generation;
}

/* Receive rates: the ring's rate over each power of two decimation. */
#define RATE_MAX_HZ (ESP_SDR_RING_RATE_HZ / ESP_SDR_RING_DECIM_MIN)
#define RATE_COUNT  (LOG2(ESP_SDR_RING_DECIM_MAX / ESP_SDR_RING_DECIM_MIN) + 1)

/* ---- control requests (USB stack thread) ---- */

static void changed(void)
{
	want_gen++;
}

/*
 * The requests through the core (esdr_req.h). The ops run inside the spinlock of
 * usb_sdr_control_out(): they record the setting and what changed, nothing blocks.
 */
static int op_reset(void *ctx)
{
	ARG_UNUSED(ctx);
	want = want_start;
	changed();
	return 0;
}

static int op_set_mode(void *ctx, uint16_t mode)
{
	ARG_UNUSED(ctx);
	want.mode = mode;
	changed();
	return 0;
}

static int op_set_freq(void *ctx, uint64_t freq_hz)
{
	ARG_UNUSED(ctx);
	want.freq_hz = freq_hz;
	changed();
	return 0;
}

static int op_set_rate(void *ctx, uint32_t rate_hz)
{
	ARG_UNUSED(ctx);
	want.rate_hz = rate_hz;
	changed();
	return 0;
}

static int op_set_rx_gain(void *ctx, uint16_t gain)
{
	ARG_UNUSED(ctx);
	want.rx_gain = gain;
	changed();
	return 0;
}

static int op_set_tx_gain(void *ctx, uint16_t gain)
{
	ARG_UNUSED(ctx);
	want.tx_gain = gain;
	changed();
	return 0;
}

static int op_set_bandwidth(void *ctx, uint32_t bandwidth_hz)
{
	ARG_UNUSED(ctx);
	want.bandwidth_hz = bandwidth_hz;
	changed();
	return 0;
}

static int op_set_format(void *ctx, uint8_t bits)
{
	ARG_UNUSED(ctx);
	want.bits = bits;
	changed();
	return 0;
}

static int op_set_freq_corr(void *ctx, int32_t ppb)
{
	ARG_UNUSED(ctx);
	want.corr_ppb = ppb;
	changed();
	return 0;
}

static int op_set_options(void *ctx, uint32_t opts)
{
	ARG_UNUSED(ctx);
	want.options = opts;
	changed();
	return 0;
}

static int op_set_dgain(void *ctx, uint16_t dgain_db)
{
	ARG_UNUSED(ctx);
	want.dgain = dgain_db;
	changed();
	return 0;
}

static void op_get_state(void *ctx, struct esdr_state *out_state)
{
	struct sdr_settings settings;

	ARG_UNUSED(ctx);
	snapshot(&settings, NULL);
	*out_state = (struct esdr_state){
		.mode = settings.mode,
		.bits = settings.bits,
		.options = settings.options,
		.rx_gain = settings.rx_gain,
		.tx_gain = settings.tx_gain,
		.digital_gain_db = (uint16_t)sdr_dgain_db(&settings),
		.freq_hz = settings.freq_hz,
		.center_hz = cur_center_hz,
		.sample_rate_hz = settings.rate_hz,
		.bandwidth_hz = settings.bandwidth_hz,
		.freq_corr_ppb = settings.corr_ppb,
		.lo_mhz = cur_lo_mhz,
		.lo_offset_khz = cur_lo_khz,
	};
}

static const struct esdr_stats *op_get_stats(void *ctx)
{
	ARG_UNUSED(ctx);
	return &stats;
}

/* The ladder's size is the radio library's: not a constant here. */
static uint16_t op_tx_gain_max(void *ctx)
{
	ARG_UNUSED(ctx);
	return (uint16_t)esp_sdr_tx_gain_max();
}

BUILD_ASSERT(IN_RANGE(CONFIG_APP_RX_GAIN_MAX, 0, ESDR_GAIN_AUTO - 1), "a gain index below AUTO");

/* Offset tuning only, no calibration (SET_CAL: the worker would have to retune), no drain. */
static const struct esdr_req_caps req_caps = {
	.rate_max_hz = RATE_MAX_HZ,
	.rate_count = RATE_COUNT,
	.rx_gain_max = CONFIG_APP_RX_GAIN_MAX,
	.firmware = "esp-sdr osmosdr 0.1",
	.modes = BIT(ESDR_MODE_OFF) | BIT(ESDR_MODE_RX) | BIT(ESDR_MODE_TX) |
		 BIT(ESDR_MODE_TEST_IN) | BIT(ESDR_MODE_TEST_OUT),
	.formats = BIT(4) | BIT(8) | BIT(16),
	.options_mask = ESDR_OPT_OFFSET_TUNING,
};

static const struct esdr_req_ops req_ops = {
	.reset = op_reset,
	.set_mode = op_set_mode,
	.set_freq = op_set_freq,
	.set_rate = op_set_rate,
	.set_rx_gain = op_set_rx_gain,
	.set_tx_gain = op_set_tx_gain,
	.set_bandwidth = op_set_bandwidth,
	.set_format = op_set_format,
	.set_freq_corr = op_set_freq_corr,
	.set_options = op_set_options,
	.set_dgain = op_set_dgain,
	.get_state = op_get_state,
	.get_stats = op_get_stats,
	.tx_gain_max = op_tx_gain_max,
};

static const struct esdr_req_ctx req = {
	.ops = &req_ops,
	.caps = &req_caps,
};

int usb_sdr_control_out(uint8_t req_id, uint16_t value, const uint8_t *data, size_t len)
{
	k_spinlock_key_t key;
	int ret;

	key = k_spin_lock(&lock);
	ret = esdr_req_out(&req, req_id, value, data, (uint16_t)len);
	k_spin_unlock(&lock, key);
	if (ret == 0) {
		/* A running ring holds the radio: end the run so the worker applies the change. */
		esp_sdr_ring_stop();
		k_sem_give(&rx_wake);
		k_sem_give(&usb_wake);
	}
	return ret;
}

int usb_sdr_control_in(uint8_t req_id, uint16_t value, uint8_t *buf, size_t max)
{
	return esdr_req_in(&req, req_id, value, buf, (uint16_t)max);
}

/* ---- block pipeline ---- */

/* Drop everything queued on USB and wait for the cancelled transfers to complete. */
static void usb_flush(void)
{
	usb_sdr_cancel();
	for (int waited_ms = 0; waited_ms < 100 && atomic_get(&done) != atomic_get(&sub); waited_ms++) {
		k_sleep(K_MSEC(1));
	}
	atomic_set(&prod, atomic_get(&sub));
	atomic_set(&done, atomic_get(&sub));
}

/* Transmit: park the host's OUT blocks on the DAC queue while it has room. */
static void usb_drain_tx_park(void)
{
	while (atomic_get(&tx_park_r) != atomic_get(&tx_park_w) &&
	       esp_sdr_tx_dac_queued() < tx_limit) {
		uint32_t read_index = (uint32_t)atomic_get(&tx_park_r);

		(void)usb_sdr_submit_out(tx_park[read_index % ARRAY_SIZE(tx_park)],
					 ESDR_BLOCK_BYTES);
		atomic_set(&tx_park_r, (atomic_val_t)(read_index + 1U));
	}
	stats.tx_queued_max = MAX(stats.tx_queued_max, esp_sdr_tx_dac_queued());
}

/* The mode changed: returns the new one. */
static uint16_t usb_switch_mode(uint16_t old_mode, uint16_t new_mode)
{
	/*
	 * Leaving a test mode: no partial block may stay queued, or the
	 * next session would start mid-block. Receive flushes itself
	 * when a new stream starts.
	 */
	if (old_mode == ESDR_MODE_TEST_IN || old_mode == ESDR_MODE_TEST_OUT) {
		usb_flush();
	}
	if (new_mode == ESDR_MODE_TEST_OUT && usb_sdr_enabled()) {
		for (int k = 0; k < OUT_BUFS; k++) {
			(void)usb_sdr_submit_out(block(k), ESDR_BLOCK_BYTES);
		}
	}
	return new_mode;
}

/* As fast as the bus takes them: keep every block queued. */
static void usb_fill_test_in(void)
{
	while (usb_sdr_enabled() && (uint32_t)(atomic_get(&prod) - atomic_get(&done)) < BLOCKS) {
		uint32_t k = (uint32_t)atomic_get(&prod);
		uint8_t *blk = block(k);
		struct esdr_block_hdr header = {
			.magic = ESDR_BLOCK_MAGIC,
			.flags = ESDR_BLK_TEST,
			.samples = 0,
			.index = k,
		};

		memcpy(blk, &header, sizeof(header));
		atomic_inc(&prod);
	}
}

static void usb_submit_queued_in(void)
{
	while (atomic_get(&sub) != atomic_get(&prod)) {
		uint32_t k = (uint32_t)atomic_get(&sub);

		if (usb_sdr_submit_in(block(k), ESDR_BLOCK_BYTES) != 0) {
			/* Host gone: the block counts as sent. */
			atomic_inc(&done);
		}
		atomic_inc(&sub);
	}
}

/* Hand full blocks to bulk IN (USB thread, CPU 0). */
static void usb_thread_fn(void *p1, void *p2, void *p3)
{
	uint16_t mode = ESDR_MODE_OFF;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		struct sdr_settings settings;

		/* Transmit polls the DAC backlog; the rest waits for work. */
		(void)k_sem_take(&usb_wake, atomic_get(&tx_on) ? K_MSEC(2) : K_MSEC(100));
		snapshot(&settings, NULL);
		if (IS_ENABLED(CONFIG_ESP_SDR_TX) && atomic_get(&tx_on)) {
			usb_drain_tx_park();
			continue;
		}
		if (settings.mode != mode) {
			mode = usb_switch_mode(mode, settings.mode);
		}
		if (mode == ESDR_MODE_TEST_IN) {
			usb_fill_test_in();
		}
		usb_submit_queued_in();
	}
}

void usb_sdr_in_done(uint8_t *data, size_t len, int err)
{
	ARG_UNUSED(data);
	ARG_UNUSED(len);
	if (err == 0) {
		/* Always whole blocks (the controller consumes the buffer's length). */
		stats.usb_in_bytes += ESDR_BLOCK_BYTES;
	}
	atomic_inc(&done);
	k_sem_give(&usb_wake);
}

static inline int16_t tx_item(const uint8_t *item_bytes)
{
	return txs.bits16 ? (int16_t)sys_get_le16(item_bytes) : (int16_t)((int8_t)item_bytes[0] * 256);
}

/* Host samples to the DAC stream, rotated by the fine tuning residual. */
static void tx_convert(const uint8_t *payload, size_t len)
{
	const size_t item = txs.bits16 ? 4U : 2U;
	size_t count_samples = 0;

	while (len > 0U) {
		const uint8_t *smp;

		if (txs.carry_len > 0U || len < item) {
			size_t k = MIN(item - txs.carry_len, len);

			memcpy(txs.carry + txs.carry_len, payload, k);
			txs.carry_len += k;
			payload += k;
			len -= k;
			if (txs.carry_len < item) {
				break;
			}
			txs.carry_len = 0;
			smp = txs.carry;
		} else {
			smp = payload;
			payload += item;
			len -= item;
		}
		int16_t value_i = tx_item(smp), value_q = tx_item(smp + item / 2U);

		if (txs.nco) {
			float float_i = (float)value_i, float_q = (float)value_q, next_cos;

			value_i = (int16_t)CLAMP((int32_t)(float_i * txs.pc - float_q * txs.ps), INT16_MIN, INT16_MAX);
			value_q = (int16_t)CLAMP((int32_t)(float_i * txs.ps + float_q * txs.pc), INT16_MIN, INT16_MAX);
			next_cos = txs.pc * txs.rc - txs.ps * txs.rs;
			txs.ps = txs.pc * txs.rs + txs.ps * txs.rc;
			txs.pc = next_cos;
			if (++txs.renorm == 1024U) {
				float norm_gain = 1.5f - 0.5f * (txs.pc * txs.pc + txs.ps * txs.ps);

				txs.pc *= norm_gain;
				txs.ps *= norm_gain;
				txs.renorm = 0;
			}
		}
		tx_conv[count_samples].i = value_i;
		tx_conv[count_samples].q = value_q;
		if (++count_samples == ARRAY_SIZE(tx_conv)) {
			(void)esp_sdr_tx_write(tx_conv, count_samples);
			count_samples = 0;
		}
	}
	if (count_samples > 0U) {
		(void)esp_sdr_tx_write(tx_conv, count_samples);
	}
}

void usb_sdr_out_done(uint8_t *data, size_t len, int err)
{
	struct sdr_settings settings;

	if (err != 0) {
		return;
	}
	stats.usb_out_bytes += len;
	if (IS_ENABLED(CONFIG_ESP_SDR_TX) && atomic_get(&tx_on)) {
		uint32_t write_index = (uint32_t)atomic_get(&tx_park_w);

		tx_convert(data, len);
		tx_park[write_index % ARRAY_SIZE(tx_park)] = data;
		atomic_set(&tx_park_w, (atomic_val_t)(write_index + 1U));
		k_sem_give(&usb_wake);
		return;
	}
	snapshot(&settings, NULL);
	if (settings.mode == ESDR_MODE_TEST_OUT) {
		(void)usb_sdr_submit_out(data, ESDR_BLOCK_BYTES);
	}
}

void usb_sdr_link(bool link_up)
{
	if (!link_up) {
		esp_sdr_ring_stop();
	}
	k_sem_give(&rx_wake);
	k_sem_give(&usb_wake);
}

/* ---- receive sink (CPU 1, interrupts masked between the ring's windows) ---- */

ESP_SDR_CODE(PACED_CHUNK, block_close)
static inline void block_close(void)
{
	struct esdr_block_hdr *header = (struct esdr_block_hdr *)snk.blk;

	header->flags = snk.flags | (snk.bits16 ? ESDR_BLK_16BIT : 0U) | (snk.bits4 ? ESDR_BLK_4BIT : 0U);
	header->samples = (uint16_t)snk.samples;
	/* Zero the unused tail: the host may read the whole block. */
	memset(snk.blk + sizeof(*header) + snk.fill, 0, ESDR_BLOCK_PAYLOAD - snk.fill);
	__asm__ volatile("memw" ::: "memory");
	atomic_inc(&prod);
	stats.rx_blocks++;
	snk.blk = NULL;
	snk.flags = 0;
	k_sem_give(&usb_wake);
}

ESP_SDR_CODE(PACED_CHUNK, block_open)
static inline bool block_open(uint64_t index)
{
	struct esdr_block_hdr *header;

	if ((uint32_t)(atomic_get(&prod) - atomic_get(&done)) >= BLOCKS) {
		return false;
	}
	snk.blk = block((uint32_t)atomic_get(&prod));
	header = (struct esdr_block_hdr *)snk.blk;
	header->magic = ESDR_BLOCK_MAGIC;
	header->index = index;
	snk.fill = 0;
	snk.samples = 0;
	return true;
}

static inline int32_t sat(int32_t value, int32_t lim)
{
	return CLAMP(value, -lim - 1, lim);
}

/* Items of m samples at the block's fill position: 4-byte aligned, little endian. */
ESP_SDR_CODE(PACED_SAMPLE, put_items)
static void put_items(const int32_t *wide_i, const int32_t *wide_q, size_t count_samples)
{
	uint8_t *out_bytes = snk.blk + sizeof(struct esdr_block_hdr) + snk.fill;
	const uint32_t shl = snk.shl;

	if (snk.bits16) {
		uint32_t *words32 = (uint32_t *)out_bytes;

		/* Ring full scale 16384 to 32768. */
		for (size_t k = 0; k < count_samples; k++) {
			words32[k] = (uint16_t)sat((wide_i[k] << shl) * 2, 32767) |
			       ((uint32_t)(uint16_t)sat((wide_q[k] << shl) * 2, 32767) << 16);
		}
		snk.fill += 4U * count_samples;
	} else if (snk.bits4) {
		/* One byte a sample: I in the low nibble, Q in the high one, full scale 8. */
		for (size_t k = 0; k < count_samples; k++) {
			out_bytes[k] = (uint8_t)((sat(((wide_i[k] << shl) + 1024) >> 11, 7) & 0xf) |
					  (sat(((wide_q[k] << shl) + 1024) >> 11, 7) << 4));
		}
		snk.fill += count_samples;
	} else {
		uint16_t *words16 = (uint16_t *)out_bytes;

		/* Round to nearest: a plain shift floors and leaves a DC offset. */
		for (size_t k = 0; k < count_samples; k++) {
			words16[k] = (uint8_t)sat(((wide_i[k] << shl) + 64) >> 7, 127) |
			       ((uint16_t)(uint8_t)sat(((wide_q[k] << shl) + 64) >> 7, 127) << 8);
		}
		snk.fill += 2U * count_samples;
	}
}

#define SINK_RUN 32

ESP_SDR_CODE(PACED_SAMPLE, sink_pack)
static void sink_pack(const int16_t *i, const int16_t *q, size_t count_samples)
{
	int32_t wide_i[SINK_RUN], wide_q[SINK_RUN];

	while (count_samples > 0U) {
		size_t run_samples = MIN(count_samples, SINK_RUN);

		for (size_t k = 0; k < run_samples; k++) {
			wide_i[k] = i[k];
			wide_q[k] = q[k];
		}
		put_items(wide_i, wide_q, run_samples);
		i += run_samples;
		q += run_samples;
		count_samples -= run_samples;
	}
}

/* With the fine tuning rotation. */
ESP_SDR_CODE(PACED_SAMPLE, sink_nco)
static void sink_nco(const int16_t *i, const int16_t *q, size_t count_samples)
{
	int32_t wide_i[SINK_RUN], wide_q[SINK_RUN];

	while (count_samples > 0U) {
		size_t run_samples = MIN(count_samples, SINK_RUN);

		for (size_t k = 0; k < run_samples; k++) {
			float float_i = (float)i[k], float_q = (float)q[k], next_cos;

			wide_i[k] = (int32_t)(float_i * snk.pc - float_q * snk.ps);
			wide_q[k] = (int32_t)(float_i * snk.ps + float_q * snk.pc);
			next_cos = snk.pc * snk.rc - snk.ps * snk.rs;
			snk.ps = snk.pc * snk.rs + snk.ps * snk.rc;
			snk.pc = next_cos;
		}
		/* First order magnitude correction keeps the phasor on the unit circle. */
		if ((snk.renorm += run_samples) >= 1024U) {
			float norm_gain = 1.5f - 0.5f * (snk.pc * snk.pc + snk.ps * snk.ps);

			snk.pc *= norm_gain;
			snk.ps *= norm_gain;
			snk.renorm = 0;
		}
		put_items(wide_i, wide_q, run_samples);
		i += run_samples;
		q += run_samples;
		count_samples -= run_samples;
	}
}

/* Runs inside the ring loop: every cycle here comes off the filter's margin. */
/* The settings generation the running ring was started for. */
static uint32_t run_gen;

ESP_SDR_CODE(PACED_SAMPLE, sink)
static void sink(void *user, const int16_t *i, const int16_t *q, size_t count_samples,
			  uint64_t index)
{
	ARG_UNUSED(user);

	/*
	 * esp_sdr_ring_run() clears a stop requested just before it starts: a
	 * change that slipped in there ends the run from here instead.
	 */
	if (*(volatile uint32_t *)&want_gen != run_gen) {
		esp_sdr_ring_stop();
	}
	index += snk.base;
	if (index != snk.expect) {
		/* Ring input lost: the block in progress ends before the hole. */
		if (snk.blk != NULL) {
			block_close();
		}
		snk.flags |= ESDR_BLK_GAP;
	}
	for (size_t k = 0; k < count_samples;) {
		size_t run_samples;

		if (snk.blk == NULL && !block_open(index + k)) {
			stats.rx_overflow_samples += count_samples - k;
			stats.rx_overflows++;
			snk.flags |= ESDR_BLK_OVERFLOW | ESDR_BLK_GAP;
			break;
		}
		/* A run of samples into the open block. */
		run_samples = MIN(count_samples - k, snk.max_samples - snk.samples);
		if (snk.nco) {
			sink_nco(&i[k], &q[k], run_samples);
		} else {
			sink_pack(&i[k], &q[k], run_samples);
		}
		k += run_samples;
		snk.samples += run_samples;
		if (snk.samples == snk.max_samples) {
			block_close();
		}
	}
	snk.expect = index + count_samples;
	stats.rx_samples += count_samples;
}

/* ---- receive worker (CPU 1) ---- */

/*
 * LO plan: the wanted LO @p wanted_lo_hz as whole MHz plus a kHz PLL offset on the
 * corrected crystal; returns how far the real LO lies below the wanted one,
 * for the NCO.
 */
static double lo_plan(double wanted_lo_hz, int32_t corr_ppb, uint32_t *mhz, int32_t *khz)
{
	double corr = 1.0 + (double)corr_ppb * 1e-9;
	double nominal = wanted_lo_hz / corr;

	*mhz = (uint32_t)llround(nominal / 1e6);
	*khz = (int32_t)llround((nominal - (double)*mhz * 1e6) / 1e3);
	return wanted_lo_hz - ((double)*mhz * 1e6 + (double)*khz * 1e3) * corr;
}

/* Offset tuning, unless the LO would fall below the tuning range. */
static bool use_offset(const struct sdr_settings *settings)
{
	return (settings->options & ESDR_OPT_OFFSET_TUNING) != 0U &&
	       settings->freq_hz >= (uint64_t)ESP_SDR_FREQ_MIN_MHZ * 1000000U + OFFSET_HZ;
}

static int radio_apply(const struct sdr_settings *settings, bool force)
{
	bool offset = use_offset(settings);
	double lo_hz = (double)settings->freq_hz - (offset ? (double)OFFSET_HZ : 0.0);
	uint32_t mhz;
	int32_t khz;
	double residual = lo_plan(lo_hz, settings->corr_ppb, &mhz, &khz);
	double actual = lo_hz - residual;
	int ret = 0;

	if (force || mhz != cur_lo_mhz || khz != cur_lo_khz) {
		ret = esp_sdr_set_lo(mhz, khz);
		if (ret != 0) {
			LOG_ERR("tune %u MHz %+d kHz: %d", mhz, khz, ret);
			return ret;
		}
		cur_lo_mhz = mhz;
		cur_lo_khz = khz;
	}
	if (force || settings->rx_gain != cur.rx_gain) {
		ret = esp_sdr_rx_set_gain(settings->rx_gain == ESDR_GAIN_AUTO ? ESP_SDR_RX_GAIN_AUTO
								: (int)settings->rx_gain);
		if (ret != 0) {
			LOG_ERR("rx gain %u: %d", settings->rx_gain, ret);
		}
	}
	if (force || settings->bandwidth_hz != cur.bandwidth_hz) {
		/* 0 is the PHY's own setting (ESDR_REQ_SET_BANDWIDTH). */
		ret = settings->bandwidth_hz == 0U ? esp_sdr_rx_set_lpf(ESP_SDR_RX_LPF_AUTO)
					    : esp_sdr_rx_set_bandwidth(settings->bandwidth_hz / 1000000U);
		if (ret != 0) {
			LOG_ERR("bandwidth %u Hz: %d", settings->bandwidth_hz, ret);
		}
	}
	/* The NCO shifts the residual down: rotate by -residual. */
	{
		double nco_phase_rad = -ESP_SDR_TAU * residual / (double)settings->rate_hz;

		snk.nco = fabs(residual) > 0.5;
		snk.rc = (float)cos(nco_phase_rad);
		snk.rs = (float)sin(nco_phase_rad);
		snk.pc = 1.0f;
		snk.ps = 0.0f;
		snk.renorm = 0;
	}
	cur_center_hz = (uint64_t)llround(actual + residual + (offset ? (double)OFFSET_HZ : 0.0));
	cur = *settings;
	return 0;
}

static void tx_collect_dac_stats(void)
{
	struct esp_sdr_tx_dac_stats dac;

	esp_sdr_tx_dac_get_stats(&dac);
	stats.tx_samples = dac.played;
	stats.tx_dropped = dac.dropped;
	stats.tx_underruns = dac.underruns;
	stats.tx_restarts = dac.restarts;
}

/* One transmit session: until the mode or any setting changes. */
static void tx_session(const struct sdr_settings *settings, uint32_t gen)
{
	uint32_t mhz;
	int32_t khz;
	double residual = lo_plan((double)settings->freq_hz, settings->corr_ppb, &mhz, &khz);
	double nco_phase_rad = ESP_SDR_TAU * residual / (double)settings->rate_hz;
	int ret;

	/* The real LO lies residual below the wanted one: rotate the samples up by it. */
	txs.bits16 = settings->bits == 16U;
	txs.nco = fabs(residual) > 0.5;
	txs.rc = (float)cos(nco_phase_rad);
	txs.rs = (float)sin(nco_phase_rad);
	txs.pc = 1.0f;
	txs.ps = 0.0f;
	txs.renorm = 0;
	txs.carry_len = 0;
	/* 50 ms ahead, beyond the DAC stream's 20 ms start buffer. */
	tx_limit = settings->rate_hz / 20U + ESDR_BLOCK_BYTES;

	/* MHz and offset in one step: the offset alone would be checked at the RX LO still set.
	 * esp_sdr_tx_start() keeps the offset and retunes to the same LO. */
	ret = esp_sdr_set_lo(mhz, khz);
	if (ret == 0) {
		ret = esp_sdr_tx_set_gain(settings->tx_gain);
	}
	if (ret == 0) {
		/* Transmit needs CONFIG_ESP_SDR_TX (PSRAM and the RF test library). */
		ret = IS_ENABLED(CONFIG_ESP_SDR_TX)
			      ? esp_sdr_tx_start((uint64_t)mhz * 1000000U, settings->rate_hz)
			      : -ENOTSUP;
	}
	cur_lo_mhz = 0;
	cur_center_hz = settings->freq_hz;
	if (ret != 0) {
		LOG_ERR("tx start %u MHz %+d kHz at %u S/s: %d", mhz, khz, settings->rate_hz, ret);
		while (current_gen() == gen) {
			(void)k_sem_take(&rx_wake, K_MSEC(100));
		}
		return;
	}
	stats.tx_sessions++;
	usb_flush();
	atomic_set(&tx_park_r, 0);
	for (uint32_t k = 0; k < BLOCKS; k++) {
		tx_park[k] = block(k);
	}
	atomic_set(&tx_park_w, BLOCKS);
	atomic_set(&tx_on, 1);
	k_sem_give(&usb_wake);

	while (current_gen() == gen && usb_sdr_enabled()) {
		(void)k_sem_take(&rx_wake, K_MSEC(100));
		tx_collect_dac_stats();
	}

	/* No more submissions, then cancel what the host may still fill. */
	atomic_set(&tx_on, 0);
	k_sem_give(&usb_wake);
	k_sleep(K_MSEC(5));
	usb_flush();
	(void)esp_sdr_tx_stop();
	tx_collect_dac_stats();
}

static ALWAYS_INLINE void rx_collect_ring_stats(const struct esp_sdr_ring_stats *rst, int ret)
{
	stats.rx_ring_lost_pairs += rst->lost_pairs;
	stats.ring_abandoned += rst->abandoned;
	stats.ring_gain_refreshed += rst->gain_refreshed;
	stats.ring_late_max = MAX(stats.ring_late_max, rst->late_max);
	for (unsigned int i = 0; i < ESP_SDR_RING_LATE_BINS; i++) {
		late_hist[i] += rst->late_hist[i];
	}
	stats.ring_cycles_x100 = rst->cycles_x100;
	if (ret != 0) {
		stats.ring_errors++;
		stats.ring_last_status = rst->status;
		stats.ring_last_detail = rst->detail;
		LOG_WRN("ring stopped: %d, status %d detail 0x%08x after %u units", ret,
			rst->status, rst->detail, rst->units);
		k_sleep(K_MSEC(10));
	}
}

ESP_SDR_CODE(CHUNK, rx_thread_fn)
static void rx_thread_fn(void *p1, void *p2, void *p3)
{
	struct esp_sdr_ring_stats rst;
	struct esp_sdr_ring_cfg cfg = {.sink = sink};
	uint64_t end_cycles = 0;
	bool first = true, was_rx = false;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		struct sdr_settings settings;
		uint32_t gen;
		int ret;

		snapshot(&settings, &gen);
		if (settings.mode == ESDR_MODE_TX && usb_sdr_enabled()) {
			was_rx = false;
			tx_session(&settings, gen);
			/* The transmitter moved the LO: retune for the next receive. */
			first = true;
			continue;
		}
		if (settings.mode != ESDR_MODE_RX || !usb_sdr_enabled()) {
			if (was_rx) {
				/* Stream over: drop the partial block, restart the axis next time. */
				snk.blk = NULL;
				was_rx = false;
			}
			(void)k_sem_take(&rx_wake, K_FOREVER);
			continue;
		}
		if (radio_apply(&settings, first) != 0) {
			k_sleep(K_MSEC(100));
			continue;
		}
		first = false;

		if (!was_rx) {
			/* A new stream: blocks of an old one must not reach the host. */
			usb_flush();
			/* The index starts at 0. */
			snk.base = 0;
			snk.expect = 0;
			snk.blk = NULL;
			snk.flags = 0;
			end_cycles = 0;
			was_rx = true;
		} else {
			/* Keep the time axis: count the restart as missing samples. */
			uint64_t gap = (k_cycle_get_64() - end_cycles) * settings.rate_hz /
				       sys_clock_hw_cycles_per_sec();

			if (snk.blk != NULL) {
				block_close();
			}
			snk.base = snk.expect + gap;
			snk.expect = snk.base;
			stats.rx_restart_samples += gap;
		}
		snk.bits16 = settings.bits == 16U;
		snk.bits4 = settings.bits == 4U;
		snk.shl = sdr_dgain_db(&settings) / 6U;
		snk.max_samples = ESDR_BLOCK_PAYLOAD / (snk.bits16 ? 4U : snk.bits4 ? 1U : 2U);
		cfg.decim = ESP_SDR_RING_RATE_HZ / settings.rate_hz;
		cfg.shift_fs4 = use_offset(&settings);

		/* A change between the snapshot and here must not wait for the next one. */
		if (current_gen() != gen) {
			continue;
		}
		stats.ring_runs++;
		run_gen = gen;
		ret = esp_sdr_ring_run(&cfg, &rst);
		end_cycles = k_cycle_get_64();
		rx_collect_ring_stats(&rst, ret);
	}
}

/*
 * Stacks above the capture bank: the DRAM image must end below the ring banks.
 * Receive peak: 1808 bytes, 1920 in multiapp.
 */
ESP_SDR_STACK_DEFINE(sdr_rx_stack, 2560);
ESP_SDR_STACK_DEFINE(sdr_usb_stack, 1024);
static struct k_thread rx_thread, usb_thread;

unsigned int sdr_dgain_db(const struct sdr_settings *settings)
{
	if (settings->dgain != ESDR_DGAIN_DEFAULT) {
		return settings->dgain;
	}
	return settings->bits == 16U ? 0U : 24U;
}

void sdr_get_settings(struct sdr_settings *settings)
{
	snapshot(settings, NULL);
}

static void null_sink(void *user, const int16_t *i, const int16_t *q, size_t count_samples, uint64_t index)
{
	ARG_UNUSED(user);
	ARG_UNUSED(i);
	ARG_UNUSED(q);
	ARG_UNUSED(count_samples);
	ARG_UNUSED(index);
}

int sdr_bench(unsigned int decim, bool real_sink, bool rot, struct esp_sdr_ring_bench_result *bench_result)
{
	struct esp_sdr_ring_cfg cfg = {
		.decim = decim, .shift_fs4 = rot, .sink = real_sink ? sink : null_sink,
	};
	struct sdr_settings settings;

	snapshot(&settings, NULL);
	if (settings.mode != ESDR_MODE_OFF) {
		return -EBUSY;
	}
	/* The real sink fills blocks: start from an empty pipeline, leave it empty. */
	snk.blk = NULL;
	snk.max_samples = ESDR_BLOCK_PAYLOAD / 4U;
	snk.bits16 = true;
	snk.bits4 = false;
	usb_flush();
	int ret = esp_sdr_ring_bench(&cfg, 8, bench_result);

	atomic_set(&prod, atomic_get(&sub));
	return ret;
}

void sdr_get_stats(struct esdr_stats *stats_out)
{
	*stats_out = stats;
}

void sdr_get_late_hist(uint32_t *hist)
{
	memcpy(hist, late_hist, sizeof(late_hist));
}

int sdr_init(void)
{
	int ret = esp_sdr_init();

	if (ret != 0) {
		LOG_ERR("radio init: %d", ret);
		return ret;
	}
	(void)esp_sdr_set_channel_bw(CONFIG_APP_CBW);
	{
		/* Kconfig as in apps/link (0 widest, -1 the PHY's); the protocol's 0 is the PHY's. */
		uint32_t bw_min, bw_max;

		esp_sdr_rx_bandwidth_range(&bw_min, &bw_max);
		want.bandwidth_hz = CONFIG_APP_RX_BW_MHZ < 0
					    ? 0U
					    : (CONFIG_APP_RX_BW_MHZ == 0 ? bw_max : (uint32_t)CONFIG_APP_RX_BW_MHZ) *
						      1000000U;
	}
	want_start = want;

	k_thread_create(&rx_thread, sdr_rx_stack, K_KERNEL_STACK_SIZEOF(sdr_rx_stack), rx_thread_fn, NULL,
			NULL, NULL, K_PRIO_COOP(2), K_FP_REGS, K_FOREVER);
	k_thread_create(&usb_thread, sdr_usb_stack, K_KERNEL_STACK_SIZEOF(sdr_usb_stack), usb_thread_fn,
			NULL, NULL, NULL, K_PRIO_PREEMPT(3), 0, K_FOREVER);
	k_thread_name_set(&rx_thread, "sdr_radio");
	k_thread_name_set(&usb_thread, "sdr_usb");
#if defined(CONFIG_SCHED_CPU_MASK)
	if (arch_num_cpus() > 1) {
		k_thread_cpu_pin(&rx_thread, RX_CPU);
		k_thread_cpu_pin(&usb_thread, USB_CPU);
	}
#endif
	k_thread_start(&rx_thread);
	k_thread_start(&usb_thread);
	return 0;
}
