/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The SX1280 as a reference 2.4 GHz LoRa transmitter, recorded by the S3's own Wi-Fi receiver:
 * the esp-sdr gapless ring at 4 MS/s (ring on CPU 1, staged in SRAM bank 2) and a copy of the
 * stage into a PSRAM buffer on CPU 0, which the host fetches over the CDC-ACM shell
 * (tools/lora_cap.py). The S3 transmits only with CONFIG_APP_LORA_TX (s3tx.c, `slora tx`, at the
 * weakest power step by default); without it nothing here enables the esp-sdr transmit path.
 */

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/app_version.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_heap.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_ring.h>
#include <esp_sdr/esp_sdr_ring_stage.h>
#include <esp_sdr/esp_sdr_xtensa.h>
#if IS_ENABLED(CONFIG_APP_LORA_RX)
#include <esp_sdr/lora_phy.h>
#if IS_ENABLED(CONFIG_ESP_SDR_LORA_PIE_KERN)
/* the kernels' prototypes and their C models */
#define LORA_PHY_PIE_KERN 1
#if IS_ENABLED(CONFIG_ESP_SDR_LORA_PIE_FFT)
#define LORA_PHY_PIE_FFT 1
#endif
#include "lora_dsp.h"
#endif
#endif

#include "app_cpu.h"
#include "app_crash.h"
#include "app_shell.h"
#include "app_usb.h"
#include "cal.h"
#include "s3tx.h"

#define U(x) ((unsigned int)(x))

/* The SX1280 parts exist only on a board with the lora0 alias (the T3-S3); any other S3 board
 * (the DevKitC) keeps the receiver, the capture and the dump.
 */
#define HAS_SX DT_HAS_ALIAS(lora0)

#if HAS_SX
#include <zephyr/drivers/lora.h>
#include <esp_sdr/lora_sx128x.h>

#define LORA_NODE DT_ALIAS(lora0)
/* The board's clamp (the external PA's rated input). */
#define SX_POWER_MAX_DBM DT_PROP(LORA_NODE, tx_power_max_dbm)
#endif

/* The ring's output rate, and the LO's distance below the stream's centre (the fs/4 mix). */
#define RING_RATE_HZ  (ESP_SDR_RING_RATE_HZ / ESP_SDR_RING_DECIM_BOX4)
#define LO_BELOW_KHZ  4000U
/* A staged run needs units of about 3000 pairs at most (esp_sdr_ring_cfg::spare_bank_app). */
#define RING_UNIT_PAIRS 2048U
/* Full scale of the ring's box4 output, the stage's words. */
#define STAGE_FULL_SCALE ESP_SDR_RING_BOX4_FULL_SCALE
/* The raw 10 bit samples of a burst capture. */
#define RAW_FULL_SCALE 512

#define CAP_BYTES     ((size_t)CONFIG_APP_CAP_KB * 1024U)
/* PSRAM of the live receiver: its memory pool and the frame queue (the sizes are Kconfig ints even
 * with the receiver off, so the asserts below read them either way).
 */
#define LIVE_PSRAM_KB                                                                              \
	(IS_ENABLED(CONFIG_APP_LORA_RX) ?                                                           \
		 CONFIG_APP_LORA_RX_PSRAM_KB + CONFIG_APP_LORA_FRAMES * 280 / 1024 + 1 : 0)
/* PSRAM of the transmitter: the gapless ring (4 bytes a sample) and the pre-rendered frame. */
#define TX_PSRAM_KB                                                                                \
	COND_CODE_1(CONFIG_APP_LORA_TX,                                                            \
		    (CONFIG_ESP_SDR_TX_DAC_RING_SAMPLES / 256 + CONFIG_APP_LORA_TX_PRERENDER_KB), (0))
#define DRAIN_CHUNK   2048U
#define LEVEL_BURSTS  16U
#define RING_RESTARTS 16U
#define SHELL_PAYLOAD_MAX 120U
#define PAYLOAD_MAX   255U

/* Static data in PSRAM plus its heap must fit the PSRAM (2 MiB quad, 8 MiB octal), with room for
 * the library's own.
 */
BUILD_ASSERT(CONFIG_APP_CAP_KB + LIVE_PSRAM_KB + TX_PSRAM_KB + CONFIG_ESP_SPIRAM_HEAP_SIZE / 1024 <=
		     CONFIG_ESP_SPIRAM_SIZE / 1024 - 16,
	     "capture buffer and PSRAM heap do not fit the PSRAM");
/* `level` captures into it, 4 bytes a sample. */
BUILD_ASSERT(CAP_BYTES >= 4U * ESP_SDR_SAMPLES_MAX, "capture buffer smaller than a level burst");

#if HAS_SX
static const struct device *const lora = DEVICE_DT_GET(LORA_NODE);
#endif

ESP_SDR_BUF_DEFINE(BULK, uint8_t, cap_buf, [CAP_BYTES], 32, NONE);

/* ---- State ---- */

enum cap_fmt {
	FMT_S16,
	FMT_S8,
};

static const char *const fmt_name[] = {"s16", "s8"};

#if HAS_SX
/* The SX1280 as `slora sx` configured it; sx.ready once the chip has it. */
static struct {
	bool ready;
	struct lora_modem_config cfg;
	struct sx128x_ext ext;
	unsigned int bw_arg;
} sx;
#endif

static struct {
	bool up;
	uint32_t centre_khz;
	int gain;
} rx = {
	.centre_khz = CONFIG_APP_RX_FREQ_MHZ * 1000U,
	.gain = CONFIG_APP_RX_GAIN,
};

static bool shell_pinned;
static enum cap_fmt cap_fmt;
/* Pairs averaged: 2 MS/s instead of 4. */
static bool cap_half = !IS_ENABLED(CONFIG_APP_CAP_4MSPS);

/* The last capture, and what the dump says of it. */
static struct {
	bool valid;
	enum cap_fmt fmt;
	uint32_t samples, rate_hz, freq_khz, bytes, crc, gaps, first_gap;
	int gain;
} cap;

#define NO_GAP 0xffffffffU

static uint32_t cap_rate_hz(void)
{
	return cap_half ? RING_RATE_HZ / 2U : RING_RATE_HZ;
}

static size_t fmt_bytes(enum cap_fmt format)
{
	return format == FMT_S16 ? 4U : 2U;
}

/* ---- Threads: the ring on CPU 1, the SX1280's send on CPU 0 ---- */

/* Pinning needs SCHED_CPU_MASK (SMP); without SMP there is one CPU and the threads share it. */
#if defined(CONFIG_SCHED_CPU_MASK)
#define PIN_CPU(t, c) (void)k_thread_cpu_pin((t), (c))
#else
#define PIN_CPU(t, c) ((void)0)
#endif

ESP_SDR_STACK_DEFINE(ring_stack, 2048);
static struct k_thread ring_thread;
#if HAS_SX
ESP_SDR_STACK_DEFINE(tx_stack, 2048);
static struct k_thread tx_thread;
#endif
static K_SEM_DEFINE(ring_go, 0, 1);
static K_SEM_DEFINE(ring_done, 0, 1);
static atomic_t stop_req;

#if IS_ENABLED(CONFIG_APP_LORA_RX)
static bool live_on(void);
#else
static inline bool live_on(void)
{
	return false;
}
#endif

/* What the runs of one capture add up to. */
static struct {
	int ret;
	uint32_t runs, units, abandoned, lost_pairs, late_max, cycles_x100, stalls, irq_windows,
		irq_lines;
	uint64_t idle_cycles, idle_job_cycles, elapsed_us;
	enum esp_sdr_ring_status status;
} ring_tot;


/* One capture's ring: restarts after a late bank switch, ends at a stop request. */
static void ring_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		k_sem_take(&ring_go, K_FOREVER);
		memset(&ring_tot, 0, sizeof(ring_tot));
		while (!atomic_get(&stop_req)) {
			struct esp_sdr_ring_stats ring_stats = {0};
			struct esp_sdr_ring_cfg cfg = {
				.decim = ESP_SDR_RING_DECIM_BOX4,
				.shift_fs4 = true,
				.sink = esp_sdr_stage_sink,
				.subsample = !IS_ENABLED(CONFIG_APP_RING_SUMS),
				.unit_pairs = RING_UNIT_PAIRS,
				.spare_bank_app = true,
				/* the S3 only listens; the re-force is a hole every second */
				.no_gain_refresh = live_on(),
			};
			int ret;

			/* Each run counts its output from 0 again: a hole in the stage. */
			esp_sdr_stage_run_start();
			ret = esp_sdr_ring_run(&cfg, &ring_stats);
			ring_tot.ret = ret;
			ring_tot.runs++;
			ring_tot.units += ring_stats.units;
			ring_tot.abandoned += ring_stats.abandoned;
			ring_tot.lost_pairs += ring_stats.lost_pairs;
			ring_tot.late_max = MAX(ring_tot.late_max, ring_stats.late_max);
			ring_tot.stalls += ring_stats.stalls;
			ring_tot.irq_windows += ring_stats.irq_windows;
			ring_tot.irq_lines |= ring_stats.irq_lines;
			ring_tot.cycles_x100 = ring_stats.cycles_x100;
			ring_tot.idle_cycles += ring_stats.idle_cycles;
			ring_tot.idle_job_cycles += ring_stats.idle_job_cycles;
			ring_tot.elapsed_us += ring_stats.elapsed_us;
			if (ring_stats.status != ESP_SDR_RING_OK) {
				ring_tot.status = ring_stats.status;
			}
			/* -EIO (a late bank switch): start over. ESP_SDR_RING_WINDOW (return 0,
			 * only with the radio arbiter) and -EBUSY (the arbiter holds the radio,
			 * or another run does) end the capture; cmd_cap says which.
			 */
			if (ret != -EIO || (ring_tot.runs >= RING_RESTARTS && !live_on())) {
				break;
			}
			k_busy_wait(1000);
		}
		k_sem_give(&ring_done);
	}
}

#if HAS_SX
static K_SEM_DEFINE(tx_go, 0, 1);
static K_SEM_DEFINE(tx_done, 0, 1);
static uint8_t tx_buf[PAYLOAD_MAX];
static uint32_t tx_len;
static int tx_ret;

static void tx_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		k_sem_take(&tx_go, K_FOREVER);
		tx_ret = lora_send(lora, tx_buf, tx_len);
		k_sem_give(&tx_done);
	}
}
#endif

/* ---- Parsing and formatting ---- */

/* A frequency in MHz, "2425" or "2425.5" (up to three decimals), as kHz. */
int parse_khz(const struct shell *sh, const char *text, uint32_t *khz)
{
	uint32_t whole = 0, frac = 0, scale = 100;
	const char *cursor = text;

	if (*cursor < '0' || *cursor > '9') {
		goto bad;
	}
	for (; *cursor >= '0' && *cursor <= '9'; cursor++) {
		whole = whole * 10U + (uint32_t)(*cursor - '0');
		if (whole > 100000U) {
			goto bad;
		}
	}
	if (*cursor == '.') {
		for (cursor++; *cursor >= '0' && *cursor <= '9' && scale > 0U; cursor++, scale /= 10U) {
			frac += scale * (uint32_t)(*cursor - '0');
		}
	}
	if (*cursor != '\0') {
		goto bad;
	}
	*khz = whole * 1000U + frac;
	return 0;
bad:
	shell_error(sh, "bad frequency: %s (MHz, up to 3 decimals)", text);
	return -EINVAL;
}

/* "dB" of a power ratio in tenths, as text (no float printf in the build). */
static void db_str(char *out, size_t size_bytes, float ratio)
{
	int tenths_db = ratio > 1e-12f ? (int)lroundf(100.0f * log10f(ratio)) : -1200;

	snprintk(out, size_bytes, "%s%d.%d", tenths_db < 0 ? "-" : "", abs(tenths_db) / 10, abs(tenths_db) % 10);
}

#if HAS_SX
/* ---- SX1280 ---- */

static int parse_hex(const struct shell *sh, const char *hex, uint8_t *out, size_t max, size_t *len)
{
	size_t hex_length = strlen(hex);

	if (hex_length == 0U || (hex_length & 1U) != 0U || hex_length / 2U > max || hex2bin(hex, hex_length, out, max) != hex_length / 2U) {
		shell_error(sh, "bad payload: even number of hex digits, 1 to %u bytes", U(max));
		return -EINVAL;
	}
	*len = hex_length / 2U;
	return 0;
}

static int sx_need_ready(const struct shell *sh)
{
	if (!device_is_ready(lora)) {
		shell_error(sh, "SX1280 not ready");
		return -ENODEV;
	}
	if (!sx.ready) {
		shell_error(sh, "SX1280 not configured: slora sx <MHz> <bw> <sf> <cr>");
		return -EAGAIN;
	}
	return 0;
}

/* Write the configuration and the extensions to the chip. */
static int sx_apply(const struct shell *sh)
{
	int ret = sx128x_set_ext(lora, &sx.ext);

	if (ret == 0) {
		ret = lora_config(lora, &sx.cfg);
	}
	sx.ready = ret == 0;
	if (ret != 0) {
		shell_error(sh, "SX1280 config failed: %d", ret);
	}
	return ret;
}

/* slora sx <MHz> <bw> <sf> <cr> */
static int cmd_sx(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t khz;
	long bandwidth, spreading_factor, coding_rate;
	enum lora_signal_bandwidth bw_enum;

	if (argc != 5) {
		shell_error(sh, "usage: slora sx <MHz> <bw 203|406|812|1625> <sf 5..12> <cr 1..4>");
		return -EINVAL;
	}
	if (parse_khz(sh, argv[1], &khz) != 0 || app_shell_long(sh, argv[2], 1, 2000, &bandwidth) != 0 ||
	    app_shell_long(sh, argv[3], 5, 12, &spreading_factor) != 0 ||
	    app_shell_long(sh, argv[4], 1, 4, &coding_rate) != 0) {
		return -EINVAL;
	}
	switch (bandwidth) {
	case 203:
		bw_enum = BW_200_KHZ;
		break;
	case 406:
		bw_enum = BW_400_KHZ;
		break;
	case 812:
		bw_enum = BW_800_KHZ;
		break;
	case 1625:
		bw_enum = BW_1600_KHZ;
		break;
	default:
		shell_error(sh, "bad bandwidth: %ld (203, 406, 812 or 1625 kHz)", bandwidth);
		return -EINVAL;
	}
	/* The whole channel inside the 2400 to 2483.5 MHz ISM band. */
	if (khz < 2400000U + (uint32_t)bandwidth / 2U + 1U || khz + (uint32_t)bandwidth / 2U + 1U > 2483500U) {
		shell_error(sh, "channel outside 2400 to 2483.5 MHz");
		return -EINVAL;
	}
	sx.cfg.frequency = khz * 1000U;
	sx.cfg.bandwidth = bw_enum;
	sx.bw_arg = (unsigned int)bandwidth;
	sx.cfg.datarate = (enum lora_datarate)spreading_factor;
	sx.cfg.coding_rate = (enum lora_coding_rate)coding_rate;
	return sx_apply(sh);
}

/* slora sx ext <implicit 0|1> <len 0..255> <crc 0|1> <iq 0|1> <sync 16 bit> */
static int cmd_sx_ext(const struct shell *sh, size_t argc, char **argv)
{
	long impl, len, crc, iq_inverted, sync;
	struct sx128x_ext old = sx.ext;
	int ret;

	if (argc != 6) {
		shell_error(sh, "usage: slora sx ext <implicit 0|1> <len 0..255> <crc 0|1> "
				"<iq inverted 0|1> <sync 0x0001..0xffff>");
		return -EINVAL;
	}
	if (app_shell_long(sh, argv[1], 0, 1, &impl) != 0 ||
	    app_shell_long(sh, argv[2], 0, 255, &len) != 0 ||
	    app_shell_long(sh, argv[3], 0, 1, &crc) != 0 ||
	    app_shell_long(sh, argv[4], 0, 1, &iq_inverted) != 0 ||
	    app_shell_long(sh, argv[5], 1, 0xffff, &sync) != 0) {
		return -EINVAL;
	}
	sx.ext.implicit_header = impl != 0;
	sx.ext.payload_len = (uint8_t)len;
	sx.ext.crc = crc != 0;
	sx.ext.iq_inverted = iq_inverted != 0;
	sx.ext.sync_word = (uint16_t)sync;
	ret = sx128x_set_ext(lora, &sx.ext);
	if (ret != 0) {
		shell_error(sh, "bad extension options: %d", ret);
		sx.ext = old;
		return ret;
	}
	/* Before `slora sx` the options wait for it. */
	return sx.cfg.frequency != 0U ? sx_apply(sh) : 0;
}

static int sx_send_one(const struct shell *sh, const uint8_t *buf, size_t len)
{
	int ret;

	memcpy(tx_buf, buf, len);
	ret = lora_send(lora, tx_buf, (uint32_t)len);
	if (ret != 0) {
		shell_error(sh, "send failed: %d", ret);
	}
	return ret;
}

/* slora sx send <hex> */
static int cmd_sx_send(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t buf[SHELL_PAYLOAD_MAX];
	size_t len;
	int ret;

	ARG_UNUSED(argc);
	if (sx_need_ready(sh) != 0 || parse_hex(sh, argv[1], buf, sizeof(buf), &len) != 0) {
		return -EINVAL;
	}
	ret = sx_send_one(sh, buf, len);
	shell_print(sh, "send: len=%u airtime_ms=%u ret=%d", U(len),
		    U(lora_airtime(lora, (uint32_t)len)), ret);
	return ret;
}

/* slora sx sendn <n> <len> <gap_ms>: payloads of a big endian count and a counting fill. */
static int cmd_sx_sendn(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t buf[PAYLOAD_MAX];
	long count, len, gap;
	long sent = 0;
	int ret = 0;

	ARG_UNUSED(argc);
	if (sx_need_ready(sh) != 0 || app_shell_long(sh, argv[1], 1, 1000, &count) != 0 ||
	    app_shell_long(sh, argv[2], 2, PAYLOAD_MAX, &len) != 0 ||
	    app_shell_long(sh, argv[3], 0, 60000, &gap) != 0) {
		return -EINVAL;
	}
	for (long i = 0; i < count; i++) {
		sys_put_be16((uint16_t)i, buf);
		for (long k = 2; k < len; k++) {
			buf[k] = (uint8_t)k;
		}
		ret = sx_send_one(sh, buf, (size_t)len);
		if (ret != 0) {
			break;
		}
		sent++;
		if (gap > 0 && i + 1 < count) {
			k_msleep(gap);
		}
	}
	shell_print(sh, "sendn: sent=%ld of %ld len=%ld airtime_ms=%u ret=%d", sent, count, len,
		    U(lora_airtime(lora, (uint32_t)len)), ret);
	return ret;
}

/* The exact bandwidth of the nominal kHz the shell takes (203, 406, 812, 1625). */
static uint32_t sx_bw_hz(unsigned int khz)
{
	return khz > 1000U ? 1625000U : khz > 600U ? 812500U : khz > 300U ? 406250U : 203125U;
}

/* slora sx rx <n> <timeout_ms>: receive only, never transmits (the driver switches the RF path). */
static int cmd_sx_rx(const struct shell *sh, size_t argc, char **argv)
{
	static uint8_t buf[255];
	long count, timeout;
	long idx = 0;
	uint32_t crc0, hdr0, crc1, hdr1;
	uint32_t crc_bad = 0, hdr_bad = 0;
	int64_t end;
	int32_t fei;
	bool timed_out = false;

	ARG_UNUSED(argc);
	if (sx_need_ready(sh) != 0 || app_shell_long(sh, argv[1], 1, 1000, &count) != 0 ||
	    app_shell_long(sh, argv[2], 1, 600000, &timeout) != 0) {
		return -EINVAL;
	}
	end = k_uptime_get() + timeout;
	while (idx < count) {
		int64_t left = end - k_uptime_get();
		int16_t rssi = 0;
		int8_t snr = 0;
		int len;

		if (left <= 0) {
			timed_out = true;
			break;
		}
		(void)sx128x_get_rx_errors(lora, &crc0, &hdr0);
		len = lora_recv(lora, buf, sizeof(buf), K_MSEC(left), &rssi, &snr);
		if (len == -EAGAIN) {
			timed_out = true;
			break;
		}
		if (len == -EIO) {
			int16_t bad_rssi;
			int8_t bad_snr;

			(void)sx128x_get_rx_errors(lora, &crc1, &hdr1);
			hdr_bad += hdr1 - hdr0;
			if (crc1 != crc0) {
				crc_bad += crc1 - crc0;
				(void)sx128x_get_packet_status(lora, &bad_rssi, &bad_snr);
				shell_print(sh, "SXRX %ld len=0 crc=bad rssi=%d snr=%d data=", idx++,
					    bad_rssi, bad_snr / 4);
			}
			continue;
		}
		if (len < 0) {
			shell_error(sh, "recv failed: %d", len);
			break;
		}
		shell_fprintf(sh, SHELL_NORMAL, "SXRX %ld len=%d crc=ok rssi=%d snr=%d data=", idx++,
			      len, rssi, snr);
		for (int i = 0; i < len; i++) {
			shell_fprintf(sh, SHELL_NORMAL, "%02x", buf[i]);
		}
		shell_print(sh, "");
		/* The driver left the chip in standby, where the FEI of the packet stays readable.
		 * bw_arg is the nominal kHz, the FEI scale wants the exact bandwidth. */
		if (sx128x_get_fei_hz(lora, sx_bw_hz(sx.bw_arg), &fei) == 0) {
			shell_print(sh, "SXFEI seq=%ld hz=%d", idx - 1, (int)fei);
		}
	}
	(void)sx128x_standby(lora);
	shell_print(sh, "SXRX done rx=%ld crc_bad=%u hdr_bad=%u timeout=%u", idx - (long)crc_bad,
		    U(crc_bad), U(hdr_bad), timed_out);
	return 0;
}

static void sx_rssi_drop(const struct device *dev, uint8_t *data, uint16_t size, int16_t rssi,
			 int8_t snr, void *user_data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(data);
	ARG_UNUSED(size);
	ARG_UNUSED(rssi);
	ARG_UNUSED(snr);
	ARG_UNUSED(user_data);
}

/* slora sx rssi <ms> <thr_dbm>: receive continuously, sample the instantaneous RSSI every ms. */
static int cmd_sx_rssi(const struct shell *sh, size_t argc, char **argv)
{
	long duration_ms, thr;
	int16_t rssi;
	int min = INT16_MAX, max = INT16_MIN, above = 0, count = 0;
	int64_t sum = 0;
	int ret;

	ARG_UNUSED(argc);
	if (sx_need_ready(sh) != 0 || app_shell_long(sh, argv[1], 1, 60000, &duration_ms) != 0 ||
	    app_shell_long(sh, argv[2], -130, 0, &thr) != 0) {
		return -EINVAL;
	}
	ret = lora_recv_async(lora, sx_rssi_drop, NULL);
	if (ret != 0) {
		shell_error(sh, "rx start failed: %d", ret);
		return ret;
	}
	for (int64_t end = k_uptime_get() + duration_ms; k_uptime_get() < end; k_msleep(1)) {
		if (lora_rssi(lora, &rssi) != 0) {
			continue;
		}
		count++;
		sum += rssi;
		min = MIN(min, rssi);
		max = MAX(max, rssi);
		above += rssi >= thr;
	}
	(void)lora_recv_async(lora, NULL, NULL);
	(void)sx128x_standby(lora);
	shell_print(sh, "SXRSSI n=%d min=%d mean=%d max=%d above=%d thr=%ld", count, count ? min : 0,
		    count ? (int)(sum / count) : 0, count ? max : 0, above, thr);
	return 0;
}

static void print_sx(const struct shell *sh)
{
	shell_print(sh, "sx: ready=%u f_khz=%u bw=%u sf=%u cr=%u implicit=%u len=%u crc=%u iq=%u "
			"sync=0x%04x pre=%u pwr_dbm=%d",
		    sx.ready, U(sx.cfg.frequency / 1000U), sx.bw_arg, U(sx.cfg.datarate),
		    U(sx.cfg.coding_rate), sx.ext.implicit_header, sx.ext.payload_len, sx.ext.crc,
		    sx.ext.iq_inverted, sx.ext.sync_word, sx.cfg.preamble_len,
		    MIN((int)sx.cfg.tx_power, SX_POWER_MAX_DBM));
}

static int cmd_sx_show(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	print_sx(sh);
	return 0;
}
#endif /* HAS_SX */

/* ---- The S3 receiver ---- */

static int rx_set(const struct shell *sh, uint32_t centre_khz, int gain)
{
	uint32_t lo_khz = centre_khz - LO_BELOW_KHZ;
	int ret;

	ret = esp_sdr_set_freq_offset((int32_t)(lo_khz % 1000U));
	if (ret == 0 || ret == -ERANGE) {
		ret = esp_sdr_set_freq(lo_khz / 1000U);
	}
	if (ret == -ERANGE) {
		shell_warn(sh, "tuned, but the PLL may not lock there");
	} else if (ret != 0) {
		shell_error(sh, "tune failed: %d (LO %u kHz)", ret, U(lo_khz));
		return ret;
	}
	if (gain != ESP_SDR_RX_GAIN_AUTO) {
		gain = MIN(gain, esp_sdr_rx_gain_max());
	}
	ret = esp_sdr_rx_set_gain(gain);
	if (ret != 0) {
		shell_error(sh, "gain failed: %d", ret);
		return ret;
	}
	rx.centre_khz = centre_khz;
	rx.gain = gain;
	return 0;
}

/* Bring the radio up on first use, at the defaults. */
static int rx_up(const struct shell *sh)
{
	int ret;

	if (rx.up) {
		return 0;
	}
	ret = esp_sdr_init();
	if (ret != 0) {
		shell_error(sh, "esp_sdr_init failed: %d", ret);
		return ret;
	}
	rx.up = true;
	return rx_set(sh, rx.centre_khz, rx.gain);
}

bool lora_app_radio_started(void)
{
	return rx.up;
}

#if IS_ENABLED(CONFIG_APP_LORA_TX)
int lora_app_radio_up(const struct shell *sh)
{
	return rx_up(sh);
}

/* A transmission retunes the shared LO: the receiver's centre and gain back. */
int lora_app_radio_restore(const struct shell *sh)
{
	return rx.up ? rx_set(sh, rx.centre_khz, rx.gain) : 0;
}
#endif

#if IS_ENABLED(CONFIG_APP_LORA_TX) || IS_ENABLED(CONFIG_APP_LORA_RX)
bool lora_app_rx_running(void)
{
	return live_on();
}
#endif

#if IS_ENABLED(CONFIG_APP_LORA_RX)
/* The LO the receiver is tuned to, kHz (`slora cal run`). */
uint32_t lora_app_lo_khz(void)
{
	return rx.centre_khz - LO_BELOW_KHZ;
}
#endif

/* slora tune <MHz> [gain|auto] */
static int cmd_tune(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t khz;
	long gain = rx.gain;
	int ret;

	if (parse_khz(sh, argv[1], &khz) != 0) {
		return -EINVAL;
	}
	if (khz < LO_BELOW_KHZ || (argc > 2 && strcmp(argv[2], "auto") != 0 &&
				   app_shell_long(sh, argv[2], 0, 255, &gain) != 0)) {
		return -EINVAL;
	}
	if (argc > 2 && strcmp(argv[2], "auto") == 0) {
		gain = ESP_SDR_RX_GAIN_AUTO;
	}
	ret = rx_up(sh);
	if (ret == 0) {
		ret = rx_set(sh, khz, (int)gain);
	}
	if (ret == 0) {
		shell_print(sh, "tune: centre_khz=%u gain=%d", U(rx.centre_khz), rx.gain);
	}
	return ret;
}

static void print_rx(const struct shell *sh)
{
	shell_print(sh, "rx: up=%u centre_khz=%u lo_khz=%u gain=%d gain_max=%d fmt=%s rate=%u "
			"cap_bytes=%u",
		    rx.up, U(rx.centre_khz), U(rx.centre_khz - LO_BELOW_KHZ), rx.gain,
		    rx.up ? esp_sdr_rx_gain_max() : -1, fmt_name[cap_fmt], U(cap_rate_hz()),
		    U(CAP_BYTES));
}

static int cmd_show(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
#if HAS_SX
	print_sx(sh);
#endif
	print_rx(sh);
	return 0;
}

/* slora fmt <s16|s8> [4|2]: int16 or int8 pairs, 4 or 2 MS/s. */
static int cmd_fmt(const struct shell *sh, size_t argc, char **argv)
{
	enum cap_fmt format;
	bool half = cap_half;

	if (strcmp(argv[1], "s16") == 0) {
		format = FMT_S16;
	} else if (strcmp(argv[1], "s8") == 0) {
		format = FMT_S8;
	} else {
		shell_error(sh, "usage: slora fmt <s16|s8> [4|2]");
		return -EINVAL;
	}
	if (argc > 2) {
		if (strcmp(argv[2], "4") == 0) {
			half = false;
		} else if (strcmp(argv[2], "2") == 0) {
			half = true;
		} else {
			shell_error(sh, "rate: 4 or 2 (MS/s)");
			return -EINVAL;
		}
	}
	cap_fmt = format;
	cap_half = half;
	print_rx(sh);
	return 0;
}

/* slora level: raw 10 bit samples at 16 MS/s over some milliseconds. */
static int cmd_level(const struct shell *sh, size_t argc, char **argv)
{
	struct esp_sdr_iq16 *raw_iq = (struct esp_sdr_iq16 *)(void *)cap_buf;
	uint64_t first_ns;
	int64_t sum_i = 0, sum_q = 0;
	uint64_t sum_sq = 0;
	uint32_t peak_sq = 0, max_abs = 0, sample_count = 0;
	char mean_s[16], peak_s[16];
	float mean_i, mean_q, power;
	int ret;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (live_on()) {
		shell_error(sh, "the live receiver holds the ring: slora rx stop");
		return -EBUSY;
	}
	ret = rx_up(sh);
	if (ret != 0) {
		return ret;
	}
	for (uint32_t burst = 0; burst < LEVEL_BURSTS; burst++) {
		ret = esp_sdr_rx_capture_iq(ESP_SDR_RATE_16MSPS, ESP_SDR_SAMPLES_MAX, raw_iq, &first_ns);
		if (ret != 0) {
			shell_error(sh, "capture failed: %d", ret);
			return ret;
		}
		for (uint32_t k = 0; k < ESP_SDR_SAMPLES_MAX; k++) {
			int32_t i = raw_iq[k].i, q = raw_iq[k].q;
			uint32_t power_sq = (uint32_t)(i * i + q * q);

			sum_i += i;
			sum_q += q;
			sum_sq += power_sq;
			peak_sq = MAX(peak_sq, power_sq);
			max_abs = MAX(max_abs, (uint32_t)MAX(abs(i), abs(q)));
		}
		sample_count += ESP_SDR_SAMPLES_MAX;
	}
	mean_i = (float)sum_i / (float)sample_count;
	mean_q = (float)sum_q / (float)sample_count;
	/* Power without the DC, against a full scale complex tone (|x| = 512). */
	power = (float)sum_sq / (float)sample_count - (mean_i * mean_i + mean_q * mean_q);
	db_str(mean_s, sizeof(mean_s), power / (float)(RAW_FULL_SCALE * RAW_FULL_SCALE));
	db_str(peak_s, sizeof(peak_s),
	       (float)peak_sq / (float)(RAW_FULL_SCALE * RAW_FULL_SCALE));
	shell_print(sh, "level: samples=%u mean_dbfs=%s peak_dbfs=%s max_abs=%u of %d clip=%u "
			"dc_i=%d dc_q=%d gain=%d wideband=1",
		    U(sample_count), mean_s, peak_s, U(max_abs), RAW_FULL_SCALE - 1, max_abs >= 511U,
		    (int)mean_i, (int)mean_q, rx.gain);
	return 0;
}

/* ---- Capture ---- */

/* The sums of what is copied into the capture buffer. */
struct acc {
	uint32_t n, peak;
	uint64_t sum_sq;
};

static void store_s16(struct acc *acc, const uint32_t *words, uint32_t count)
{
	uint32_t *dest = (uint32_t *)(void *)(cap_buf + (size_t)acc->n * 4U);
	uint32_t peak = acc->peak;
	uint64_t sum_sq = acc->sum_sq;

	for (uint32_t k = 0; k < count; k++) {
		int32_t i = (int16_t)words[k], q = (int16_t)(words[k] >> 16);

		dest[k] = words[k];
		peak = MAX(peak, (uint32_t)MAX(abs(i), abs(q)));
		sum_sq += (uint32_t)(i * i + q * q);
	}
	acc->peak = peak;
	acc->sum_sq = sum_sq;
	acc->n += count;
}

/* The int16 words divided by 64 and clamped: the box4 full scale 8192 becomes 128. */
static void store_s8(struct acc *acc, const uint32_t *words, uint32_t count)
{
	int8_t *dest = (int8_t *)(cap_buf + (size_t)acc->n * 2U);
	uint32_t peak = acc->peak;
	uint64_t sum_sq = acc->sum_sq;

	for (uint32_t k = 0; k < count; k++) {
		int32_t i = (int16_t)words[k], q = (int16_t)(words[k] >> 16);

		peak = MAX(peak, (uint32_t)MAX(abs(i), abs(q)));
		sum_sq += (uint32_t)(i * i + q * q);
		dest[2U * k] = (int8_t)CLAMP(i >> 6, -128, 127);
		dest[2U * k + 1U] = (int8_t)CLAMP(q >> 6, -128, 127);
	}
	acc->peak = peak;
	acc->sum_sq = sum_sq;
	acc->n += count;
}

static void ring_stop_wait(void)
{
	int tries = 0;

	atomic_set(&stop_req, 1);
	do {
		esp_sdr_ring_stop();
	} while (k_sem_take(&ring_done, K_MSEC(2)) != 0 && ++tries < 1000);
}

/* What one `slora cap` run keeps between the drain steps. */
struct cap_run {
	struct esp_sdr_stage_reader reader;
	struct acc acc;
	uint32_t want_samples, expect, lapped, bad, gaps, lost, first_gap;
	int64_t last_progress_ms;
	bool first;
#if HAS_SX
	bool send, triggered;
	uint32_t trigger_at, sent_at;
#endif
};

/* The arguments of `slora cap`: the length in milliseconds, and the SX1280 payload if any. */
static int cap_parse_args(const struct shell *sh, size_t argc, char **argv, uint32_t rate_hz,
			  long *duration_ms)
{
	const uint32_t max_samples = (uint32_t)(CAP_BYTES / fmt_bytes(cap_fmt));

	if (argc != 2 && !(HAS_SX && argc == 4 && strcmp(argv[2], "send") == 0)) {
		shell_error(sh, HAS_SX ? "usage: slora cap <ms> [send <hex>]" : "usage: slora cap <ms>");
		return -EINVAL;
	}
	if (app_shell_long(sh, argv[1], 1, 1000, duration_ms) != 0) {
		return -EINVAL;
	}
	if ((uint32_t)*duration_ms * (rate_hz / 1000U) > max_samples) {
		shell_error(sh, "too long: %u ms at most with %s at %u S/s",
			    U(max_samples / (rate_hz / 1000U)), fmt_name[cap_fmt], U(rate_hz));
		return -EINVAL;
	}
#if HAS_SX
	if (argc > 2) {
		size_t length_bytes;

		if (sx_need_ready(sh) != 0 ||
		    parse_hex(sh, argv[3], tx_buf, SHELL_PAYLOAD_MAX, &length_bytes) != 0) {
			return -EINVAL;
		}
		tx_len = (uint32_t)length_bytes;
		if (CONFIG_APP_CAP_TX_DELAY_MS + lora_airtime(lora, tx_len) > (uint32_t)*duration_ms) {
			shell_warn(sh, "the capture ends before the packet does (%u ms airtime)",
				   U(lora_airtime(lora, tx_len)));
		}
	}
#endif
	return 0;
}

/* Why the ring stopped before the capture was full; 0 while it still runs. */
static int cap_ring_ended_ret(const struct shell *sh)
{
	if (k_sem_count_get(&ring_done) == 0U) {
		return 0;
	}
	if (ring_tot.ret == -EBUSY) {
		shell_error(sh, "ring refused: the radio is busy (arbiter or another run)");
		return -EBUSY;
	}
	if (ring_tot.status == ESP_SDR_RING_WINDOW) {
		/* Not a failure of the ring: the radio window ended. */
		shell_warn(sh, "radio window ended, capture is short");
		return -ECANCELED;
	}
	shell_error(sh, "ring ended early: ret=%d status=%d", ring_tot.ret, (int)ring_tot.status);
	return -EIO;
}

/* Fires the SX1280's send once the stage has delivered the trigger delay's worth of samples. */
static void cap_trigger_send(struct cap_run *run)
{
#if HAS_SX
	if (run->send && !run->triggered && esp_sdr_stage_written() >= run->trigger_at &&
	    esp_sdr_stage_written() != 0U) {
		run->triggered = true;
		run->sent_at = esp_sdr_stage_written();
		k_sem_give(&tx_go);
	}
#else
	ARG_UNUSED(run);
#endif
}

static void cap_store_chunk(const struct shell *sh, struct cap_run *run, const uint32_t *words,
			    uint64_t index, uint32_t count)
{
	if (!run->first && index != run->expect) {
		run->gaps++;
		run->lost += (uint32_t)(index - run->expect);
		run->first_gap = MIN(run->first_gap, run->acc.n);
	}
	if (run->first) {
		/* The host waits for this line before it commands the SX1280's send. */
		shell_print(sh, "cap: running");
	}
	run->first = false;
	run->expect = (uint32_t)index + count;
	if (cap_fmt == FMT_S16) {
		store_s16(&run->acc, words, count);
	} else {
		store_s8(&run->acc, words, count);
	}
	if (!esp_sdr_stage_advance(&run->reader, count)) {
		run->bad++;
	}
}

/* One look at the stage: copies what is there; -ETIMEDOUT if nothing came for 200 ms. */
static int cap_drain_step(const struct shell *sh, struct cap_run *run)
{
	const uint32_t *words;
	uint64_t index;
	uint32_t count = esp_sdr_stage_peek(&run->reader, &words, &index,
					    MIN(DRAIN_CHUNK, run->want_samples - run->acc.n));

	if (count == 0U) {
		if (k_uptime_get() - run->last_progress_ms > 200) {
			shell_error(sh, "no samples for 200 ms");
			return -ETIMEDOUT;
		}
		k_busy_wait(50);
		return 0;
	}
	run->last_progress_ms = k_uptime_get();
	cap_store_chunk(sh, run, words, index, count);
	return 0;
}

static void cap_start_ring(struct cap_run *run)
{
	/* The shell thread drains the stage on CPU 0. */
	if (!shell_pinned) {
		app_cpu_pin_self(0);
		shell_pinned = true;
	}
	cap.valid = false;
	esp_sdr_stage_init(cap_half);
	esp_sdr_stage_reader_init(&run->reader);
	atomic_set(&stop_req, 0);
	k_sem_reset(&ring_done);
#if HAS_SX
	k_sem_reset(&tx_done);
#endif
	k_sem_give(&ring_go);
	run->last_progress_ms = k_uptime_get();
}

static void cap_publish(const struct cap_run *run, uint32_t rate_hz)
{
	cap.samples = run->acc.n;
	cap.fmt = cap_fmt;
	cap.rate_hz = rate_hz;
	cap.freq_khz = rx.centre_khz;
	cap.gain = rx.gain;
	cap.bytes = run->acc.n * (uint32_t)fmt_bytes(cap_fmt);
	cap.gaps = run->gaps + run->bad;
	cap.first_gap = run->first_gap;
	cap.crc = crc32_ieee(cap_buf, cap.bytes);
	cap.valid = run->acc.n != 0U;
}

static uint32_t ring_idle_pct_x10(void)
{
	if (ring_tot.elapsed_us == 0U) {
		return 0U;
	}
	return (uint32_t)(ring_tot.idle_cycles * 1000U / (ring_tot.elapsed_us * 240U));
}

static void cap_print_report(const struct shell *sh, const struct cap_run *run,
			     uint32_t rate_hz, int ret)
{
	const uint32_t samples = run->acc.n;
	char mean_s[16];

	db_str(mean_s, sizeof(mean_s),
	       samples != 0U ? (float)run->acc.sum_sq / (float)samples /
				       ((float)STAGE_FULL_SCALE * (float)STAGE_FULL_SCALE)
			     : 0.0f);
	shell_print(sh, "cap: samples=%u fmt=%s rate=%u us=%u gaps=%u lost=%u first_gap=%d "
			"lapped=%u bad=%u",
		    U(samples), fmt_name[cap_fmt], U(rate_hz),
		    U((uint64_t)samples * 1000000U / rate_hz), U(run->gaps), U(run->lost),
		    run->first_gap == NO_GAP ? -1 : (int)run->first_gap, U(run->lapped),
		    U(run->bad));
	shell_print(sh, "cap: ring_ret=%d status=%d runs=%u units=%u abandoned=%u lost_pairs=%u "
			"late_max=%u cycles_x100=%u idle_pct_x10=%u",
		    ring_tot.ret, (int)ring_tot.status, U(ring_tot.runs), U(ring_tot.units),
		    U(ring_tot.abandoned), U(ring_tot.lost_pairs), U(ring_tot.late_max),
		    U(ring_tot.cycles_x100), U(ring_idle_pct_x10()));
	shell_print(sh, "cap: peak=%u of %u mean_dbfs=%s centre_khz=%u gain=%d", U(run->acc.peak),
		    U(STAGE_FULL_SCALE), mean_s, U(rx.centre_khz), rx.gain);
#if HAS_SX
	if (run->send) {
		shell_print(sh, "cap: send triggered=%u at_sample=%u send_ret=%d len=%u airtime_ms=%u",
			    run->triggered, U(run->sent_at), tx_ret, U(tx_len),
			    U(lora_airtime(lora, tx_len)));
	}
#endif
	shell_print(sh, "cap: crc=0x%08x bytes=%u ret=%d", U(cap.crc), U(cap.bytes), ret);
}

/* slora cap <ms> [send <hex>] */
static int cmd_cap(const struct shell *sh, size_t argc, char **argv)
{
	const uint32_t rate_hz = cap_rate_hz();
	struct cap_run run = {.first = true, .first_gap = NO_GAP};
	long duration_ms;
	int ret;

	if (live_on()) {
		shell_error(sh, "the live receiver holds the ring: slora rx stop");
		return -EBUSY;
	}
	ret = cap_parse_args(sh, argc, argv, rate_hz, &duration_ms);
	if (ret != 0) {
		return ret;
	}
	run.want_samples = (uint32_t)duration_ms * (rate_hz / 1000U);
#if HAS_SX
	run.send = argc > 2;
	run.trigger_at = rate_hz / 1000U * CONFIG_APP_CAP_TX_DELAY_MS;
#endif
	ret = rx_up(sh);
	if (ret != 0) {
		return ret;
	}
	cap_start_ring(&run);
	while (run.acc.n < run.want_samples) {
		ret = cap_ring_ended_ret(sh);
		if (ret == 0) {
			cap_trigger_send(&run);
			ret = cap_drain_step(sh, &run);
		}
		if (ret != 0) {
			break;
		}
	}
	run.lapped = run.reader.lapped;
	ring_stop_wait();
#if HAS_SX
	/* The send may still be on air, or not started if the capture was short. */
	if (run.send && run.triggered) {
		(void)k_sem_take(&tx_done, K_MSEC(2U * lora_airtime(lora, tx_len) + 1000U));
	} else if (run.send) {
		tx_ret = -ECANCELED;
	}
#endif
	cap_publish(&run, rate_hz);
	cap_print_report(sh, &run, rate_hz, ret);
	return ret;
}

/*
 * The dump frame, little endian, then the data (tools/lora_cap.py parses it):
 *   0 magic "LCAP"   4 version u16 (1)   6 header length u16 (44)   8 data bytes u32
 *  12 samples u32   16 rate Hz u32   20 centre kHz u32   24 gain i16 (-1 auto)   26 format u8
 *  (0 s16, 1 s8)   27 flags u8 (bit 0: gaps)   28 gap count u32   32 first gap sample u32
 *  36 data CRC-32 (zlib)   40 header CRC-32 of bytes 0 to 39.
 */
#define DUMP_HDR_LEN 44U
#define DUMP_CHUNK   1024U

/* The shell's raw transmit path: the dump is binary, and shell_print() would mangle newlines. */
extern void z_shell_write(const struct shell *sh, const void *data, size_t length);

static int cmd_dump(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t header[DUMP_HDR_LEN];

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!cap.valid) {
		shell_error(sh, "no capture");
		return -ENODATA;
	}
	memcpy(header, "LCAP", 4);
	sys_put_le16(1, &header[4]);
	sys_put_le16(DUMP_HDR_LEN, &header[6]);
	sys_put_le32(cap.bytes, &header[8]);
	sys_put_le32(cap.samples, &header[12]);
	sys_put_le32(cap.rate_hz, &header[16]);
	sys_put_le32(cap.freq_khz, &header[20]);
	sys_put_le16((uint16_t)(int16_t)cap.gain, &header[24]);
	header[26] = (uint8_t)cap.fmt;
	header[27] = cap.gaps != 0U ? 1U : 0U;
	sys_put_le32(cap.gaps, &header[28]);
	sys_put_le32(cap.first_gap, &header[32]);
	sys_put_le32(cap.crc, &header[36]);
	sys_put_le32(crc32_ieee(header, 40), &header[40]);
	/* The text before the frame ends the shell's own line handling. */
	shell_print(sh, "dump: bytes=%u", U(cap.bytes));
	z_shell_write(sh, header, sizeof(header));
	for (uint32_t off = 0; off < cap.bytes; off += DUMP_CHUNK) {
		z_shell_write(sh, cap_buf + off, MIN(DUMP_CHUNK, cap.bytes - off));
	}
	shell_print(sh, "\ndump: end");
	return 0;
}

#if IS_ENABLED(CONFIG_APP_LORA_RX)
/* ---- The live soft LoRa receiver (lib/lora) ----
 *
 * The ring runs on CPU 1 into the stage (as for a capture); one PHY thread on CPU 0 reads the
 * stage in place and feeds lora_phy_feed() in blocks, the way lib/ieee802154's glue runs its PHY.
 * The thread sits one step above the shell (the lowest application priority) and yields after every
 * block: the shell runs while the PHY waits for samples, so printing (`slora stats`) no longer holds
 * the drain off for milliseconds and laps the stream. When the PHY cannot keep up, every lap sleeps
 * 1 ms, so the shell still runs and nothing wedges. Frames go to a k_msgq, `slora frames` prints them.
 *
 * Memory of the receiver (lora_phy_mem_size() plus sizeof(struct lora_phy) in internal RAM): six
 * regions, each in the internal pool (APP_LORA_RX_INT_KB, 25 KiB default, in the high SRAM) while it fits, in
 * the order of `slora place`, else in PSRAM (APP_LORA_RX_PSRAM_KB; SF12 at BW 203 and 4 MS/s needs about 885 KiB, 864 of them in PSRAM).
 */
/* Chip ring history: the 11 symbols the frame start looks back on from its first downchirp window, the
 * up to 7 it has read on by then, and below SF9 a few more (24; 21 at SF7, where more would not fit
 * the 25 KiB internal pool); SF9 and up also hold the backlog of windows that waits while the
 * stage is drained. */
#define LIVE_HIST_SYMS(sf) ((sf) >= 11U ? 48U : ((sf) >= 9U ? 32U : ((sf) == 7U ? 21U : 24U)))
#define LIVE_BLOCK       1024U
/* Evaluate windows while the stage backlog is below this (of 16240 samples). */
#define LIVE_WORK_BELOW  6000U
#define LIVE_TARGET_RMS  3000.0
#define LIVE_RMS_MS      40U
#define LIVE_DC_SHIFT    14U
#define LIVE_FRAMES      CONFIG_APP_LORA_FRAMES

struct live_frame {
	uint8_t payload[PAYLOAD_MAX];
	uint8_t len, sf, cr, flags;
	uint32_t n;
	int32_t cfo_hz, snr_x10;
};

#define LF_CRC_OK 0x01U
#define LF_CRC_PRESENT 0x02U

enum live_state {
	LIVE_IDLE,
	LIVE_STARTING,
	LIVE_RUNNING,
};

/* Where the receiver's memory went: the regions of lora_phy_mem_regions() and a string of their
 * places in that order (hist, taps, fft, twiddles, cold, ring): i internal and p PSRAM. hot_b is all
 * but the ring, for the reports. */
struct live_place {
	void *base[LORA_REG_COUNT];
	size_t size[LORA_REG_COUNT];
	size_t hot_b, ring_b;
	int16_t *fe_bi, *fe_bq;
	uint32_t fe_cap;
	char where[LORA_REG_COUNT + 1];
};

static struct {
	volatile enum live_state state;
	atomic_t stop;
	int err;
	bool half, auto_gain, fe1;
	struct lora_phy_cfg cfg;
	uint32_t rms_x10;
	struct live_place pl;
	/* counters, written by the PHY thread */
	uint32_t frames, ok, crc_fail, seq, q_drop, gaps, lost, lapped, ring_ended;
	struct lora_phy_stats base;
	volatile uint64_t cycles, samples;
	uint32_t feed_max, feed_max_at, feeds_long, work_max, work_max_state, ing_max;
	uint32_t st_max[8], st_n[8];
	uint64_t st_sum[8];
	uint32_t slow_n, slow_st0, slow_st1, slow_win, slow_cyc, slow_y;
	uint32_t gap_at[4], gap_state[4], gap_lost[4];
	uint64_t work_cyc, ing_cyc;
	uint32_t stall_at[6], stall_cyc[6], stalls;
	uint32_t works, ings;
	int32_t cfo_hz, snr_x10;
} live;

static struct lora_phy live_phy;
/* The internal pool is in the high SRAM above the capture bank (about 27 KiB are free there); the front end's
 * ring (4 KiB) is split over the high SRAM and the DRAM image, see live_fe_bi. */
ESP_SDR_BUF_DEFINE(STATE, uint8_t, live_mem_int, [CONFIG_APP_LORA_RX_INT_KB * 1024U], 16, NOINIT);
/* A second internal pool in the DRAM image (zeroed .bss, raw noinit is not allowed by the place lint): the space the
 * system heap gave up (CONFIG_HEAP_MEM_POOL_SIZE, peak use 2 KiB), below the ring banks. */
#if CONFIG_APP_LORA_RX_DRAM_KB > 0
static uint8_t live_mem_dram[CONFIG_APP_LORA_RX_DRAM_KB * 1024U] __aligned(16);
#else
#define live_mem_dram ((uint8_t *)NULL)
#endif
ESP_SDR_BUF_DEFINE(BULK, uint8_t, live_mem_ps, [CONFIG_APP_LORA_RX_PSRAM_KB * 1024U], 16, NONE);
ESP_SDR_BUF_DEFINE(BULK, uint8_t, live_q_buf, [LIVE_FRAMES * sizeof(struct live_frame)], 4, NONE);
static struct k_msgq live_q;
/* lora_phy_feed() holds a frame (about 2 KiB) and the decoder's result on its stack. */
ESP_SDR_STACK_DEFINE(live_stack, 5120);
static struct k_thread live_thread;
static K_SEM_DEFINE(live_go, 0, 1);
static K_SEM_DEFINE(live_done, 0, 1);
static K_SEM_DEFINE(live_ready, 0, 1);

#define LIVE_FE_RING  1024U  /* samples, two planes (decimated ones with --dec 2) */
#define LIVE_FE_CHUNK (LIVE_FE_RING / 2U) /* a drain or a block: half of the small ring */
/* SF11 and up: a ring of up to LIVE_FE_BIG samples, placed internally at the 'e' of live_order (CPU 0 sometimes
 * runs 1 ms without draining; a PSRAM ring starves CPU 1). Not even 2048 fitting there keeps the static 1024 ring. */
#define LIVE_FE_BIG   2048U
/* without SMP there is no second CPU: no ring (--fe 1 falls back to 0) */
#define LIVE_FE_BUF (IS_ENABLED(CONFIG_SMP) ? LIVE_FE_RING : 8U)
/* The SF7 receiver needs 24.1 KiB of the high SRAM pool (INT_KB 25), which leaves 2 KiB there: one plane of the
 * ring (2 KiB) goes there, the other into the DRAM image (a few hundred bytes of the libc arena are free below the
 * ring banks with BENCH off, 4 KiB would not link; zeroed .bss, raw noinit is not allowed by the place lint). */
static int16_t live_fe_bi[LIVE_FE_BUF] __aligned(16);
ESP_SDR_BUF_DEFINE(STATE, int16_t, live_fe_bq, [LIVE_FE_BUF], 16, NOINIT);

static uint16_t live_fe_big = LIVE_FE_BIG; /* upper bound of the big ring, `slora fering` */

static bool live_on(void)
{
	return live.state != LIVE_IDLE;
}

#define ROUND16(x) (((x) + 15U) & ~(size_t)15U)

/*
 * The regions go into the internal pool in the order of live_order (the letters h t f w c r: hist,
 * taps, fft buffer, twiddles, cold, ring; the default is what a sample or a window touches
 * most first); a region that does not fit the rest of the pool, or is not in the string, goes to
 * the PSRAM pool. `slora place <letters>` changes the order (for the measurements of what is
 * worth the internal RAM). The letter e is the front end's big ring (SF11 and up): internal pools only, never
 * the PSRAM; without it, or when it does not fit, the static 1024 ring stays.
 */
static char live_order[LORA_REG_COUNT + 2] = "htfewcr";

/* How much of each memory pool the regions placed so far have taken. */
struct place_used {
	size_t internal_bytes, dram_bytes, psram_bytes;
};

/* The next @p bytes of the internal pool, else of the DRAM image pool; NULL if neither has room. */
static void *place_alloc_internal(struct place_used *used, size_t bytes)
{
	void *base;

	if (used->internal_bytes + bytes <= sizeof(live_mem_int)) {
		base = live_mem_int + used->internal_bytes;
		used->internal_bytes += bytes;
		return base;
	}
	if (CONFIG_APP_LORA_RX_DRAM_KB > 0 &&
	    used->dram_bytes + bytes <= (size_t)CONFIG_APP_LORA_RX_DRAM_KB * 1024U) {
		base = live_mem_dram + used->dram_bytes;
		used->dram_bytes += bytes;
		return base;
	}
	return NULL;
}

/* The front end's big ring, the largest size from live_fe_big down to 2048 that fits twice. */
static void place_front_end_ring(const struct lora_phy_cfg *cfg, struct live_place *place,
				 struct place_used *used, bool fe1)
{
	if (!fe1 || !IS_ENABLED(CONFIG_SMP) || cfg->sf < 11) {
		return;
	}
	for (uint32_t samples = live_fe_big; samples >= 2048U; samples /= 2U) {
		const size_t plane_bytes = ROUND16(samples * sizeof(int16_t));
		struct place_used trial = *used;
		int16_t *plane_i = place_alloc_internal(&trial, plane_bytes);
		int16_t *plane_q = plane_i != NULL ? place_alloc_internal(&trial, plane_bytes) : NULL;

		if (plane_q != NULL) {
			place->fe_bi = plane_i;
			place->fe_bq = plane_q;
			place->fe_cap = samples;
			*used = trial;
			return;
		}
	}
}

/* Index into LORA_REG_* of a letter of live_order, or -1 for a letter that is no region. */
static int place_region_of_letter(char letter)
{
	const char *found = strchr("htfwcr", letter);

	return found != NULL ? (int)(found - "htfwcr") : -1;
}

static void place_region_internal(struct live_place *place, struct place_used *used, int region)
{
	void *base = place_alloc_internal(used, ROUND16(place->size[region]));

	if (base != NULL) {
		place->base[region] = base;
		place->where[region] = 'i';
	}
}

static int live_place_mem(const struct lora_phy_cfg *cfg, struct live_place *place, bool fe1)
{
	struct place_used used = {0};
	bool done[LORA_REG_COUNT] = {false}, fe_done = false;

	if (lora_phy_mem_regions(cfg, place->size) != 0) {
		return -EINVAL;
	}
	place->hot_b = 0;
	for (int i = 0; i < LORA_REG_RING; i++) {
		place->hot_b += place->size[i];
	}
	place->ring_b = place->size[LORA_REG_RING];
	for (int i = 0; i < LORA_REG_COUNT; i++) {
		place->where[i] = 'p';
	}
	place->where[LORA_REG_COUNT] = '\0';
	place->fe_bi = live_fe_bi;
	place->fe_bq = live_fe_bq;
	place->fe_cap = fe1 ? LIVE_FE_RING : 0U;
	for (const char *letter = live_order; *letter != '\0'; letter++) {
		const int region = place_region_of_letter(*letter);

		if (*letter == 'e') {
			if (!fe_done) {
				place_front_end_ring(cfg, place, &used, fe1);
			}
			fe_done = true;
		} else if (region >= 0 && !done[region]) {
			done[region] = true;
			place_region_internal(place, &used, region);
		}
	}
	for (int region = 0; region < LORA_REG_COUNT; region++) {
		const size_t bytes = ROUND16(place->size[region]);

		if (place->where[region] == 'i') {
			continue;
		}
		if (used.psram_bytes + bytes > sizeof(live_mem_ps)) {
			return -ENOMEM;
		}
		place->base[region] = live_mem_ps + used.psram_bytes;
		used.psram_bytes += bytes;
	}
	return 0;
}

/*
 * The digital gain of `auto`: the input rms was measured with no frame in it (the noise floor,
 * 12 LSB per component with the radio at gain 8). The strongest frame expected is about 15 dB
 * above it (recordings at gain 8: 65 to 160 LSB rms), so the gain brings noise rms times that
 * headroom to the PHY's 3000 LSB target and is capped at CONFIG_APP_LORA_GAIN_MAX_X (30: 160
 * LSB become 4800 of 32767, noise 360), never below 1.
 */
static uint16_t live_auto_gain(double noise_rms)
{
	const double headroom = 5.6; /* 15 dB in amplitude */
	uint16_t gain_q8 = lora_phy_gain_for(noise_rms * headroom, LIVE_TARGET_RMS);

	gain_q8 = MIN(gain_q8, (uint16_t)(CONFIG_APP_LORA_GAIN_MAX_X * 256U));
	return MAX(gain_q8, (uint16_t)256U);
}

static void live_frame_cb(const struct lora_phy_frame *frame, void *user)
{
	/* Static: the PHY thread is the only caller, and its stack is tight. */
	static struct live_frame live_frame;

	live_frame = (struct live_frame){
		.len = frame->len,
		.sf = frame->sf,
		.cr = frame->cr,
		.flags = (frame->crc_ok ? LF_CRC_OK : 0U) | (frame->crc_present ? LF_CRC_PRESENT : 0U),
		.n = live.seq,
		.cfo_hz = (int32_t)lroundf(frame->cfo_hz),
		.snr_x10 = (int32_t)lroundf(10.0f * frame->snr_db),
	};

	ARG_UNUSED(user);
	memcpy(live_frame.payload, frame->payload, frame->len);
	live.seq++;
	live.frames++;
	if (frame->crc_ok) {
		live.ok++;
	} else {
		live.crc_fail++;
	}
	live.cfo_hz = live_frame.cfo_hz;
	live.snr_x10 = live_frame.snr_x10;
	if (frame->crc_ok) {
		lora_cal_feed(frame->cfo_hz);
	}
	if (k_msgq_put(&live_q, &live_frame, K_NO_WAIT) != 0) {
		/* Full: the oldest frame goes, the host reads late. */
		static struct live_frame old;

		(void)k_msgq_get(&live_q, &old, K_NO_WAIT);
		(void)k_msgq_put(&live_q, &live_frame, K_NO_WAIT);
		live.q_drop++;
	}
}

/* The receiver's counters of the earlier stream segments, kept over lora_phy_reset(). */
static void live_stream_restart(void)
{
	const struct lora_phy_stats *phy_stats = lora_phy_stats(&live_phy);

	live.base.detections += phy_stats->detections;
	live.base.bad_header += phy_stats->bad_header;
	live.base.bad_sync += phy_stats->bad_sync;
	live.base.too_long += phy_stats->too_long;
	live.base.overrun += phy_stats->overrun;
	if (phy_stats->overrun != 0U) {
		live.base.overrun_state = phy_stats->overrun_state;
		live.base.overrun_short = phy_stats->overrun_short;
	}
	lora_phy_reset(&live_phy);
}

/* The next stage samples, waiting for them: their count, or -ECANCELED (stop, ring ended) or
 * -ETIMEDOUT.
 */
static int live_wait_min(struct esp_sdr_stage_reader *reader, const uint32_t **words, uint64_t *index,
			 uint32_t max, uint32_t min)
{
	int64_t start_ms = k_uptime_get();

	for (;;) {
		uint32_t got;

		if (atomic_get(&live.stop) != 0) {
			return -ECANCELED;
		}
		if (k_sem_count_get(&ring_done) != 0U) {
			live.ring_ended = 1;
			return -ECANCELED;
		}
		got = esp_sdr_stage_peek(reader, words, index, max);
		/* A short piece is the end of the stage's buffer: the rest of the block is behind the wrap. */
		if (got >= MAX(min, 1U) || (got != 0U && esp_sdr_stage_written() - reader->pos >= min)) {
			return (int)got;
		}
		if (k_uptime_get() - start_ms > 500) {
			return got != 0U ? (int)got : -ETIMEDOUT;
		}
		/* 10 kHz ticks: 100 us, a fraction of the stage's 4 ms (2 MS/s: 8 ms). */
		k_usleep(100);
	}
}

static int live_wait(struct esp_sdr_stage_reader *reader, const uint32_t **words, uint64_t *index,
		     uint32_t max)
{
	return live_wait_min(reader, words, index, max, 1U);
}

/* The input level over LIVE_RMS_MS: rms per component about the mean, in 0.1 LSB. */
static int live_measure(struct esp_sdr_stage_reader *reader, uint32_t sample_rate_hz, double *rms)
{
	uint32_t want = sample_rate_hz / 1000U * LIVE_RMS_MS, sample_count = 0;
	int64_t sum_i = 0, sum_q = 0;
	uint64_t sum_sq = 0;
	double mean_i, mean_q, power;

	while (sample_count < want) {
		const uint32_t *words;
		uint64_t index;
		int got = live_wait(reader, &words, &index, MIN(DRAIN_CHUNK, want - sample_count));

		if (got < 0) {
			return got;
		}
		for (int k = 0; k < got; k++) {
			int32_t i = (int16_t)words[k], q = (int16_t)(words[k] >> 16);

			sum_i += i;
			sum_q += q;
			sum_sq += (uint32_t)(i * i + q * q);
		}
		sample_count += (uint32_t)got;
		(void)esp_sdr_stage_advance(reader, (uint32_t)got);
	}
	mean_i = (double)sum_i / sample_count;
	mean_q = (double)sum_q / sample_count;
	power = (double)sum_sq / sample_count - mean_i * mean_i - mean_q * mean_q;
	*rms = power > 0.0 ? sqrt(power / 2.0) : 0.0;
	return 0;
}

static void live_feed_note(uint32_t elapsed_cycles)
{
	if (elapsed_cycles > live.feed_max) {
		live.feed_max = elapsed_cycles;
		live.feed_max_at = (uint32_t)live.samples;
	}
	if (elapsed_cycles > 1000000U) {
		live.feeds_long++;
	}
}

/*
 * Between the chunks of a long window (SF12: more than the stage holds) the stage is drained too.
 * Only while the chip ring has room for the block (lora_phy_slack(): the main loop calls the work
 * exactly when it is low, and a block ingested then would overwrite what the state looks back
 * at). A stage that was lapped under the window is left to the main loop; one that is advanced
 * badly sets `bad`, which the main loop handles when the work call returns.
 */
static struct {
	struct esp_sdr_stage_reader *rd;
	uint64_t *expect;
	int32_t slack_min;
	uint32_t calls, cyc;
	uint32_t skip_slack, skip_avail;
	uint32_t drain_last, drain_max; /* CPU 0 cycles between two drains of the FE ring */
	bool drain_seen;
	/* CPU 0 stretches without a yield call inside lora_phy_work */
	uint32_t ylast, ygap_max, ygap_excess, ygap_long;
	uint8_t drain_state, ygap_state;
	bool bad;
} live_y;

#define LIVE_YGAP_LONG 120000U /* 0.5 ms, the FE ring's time */

static __noinline void live_ygap_note(uint32_t now)
{
	const uint32_t gap_cycles = now - live_y.ylast;

	if (gap_cycles > live_y.ygap_max) {
		live_y.ygap_max = gap_cycles;
		live_y.ygap_state = (uint8_t)live_phy.state;
	}
	if (gap_cycles > LIVE_YGAP_LONG) {
		live_y.ygap_long++;
		if (live_y.ygap_excess < UINT32_MAX - gap_cycles) {
			live_y.ygap_excess += gap_cycles - LIVE_YGAP_LONG;
		}
	}
}

/*
 * The front end on the other CPU: the ring loop's idle polls (CPU 1) read the stage, condition the
 * samples (DC, gain, NCO, IQ inversion, 20 to 25 cycles a sample) into live_fe, and this thread
 * (CPU 0) resamples from there. The reader of the stage belongs to the idle job from live_fe_arm()
 * on. A hole in the stream stops the job (paused) until this thread has noted it and reset the
 * receiver (a new epoch of live_fe).
 */
/* --dec 2 needs the band plus max(50 kHz, |offset prior| + 25 kHz) within the halfband's passband (lora_phy_cfg.fe_decim) */
#define LIVE_DEC_OK(bw, fs, cfo) (0.5 * (bw) + fmax(50e3, fabs(cfo) + 25e3) <= 0.215625 * (fs) * (1.0 + 1e-9))
#define LIVE_FE_BLOCK 128U  /* a call of the job: about 3000 cycles at 2 MS/s */
static struct lora_fe_ring live_fe;
static struct {
	struct esp_sdr_stage_reader rd;
	volatile bool armed, paused;
	volatile uint32_t busy; /* the job is inside its body (disarm waits for 0) */
	volatile uint32_t gaps, lost, calls, full;
	uint32_t epoch;
	uint64_t expect;
	bool first;
	/* CPU 1 only (its ccount): the run of full returns, the last produce, and at each of the first 4 laps */
	bool in_full;
	uint32_t full_t0, prod_t;
	uint16_t gap_full_cyc[4], gap_since_prod[4]; /* units of 16 cycles, saturating */
	uint8_t gap_full; /* bit per gap */
} lfe;

static inline uint16_t live_c16(uint32_t cycles)
{
	return (uint16_t)MIN(cycles >> 4, 0xffffU);
}

static __noinline void live_fe_lap_note(void)
{
	const uint32_t gap_index = lfe.gaps;

	if (gap_index < ARRAY_SIZE(lfe.gap_full_cyc)) {
		const uint32_t now_cycles = esp_sdr_ccount();

		lfe.gap_full = (uint8_t)((lfe.gap_full & ~(1U << gap_index)) | (lfe.in_full ? 1U << gap_index : 0U));
		lfe.gap_full_cyc[gap_index] = lfe.in_full ? live_c16(now_cycles - lfe.full_t0) : 0U;
		lfe.gap_since_prod[gap_index] = live_c16(now_cycles - lfe.prod_t);
	}
}

/* CPU 0: a drain of the FE ring happens now (a yield or the main loop) */
static __noinline void live_drain_note(void)
{
	const uint32_t now_cycles = esp_sdr_ccount();

	if (live_y.drain_seen && now_cycles - live_y.drain_last > live_y.drain_max) {
		live_y.drain_max = now_cycles - live_y.drain_last;
		live_y.drain_state = (uint8_t)live_phy.state;
	}
	live_y.drain_last = now_cycles;
	live_y.drain_seen = true;
}

ESP_SDR_CODE(PACED_SAMPLE, live_fe_body) static bool live_fe_body(void)
{
	const uint32_t *words;
	uint64_t index;
	uint32_t got, took;

	if (lfe.epoch != live_fe.epoch) {
		/* the receiver started over: from where the reader is, a stream without a hole */
		lfe.epoch = live_fe.epoch;
		lfe.paused = false;
		lfe.first = true;
	}
	if (lfe.paused) {
		return false;
	}
	got = esp_sdr_stage_peek(&lfe.rd, &words, &index, LIVE_FE_BLOCK);
	if (got >= 8U) {
		got &= ~7U; /* whole blocks of the vector kernel */
	}
	if (got == 0U) {
		return false;
	}
	if (!lfe.first && index != lfe.expect) {
		lfe.lost = (uint32_t)(index - lfe.expect);
		live_fe_lap_note();
		lfe.gaps++;
		lfe.paused = true;
		return false;
	}
	lfe.first = false;
	took = lora_phy_fe_produce(&live_phy, (const int16_t *)(const void *)words, got);
	if (took == 0U) {
		if (!lfe.in_full) {
			lfe.in_full = true;
			lfe.full_t0 = esp_sdr_ccount();
		}
		lfe.full++;
		return false;
	}
	lfe.in_full = false;
	lfe.prod_t = esp_sdr_ccount();
	lfe.calls++;
	lfe.expect = index + took;
	if (!esp_sdr_stage_advance(&lfe.rd, took)) {
		lfe.lost = 0U;
		live_fe_lap_note();
		lfe.gaps++;
		lfe.paused = true;
	}
	return true;
}

ESP_SDR_CODE(PACED_SAMPLE, live_fe_idle) static bool live_fe_idle(void *user)
{
	bool did = false;

	ARG_UNUSED(user);
	lfe.busy = 1U;
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	if (lfe.armed) {
		did = live_fe_body();
	}
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	lfe.busy = 0U;
	return did;
}

static void live_fe_arm(const struct esp_sdr_stage_reader *reader)
{
	lfe.rd = *reader;
	lfe.first = true;
	lfe.expect = 0;
	lfe.paused = false;
	lfe.gaps = lfe.lost = lfe.calls = lfe.full = 0;
	lfe.in_full = false;
	lfe.prod_t = esp_sdr_ccount();
	lfe.gap_full = 0;
	memset(lfe.gap_full_cyc, 0, sizeof(lfe.gap_full_cyc));
	memset(lfe.gap_since_prod, 0, sizeof(lfe.gap_since_prod));
	lora_phy_fe_attach(&live_phy, &live_fe, live.pl.fe_bi, live.pl.fe_bq, live.pl.fe_cap);
	lfe.epoch = live_fe.epoch;
	lfe.armed = true;
	esp_sdr_ring_set_idle(live_fe_idle, NULL);
}

static void live_fe_disarm(void)
{
	esp_sdr_ring_set_idle(NULL, NULL);
	lfe.armed = false;
	/* Dekker pair with live_fe_idle() (busy = 1; fence; load armed): after this fence either the job
	 * sees armed == false, or this side sees its busy == 1 and waits for the body to end. */
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	/* a call of the job in flight on the other CPU ends (the hook was cleared first, so none starts) */
	for (int64_t start_ms = k_uptime_get(); lfe.busy != 0U && k_uptime_get() - start_ms < 100;) {
		k_usleep(50);
	}
	lora_phy_fe_detach(&live_phy);
}

/* The same for the samples the front end on the other CPU has conditioned (live_fe). */
static int live_wait_fe(uint32_t min, uint32_t gaps_seen)
{
	int64_t start_ms = k_uptime_get();

	for (;;) {
		const uint32_t got = lora_phy_fe_avail(&live_phy);

		if (atomic_get(&live.stop) != 0) {
			return -ECANCELED;
		}
		if (k_sem_count_get(&ring_done) != 0U) {
			live.ring_ended = 1;
			return -ECANCELED;
		}
		if (got >= MAX(min, 1U)) {
			return (int)got;
		}
		if (lfe.paused && lfe.gaps != gaps_seen) {
			return (int)got; /* an unhandled hole: what there is, then the loop handles it */
		}
		if (k_uptime_get() - start_ms > 500) {
			return got != 0U ? (int)got : -ETIMEDOUT;
		}
		k_usleep(100);
	}
}

/*
 * Diagnostic event trace (slora trace): the PHY's lora_phy_cfg.trace events and the front end gaps, in a ring in
 * PSRAM. Positions are the PHY's own, chip rate samples (lora_phy.n_out for a gap). One writer (the PHY thread).
 */
#define TRACE_N      512U
#define TRACE_EV_GAP 16U

struct trace_rec {
	uint32_t pos_lo;
	int32_t a, b;
	uint16_t pos_hi; /* pos bits 32..47 */
	uint8_t ev, pad;
};
BUILD_ASSERT(sizeof(struct trace_rec) == 16, "trace record size");

/* All in PSRAM (the internal RAM has no room): the control words and the ring in one region */
struct trace_buf {
	volatile uint32_t wr; /* records written since the last clear */
	volatile uint32_t on;
	struct trace_rec rec[TRACE_N];
};
ESP_SDR_BUF_DEFINE(BULK, struct trace_buf, trace_buf, [1], 8, NONE);
#define trace_ring (trace_buf[0].rec)
#define trace_wr   (trace_buf[0].wr)
#define trace_on   (trace_buf[0].on)

static void live_trace(void *ctx, uint8_t event, int64_t pos, int32_t value_a, int32_t value_b)
{
	struct trace_rec *record;

	ARG_UNUSED(ctx);
	if (!trace_on) {
		return;
	}
	record = &trace_ring[trace_wr % TRACE_N];
	record->pos_lo = (uint32_t)pos;
	record->pos_hi = (uint16_t)((uint64_t)pos >> 32);
	record->ev = event;
	record->a = value_a;
	record->b = value_b;
	__asm__ volatile("" ::: "memory"); /* the record before the count */
	trace_wr = trace_wr + 1U;
}

static void live_gap_note(uint32_t lost)
{
	/* pos: the PHY's chip sample count (what the PHY events use); gap_at below counts input samples */
	live_trace(NULL, TRACE_EV_GAP, (int64_t)live_phy.n_out, (int32_t)lost, (int32_t)live.samples);
	if (live.gaps < 4U) {
		live.gap_at[live.gaps] = (uint32_t)live.samples;
		live.gap_state[live.gaps] = (uint32_t)live_phy.state;
		live.gap_lost[live.gaps] = lost;
	}
	live.gaps++;
	live.lost += lost;
}

static inline void live_yield_body(void *ctx);

ESP_SDR_CODE(PACED_SAMPLE, live_yield) static void live_yield(void *ctx)
{
	live_ygap_note(esp_sdr_ccount());
	live_yield_body(ctx);
	live_y.ylast = esp_sdr_ccount(); /* the yield's own ingest is not counted */
}

static inline void live_yield_body(void *ctx)
{
	const uint32_t *words;
	uint64_t index;
	uint32_t ingest_cycles, got;

	ARG_UNUSED(ctx);
	live_y.calls++;
	if (live.fe1) {
		if (lora_phy_fe_avail(&live_phy) < LIVE_FE_CHUNK) {
			live_y.skip_avail++;
			return;
		}
		if (lora_phy_slack(&live_phy) < live_y.slack_min) {
			live_y.skip_slack++;
			return;
		}
		live_drain_note();
		ingest_cycles = esp_sdr_ccount();
		got = (uint32_t)lora_phy_pump_ingest(&live_phy, LIVE_FE_CHUNK);
		ingest_cycles = esp_sdr_ccount() - ingest_cycles;
		live.ing_cyc += ingest_cycles;
		live_y.cyc += ingest_cycles;
		live.ings++;
		live.samples += got * (live.cfg.fe_decim == 2U ? 2U : 1U);
		return;
	}
	if (live_y.bad || (esp_sdr_stage_written() - live_y.rd->pos) < LIVE_BLOCK ||
	    lora_phy_slack(&live_phy) < live_y.slack_min) {
		return;
	}
	got = esp_sdr_stage_peek(live_y.rd, &words, &index, LIVE_BLOCK);
	if (got == 0U || index != *live_y.expect) {
		return; /* a hole: the main loop sees it */
	}
	ingest_cycles = esp_sdr_ccount();
	lora_phy_ingest(&live_phy, (const int16_t *)(const void *)words, got);
	ingest_cycles = esp_sdr_ccount() - ingest_cycles;
	live.ing_cyc += ingest_cycles;
	live_y.cyc += ingest_cycles;
	live.ings++;
	*live_y.expect = index + got;
	live.samples += got;
	if (!esp_sdr_stage_advance(live_y.rd, got)) {
		live_y.bad = true;
	}
}

/* The state of the receive loop that its steps share. */
struct live_loop {
	struct esp_sdr_stage_reader reader;
	uint64_t expect;
	uint32_t gaps_seen, loop_start_cycles;
	/* A block, the backlog that still gets windows first, and the ring slack a window needs. */
	uint32_t block_samples, work_below_samples, ring_per_input;
	int32_t slack_min;
	bool first, more, offload, defer;
};

static void live_reset_counters(void)
{
	memset(&live.base, 0, sizeof(live.base));
	live.frames = live.ok = live.crc_fail = live.seq = live.q_drop = 0;
	live.gaps = live.lost = live.lapped = live.ring_ended = 0;
	live.cycles = live.samples = 0;
	live.feed_max = live.feed_max_at = live.feeds_long = 0;
	live.work_max = live.work_max_state = live.ing_max = live.slow_n = 0;
	memset(live.st_max, 0, sizeof(live.st_max));
	memset(live.st_n, 0, sizeof(live.st_n));
	memset(live.st_sum, 0, sizeof(live.st_sum));
	live.work_cyc = live.ing_cyc = 0;
	live.works = live.ings = 0;
	live.stalls = 0;
	memset(live.gap_at, 0, sizeof(live.gap_at));
	memset(live.gap_state, 0, sizeof(live.gap_state));
	memset(live.gap_lost, 0, sizeof(live.gap_lost));
	live.cfo_hz = live.snr_x10 = 0;
	live.err = 0;
	k_msgq_purge(&live_q);
}

static void live_start_ring(struct live_loop *loop)
{
	esp_sdr_stage_init(live.half);
	esp_sdr_stage_reader_init(&loop->reader);
	atomic_set(&stop_req, 0);
	k_sem_reset(&ring_done);
	k_sem_give(&ring_go);
}

/* Measures the noise floor, then brings the PHY up with the gain and noise level from it. */
static int live_start_phy(struct live_loop *loop)
{
	double rms = 0.0;
	int ret = live_measure(&loop->reader, live.cfg.fs_hz, &rms);

	if (ret != 0) {
		return ret;
	}
	live.rms_x10 = (uint32_t)lround(rms * 10.0);
	if (live.auto_gain) {
		live.cfg.gain_q8 = live_auto_gain(rms);
	}
	live.cfg.noise_rms = rms;
	return lora_phy_init_regions(&live_phy, &live.cfg, live.pl.base, live.pl.size,
				     live_frame_cb, NULL);
}

/* Starts the front end job and the yield hook, and tells start() that the receiver runs. */
static void live_go_running(struct live_loop *loop)
{
	lora_phy_prof_reset();
	if (loop->offload) {
		live_fe_arm(&loop->reader);
	}
	live.state = LIVE_RUNNING;
	live_y.rd = &loop->reader;
	live_y.expect = &loop->expect;
	live_y.calls = live_y.cyc = 0;
	live_y.skip_slack = live_y.skip_avail = 0;
	live_y.drain_max = live_y.drain_state = 0;
	live_y.drain_seen = false;
	live_y.ygap_max = live_y.ygap_state = live_y.ygap_long = live_y.ygap_excess = 0;
	live_y.bad = false;
	live_y.slack_min = 0;
	if (live.cfg.sf >= 9U) {
		lora_phy_set_yield(&live_phy, live_yield, NULL);
	}
	k_sem_give(&live_ready);
}

/*
 * The stage holds only 8 ms at 2 MS/s, the start of a frame needs about 25 windows in a row
 * (SF9: 13 ms). So the samples come first: whatever the stage holds goes into the chip ring
 * (lora_phy_ingest(), the front end only), and a window is evaluated only while the stage is
 * empty (lora_phy_work()). The backlog waits in the chip ring, which holds 24 to 48 symbols (LIVE_HIST_SYMS).
 */
static void live_loop_params(struct live_loop *loop)
{
	const uint32_t rate_hz = live.cfg.fs_hz;
	const uint32_t decimation = live.cfg.fe_decim == 2U ? 2U : 1U;
	/* A block and the backlog that still gets windows first are a few symbols, so that what waits
	 * in the chip ring (hist_syms of them) stays small at the small SF. */
	const uint32_t symbol_samples =
		(uint32_t)((uint64_t)rate_hz << live.cfg.sf) / (uint32_t)live.cfg.bw_hz;

	/* the ring of the front end on CPU 1 holds decimated samples: decimation of them are an input
	 * sample's worth */
	loop->ring_per_input = loop->offload ? decimation : 1U;
	/* Up to SF8 the burst of a frame start fits the stage (8 ms): windows run as the samples come. */
	loop->defer = live.cfg.sf >= 9U;
	/* the front end's ring holds LIVE_FE_RING at least: a block of half of it at most */
	loop->block_samples = CLAMP(4U * symbol_samples / loop->ring_per_input, 128U,
				    loop->offload ? LIVE_FE_CHUNK : LIVE_BLOCK);
	loop->work_below_samples = MIN(6U * symbol_samples, LIVE_WORK_BELOW);
	/* A block and a window's worth of chips must still fit the ring before the next evaluation. */
	loop->slack_min = (int32_t)((uint64_t)loop->block_samples * loop->ring_per_input *
				    (uint64_t)live.cfg.bw_hz / rate_hz) +
			  (int32_t)(2U << live.cfg.sf);
	live_y.slack_min = (int32_t)((uint64_t)LIVE_BLOCK * (uint64_t)live.cfg.bw_hz / rate_hz) +
			   (int32_t)(2U << live.cfg.sf);
}

/* Wall time between two turns of the loop above 2 ms: something else had the CPU. */
static void live_note_stall(struct live_loop *loop)
{
	const uint32_t now_cycles = esp_sdr_ccount();

	if (now_cycles - loop->loop_start_cycles > 480000U) {
		if (live.stalls < ARRAY_SIZE(live.stall_at)) {
			live.stall_at[live.stalls] = k_uptime_get_32();
			live.stall_cyc[live.stalls] = now_cycles - loop->loop_start_cycles;
		}
		live.stalls++;
	}
	loop->loop_start_cycles = now_cycles;
}

/* After a hole or a bad block: no window spans it, so the PHY starts its stream over. */
static void live_resync(struct live_loop *loop)
{
	live_stream_restart();
	loop->more = false;
	k_msleep(1);
}

/*
 * What the next step has to work with: @p got samples (of the stage, or of the front end's ring)
 * and the @p backlog_samples behind them. False after a hole of the front end was handled.
 */
static bool live_fetch_input(struct live_loop *loop, int *got, uint32_t *backlog_samples,
			     const uint32_t **words, uint64_t *index)
{
	if (!loop->offload) {
		*got = (int)esp_sdr_stage_peek(&loop->reader, words, index, loop->block_samples);
		*backlog_samples = (uint32_t)(esp_sdr_stage_written() - loop->reader.pos);
		return true;
	}
	if (lfe.gaps != loop->gaps_seen && lora_phy_fe_avail(&live_phy) == 0U) {
		/* the producer stopped at a hole and what it made before is used up */
		loop->gaps_seen = lfe.gaps;
		live_gap_note(lfe.lost);
		live_resync(loop);
		return false;
	}
	*got = (int)MIN(lora_phy_fe_avail(&live_phy), loop->block_samples);
	*backlog_samples = (uint32_t)(esp_sdr_stage_written() - lfe.rd.pos) +
			   (uint32_t)*got * loop->ring_per_input;
	return true;
}

/* The per state cycle statistics of a lora_phy_work() call, for the bench build. */
static void live_work_account(uint32_t duration_cycles, int state_before, uint32_t windows_before)
{
	const uint32_t own_cycles = duration_cycles - live_y.cyc;
	const int state_slot = state_before & 7;

	live.work_cyc += own_cycles; /* the yields counted theirs as ingest */
	live.works++;
	if (IS_ENABLED(CONFIG_APP_LORA_BENCH) && duration_cycles > 1000000U) {
		live.slow_n++;
		live.slow_st0 = (uint32_t)state_before;
		live.slow_st1 = (uint32_t)live_phy.state;
		live.slow_win = live_phy.wcount - windows_before;
		live.slow_cyc = duration_cycles;
		live.slow_y = live_y.cyc;
	}
	if (IS_ENABLED(CONFIG_APP_LORA_BENCH) && own_cycles > live.st_max[state_slot]) {
		live.st_max[state_slot] = own_cycles;
	}
	if (IS_ENABLED(CONFIG_APP_LORA_BENCH)) {
		live.st_sum[state_slot] += own_cycles;
		live.st_n[state_slot]++;
	}
	if (duration_cycles > live.work_max) {
		live.work_max = duration_cycles;
		live.work_max_state = (uint32_t)state_before;
	}
	live.cycles += duration_cycles;
	live_feed_note(duration_cycles);
}

/* Windows while the stage holds less than a part of it. */
static void live_work_step(struct live_loop *loop)
{
	const uint32_t start_cycles = esp_sdr_ccount();
	const int state_before = live_phy.state;
	const uint32_t windows_before = live_phy.wcount;

	live_y.cyc = 0;
	live_y.ylast = esp_sdr_ccount();
	loop->more = lora_phy_work(&live_phy);
	live_ygap_note(esp_sdr_ccount());
	live_work_account((uint32_t)(esp_sdr_ccount() - start_cycles), state_before, windows_before);
	if (live_y.bad) {
		/* the sink wrote over what a yield ingested */
		live_y.bad = false;
		live_gap_note(0U);
		live.lapped = loop->reader.lapped;
		live_resync(loop);
	}
}

/*
 * A feed call costs about 2500 cycles of set-up: whole blocks only (the stage's 100 us polls
 * would hand over about 140 samples at 2 MS/s). The deferred mode drains whatever it finds.
 */
static int live_wait_input(struct live_loop *loop, int got, const uint32_t **words,
			   uint64_t *index)
{
	const uint32_t block = loop->block_samples;
	const uint32_t wanted = loop->defer ? 1U : block;

	if (got != 0 && (loop->defer || (uint32_t)got >= block)) {
		return got;
	}
	if (!loop->offload) {
		return live_wait_min(&loop->reader, words, index, block, wanted);
	}
	got = live_wait_fe(wanted, loop->gaps_seen);
	return got > 0 ? (int)MIN((uint32_t)got, block) : got;
}

/* Hands @p got samples to the PHY, in the mode the SF and the front end call for. */
static void live_ingest_step(struct live_loop *loop, const uint32_t *words, int got)
{
	const int16_t *samples = (const int16_t *)(const void *)words;
	const uint32_t start_cycles = esp_sdr_ccount();
	uint32_t duration_cycles;

	if (loop->defer && loop->offload) {
		live_drain_note();
		got = (int)lora_phy_pump_ingest(&live_phy, (size_t)got);
	} else if (loop->defer) {
		lora_phy_ingest(&live_phy, samples, (size_t)got);
	} else if (loop->offload) {
		live_drain_note();
		got = (int)lora_phy_pump(&live_phy, (size_t)got);
	} else {
		lora_phy_feed(&live_phy, samples, (size_t)got);
	}
	loop->more = loop->defer ? true : loop->more;
	duration_cycles = (uint32_t)(esp_sdr_ccount() - start_cycles);
	live.ing_cyc += duration_cycles;
	live.ings++;
	if (duration_cycles > live.ing_max) {
		live.ing_max = duration_cycles;
	}
	live.cycles += duration_cycles;
	live_feed_note(duration_cycles);
	live.samples += (uint32_t)got * loop->ring_per_input;
	live.lapped = loop->offload ? lfe.rd.lapped : loop->reader.lapped;
	if (!loop->offload && !esp_sdr_stage_advance(&loop->reader, (uint32_t)got)) {
		/* The sink wrote over what was fed: the last block was not clean. */
		live_gap_note(0U);
		live_resync(loop);
	}
	k_yield();
}

static void live_receive_loop(struct live_loop *loop)
{
	live_loop_params(loop);
	loop->loop_start_cycles = esp_sdr_ccount();
	while (atomic_get(&live.stop) == 0) {
		const uint32_t *words = NULL;
		uint64_t index = 0;
		uint32_t backlog_samples;
		int got;

		live_note_stall(loop);
		if (!live_fetch_input(loop, &got, &backlog_samples, &words, &index)) {
			continue;
		}
		/* Windows while the stage holds less than a part of it, else samples first. */
		if (loop->more && (got == 0 || backlog_samples < loop->work_below_samples ||
				   lora_phy_slack(&live_phy) < loop->slack_min)) {
			live_work_step(loop);
			continue;
		}
		got = live_wait_input(loop, got, &words, &index);
		if (got < 0) {
			live.err = got == -ECANCELED ? 0 : got;
			break;
		}
		if (loop->offload && got == 0) {
			continue; /* a hole: the top of the loop handles it */
		}
		if (!loop->offload && !loop->first && index != loop->expect) {
			/* A hole in the stream (the stage lapped, a ring restart): no window spans it. */
			live_gap_note((uint32_t)(index - loop->expect));
			live_resync(loop);
		}
		loop->first = false;
		loop->expect = index + (uint32_t)got;
		live_ingest_step(loop, words, got);
	}
}

static void live_run(void)
{
	struct live_loop loop = {.first = true, .offload = live.fe1};

	live_reset_counters();
	live_start_ring(&loop);
	live.err = live_start_phy(&loop);
	if (live.err == 0) {
		live_go_running(&loop);
		live_receive_loop(&loop);
	}
	if (loop.offload) {
		live_fe_disarm();
	}
	ring_stop_wait();
	if (live.err != 0) {
		/* start() is waiting for the ready flag. */
		k_sem_give(&live_ready);
	}
	live.state = LIVE_IDLE;
}

static void live_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		k_sem_take(&live_go, K_FOREVER);
		live_run();
		k_sem_give(&live_done);
	}
}

static void fmt_x10(char *out, size_t out_size, int32_t value_x10)
{
	snprintk(out, out_size, "%s%d.%d", value_x10 < 0 ? "-" : "", abs(value_x10) / 10, abs(value_x10) % 10);
}

static void live_stats_get(uint64_t *cyc, uint64_t *smp)
{
	do {
		*cyc = live.cycles;
		*smp = live.samples;
	} while (*cyc != live.cycles || *smp != live.samples);
}

static void stats_print_config(const struct shell *sh)
{
	shell_print(sh, "stats: running=%u sf=%u bw_hz=%u fs=%u dec=%u gain_q8=%u mem=%u+%u in=%s fe=%u cfo_prior=%d",
		    live.state == LIVE_RUNNING, live.cfg.sf, U(live.cfg.bw_hz), U(live.cfg.fs_hz),
		    live.cfg.fe_decim == 2U ? 2U : 0U, live.cfg.gain_q8, U(live.pl.hot_b),
		    U(live.pl.ring_b), live.pl.where, U(live.pl.fe_cap),
		    (int)live.cfg.cfo_prior_hz);
}

static void stats_print_counts(const struct shell *sh)
{
	const struct lora_phy_stats *phy_stats = lora_phy_stats(&live_phy);

	shell_print(sh, "stats: frames=%u ok=%u crc_fail=%u detections=%u bad_header=%u bad_sync=%u too_long=%u "
			"overrun=%u q_drop=%u overrun_state=%u overrun_short=%u",
		    U(live.frames), U(live.ok), U(live.crc_fail), U(live.base.detections + phy_stats->detections),
		    U(live.base.bad_header + phy_stats->bad_header),
		    U(live.base.bad_sync + phy_stats->bad_sync), U(live.base.too_long + phy_stats->too_long),
		    U(live.base.overrun + phy_stats->overrun), U(live.q_drop),
		    U(phy_stats->overrun != 0U ? phy_stats->overrun_state : live.base.overrun_state),
		    U(phy_stats->overrun != 0U ? phy_stats->overrun_short : live.base.overrun_short));
	shell_print(sh, "stats: gaps=%u lost=%u lapped=%u ring_runs=%u ring_abandoned=%u "
			"ring_lost_pairs=%u ring_late_max=%u ring_ended=%u err=%d ring_stalls=%u "
			"ring_irq_windows=%u ring_irq_lines=0x%x",
		    U(live.gaps), U(live.lost), U(live.lapped), U(ring_tot.runs),
		    U(ring_tot.abandoned), U(ring_tot.lost_pairs), U(ring_tot.late_max),
		    U(live.ring_ended), live.err, U(ring_tot.stalls), U(ring_tot.irq_windows),
		    U(ring_tot.irq_lines));
}

static void stats_print_stalls_and_gaps(const struct shell *sh)
{
	for (unsigned i = 0; i < ARRAY_SIZE(live.stall_at) && i < live.stalls; i++) {
		shell_print(sh, "stats: stall%u uptime_ms=%u cycles=%u", i, U(live.stall_at[i]),
			    U(live.stall_cyc[i]));
	}
	for (unsigned i = 0; i < 4U && i < live.gaps; i++) {
		shell_print(sh, "stats: gap%u at=%u state=%u lost=%u full=%u full_cyc=%u since_prod=%u", i,
			    U(live.gap_at[i]), U(live.gap_state[i]), U(live.gap_lost[i]), U((lfe.gap_full >> i) & 1U),
			    U((uint32_t)lfe.gap_full_cyc[i] << 4), U((uint32_t)lfe.gap_since_prod[i] << 4));
	}
}

/* What cmd_stats reads once, before its first line, so that all lines come from one instant. */
struct stats_snapshot {
	uint64_t cycles, samples;
	char rms_text[16], snr_text[16];
};

static void stats_print_timing(const struct shell *sh, const struct stats_snapshot *snapshot)
{
	const uint64_t cycles = snapshot->cycles, samples = snapshot->samples;
	uint32_t cycles_per_sample_x100 = 0, realtime_x10 = 0;

	if (samples != 0U) {
		cycles_per_sample_x100 = (uint32_t)(cycles * 100U / samples);
		/* Real time: cycles per sample times samples per second over the CPU's cycles. */
		realtime_x10 = (uint32_t)(cycles * live.cfg.fs_hz * 1000U /
					  (samples * sys_clock_hw_cycles_per_sec()));
	}
	shell_print(sh, "stats: drain_max=%u drain_state=%u yskip_slack=%u yskip_avail=%u "
			"ygap_max=%u ygap_state=%u ygap_long=%u ygap_excess=%u",
		    U(live_y.drain_max), U(live_y.drain_state), U(live_y.skip_slack), U(live_y.skip_avail),
		    U(live_y.ygap_max), U(live_y.ygap_state), U(live_y.ygap_long), U(live_y.ygap_excess));
	shell_print(sh, "stats: cfo=%d snr=%s rms_in=%s samples=%u cyc_per_sample_x100=%u "
			"rt_pct_x10=%u feed_max=%u at=%u long=%u work_max=%u work_state=%u ing_max=%u works=%u work_cyc=%u ings=%u ing_cyc=%u yields=%u",
		    U(live.cfo_hz), snapshot->snr_text, snapshot->rms_text, U((uint32_t)samples), U(cycles_per_sample_x100),
		    U(realtime_x10),
		    U(live.feed_max), U(live.feed_max_at), U(live.feeds_long), U(live.work_max),
		    U(live.work_max_state), U(live.ing_max), U(live.works),
		    U((uint32_t)(live.work_cyc >> 8)), U(live.ings), U((uint32_t)(live.ing_cyc >> 8)), U(live_y.calls));
	shell_print(sh, "stats: fe=%s fe_calls=%u fe_full=%u fe_gaps=%u cpu1_job_pct_x10=%u cpu1_idle_pct_x10=%u",
		    live.fe1 ? "cpu1" : "cpu0", U(lfe.calls), U(lfe.full), U(lfe.gaps),
		    U((uint32_t)(ring_tot.elapsed_us ? ring_tot.idle_job_cycles * 1000U / (ring_tot.elapsed_us * 240U) : 0U)),
		    U((uint32_t)(ring_tot.elapsed_us ? ring_tot.idle_cycles * 1000U / (ring_tot.elapsed_us * 240U) : 0U)));
}

#if IS_ENABLED(CONFIG_APP_LORA_BENCH)
static void stats_print_profile(const struct shell *sh)
{
	/* the profile of the live run, wall cycles by part (a preempted part counts its wait) */
	const struct lora_phy_prof prof = lora_phy_prof;
	uint32_t windows_total = 0;

	for (unsigned i = 0; i < 7; i++) {
		windows_total += prof.windows[i];
	}
	shell_print(sh, "stats: slow_work n=%u last st %u>%u windows=%u cyc=%u yield_cyc=%u", U(live.slow_n),
		    U(live.slow_st0), U(live.slow_st1), U(live.slow_win), U(live.slow_cyc), U(live.slow_y));
	shell_print(sh, "stats: work_kcyc_by_state %u %u %u %u %u %u %u %u (calls %u %u %u %u %u %u %u %u)",
		    U((uint32_t)(live.st_sum[0] >> 10)), U((uint32_t)(live.st_sum[1] >> 10)),
		    U((uint32_t)(live.st_sum[2] >> 10)), U((uint32_t)(live.st_sum[3] >> 10)),
		    U((uint32_t)(live.st_sum[4] >> 10)), U((uint32_t)(live.st_sum[5] >> 10)),
		    U((uint32_t)(live.st_sum[6] >> 10)), U((uint32_t)(live.st_sum[7] >> 10)),
		    U(live.st_n[0]), U(live.st_n[1]), U(live.st_n[2]), U(live.st_n[3]), U(live.st_n[4]),
		    U(live.st_n[5]), U(live.st_n[6]), U(live.st_n[7]));
	shell_print(sh, "stats: work_max_noyield_by_state %u %u %u %u %u %u %u %u", U(live.st_max[0]),
		    U(live.st_max[1]), U(live.st_max[2]), U(live.st_max[3]), U(live.st_max[4]),
		    U(live.st_max[5]), U(live.st_max[6]), U(live.st_max[7]));
	shell_print(sh, "stats: prof_kcyc front=%u fe=%u rs=%u win=%u fft=%u peak=%u rest=%u windows=%u "
			"detect=%u sfd=%u fin=%u cell=%u ref=%u pay=%u",
		    U((uint32_t)(prof.cycles[LORA_PROF_FRONT] >> 10)), U((uint32_t)(prof.fe_cycles >> 10)),
		    U((uint32_t)(prof.rs_cycles >> 10)), U((uint32_t)(prof.cycles[LORA_PROF_WIN] >> 10)),
		    U((uint32_t)(prof.cycles[LORA_PROF_FFT] >> 10)),
		    U((uint32_t)(prof.cycles[LORA_PROF_PEAK] >> 10)),
		    U((uint32_t)(prof.cycles[LORA_PROF_REST] >> 10)), U(windows_total), U(prof.windows[0]),
		    U(prof.windows[1]), U(prof.windows[2]), U(prof.windows[3]), U(prof.windows[4]),
		    U(prof.windows[5]));
}
#endif

#if defined(CONFIG_THREAD_STACK_INFO)
static void stats_print_stack(const struct shell *sh)
{
	size_t unused;

	if (k_thread_stack_space_get(&live_thread, &unused) == 0) {
		shell_print(sh, "stats: phy_stack_size=%u phy_stack_used_max=%u",
			    U(K_KERNEL_STACK_SIZEOF(live_stack)),
			    U(K_KERNEL_STACK_SIZEOF(live_stack) - unused));
	}
}
#endif

static int cmd_stats(const struct shell *sh, size_t argc, char **argv)
{
	struct stats_snapshot snapshot;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (live.cfg.sf == 0U) {
		shell_error(sh, "no receiver run yet: slora rx start");
		return -ENODATA;
	}
	live_stats_get(&snapshot.cycles, &snapshot.samples);
	fmt_x10(snapshot.rms_text, sizeof(snapshot.rms_text), (int32_t)live.rms_x10);
	fmt_x10(snapshot.snr_text, sizeof(snapshot.snr_text), live.snr_x10);
	stats_print_config(sh);
	stats_print_counts(sh);
	stats_print_stalls_and_gaps(sh);
	stats_print_timing(sh, &snapshot);
#if IS_ENABLED(CONFIG_APP_LORA_BENCH)
	stats_print_profile(sh);
#endif
#if defined(CONFIG_THREAD_STACK_INFO)
	stats_print_stack(sh);
#endif
	return 0;
}

static void trace_print(const struct shell *sh, uint32_t i, const struct trace_rec *rec)
{
	static const char *const event_names[] = {"?", "DET", "SFD_FAIL", "HDR_BAD", "TOO_LONG", "DELIVER",
					 "DECODE_FAIL", "BAD_SYNC", "LOST", "HDR_BAD2"};
	const long long pos = (long long)(((uint64_t)rec->pos_hi << 32) | rec->pos_lo);
	const uint32_t word_a = (uint32_t)rec->a, word_b = (uint32_t)rec->b;

	switch (rec->ev) {
	case LORA_PHY_EV_DET:
		shell_print(sh, "%u DET pos=%lld bin=%d.%02d run=%d", U(i), pos, rec->a / 16,
			    (rec->a % 16) * 100 / 16, rec->b);
		break;
	case LORA_PHY_EV_SFD_FAIL:
		shell_print(sh, "%u SFD_FAIL pos=%lld reason=%d(%s) n=%d", U(i), pos, rec->a,
			    rec->a == LORA_PHY_SFD_NO_DOWN ? "no_down" : "not_down", rec->b);
		break;
	case LORA_PHY_EV_HDR_BAD:
		shell_print(sh, "%u HDR_BAD pos=%lld syms=%u %u %u %u (+4 in the next)", U(i), pos,
			    U(word_a & 0xffffU), U(word_a >> 16), U(word_b & 0xffffU), U(word_b >> 16));
		break;
	case LORA_PHY_EV_HDR_BAD2:
		shell_print(sh, "%u HDR_BAD2 pos=%lld syms=%u %u %u %u", U(i), pos, U(word_a & 0xffffU),
			    U(word_a >> 16), U(word_b & 0xffffU), U(word_b >> 16));
		break;
	case LORA_PHY_EV_TOO_LONG:
		shell_print(sh, "%u TOO_LONG pos=%lld nsyms=%d len=%d", U(i), pos, rec->a, rec->b);
		break;
	case LORA_PHY_EV_BAD_SYNC:
		shell_print(sh, "%u BAD_SYNC pos=%lld bins=%d.%02d %d.%02d", U(i), pos, rec->a / 16,
			    (rec->a % 16) * 100 / 16, rec->b / 16, (rec->b % 16) * 100 / 16);
		break;
	case LORA_PHY_EV_DELIVER:
		shell_print(sh, "%u %s pos=%lld first=%04x sync=%u crc=%u len=%u", U(i),
			    event_names[rec->ev], pos, U(word_a & 0xffffU), U(word_b & 1U), U((word_b >> 1) & 1U), U(word_b >> 8));
		if (rec->a < 0) {
			shell_print(sh, "  (first bytes: none)");
		}
		break;
	case LORA_PHY_EV_DECODE_FAIL:
		shell_print(sh, "%u DECODE_FAIL pos=%lld nsyms=%d rc=%d", U(i), pos, rec->a, rec->b);
		break;
	case LORA_PHY_EV_LOST:
		shell_print(sh, "%u LOST pos=%lld state=%d short=%d", U(i), pos, rec->a, rec->b);
		break;
	case TRACE_EV_GAP:
		shell_print(sh, "%u GAP pos=%lld lost=%d at_in=%u", U(i), pos, rec->a, U(word_b));
		break;
	default:
		shell_print(sh, "%u ev%u pos=%lld a=%d b=%d", U(i), rec->ev, pos, rec->a, rec->b);
		break;
	}
}

/* slora trace [on|off|clear|<n>]: the last n records (default 32), oldest first */
static int cmd_trace(const struct shell *sh, size_t argc, char **argv)
{
	long count = 32;
	uint32_t written = trace_wr, first;

	if (argc > 1 && strcmp(argv[1], "on") == 0) {
		trace_on = 1U;
		shell_print(sh, "trace on");
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "off") == 0) {
		trace_on = 0U;
		shell_print(sh, "trace off (%u records)", U(written));
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "clear") == 0) {
		trace_wr = 0U;
		shell_print(sh, "trace cleared");
		return 0;
	}
	if (argc > 1 && app_shell_long(sh, argv[1], 1, TRACE_N, &count) != 0) {
		return -EINVAL;
	}
	count = MIN((long)count, (long)MIN(written, TRACE_N));
	first = written - (uint32_t)count;
	shell_print(sh, "trace %s: %u written, showing %ld (pos in PHY chip samples)",
		    trace_on ? "on" : "off", U(written), count);
	for (uint32_t i = first; i != written; i++) {
		trace_print(sh, i, &trace_ring[i % TRACE_N]);
	}
	return 0;
}

static int cmd_frames(const struct shell *sh, size_t argc, char **argv)
{
	static char hex[2U * PAYLOAD_MAX + 1U];
	struct live_frame frame;
	long max = LIVE_FRAMES;
	unsigned int printed = 0;

	if (argc > 1 && app_shell_long(sh, argv[1], 1, LIVE_FRAMES, &max) != 0) {
		return -EINVAL;
	}
	while (printed < (unsigned int)max && k_msgq_get(&live_q, &frame, K_NO_WAIT) == 0) {
		char snr_s[16];

		fmt_x10(snr_s, sizeof(snr_s), frame.snr_x10);
		(void)bin2hex(frame.payload, frame.len, hex, sizeof(hex));
		shell_print(sh, "RX n=%u len=%u crc=%u sf=%u cr=%u cfo=%d snr=%s data=%s", U(frame.n),
			    frame.len, (frame.flags & LF_CRC_OK) != 0U, frame.sf, frame.cr, (int)frame.cfo_hz, snr_s,
			    hex);
		printed++;
	}
	shell_print(sh, "frames: printed=%u left=%u", printed, U(k_msgq_num_used_get(&live_q)));
	return 0;
}

static int cmd_rx_stop(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (k_sem_take(&live_done, K_NO_WAIT) == 0) {
		shell_print(sh, "rx: stopped (had ended: err=%d ring_ended=%u)", live.err,
			    U(live.ring_ended));
		return 0;
	}
	if (live.state == LIVE_IDLE) {
		shell_print(sh, "rx: not running");
		return 0;
	}
	atomic_set(&live.stop, 1);
	if (k_sem_take(&live_done, K_MSEC(3000)) != 0) {
		shell_error(sh, "rx: the receiver thread does not stop");
		return -ETIMEDOUT;
	}
	shell_print(sh, "rx: stopped");
	return 0;
}

int lora_app_rx_stop(const struct shell *sh)
{
	return cmd_rx_stop(sh, 0, NULL);
}

/* What `slora rx start` collects from its arguments before the receiver is configured. */
struct rx_options {
	struct lora_phy_cfg cfg;
	bool half, auto_gain, fe1;
	long dec; /* --dec: -1 the default (2 when the band allows it) */
};

static int rx_parse_bandwidth(const struct shell *sh, long bw_khz, struct lora_phy_cfg *cfg)
{
	switch (bw_khz) {
	case 203:
		cfg->bw_hz = 203125.0;
		return 0;
	case 406:
		cfg->bw_hz = 406250.0;
		return 0;
	case 812:
		cfg->bw_hz = 812500.0;
		return 0;
	case 1625:
		cfg->bw_hz = 1625000.0;
		return 0;
	default:
		shell_error(sh, "bad bandwidth: %ld (203, 406, 812 or 1625 kHz)", bw_khz);
		return -EINVAL;
	}
}

static int rx_option_fs(const struct shell *sh, const char *value, struct rx_options *opts)
{
	if (strcmp(value, "2") == 0) {
		opts->half = true;
	} else if (strcmp(value, "4") == 0) {
		opts->half = false;
	} else {
		shell_error(sh, "--fs: 2 or 4 (MS/s)");
		return -EINVAL;
	}
	return 0;
}

static int rx_option_gain(const struct shell *sh, const char *value, struct rx_options *opts)
{
	long gain_q8;

	if (strcmp(value, "auto") == 0) {
		opts->auto_gain = true;
	} else if (app_shell_long(sh, value, 1, 32767, &gain_q8) == 0) {
		opts->auto_gain = false;
		opts->cfg.gain_q8 = (uint16_t)gain_q8;
	} else {
		return -EINVAL;
	}
	return 0;
}

static int rx_option_fe(const struct shell *sh, const char *value, struct rx_options *opts)
{
	long enable;

	/* 1: the front end in the ring loop's idle polls on CPU 1, 0: in this thread */
	if (app_shell_long(sh, value, 0, 1, &enable) != 0) {
		return -EINVAL;
	}
	opts->fe1 = enable != 0;
	if (opts->fe1 && !IS_ENABLED(CONFIG_SMP)) {
		shell_warn(sh, "--fe 1 needs SMP: the front end stays in this thread");
		opts->fe1 = false;
	}
	return 0;
}

static int rx_option_dec(const struct shell *sh, const char *value, struct rx_options *opts)
{
	/* 2: the halfband decimator at the end of the front end, 0: none */
	if (strcmp(value, "0") != 0 && strcmp(value, "2") != 0) {
		shell_error(sh, "--dec: 0 or 2");
		return -EINVAL;
	}
	opts->dec = value[0] - '0';
	return 0;
}

static int rx_parse_option(const struct shell *sh, const char *name, const char *value,
			   struct rx_options *opts)
{
	long number;

	if (strcmp(name, "--fs") == 0) {
		return rx_option_fs(sh, value, opts);
	}
	if (strcmp(name, "--gain") == 0) {
		return rx_option_gain(sh, value, opts);
	}
	if (strcmp(name, "--cfo") == 0) {
		if (app_shell_long(sh, value, -2000000, 2000000, &number) != 0) {
			return -EINVAL;
		}
		opts->cfg.cfo_prior_hz = (double)number;
		return 0;
	}
	if (strcmp(name, "--sync") == 0) {
		if (app_shell_long(sh, value, 0, 255, &number) != 0) {
			return -EINVAL;
		}
		opts->cfg.sync_word = (uint8_t)number;
		return 0;
	}
	if (strcmp(name, "--fe") == 0) {
		return rx_option_fe(sh, value, opts);
	}
	if (strcmp(name, "--inv") == 0) {
		if (app_shell_long(sh, value, 0, 1, &number) != 0) {
			return -EINVAL;
		}
		opts->cfg.iq_inverted = number != 0;
		return 0;
	}
	if (strcmp(name, "--dec") == 0) {
		return rx_option_dec(sh, value, opts);
	}
	shell_error(sh, "unknown option: %s", name);
	return -EINVAL;
}

static int rx_parse_args(const struct shell *sh, size_t argc, char **argv, struct rx_options *opts)
{
	long spreading_factor, bw_khz, coding_rate;
	size_t arg_index = 3;
	int ret;

	if (argc < 3 || app_shell_long(sh, argv[1], 5, 12, &spreading_factor) != 0 ||
	    app_shell_long(sh, argv[2], 203, 1625, &bw_khz) != 0) {
		shell_error(sh, "usage: slora rx start <sf 5..12> <bw 203|406|812|1625> [cr] "
				"[--fs 2|4] [--gain q8|auto] [--cfo hz] [--sync 0x12] [--inv 0|1] [--fe 0|1] "
				"[--dec 0|2]");
		return -EINVAL;
	}
	ret = rx_parse_bandwidth(sh, bw_khz, &opts->cfg);
	if (ret != 0) {
		return ret;
	}
	opts->cfg.trace = live_trace;
	opts->cfg.sf = (uint8_t)spreading_factor;
	/* The windows of a frame start wait in the chip ring (lora_phy_ingest()). */
	opts->cfg.hist_syms = LIVE_HIST_SYMS(opts->cfg.sf);
	/* A coding rate argument is accepted and ignored: the explicit header carries it. */
	if (arg_index < argc && argv[arg_index][0] != '-') {
		if (app_shell_long(sh, argv[arg_index], 1, 4, &coding_rate) != 0) {
			return -EINVAL;
		}
		arg_index++;
	}
	for (; arg_index < argc; arg_index += 2) {
		if (arg_index + 1 >= argc) {
			shell_error(sh, "option %s needs a value", argv[arg_index]);
			return -EINVAL;
		}
		ret = rx_parse_option(sh, argv[arg_index], argv[arg_index + 1], opts);
		if (ret != 0) {
			return ret;
		}
	}
	return 0;
}

/* Hands the configuration to the receiver thread and waits until it runs or refuses. */
static int rx_launch(const struct shell *sh, const struct rx_options *opts,
		     const struct live_place *place)
{
	int ret = rx_up(sh);

	if (ret != 0) {
		return ret;
	}
	live.cfg = opts->cfg;
	live.pl = *place;
	live.half = opts->half;
	live.auto_gain = opts->auto_gain;
	live.fe1 = opts->fe1;
	live.rms_x10 = 0;
	atomic_set(&live.stop, 0);
	k_sem_reset(&live_done);
	k_sem_reset(&live_ready);
	live.state = LIVE_STARTING;
	k_sem_give(&live_go);
	if (k_sem_take(&live_ready, K_MSEC(3000)) != 0 || live.err != 0) {
		int err = live.err != 0 ? live.err : -ETIMEDOUT;

		shell_error(sh, "rx failed to start: %d (no samples, or the receiver refused)", err);
		atomic_set(&live.stop, 1);
		(void)k_sem_take(&live_done, K_MSEC(3000));
		return err;
	}
	return 0;
}

/* slora rx start <sf> <bw 203|406|812|1625> [cr] [--fs 2|4] [--gain q8|auto] [--cfo hz]
 *                [--sync 0x12] [--inv 0|1] [--fe 0|1] [--dec 0|2]
 */
static int cmd_rx_start(const struct shell *sh, size_t argc, char **argv)
{
	struct rx_options opts = {
		.cfg = {
			.fs_hz = RING_RATE_HZ,
			.sync_word = 0x12,
			.iq_inverted = true,
			.cfo_prior_hz = CONFIG_APP_LORA_CFO_HZ,
			.dc_shift = LIVE_DC_SHIFT,
			.ldro = LORA_LDRO_AUTO,
			.require_sync = true,
		},
		.auto_gain = true,
		.fe1 = IS_ENABLED(CONFIG_SMP),
		.dec = -1,
	};
	struct lora_phy_cfg *cfg = &opts.cfg;
	struct live_place place;
	size_t need_bytes;
	int ret;

	if (live_on() || k_sem_count_get(&live_done) != 0U) {
		shell_error(sh, "the receiver runs or has not been collected: slora rx stop");
		return -EBUSY;
	}
	if (lora_s3tx_busy()) {
		shell_error(sh, "the transmitter runs: wait for slora tx to end");
		return -EBUSY;
	}
	ret = rx_parse_args(sh, argc, argv, &opts);
	if (ret != 0) {
		return ret;
	}
	cfg->fs_hz = opts.half ? RING_RATE_HZ / 2U : RING_RATE_HZ;
	cfg->fe_decim = (uint8_t)(opts.dec >= 0 ? opts.dec
						 : (LIVE_DEC_OK(cfg->bw_hz, cfg->fs_hz, cfg->cfo_prior_hz) ? 2 : 0));
	if (!opts.fe1 && cfg->bw_hz >= 1625000.0) {
		/* measured: the front end alone is 10 to 22 cycles a sample, the resampler 20, the windows
		 * 10 to 40 more: 4 MS/s leave 60 */
		shell_warn(sh, "rx: BW 1625 kHz at %u MS/s needs both CPUs (--fe 1, SMP): with the front end on this CPU the "
			       "receiver is slower than real time (the stage laps and frames are lost); decoding stays correct",
			   U(cfg->fs_hz / 1000000U));
	}
	need_bytes = lora_phy_mem_size(cfg);
	if (need_bytes == 0U) {
		shell_error(sh, "configuration refused (fs %u must be at least the bandwidth; --dec 2 needs "
				"BW/2 + max(50 kHz, |cfo| + 25 kHz) <= 0.2156 fs, try a smaller --cfo or --dec 0)", U(cfg->fs_hz));
		return -EINVAL;
	}
	ret = live_place_mem(cfg, &place, opts.fe1);
	if (ret != 0) {
		shell_error(sh, "the receiver needs %u bytes, the PSRAM pool has %u", U(need_bytes),
			    U(sizeof(live_mem_ps)));
		return ret;
	}
	ret = rx_launch(sh, &opts, &place);
	if (ret != 0) {
		return ret;
	}
	if (strchr(place.where, 'p') != NULL) {
		shell_warn(sh, "rx: regions in PSRAM (in=%s): slower than all internal", place.where);
	}
	shell_print(sh, "rx: running sf=%u bw_hz=%u fs=%u gain_q8=%u auto=%u rms_in_x10=%u mem=%u+%u in=%s "
			"cfo=%d sync=0x%02x inv=%u fe=%s ring=%u dec=%u",
		    cfg->sf, U(cfg->bw_hz), U(cfg->fs_hz), live.cfg.gain_q8, opts.auto_gain, U(live.rms_x10),
		    U(place.hot_b), U(place.ring_b), place.where, (int)cfg->cfo_prior_hz, cfg->sync_word,
		    cfg->iq_inverted, opts.fe1 ? "cpu1" : "cpu0", U(place.fe_cap), cfg->fe_decim == 2U ? 2U : 0U);
	return 0;
}

#if IS_ENABLED(CONFIG_APP_LORA_BENCH)
/* ---- `slora bench`: the receiver on synthetic samples, cycles by part ---- */

#define BENCH_NOISE_RMS 12.0 /* the noise floor of the XIAO at radio gain 8, LSB per component */
#define BENCH_DC        150
#define BENCH_TAU       6.283185307179586
#define BENCH_SNR_DB    10.0
#define BENCH_PAYLOAD   8U
#define BENCH_NOISE_MS  100U
#define BENCH_BLOCK     LIVE_BLOCK

extern uint8_t __esp_sdr_bank_start[];
#define BENCH_BANK_SAMPLES 16384U /* the capture bank (SRAM bank 2): 64 KiB of int16 pairs */

static uint32_t bench_rng = 0x12345678U;
static uint32_t bench_ok, bench_frames;

static double bench_gauss(void)
{
	double sum = 0;

	/* the sum of 12 uniforms less 6: about normal, no libm */
	for (int i = 0; i < 12; i++) {
		bench_rng ^= bench_rng << 13;
		bench_rng ^= bench_rng >> 17;
		bench_rng ^= bench_rng << 5;
		sum += (double)(bench_rng >> 8) / 16777216.0;
	}
	return sum - 6.0;
}

static int16_t bench_q(double value)
{
	return (int16_t)CLAMP((int)lround(value), -32768, 32767);
}

static void bench_cb(const struct lora_phy_frame *frame, void *user)
{
	ARG_UNUSED(user);
	bench_frames++;
	bench_ok += frame->crc_ok;
}

/* lora_ref.modulate as the unit test does it: phase continuous chirps at their chip times. */
static double bench_up_phase(double position_chips, unsigned symbol_value, unsigned chips)
{
	double phase = ((double)symbol_value / chips - 0.5) * position_chips + position_chips * position_chips / (2.0 * chips);

	return position_chips >= (double)(chips - symbol_value) ? phase - position_chips : phase;
}

struct bench_chirp {
	bool down;
	unsigned val;
	double len;
};

ESP_SDR_BUF_DEFINE(BULK, uint16_t, bench_syms, [LORA_PHY_MAX_SYMBOLS], 4, NONE);

/* Chirp k of the frame: 12 preamble upchirps, the two sync symbols, two downchirps and a quarter
 * (the SFD), the SF5 and SF6 gap, the symbols. */
static struct bench_chirp bench_at(const struct lora_phy_cfg *cfg, size_t k)
{
	const unsigned chips = 1U << cfg->sf;

	if (k < 12U) {
		return (struct bench_chirp){false, 0, chips};
	}
	k -= 12U;
	if (k == 0U) {
		return (struct bench_chirp){false, ((cfg->sync_word >> 4) << 3) % chips, chips};
	}
	if (k == 1U) {
		return (struct bench_chirp){false, ((cfg->sync_word & 15U) << 3) % chips, chips};
	}
	k -= 2U;
	if (k < 2U) {
		return (struct bench_chirp){true, 0, chips};
	}
	k -= 2U;
	if (k == 0U) {
		return (struct bench_chirp){true, 0, chips / 4.0};
	}
	k--;
	if (cfg->sf < 7U) {
		if (k < 2U) {
			return (struct bench_chirp){false, 0, chips};
		}
		k -= 2U;
	}
	return (struct bench_chirp){false, bench_syms[k] % chips, chips};
}

/* Silence (noise) lead, the frame, noise tail: samples into x, or 0 if more than max. */
static size_t bench_synth(const struct lora_phy_cfg *cfg, int16_t *samples, size_t max, double cfo_hz,
			  bool frame)
{
	const unsigned chips = 1U << cfg->sf;
	const double spc = cfg->fs_hz / cfg->bw_hz, cps = 1.0 / spc;
	uint8_t pay[BENCH_PAYLOAD];
	size_t nch = 0, symbol_count = 0, lead_n, n_tot, k = 0;
	double total = 0, chirp_start = 0, amp;
	struct bench_chirp cur = {0};

	if (frame) {
		int ret;

		for (size_t i = 0; i < BENCH_PAYLOAD; i++) {
			pay[i] = (uint8_t)(i * 29 + cfg->sf);
		}
		ret = lora_phy_encode(pay, sizeof(pay), cfg->sf, 1, true, LORA_LDRO_AUTO, bench_syms,
				      LORA_PHY_MAX_SYMBOLS);
		if (ret <= 0) {
			return 0;
		}
		symbol_count = (size_t)ret;
		nch = 12U + 2U + 3U + (cfg->sf < 7U ? 2U : 0U) + symbol_count;
		for (size_t i = 0; i < nch; i++) {
			total += bench_at(cfg, i).len;
		}
		cur = bench_at(cfg, 0);
	}
	lead_n = frame ? (size_t)lround(2.0 * chips * spc) : 0U;
	n_tot = frame ? lead_n + (size_t)ceil(total / cps) + lead_n + 2U : max;
	if (n_tot > max) {
		return 0;
	}
	/* SNR in the bandwidth, as the unit test: noise sigma per component, chirp amplitude */
	amp = BENCH_NOISE_RMS / sqrt(pow(10.0, -BENCH_SNR_DB / 10.0) * spc / 2.0);
	for (size_t sample_index = 0; sample_index < n_tot; sample_index++) {
		double position_chips = ((double)sample_index - (double)lead_n) * cps, real = 0, imag = 0;

		while (frame && k < nch && position_chips >= chirp_start + cur.len) {
			chirp_start += cur.len;
			k++;
			cur = bench_at(cfg, k < nch ? k : 0);
		}
		if (frame && position_chips >= 0 && k < nch) {
			double chirp_position = position_chips - chirp_start, phase, cfo_real, cfo_imag, rotated_real, rotated_imag;

			phase = cur.down ? -bench_up_phase(chirp_position, 0, chips) : bench_up_phase(chirp_position, cur.val, chips);
			real = cos(BENCH_TAU * phase);
			imag = sin(BENCH_TAU * phase);
			if (cfg->iq_inverted) {
				imag = -imag;
			}
			cfo_real = cos(BENCH_TAU * cfo_hz * (double)sample_index / cfg->fs_hz);
			cfo_imag = sin(BENCH_TAU * cfo_hz * (double)sample_index / cfg->fs_hz);
			rotated_real = real * cfo_real - imag * cfo_imag;
			rotated_imag = real * cfo_imag + imag * cfo_real;
			real = rotated_real * amp;
			imag = rotated_imag * amp;
		}
		samples[2 * sample_index] = bench_q(real + BENCH_NOISE_RMS * bench_gauss() + BENCH_DC);
		samples[2 * sample_index + 1] = bench_q(imag + BENCH_NOISE_RMS * bench_gauss() + BENCH_DC);
	}
	return n_tot;
}

struct bench_opts {
	struct lora_phy_cfg cfg;
	bool frame, half, defer;
	long dec; /* --dec: -1 the default (2 when the band allows it) */
};

/* The measured part of a run: cycles of the whole feed, of the ingest alone, and the sample count. */
struct bench_result {
	uint64_t cycles, ingest_cycles, samples;
};

static int bench_parse_args(const struct shell *sh, size_t argc, char **argv,
			    struct bench_opts *opts)
{
	long spreading_factor, bw_khz;

	if (argc < 3 || app_shell_long(sh, argv[1], 5, 12, &spreading_factor) != 0 ||
	    app_shell_long(sh, argv[2], 203, 1625, &bw_khz) != 0) {
		shell_error(sh, "usage: slora bench <sf 5..12> <bw 203|406|812|1625> [--fs 2|4] "
				"[--dec 0|2] [--frame]");
		return -EINVAL;
	}
	for (size_t k = 3; k < argc; k++) {
		if (strcmp(argv[k], "--frame") == 0) {
			opts->frame = true;
		} else if (strcmp(argv[k], "--defer") == 0) {
			opts->defer = true;
		} else if (strcmp(argv[k], "--fs") == 0 && k + 1 < argc) {
			opts->half = strcmp(argv[++k], "2") == 0;
		} else if (strcmp(argv[k], "--dec") == 0 && k + 1 < argc) {
			opts->dec = strcmp(argv[++k], "2") == 0 ? 2 : 0;
		} else {
			shell_error(sh, "unknown option: %s", argv[k]);
			return -EINVAL;
		}
	}
	opts->cfg.sf = (uint8_t)spreading_factor;
	opts->cfg.bw_hz = bw_khz == 203 ? 203125.0 : bw_khz == 406 ? 406250.0 :
			  bw_khz == 812 ? 812500.0 : 1625000.0;
	return 0;
}

static void bench_feed_block(const struct bench_opts *opts, const int16_t *samples,
			     size_t block_samples, struct bench_result *result)
{
	const uint32_t start_cycles = esp_sdr_ccount();

	if (opts->defer) {
		lora_phy_ingest(&live_phy, samples, block_samples);
		result->ingest_cycles += (uint32_t)(esp_sdr_ccount() - start_cycles);
		while (lora_phy_work(&live_phy)) {
		}
	} else {
		lora_phy_feed(&live_phy, samples, block_samples);
	}
	result->cycles += (uint32_t)(esp_sdr_ccount() - start_cycles);
	result->samples += block_samples;
}

/* Feeds the buffer to the PHY in blocks, @p passes times, and counts the cycles. */
static void bench_feed_passes(const struct bench_opts *opts, const int16_t *samples, size_t count,
			      uint32_t passes, struct bench_result *result)
{
	k_sched_lock();
	for (uint32_t pass = 0; pass < passes; pass++) {
		for (size_t i = 0; i < count; i += BENCH_BLOCK) {
			bench_feed_block(opts, samples + 2U * i, MIN(BENCH_BLOCK, count - i), result);
		}
	}
	k_sched_unlock();
}

static void bench_print_report(const struct shell *sh, const struct bench_opts *opts,
			       const struct live_place *place, const char *buffer_name,
			       const struct bench_result *result)
{
	const struct lora_phy_cfg *cfg = &opts->cfg;
	const struct lora_phy_prof prof = lora_phy_prof;
	const uint64_t total = result->samples;
	const double sym = (double)total * cfg->bw_hz / ((double)(1U << cfg->sf) * cfg->fs_hz);
	const double cps = (double)result->cycles / (double)total;
	static const char *const state_names[] = {"detect", "sfd", "sfd_fin", "cell", "ref", "payload",
						  "done"};
	uint32_t windows_all = 0;

	shell_print(sh, "bench: sf=%u bw_hz=%u fs=%u dec=%u mode=%s buf=%s mem=%u+%u in=%s gain_q8=%u "
			"samples=%u symbols_x100=%u pie_fft=%u",
		    cfg->sf, U(cfg->bw_hz), U(cfg->fs_hz), cfg->fe_decim == 2U ? 2U : 0U,
		    opts->frame ? "frame" : "noise", buffer_name,
		    U(place->hot_b), U(place->ring_b), place->where, cfg->gain_q8, U((uint32_t)total),
		    U((uint32_t)(sym * 100.0)), IS_ENABLED(CONFIG_ESP_SDR_LORA_PIE_FFT));
	shell_print(sh, "bench: ingest_x100=%u (with --defer)",
		    U((uint32_t)((double)result->ingest_cycles * 100.0 / (double)total)));
	shell_print(sh, "bench: cyc_per_sample_x100=%u rt_pct_x10=%u budget_cyc_per_sample=%u "
			"frames=%u ok=%u",
		    U((uint32_t)(cps * 100.0)),
		    U((uint32_t)(cps * cfg->fs_hz * 1000.0 / sys_clock_hw_cycles_per_sec())),
		    U((uint32_t)((double)sys_clock_hw_cycles_per_sec() / cfg->fs_hz)),
		    U(bench_frames), U(bench_ok));
	shell_print(sh, "bench: front_parts fe_x100=%u rs_x100=%u chunks=%u outputs=%u",
		    U((uint32_t)(100.0 * prof.fe_cycles / total)),
		    U((uint32_t)(100.0 * prof.rs_cycles / total)), U(prof.chunks), U(prof.outputs));
	shell_print(sh, "bench: front_x100=%u window_x100=%u fft_x100=%u peak_x100=%u "
			"rest_x100=%u (cycles per input sample)",
		    U((uint32_t)(100.0 * prof.cycles[LORA_PROF_FRONT] / total)),
		    U((uint32_t)(100.0 * prof.cycles[LORA_PROF_WIN] / total)),
		    U((uint32_t)(100.0 * prof.cycles[LORA_PROF_FFT] / total)),
		    U((uint32_t)(100.0 * prof.cycles[LORA_PROF_PEAK] / total)),
		    U((uint32_t)(100.0 * prof.cycles[LORA_PROF_REST] / total)));
	for (unsigned i = 0; i < 7; i++) {
		windows_all += prof.windows[i];
	}
	shell_print(sh, "bench: windows=%u per_symbol_x100=%u", U(windows_all),
		    U((uint32_t)(100.0 * windows_all / sym)));
	for (unsigned i = 0; i < 7; i++) {
		if (prof.windows[i] != 0U) {
			shell_print(sh, "bench: windows_%s=%u per_symbol_x100=%u", state_names[i],
				    U(prof.windows[i]), U((uint32_t)(100.0 * prof.windows[i] / sym)));
		}
	}
}

/* The passes that make a noise run long enough, or one pass for a frame. */
static uint32_t bench_pass_count(const struct bench_opts *opts, size_t count)
{
	/* at least 24 symbols of noise, or the false alarms of the detector (a few a hundred
	 * windows) make a run at SF12 a lottery */
	const double sym = opts->cfg.fs_hz * (double)(1U << opts->cfg.sf) / opts->cfg.bw_hz;
	const double want = fmax(opts->cfg.fs_hz / 1000.0 * BENCH_NOISE_MS, 24.0 * sym);

	return opts->frame ? 1U : (uint32_t)((want + (double)count - 1.0) / (double)count);
}

/* slora bench <sf> <bw 203|406|812|1625> [--fs 2|4] [--frame] */
static int cmd_bench(const struct shell *sh, size_t argc, char **argv)
{
	struct bench_opts opts = {
		.cfg = {
			.fs_hz = RING_RATE_HZ,
			.sync_word = 0x12,
			.iq_inverted = true,
			.cfo_prior_hz = CONFIG_APP_LORA_CFO_HZ,
			.dc_shift = LIVE_DC_SHIFT,
			.ldro = LORA_LDRO_AUTO,
			.require_sync = true,
		},
		.dec = -1,
	};
	struct lora_phy_cfg *cfg = &opts.cfg;
	struct bench_result result = {0};
	struct live_place place;
	const char *buffer_name = "int";
	int16_t *samples;
	size_t count, max_samples;
	int ret;

	if (live_on()) {
		shell_error(sh, "the live receiver is running: slora rx stop");
		return -EBUSY;
	}
	ret = bench_parse_args(sh, argc, argv, &opts);
	if (ret != 0) {
		return ret;
	}
	if (opts.defer) {
		cfg->hist_syms = LIVE_HIST_SYMS(cfg->sf);
	}
	cfg->fs_hz = opts.half ? RING_RATE_HZ / 2U : RING_RATE_HZ;
	cfg->fe_decim = (uint8_t)(opts.dec >= 0 ? opts.dec
						 : (LIVE_DEC_OK(cfg->bw_hz, cfg->fs_hz, cfg->cfo_prior_hz) ? 2 : 0));
	cfg->gain_q8 = live_auto_gain(BENCH_NOISE_RMS);
	cfg->noise_rms = BENCH_NOISE_RMS;
	if (lora_phy_mem_size(cfg) == 0U || live_place_mem(cfg, &place, false) != 0) {
		shell_error(sh, "configuration refused or no memory");
		return -EINVAL;
	}
	/* The bank must not be the ring's: radio up, ring idle (the live receiver is off). */
	ret = rx_up(sh);
	if (ret != 0) {
		return ret;
	}
	samples = (int16_t *)(void *)__esp_sdr_bank_start;
	max_samples = BENCH_BANK_SAMPLES;
	count = bench_synth(cfg, samples, max_samples, cfg->cfo_prior_hz, opts.frame);
	if (count == 0U && opts.frame) {
		/* a frame longer than the bank: the capture buffer in PSRAM, the feed reads it from there */
		samples = (int16_t *)(void *)cap_buf;
		max_samples = CAP_BYTES / 4U;
		buffer_name = "psram";
		count = bench_synth(cfg, samples, max_samples, cfg->cfo_prior_hz, true);
	}
	if (count == 0U) {
		shell_error(sh, "the frame does not fit the buffer");
		return -ENOMEM;
	}
	bench_frames = bench_ok = 0;
	ret = lora_phy_init_regions(&live_phy, cfg, place.base, place.size, bench_cb, NULL);
	if (ret != 0) {
		shell_error(sh, "init failed: %d", ret);
		return ret;
	}
	if (!shell_pinned) {
		app_cpu_pin_self(0);
		shell_pinned = true;
	}
	lora_phy_prof_reset();
	bench_feed_passes(&opts, samples, count, bench_pass_count(&opts, count), &result);
	bench_print_report(sh, &opts, &place, buffer_name, &result);
	return 0;
}

#if IS_ENABLED(CONFIG_ESP_SDR_LORA_PIE_KERN)
/*
 * The vector kernels of lib/lora/lora_pie.S against their C models (lora_pie_model.c, the very
 * arithmetic the host unit tests run): the same data into both, the results must be equal to the
 * last bit. Random data, with the extremes of the int16 range where the kernel saturates; every
 * alignment of the data; the cycles of one call. Prints PASS or FAIL; the return value is -EIO on
 * a difference.
 */
#define PT_RND() (rng = rng * 1664525U + 1013904223U, (int32_t)(rng >> 8))

static uint32_t pt_rng = 0xC0FFEEU;

/* A value of at most +-range, one in 16 an extreme. */
static int16_t pt_val(int32_t range, bool extremes)
{
	uint32_t rng = pt_rng;
	int32_t value = (PT_RND() & 0xFFFF) % (2 * range + 1) - range;

	if (extremes && (PT_RND() & 15) == 0) {
		value = (PT_RND() & 1) ? 32767 : -32768;
	}
	pt_rng = rng;
	return (int16_t)value;
}

static void pt_fill(int16_t *values, size_t count, int32_t range, bool extremes)
{
	for (size_t i = 0; i < count; i++) {
		values[i] = pt_val(range, extremes);
	}
}

static unsigned int pt_diff(const int16_t *first, const int16_t *second, size_t count)
{
	unsigned int differences = 0;

	for (size_t i = 0; i < count; i++) {
		differences += first[i] != second[i];
	}
	return differences;
}

/* The buffers of the test in the capture bank (ring idle), and what it counts and measures. */
struct pt_run {
	int16_t *bank;
	int16_t *in_i, *in_q, *row, *taps, *out_i, *out_q, *model_i, *model_q, *dechirp_i, *dechirp_q,
		*cos_table, *sin_table, *kern_out, *model_out, *hist_kern, *hist_model, *tab,
		*fe_coef, *iq, *spectrum;
	unsigned int bad_rs, bad_rsn, bad_w, bad_d, bad_fe, bad_cp, bad_ps, bad_pk, bad_hb;
	uint32_t cyc_hb, cyc_rsg[4], cyc_rs, cyc_w, cyc_d, cyc_fe, cyc_cp, cyc_ps, cyc_pk32,
		cyc_pk4096, cyc_du, cyc_du32, cyc_pk_parts[7], cyc_pk32d;
};

static void pt_init(struct pt_run *run)
{
	int16_t *bank = (int16_t *)(void *)__esp_sdr_bank_start;

	*run = (struct pt_run){
		.bank = bank,
		.in_i = bank, .in_q = bank + 1088, .row = bank + 2176, .taps = bank + 2240,
		.out_i = bank + 6656, .out_q = bank + 6784, .model_i = bank + 6912,
		.model_q = bank + 7040, .dechirp_i = bank + 7168, .dechirp_q = bank + 8192,
		.cos_table = bank + 9216, .sin_table = bank + 10240, .kern_out = bank + 11264,
		.model_out = bank + 13312, .hist_kern = bank + 15360, .hist_model = bank + 17408,
		.tab = bank + 19456, .fe_coef = bank + 20480, .iq = bank + 20608,
		.spectrum = bank + 22000,
	};
}

/* rs: 1 to 3 vectors of taps, every alignment of the data */
static void pt_rs(struct pt_run *run)
{
	for (uint32_t vectors = 1; vectors <= 3; vectors++) {
		for (int off = 0; off < 8; off++) {
			unsigned int key;
			uint32_t start_cycles;

			pt_fill(run->taps, 24, 16383, true);
			key = lora_pie_begin();
			start_cycles = esp_sdr_ccount();
			lora_pie_rs(run->in_i + off, run->in_q + off, run->taps, vectors, run->out_i,
				    run->out_q);
			run->cyc_rs = esp_sdr_ccount() - start_cycles;
			lora_pie_end(key);
			lora_pie_rs_model(run->in_i + off, run->in_q + off, run->taps, vectors,
					  run->model_i, run->model_q);
			run->bad_rs += (*run->out_i != *run->model_i) + (*run->out_q != *run->model_q);
		}
	}
}

/* One run of rs_g with @p vectors of taps; @p rep picks the stop by tmax. */
static void pt_rs_g_case(struct pt_run *run, uint32_t vectors, int rep)
{
	int16_t *taps = (int16_t *)(void *)cap_buf;
	struct lora_pie_rsg job, model_job;
	const uint32_t phase_start = ((uint32_t)pt_val(500, false) + 500U + 1000U) << 22;
	unsigned int key;
	uint32_t start_cycles;

	pt_fill(taps, 129 * 8 * vectors, 16383, true);
	job = (struct lora_pie_rsg){phase_start | ((uint32_t)pt_val(32767, false) * 127U & 0x3FFFFFU),
				    (2U << 22) + (uint32_t)pt_val(1000, false) * 4096U + 0x1E0000U,
				    phase_start + (rep & 1 ? 70U << 22 : 400U << 22), 37, run->in_i,
				    run->in_q, taps, vectors, run->out_i, run->out_q, 0};
	model_job = job;
	model_job.oi = run->model_i;
	model_job.oq = run->model_q;
	key = lora_pie_begin();
	start_cycles = esp_sdr_ccount();
	lora_pie_rs_g(&job);
	if (vectors == 2 || vectors == 3 || vectors == 4 || vectors == 8) {
		run->cyc_rsg[vectors == 2 ? 0 : (vectors == 3 ? 1 : (vectors == 4 ? 2 : 3))] =
			(esp_sdr_ccount() - start_cycles) * 10U / (job.n ? job.n : 1U);
	}
	lora_pie_end(key);
	lora_pie_rs_g_model(&model_job);
	run->bad_rsn += (job.n != model_job.n) + (job.pos != model_job.pos) +
			pt_diff(run->out_i, run->model_i, model_job.n) +
			pt_diff(run->out_q, run->model_q, model_job.n);
}

/* rs_g: outputs from random places, tap phases and steps; 1 to 8 and 16 vectors of taps; the stop
 * by nmax (37) and by tmax; cycles of 37 outputs */
static void pt_rs_g(struct pt_run *run)
{
	static const uint8_t vector_counts[] = {1, 2, 3, 4, 5, 6, 7, 8, 16};

	for (unsigned int index = 0; index < ARRAY_SIZE(vector_counts); index++) {
		for (int rep = 0; rep < 4; rep++) {
			pt_rs_g_case(run, vector_counts[index], rep);
		}
	}
}

/* wdot: 9 taps (the ninth too), at all alignments of the data, 8 to 200 outputs */
static void pt_wdot(struct pt_run *run)
{
	static const uint32_t output_counts[] = {8, 64, 200};

	for (int off = 0; off < 8; off++) {
		for (int count_index = 0; count_index < 3; count_index++) {
			const uint32_t outputs = output_counts[count_index];
			unsigned int key;
			uint32_t start_cycles;

			memset(run->row, 0, 80);
			pt_fill(run->row + 8, 9, 16383, true);
			key = lora_pie_begin();
			start_cycles = esp_sdr_ccount();
			lora_pie_wdot(run->in_i + off, run->in_q + off, run->row, outputs, run->kern_out,
				      run->kern_out + 512);
			run->cyc_w = esp_sdr_ccount() - start_cycles;
			lora_pie_end(key);
			lora_pie_wdot_model(run->in_i + off, run->in_q + off, run->row, outputs,
					    run->model_out, run->model_out + 512);
			run->bad_w += pt_diff(run->kern_out, run->model_out, outputs) +
				      pt_diff(run->kern_out + 512, run->model_out + 512, outputs);
		}
	}
}

/* dechirp, up and down, with the extremes */
static void pt_dechirp(struct pt_run *run)
{
	pt_fill(run->cos_table, 1024, 32767, true);
	pt_fill(run->sin_table, 1024, 32767, true);
	for (int upchirp = 0; upchirp < 2; upchirp++) {
		const uint32_t direction = upchirp ? 0x80000000U : 0U;
		unsigned int key;
		uint32_t start_cycles;

		pt_fill(run->dechirp_i, 1024, 8191, true);
		pt_fill(run->dechirp_q, 1024, 8191, true);
		key = lora_pie_begin();
		start_cycles = esp_sdr_ccount();
		lora_pie_dechirp(run->dechirp_i, run->dechirp_q, run->cos_table, run->sin_table,
				 run->kern_out, 64U | direction);
		run->cyc_d = esp_sdr_ccount() - start_cycles;
		lora_pie_dechirp(run->dechirp_i + 64, run->dechirp_q + 64, run->cos_table + 64,
				 run->sin_table + 64, run->kern_out + 128, 512U | direction);
		lora_pie_end(key);
		lora_pie_dechirp_model(run->dechirp_i, run->dechirp_q, run->cos_table, run->sin_table,
				       run->model_out, 64U | direction);
		lora_pie_dechirp_model(run->dechirp_i + 64, run->dechirp_q + 64, run->cos_table + 64,
				       run->sin_table + 64, run->model_out + 128, 512U | direction);
		run->bad_d += pt_diff(run->kern_out, run->model_out, 128 + 1024);
	}
}

static void pt_dechirp_u_case(struct pt_run *run, int off, uint32_t chip_count, bool upchirp)
{
	const uint32_t chips = chip_count | (upchirp ? 0x80000000U : 0U);
	unsigned int key;
	uint32_t start_cycles;

	pt_fill(run->dechirp_i, 1024, 32767, true);
	pt_fill(run->dechirp_q, 1024, 32767, true);
	key = lora_pie_begin();
	start_cycles = esp_sdr_ccount();
	lora_pie_dechirp_u(run->dechirp_i + off, run->dechirp_q + off, run->cos_table,
			   run->sin_table, run->kern_out, chips);
	run->cyc_du = esp_sdr_ccount() - start_cycles;
	lora_pie_end(key);
	lora_pie_dechirp_u_model(run->dechirp_i + off, run->dechirp_q + off, run->cos_table,
				 run->sin_table, run->model_out, chips);
	run->bad_d += pt_diff(run->kern_out, run->model_out, 2 * chip_count);
	if (chip_count == 32U) {
		run->cyc_du32 = run->cyc_du;
	}
}

/* dechirp_u (the ring in place): every alignment of the data, up and down, 8 to 256 chips */
static void pt_dechirp_u(struct pt_run *run)
{
	static const uint32_t chip_counts[] = {8, 32, 256};

	for (int off = 0; off < 8; off++) {
		for (int upchirp = 0; upchirp < 2; upchirp++) {
			for (int count_index = 0; count_index < 3; count_index++) {
				pt_dechirp_u_case(run, off, chip_counts[count_index], upchirp != 0);
			}
		}
	}
}

/* The twiddle table and the coefficient planes of one fe case. */
static void pt_fe_prepare(struct pt_run *run, int gain, int limit, uint32_t phase_step)
{
	for (int i = 0; i < 1024; i++) {
		run->tab[i] = (int16_t)lrint(32767.0 * cos(6.283185307179586 * i / 1024.0));
	}
	pt_fill(run->iq + 2, 2 * 8 * 40, 20000, true);
	for (int k = 0; k < 8; k++) {
		const uint32_t idx = ((uint32_t)k * phase_step + (1U << 21)) >> 22;

		run->fe_coef[k] = (int16_t)limit;
		run->fe_coef[8 + k] = (int16_t)-limit;
		run->fe_coef[16 + k] = 150;
		run->fe_coef[24 + k] = -90;
		run->fe_coef[32 + k] = (int16_t)gain;
		run->fe_coef[40 + k] = run->tab[idx & 1023];
		run->fe_coef[48 + k] = run->tab[(idx - 256) & 1023];
	}
	memset(run->hist_kern, 0, 2048 * 2);
	memset(run->hist_model, 0, 2048 * 2);
}

/* fe: 8 and 40 blocks of 8, every gain regime, the four flag settings, three mirror offsets,
 * the iq 4 byte aligned but not 16 */
static void pt_fe(struct pt_run *run)
{
	static const int gains[] = {128, 256, 3000, 7680};
	static const uint32_t mirrors[] = {512U, 0U, 200U};

	for (int gain_index = 0; gain_index < 4; gain_index++) {
		for (int flag_set = 0; flag_set < 12; flag_set++) {
			const uint32_t mirror = mirrors[flag_set >> 2];
			const int gain = gains[gain_index];
			const int limit = MIN(32767, 32767 * 256 / gain);
			const uint32_t phase0 = 0x12345678U, phase_step = 0x00ab1234U;
			const uint32_t blocks = (flag_set & 3) == 0 ? 8 : 40;
			struct lora_pie_fe_job job, model_job;
			unsigned int key;
			uint32_t start_cycles;

			pt_fe_prepare(run, gain, limit, phase_step);
			job = (struct lora_pie_fe_job){run->iq + 2, blocks, run->hist_kern,
						       run->hist_kern + 1024, (uint32_t)(flag_set & 3),
						       phase0, 8U * phase_step, run->tab,
						       run->fe_coef, mirror};
			model_job = (struct lora_pie_fe_job){run->iq + 2, blocks, run->hist_model,
							     run->hist_model + 1024,
							     (uint32_t)(flag_set & 3), phase0,
							     8U * phase_step, run->tab,
							     run->fe_coef, mirror};
			key = lora_pie_begin();
			start_cycles = esp_sdr_ccount();
			lora_pie_fe(&job);
			run->cyc_fe = (esp_sdr_ccount() - start_cycles) * 8U / blocks;
			lora_pie_end(key);
			lora_pie_fe_model(&model_job);
			run->bad_fe += pt_diff(run->hist_kern, run->hist_model, 2048);
		}
	}
}

/* cp: blocks of 8 of two planes into the history and its mirror, at every block offset */
static void pt_cp(struct pt_run *run)
{
	for (uint32_t blocks = 0; blocks <= 40; blocks = blocks < 3U ? blocks + 1U : blocks + 37U) {
		for (uint32_t off = 0; off < 3; off++) {
			unsigned int key;
			uint32_t start_cycles;

			memset(run->hist_kern, 0x5a, 2048 * 2);
			memset(run->hist_model, 0x5a, 2048 * 2);
			key = lora_pie_begin();
			start_cycles = esp_sdr_ccount();
			lora_pie_cp(run->in_i + 8U * off, run->in_q + 8U * off,
				    run->hist_kern + 8U * off, run->hist_kern + 1024 + 8U * off, blocks);
			run->cyc_cp = (esp_sdr_ccount() - start_cycles) * 8U / (blocks ? blocks : 1U);
			lora_pie_end(key);
			lora_pie_cp_model(run->in_i + 8U * off, run->in_q + 8U * off,
					  run->hist_model + 8U * off, run->hist_model + 1024 + 8U * off,
					  blocks);
			run->bad_cp += pt_diff(run->hist_kern, run->hist_model, 2048);
		}
	}
}

/* One hb case: @p blocks of 8 input samples, @p groups of 4 outputs, the input at @p off. */
static void pt_hb_case(struct pt_run *run, uint32_t blocks, uint32_t groups, int off)
{
	static const int16_t halfband_taps[16] = {-584, 662, -1074, 1773, -3282, 10364, 10364,
						  -3282, 1773, -1074, 662, -584, 16384, 0, 0, 0};
	int16_t *input = run->bank + 26000, *taps = run->bank + 31744;
	int16_t *even = run->bank + 30400, *odd = run->bank + 30800, *out = run->bank + 31200;
	int16_t *model_even = run->bank + 26400, *model_odd = run->bank + 26800;
	int16_t *model_out = run->bank + 27200;
	struct lora_pie_hb_job job, model_job;
	unsigned int key;
	uint32_t start_cycles;

	memcpy(taps, halfband_taps, sizeof(halfband_taps));
	pt_fill(input, 300, ((blocks + groups) & 1U) ? 32767 : 4095, true);
	pt_fill(even, 384, ((blocks + groups) & 2U) ? 32767 : 4095, true);
	pt_fill(odd, 384, ((blocks + groups) & 2U) ? 32767 : 4095, true);
	memcpy(model_even, even, 384 * 2);
	memcpy(model_odd, odd, 384 * 2);
	for (int guard = 0; guard < 160; guard++) {
		out[guard] = model_out[guard] = 0x5a5a;
	}
	job = (struct lora_pie_hb_job){input + 2 * off, blocks, even + 24, odd + 16, groups, even, odd,
				       out + 8, taps};
	model_job = (struct lora_pie_hb_job){input + 2 * off, blocks, model_even + 24, model_odd + 16,
					     groups, model_even, model_odd, model_out + 8, taps};
	key = lora_pie_begin();
	start_cycles = esp_sdr_ccount();
	lora_pie_hb(&job);
	if (blocks == 16U && groups == 16U) {
		run->cyc_hb = esp_sdr_ccount() - start_cycles;
	}
	lora_pie_end(key);
	lora_pie_hb_model(&model_job);
	run->bad_hb += pt_diff(even, model_even, 384) + pt_diff(odd, model_odd, 384) +
		       pt_diff(out, model_out, 160);
}

/* hb (the halfband decimator): blocks of 8 input samples split into evens and odds, groups of
 * 4 outputs, every alignment of the input (4 bytes), full range data and small; the scratch and the
 * guard words around the output are compared whole */
static void pt_hb(struct pt_run *run)
{
	for (uint32_t blocks = 0; blocks <= 16; blocks += (blocks < 2 ? 1U : 7U)) {
		for (uint32_t groups = 0; groups <= 16; groups += (groups < 2 ? 1U : 7U)) {
			for (int off = 0; off < 4; off++) {
				pt_hb_case(run, blocks, groups, off);
			}
		}
	}
}

/* powsum: the spectra of the receiver are small (the FFT divides by n); 64 to 1024 bins */
static void pt_powsum(struct pt_run *run)
{
	for (uint32_t bins = 64; bins <= 1024; bins *= 4) {
		unsigned int key;
		uint32_t start_cycles, sum;

		pt_fill(run->spectrum, 2 * bins, 2047, false);
		key = lora_pie_begin();
		start_cycles = esp_sdr_ccount();
		sum = lora_pie_powsum(run->spectrum, bins);
		run->cyc_ps = esp_sdr_ccount() - start_cycles;
		lora_pie_end(key);
		run->bad_ps += sum != lora_pie_powsum_model(run->spectrum, bins);
	}
}

/* pkscan: the strongest bin of random spectra, with the extremes and ties */
static void pt_pkscan(struct pt_run *run)
{
	int16_t *spectrum = run->spectrum;

	for (uint32_t bins = 1; bins <= 1024; bins = bins * 3U + 1U) {
		for (int rep = 0; rep < 4; rep++) {
			unsigned int key;
			uint64_t result, model_result;

			pt_fill(spectrum, 2 * bins, rep == 0 ? 32767 : 2047, rep != 1);
			if (rep == 3 && bins > 3) {
				spectrum[2 * (bins / 2)] = spectrum[2 * (bins / 3)];
				spectrum[2 * (bins / 2) + 1] = spectrum[2 * (bins / 3) + 1];
			}
			key = lora_pie_begin();
			result = lora_pie_pkscan(spectrum, bins);
			lora_pie_end(key);
			model_result = lora_pie_pkscan_model(spectrum, bins);
			run->bad_pk += result != model_result;
		}
	}
}

/* The spectrum of one pkscanv case: noise of @p amp, then the peaks and ties @p rep asks for. */
static void pt_pkscanv_fill(int16_t *spectrum, uint32_t bins, int32_t amp, int rep)
{
	pt_fill(spectrum, 2 * bins, amp, rep & 1);
	if (rep >= 2 && rep < 6) {
		/* a peak (rep 2), a second equal one (3), two equal and near (4), flat (5) */
		spectrum[2 * (bins / 3)] = (int16_t)(amp * (rep == 5 ? 1 : 4));
		spectrum[2 * (bins / 3) + 1] = 0;
		if (rep == 3 || rep == 4) {
			const uint32_t tie = rep == 3 ? bins / 2 : bins / 3 + 1;

			spectrum[2 * tie] = spectrum[2 * (bins / 3)];
			spectrum[2 * tie + 1] = 0;
		}
		if (rep == 5) {
			for (uint32_t k = 0; k < 2U * bins; k++) {
				spectrum[k] = (int16_t)amp;
			}
		}
	}
	if (rep >= 6) {
		/* only the last bin, only the first, one in the noise at 1/8 of the amplitude */
		for (uint32_t k = 0; k < 2U * bins; k++) {
			spectrum[k] = (int16_t)(spectrum[k] / 8);
		}
		spectrum[rep == 6 ? 2 * (bins - 1) : (rep == 7 ? 0 : 2 * (bins / 2) + 1)] = (int16_t)amp;
	}
}

static void pt_pkscanv_case(struct pt_run *run, uint32_t bins)
{
	int16_t *spectrum = run->spectrum;
	unsigned int key = lora_pie_begin();
	const uint32_t sum = lora_pie_powsum(spectrum, bins);
	uint64_t result;

	if (sum == 0U || sum >= 0x7FFFFFFFU) {
		lora_pie_end(key);
		return;
	}
	result = lora_pie_pkscanv(spectrum, bins, sum);
	run->bad_pk += lora_pie_pkidx(spectrum, bins, sum) != lora_pie_pkidx_model(spectrum, bins, sum);
	run->bad_pk += lora_pie_pkidx(spectrum, 8U, sum) != lora_pie_pkidx_model(spectrum, 8U, sum);
	lora_pie_end(key);
	run->bad_pk += result != lora_pie_pkscan_model(spectrum, bins);
}

/* pkscanv: the vector coarse pass returns the scalar scan's result; spectra of noise with and without
 * a peak, flat, a single bin, ties, and the powers near the 16 bit lanes' limits (the sum picks s) */
static void pt_pkscanv(struct pt_run *run)
{
	static const int32_t amps[] = {1, 3, 20, 200, 2047, 11000, 32767};

	for (uint32_t bins = 32; bins <= 4096; bins *= 2U) {
		for (unsigned int amp_index = 0; amp_index < ARRAY_SIZE(amps); amp_index++) {
			for (int rep = 0; rep < 12; rep++) {
				pt_pkscanv_fill(run->spectrum, bins, amps[amp_index], rep);
				pt_pkscanv_case(run, bins);
			}
		}
	}
	/* n = 0 returns zero (a zero count would run the zero overhead loop 2^32 times) */
	{
		unsigned int key = lora_pie_begin();

		run->bad_pk += lora_pie_pkscan(run->spectrum, 0U) != 0U;
		lora_pie_end(key);
	}
}

/* The cycles of the pieces of one peak search at 32 bins, and of the guards around them. */
static void pt_peak_parts(struct pt_run *run, int16_t *spectrum, uint32_t bins)
{
	unsigned int key = lora_pie_begin();
	uint32_t start_cycles, part_start_cycles, sum;

	(void)lora_pie_powsum(spectrum, bins);
	(void)lora_pie_pkscanv(spectrum, bins, 1000000U);
	(void)lora_pie_pkidx(spectrum, bins, 1000000U);
	start_cycles = esp_sdr_ccount();
	sum = lora_pie_powsum(spectrum, bins);
	part_start_cycles = esp_sdr_ccount();
	(void)lora_pie_pkscanv(spectrum, bins, sum);
	run->cyc_pk_parts[1] = esp_sdr_ccount() - part_start_cycles;
	part_start_cycles = esp_sdr_ccount();
	(void)lora_pie_pkscan(spectrum, bins);
	run->cyc_pk_parts[5] = esp_sdr_ccount() - part_start_cycles;
	part_start_cycles = esp_sdr_ccount();
	(void)lora_pie_pkidx(spectrum, bins, sum);
	run->cyc_pk_parts[6] = esp_sdr_ccount() - part_start_cycles;
	run->cyc_pk_parts[0] = part_start_cycles - start_cycles;
	lora_pie_end(key);
	start_cycles = esp_sdr_ccount();
	for (int repeat = 0; repeat < 64; repeat++) {
		key = lora_pie_begin();
		lora_pie_end(key);
	}
	run->cyc_pk_parts[2] = (esp_sdr_ccount() - start_cycles) / 64U;
	start_cycles = esp_sdr_ccount();
	for (int repeat = 0; repeat < 64; repeat++) {
		key = arch_irq_lock();
		arch_irq_unlock(key);
	}
	run->cyc_pk_parts[3] = (esp_sdr_ccount() - start_cycles) / 64U;
	start_cycles = esp_sdr_ccount();
	for (int repeat = 0; repeat < 64; repeat++) {
		esp_sdr_pie_enable();
	}
	run->cyc_pk_parts[4] = (esp_sdr_ccount() - start_cycles) / 64U;
}

/* the peak search of a window as the receiver has it compiled (lora_phy.c): cycles of a call
 * on a spectrum of noise with one peak, 32 bins (SF5) and 4096 (SF12) */
static void pt_peak_probe(struct pt_run *run)
{
	for (int pass = 0; pass < 2; pass++) {
		const uint32_t bins = pass ? 4096U : 32U;
		int16_t *spectrum = run->bank + 24576;
		unsigned int key;
		float sink;

		pt_fill(spectrum, 2 * bins, 40, false);
		spectrum[2 * (bins / 3)] = 3000;
		key = lora_pie_begin();
		lora_pie_end(key);
		if (pass) {
			run->cyc_pk4096 = lora_phy_peak_probe(spectrum, bins, 8U, false, 0.0f, &sink);
			continue;
		}
		run->cyc_pk32 = lora_phy_peak_probe(spectrum, bins, 16U, false, 0.0f, &sink);
		spectrum[2 * (bins / 3)] = 0;
		run->cyc_pk32d = lora_phy_peak_probe(spectrum, bins, 16U, false, 4.5f, &sink);
		pt_peak_parts(run, spectrum, bins);
	}
}

#if IS_ENABLED(CONFIG_ESP_SDR_LORA_PIE_FFT)
/* The window FFT's bias: zero mean noise through it 512 times (N 512); the mean of bin 0 (stored
 * first) and of the other bins, real and imaginary parts, in 1/100 LSB. */
static void pt_fft_bias(const struct shell *sh, struct pt_run *run)
{
	static const int32_t ranges[] = {2047, 100, 30};
	const uint32_t bins = 512, blocks = 512;

	lora_tw_init(run->hist_kern, bins);
	for (unsigned range_index = 0; range_index < ARRAY_SIZE(ranges); range_index++) {
		int64_t bin0_re = 0, bin0_im = 0, others_re = 0, others_im = 0;

		for (uint32_t blk = 0; blk < blocks; blk++) {
			pt_fill(run->kern_out, 2 * bins, ranges[range_index], false);
			lora_fft(run->kern_out, bins, run->hist_kern);
			bin0_re += run->kern_out[0];
			bin0_im += run->kern_out[1];
			for (uint32_t i = 1; i < bins; i++) {
				others_re += run->kern_out[2 * i];
				others_im += run->kern_out[2 * i + 1];
			}
		}
		shell_print(sh, "pietest: fft input +-%d: bin0_re_x100=%d bin0_im_x100=%d others_re_x100=%d others_im_x100=%d",
			    (int)ranges[range_index], (int)(bin0_re * 100 / blocks), (int)(bin0_im * 100 / blocks),
			    (int)(others_re * 100 / ((int64_t)blocks * (bins - 1U))),
			    (int)(others_im * 100 / ((int64_t)blocks * (bins - 1U))));
	}
}
#endif

static void pt_print_results(const struct shell *sh, const struct pt_run *run)
{
	shell_print(sh, "pietest: cyc_peak32=%u cyc_peak32_detect=%u cyc_peak4096=%u (32 bins: powsum %u pkscanv %u begin_end %u irq %u enable %u pkscan %u pkidx %u)", U(run->cyc_pk32), U(run->cyc_pk32d), U(run->cyc_pk4096), U(run->cyc_pk_parts[0]), U(run->cyc_pk_parts[1]), U(run->cyc_pk_parts[2]), U(run->cyc_pk_parts[3]), U(run->cyc_pk_parts[4]), U(run->cyc_pk_parts[5]), U(run->cyc_pk_parts[6]));
	shell_print(sh, "pietest: rs_diff=%u rs_g_diff=%u wdot_diff=%u dechirp_diff=%u fe_diff=%u "
			"cp_diff=%u powsum_diff=%u pkscan_diff=%u hb_diff=%u cyc_hb_128in=%u (64 outputs)", run->bad_rs, run->bad_rsn,
		    run->bad_w, run->bad_d, run->bad_fe, run->bad_cp, run->bad_ps, run->bad_pk, run->bad_hb, U(run->cyc_hb));
	shell_print(sh, "pietest: cyc_rs=%u cyc_rsg_nv2_x10=%u cyc_rsg_nv3_x10=%u cyc_rsg_nv4_x10=%u cyc_rsg_nv8_x10=%u cyc_wdot200=%u cyc_dechirp64=%u cyc_fe8blocks=%u "
			"cyc_cp8blocks=%u cyc_powsum1024=%u cyc_dechirp_u32=%u", U(run->cyc_rs), U(run->cyc_rsg[0]), U(run->cyc_rsg[1]), U(run->cyc_rsg[2]), U(run->cyc_rsg[3]), U(run->cyc_w), U(run->cyc_d), U(run->cyc_fe), U(run->cyc_cp), U(run->cyc_ps), U(run->cyc_du32));
}

static int cmd_pietest(const struct shell *sh, size_t argc, char **argv)
{
	struct pt_run run;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (live_on()) {
		shell_error(sh, "the live receiver is running: slora rx stop");
		return -EBUSY;
	}
	if (rx_up(sh) != 0) {
		return -EIO;
	}
	pt_init(&run);
	pt_fill(run.in_i, 1088, 8191, true);
	pt_fill(run.in_q, 1088, 8191, true);
	pt_rs(&run);
	pt_rs_g(&run);
	pt_wdot(&run);
	pt_dechirp(&run);
	pt_dechirp_u(&run);
	pt_fe(&run);
	pt_cp(&run);
	pt_hb(&run);
	pt_powsum(&run);
	pt_pkscan(&run);
	pt_pkscanv(&run);
	pt_peak_probe(&run);
	pt_print_results(sh, &run);
#if IS_ENABLED(CONFIG_ESP_SDR_LORA_PIE_FFT)
	pt_fft_bias(sh, &run);
#endif
	if (run.bad_rs + run.bad_rsn + run.bad_w + run.bad_d + run.bad_fe + run.bad_cp + run.bad_ps +
		    run.bad_pk + run.bad_hb != 0U) {
		shell_print(sh, "pietest: FAIL");
		return -EIO;
	}
	shell_print(sh, "pietest: PASS");
	return 0;
}
#endif
#endif /* CONFIG_APP_LORA_BENCH */

SHELL_STATIC_SUBCMD_SET_CREATE(
	live_cmds,
	SHELL_CMD_ARG(start, NULL,
		      "<sf> <bw> [cr] [--fs 2|4] [--gain q8|auto] [--cfo hz] [--sync 0x12] [--inv 0|1] [--fe 0|1] [--dec 0|2]",
		      cmd_rx_start, 3, 16),
	SHELL_CMD(stop, NULL, "Stop the live receiver", cmd_rx_stop), SHELL_SUBCMD_SET_END);

static void live_init(void)
{
	k_msgq_init(&live_q, (char *)live_q_buf, sizeof(struct live_frame), LIVE_FRAMES);
	k_thread_create(&live_thread, live_stack, K_KERNEL_STACK_SIZEOF(live_stack), live_fn, NULL,
			NULL, NULL, K_LOWEST_APPLICATION_THREAD_PRIO - 1, 0, K_FOREVER);
	k_thread_name_set(&live_thread, "lora_phy");
	PIN_CPU(&live_thread, 0);
	k_thread_start(&live_thread);
}
static int cmd_fering(const struct shell *sh, size_t argc, char **argv)
{
	const unsigned long ring_samples = argc > 1 ? strtoul(argv[1], NULL, 0) : live_fe_big;

	if (ring_samples < 1024U || ring_samples > 8192U || (ring_samples & (ring_samples - 1U)) != 0U) {
		shell_error(sh, "fering <1024|2048|4096|8192>");
		return -EINVAL;
	}
	live_fe_big = (uint16_t)ring_samples;
	shell_print(sh, "fering: %u samples (SF11 and up, at the next rx start)", live_fe_big);
	return 0;
}

static int cmd_place(const struct shell *sh, size_t argc, char **argv)
{
	if (argc < 2) {
		shell_print(sh, "place: order %s (hist, taps, fft, twiddles, cold, ring, e front-end ring)", live_order);
		return 0;
	}
	if (strlen(argv[1]) >= sizeof(live_order) || strspn(argv[1], "htfewcr") != strlen(argv[1])) {
		shell_error(sh, "letters of h t f e w c r");
		return -EINVAL;
	}
	strcpy(live_order, argv[1]);
	shell_print(sh, "place: order %s", live_order);
	return 0;
}

#endif /* CONFIG_APP_LORA_RX */

/* ---- Housekeeping ---- */

extern int _ext_ram_bss_start, _ext_ram_bss_end, _ext_ram_heap_start, _ext_ram_heap_end;

static int cmd_mem(const struct shell *sh, size_t argc, char **argv)
{
	extern struct k_heap _system_heap;
	struct sys_memory_stats heap_stats;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (sys_heap_runtime_stats_get(&_system_heap.heap, &heap_stats) != 0) {
		shell_error(sh, "no heap stats");
		return -EIO;
	}
	shell_print(sh, "system heap: %u allocated, %u free, %u peak", U(heap_stats.allocated_bytes),
		    U(heap_stats.free_bytes), U(heap_stats.max_allocated_bytes));
	shell_print(sh, "psram: static %u bytes (capture %u), heap %u, of %u",
		    U((uintptr_t)&_ext_ram_bss_end - (uintptr_t)&_ext_ram_bss_start), U(CAP_BYTES),
		    U((uintptr_t)&_ext_ram_heap_end - (uintptr_t)&_ext_ram_heap_start),
		    U(CONFIG_ESP_SPIRAM_SIZE));
	return 0;
}

static int cmd_crash(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t cause = 0;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	(void)hwinfo_get_reset_cause(&cause);
	shell_print(sh, "reset cause 0x%x (zephyr/drivers/hwinfo.h RESET_*)", U(cause));
	if (!app_crash_print(sh)) {
		shell_print(sh, "no crash record");
	}
	return 0;
}

#if HAS_SX
SHELL_STATIC_SUBCMD_SET_CREATE(
	sx_cmds,
	SHELL_CMD_ARG(ext, NULL, "<implicit 0|1> <len> <crc 0|1> <iq 0|1> <sync>", cmd_sx_ext, 6, 0),
	SHELL_CMD_ARG(send, NULL, "<hex>", cmd_sx_send, 2, 0),
	SHELL_CMD_ARG(sendn, NULL, "<n> <len> <gap_ms>", cmd_sx_sendn, 4, 0),
	SHELL_CMD_ARG(rx, NULL, "<n> <timeout_ms>", cmd_sx_rx, 3, 0),
	SHELL_CMD_ARG(rssi, NULL, "<ms> <thr_dbm>: receive, sample the RSSI every ms", cmd_sx_rssi,
		      3, 0),
	SHELL_CMD(show, NULL, "The SX1280 settings", cmd_sx_show), SHELL_SUBCMD_SET_END);
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(
	slora_cmds,
#if HAS_SX
	SHELL_CMD_ARG(sx, &sx_cmds, "<MHz> <bw 203|406|812|1625> <sf 5..12> <cr 1..4>", cmd_sx, 1,
		      4),
#endif
	SHELL_CMD_ARG(tune, NULL, "<MHz> [gain|auto]: S3 receiver centre and gain", cmd_tune, 2, 1),
	SHELL_CMD(level, NULL, "Short burst: mean and peak power, clipping", cmd_level),
	SHELL_CMD_ARG(fmt, NULL, "<s16|s8> [4|2]: capture format and MS/s", cmd_fmt, 2, 1),
	SHELL_CMD_ARG(cap, NULL, "<ms>" IF_ENABLED(HAS_SX, (" [send <hex>]")) ": gapless capture", cmd_cap,
		      2, HAS_SX ? 2 : 0),
	SHELL_CMD(dump, NULL, "The last capture as a binary frame", cmd_dump),
#if IS_ENABLED(CONFIG_APP_LORA_RX)
	SHELL_CMD(rx, &live_cmds, "Live soft LoRa receiver: start, stop", NULL),
	SHELL_CMD(stats, NULL, "Live receiver counters", cmd_stats),
	SHELL_CMD_ARG(fering, NULL, "[n]: SF11+ front-end ring, 2048..8192 (1024: none, static ring)", cmd_fering, 1, 1),
	SHELL_CMD_ARG(place, NULL, "[letters]: regions that get internal RAM, in order (htfewcr, e: SF11+ front-end ring)", cmd_place, 1, 1),
#if IS_ENABLED(CONFIG_APP_LORA_BENCH)
	SHELL_CMD_ARG(bench, NULL, "<sf> <bw> [--fs 2|4] [--frame]: cycles per sample by part",
		      cmd_bench, 3, 3),
#if IS_ENABLED(CONFIG_ESP_SDR_LORA_PIE_KERN)
	SHELL_CMD(pietest, NULL, "vector kernels against C, with cycles", cmd_pietest),
#endif
#endif
	SHELL_CMD_ARG(trace, NULL, "[on|off|clear|n]: event trace of the receiver", cmd_trace, 1, 1),
	SHELL_CMD_ARG(frames, NULL, "[n]: print and drop received frames", cmd_frames, 1, 1),
#endif
#if IS_ENABLED(CONFIG_APP_LORA_TX)
	SHELL_CMD(tx, &lora_s3tx_cmds, "S3 LoRa transmitter: cfg, opt, show, send, sendn, bench", NULL),
#endif
	SHELL_CMD(cal, &lora_cal_cmds, "Crystal correction: show, run, set, clear", NULL),
	SHELL_CMD(show, NULL, "SX1280 and receiver settings", cmd_show),
	SHELL_CMD(mem, NULL, "Heap and PSRAM use", cmd_mem),
	SHELL_CMD(crash, NULL, "Reset cause and last crash", cmd_crash), SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(slora, &slora_cmds, "SX1280 reference and S3 recorder", NULL);

int main(void)
{
	printk("lora %s\n", APP_VERSION_STRING);
	/* Before USB starts: its controller interrupt lands on the CPU that allocates it. */
	app_cpu_pin_system_threads(0);
	if (app_usb_init() != 0) {
		printk("lora: usb init failed\n");
	}
	app_cpu_pin_system_threads(0);

#if HAS_SX
	/* Nothing transmits until a shell command says so. */
	sx128x_ext_default(&sx.ext);
	sx.cfg = (struct lora_modem_config){
		.frequency = 0,
		.bandwidth = BW_800_KHZ,
		.datarate = SF_7,
		.coding_rate = CR_4_5,
		.preamble_len = CONFIG_APP_SX_PREAMBLE,
		.tx_power = CONFIG_APP_SX_POWER_DBM,
		.tx = true,
	};
	sx.bw_arg = 812;
	if (!device_is_ready(lora)) {
		printk("lora: SX1280 not ready\n");
	}
#endif

	k_thread_create(&ring_thread, ring_stack, K_KERNEL_STACK_SIZEOF(ring_stack), ring_fn, NULL,
			NULL, NULL, K_PRIO_COOP(2), 0, K_FOREVER);
	k_thread_name_set(&ring_thread, "lora_ring");
	PIN_CPU(&ring_thread, 1);
	k_thread_start(&ring_thread);

#if IS_ENABLED(CONFIG_APP_LORA_RX)
	live_init();
#endif

#if HAS_SX
	k_thread_create(&tx_thread, tx_stack, K_KERNEL_STACK_SIZEOF(tx_stack), tx_fn, NULL, NULL,
			NULL, K_PRIO_PREEMPT(5), 0, K_FOREVER);
	k_thread_name_set(&tx_thread, "lora_tx");
	PIN_CPU(&tx_thread, 0);
	k_thread_start(&tx_thread);
#endif
	return 0;
}
