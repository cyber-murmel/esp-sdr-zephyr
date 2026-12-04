/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The SX1280 as a reference 2.4 GHz LoRa transmitter, recorded by the S3's own Wi-Fi receiver:
 * the esp-sdr gapless ring at 4 MS/s (ring on CPU 1, staged in SRAM bank 2) and a copy of the
 * stage into a PSRAM buffer on CPU 0, which the host fetches over the CDC-ACM shell
 * (tools/lora_cap.py). The S3 never transmits: nothing here enables the esp-sdr transmit path.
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

#include "app_cpu.h"
#include "app_crash.h"
#include "app_shell.h"
#include "app_usb.h"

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
#define DRAIN_CHUNK   2048U
#define LEVEL_BURSTS  16U
#define RING_RESTARTS 16U
#define SHELL_PAYLOAD_MAX 120U
#define PAYLOAD_MAX   255U

/* Static data in PSRAM plus its heap must fit the PSRAM (2 MiB quad, 8 MiB octal), with room for
 * the library's own.
 */
BUILD_ASSERT(CONFIG_APP_CAP_KB + CONFIG_ESP_SPIRAM_HEAP_SIZE / 1024 <=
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

static size_t fmt_bytes(enum cap_fmt f)
{
	return f == FMT_S16 ? 4U : 2U;
}

/* ---- Threads: the ring on CPU 1, the SX1280's send on CPU 0 ---- */

ESP_SDR_STACK_DEFINE(ring_stack, 2048);
static struct k_thread ring_thread;
#if HAS_SX
ESP_SDR_STACK_DEFINE(tx_stack, 2048);
static struct k_thread tx_thread;
#endif
static K_SEM_DEFINE(ring_go, 0, 1);
static K_SEM_DEFINE(ring_done, 0, 1);
static atomic_t stop_req;

/* What the runs of one capture add up to. */
static struct {
	int ret;
	uint32_t runs, units, abandoned, lost_pairs, late_max, cycles_x100;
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
			struct esp_sdr_ring_stats st = {0};
			struct esp_sdr_ring_cfg cfg = {
				.decim = ESP_SDR_RING_DECIM_BOX4,
				.shift_fs4 = true,
				.sink = esp_sdr_stage_sink,
				.subsample = !IS_ENABLED(CONFIG_APP_RING_SUMS),
				.unit_pairs = RING_UNIT_PAIRS,
				.spare_bank_app = true,
			};
			int ret;

			/* Each run counts its output from 0 again: a hole in the stage. */
			esp_sdr_stage_run_start();
			ret = esp_sdr_ring_run(&cfg, &st);
			ring_tot.ret = ret;
			ring_tot.runs++;
			ring_tot.units += st.units;
			ring_tot.abandoned += st.abandoned;
			ring_tot.lost_pairs += st.lost_pairs;
			ring_tot.late_max = MAX(ring_tot.late_max, st.late_max);
			ring_tot.cycles_x100 = st.cycles_x100;
			if (st.status != ESP_SDR_RING_OK) {
				ring_tot.status = st.status;
			}
			/* -EIO (a late bank switch): start over. ESP_SDR_RING_WINDOW (return 0,
			 * only with the radio arbiter) and -EBUSY (the arbiter holds the radio,
			 * or another run does) end the capture; cmd_cap says which.
			 */
			if (ret != -EIO || ring_tot.runs >= RING_RESTARTS) {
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
static int parse_khz(const struct shell *sh, const char *s, uint32_t *khz)
{
	uint32_t whole = 0, frac = 0, scale = 100;
	const char *p = s;

	if (*p < '0' || *p > '9') {
		goto bad;
	}
	for (; *p >= '0' && *p <= '9'; p++) {
		whole = whole * 10U + (uint32_t)(*p - '0');
		if (whole > 100000U) {
			goto bad;
		}
	}
	if (*p == '.') {
		for (p++; *p >= '0' && *p <= '9' && scale > 0U; p++, scale /= 10U) {
			frac += scale * (uint32_t)(*p - '0');
		}
	}
	if (*p != '\0') {
		goto bad;
	}
	*khz = whole * 1000U + frac;
	return 0;
bad:
	shell_error(sh, "bad frequency: %s (MHz, up to 3 decimals)", s);
	return -EINVAL;
}

/* "dB" of a power ratio in tenths, as text (no float printf in the build). */
static void db_str(char *out, size_t n, float ratio)
{
	int t = ratio > 1e-12f ? (int)lroundf(100.0f * log10f(ratio)) : -1200;

	snprintk(out, n, "%s%d.%d", t < 0 ? "-" : "", abs(t) / 10, abs(t) % 10);
}

#if HAS_SX
/* ---- SX1280 ---- */

static int parse_hex(const struct shell *sh, const char *s, uint8_t *out, size_t max, size_t *len)
{
	size_t n = strlen(s);

	if (n == 0U || (n & 1U) != 0U || n / 2U > max || hex2bin(s, n, out, max) != n / 2U) {
		shell_error(sh, "bad payload: even number of hex digits, 1 to %u bytes", U(max));
		return -EINVAL;
	}
	*len = n / 2U;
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
	long bw, sf, cr;
	enum lora_signal_bandwidth bw_enum;

	if (argc != 5) {
		shell_error(sh, "usage: slora sx <MHz> <bw 203|406|812|1625> <sf 5..12> <cr 1..4>");
		return -EINVAL;
	}
	if (parse_khz(sh, argv[1], &khz) != 0 || app_shell_long(sh, argv[2], 1, 2000, &bw) != 0 ||
	    app_shell_long(sh, argv[3], 5, 12, &sf) != 0 ||
	    app_shell_long(sh, argv[4], 1, 4, &cr) != 0) {
		return -EINVAL;
	}
	switch (bw) {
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
		shell_error(sh, "bad bandwidth: %ld (203, 406, 812 or 1625 kHz)", bw);
		return -EINVAL;
	}
	/* The whole channel inside the 2400 to 2483.5 MHz ISM band. */
	if (khz < 2400000U + (uint32_t)bw / 2U + 1U || khz + (uint32_t)bw / 2U + 1U > 2483500U) {
		shell_error(sh, "channel outside 2400 to 2483.5 MHz");
		return -EINVAL;
	}
	sx.cfg.frequency = khz * 1000U;
	sx.cfg.bandwidth = bw_enum;
	sx.bw_arg = (unsigned int)bw;
	sx.cfg.datarate = (enum lora_datarate)sf;
	sx.cfg.coding_rate = (enum lora_coding_rate)cr;
	return sx_apply(sh);
}

/* slora sx ext <implicit 0|1> <len 0..255> <crc 0|1> <iq 0|1> <sync 16 bit> */
static int cmd_sx_ext(const struct shell *sh, size_t argc, char **argv)
{
	long impl, len, crc, iq, sync;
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
	    app_shell_long(sh, argv[4], 0, 1, &iq) != 0 ||
	    app_shell_long(sh, argv[5], 1, 0xffff, &sync) != 0) {
		return -EINVAL;
	}
	sx.ext.implicit_header = impl != 0;
	sx.ext.payload_len = (uint8_t)len;
	sx.ext.crc = crc != 0;
	sx.ext.iq_inverted = iq != 0;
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
	long n, len, gap;
	long sent = 0;
	int ret = 0;

	ARG_UNUSED(argc);
	if (sx_need_ready(sh) != 0 || app_shell_long(sh, argv[1], 1, 1000, &n) != 0 ||
	    app_shell_long(sh, argv[2], 2, PAYLOAD_MAX, &len) != 0 ||
	    app_shell_long(sh, argv[3], 0, 60000, &gap) != 0) {
		return -EINVAL;
	}
	for (long i = 0; i < n; i++) {
		sys_put_be16((uint16_t)i, buf);
		for (long k = 2; k < len; k++) {
			buf[k] = (uint8_t)k;
		}
		ret = sx_send_one(sh, buf, (size_t)len);
		if (ret != 0) {
			break;
		}
		sent++;
		if (gap > 0 && i + 1 < n) {
			k_msleep(gap);
		}
	}
	shell_print(sh, "sendn: sent=%ld of %ld len=%ld airtime_ms=%u ret=%d", sent, n, len,
		    U(lora_airtime(lora, (uint32_t)len)), ret);
	return ret;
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
	enum cap_fmt f;
	bool half = cap_half;

	if (strcmp(argv[1], "s16") == 0) {
		f = FMT_S16;
	} else if (strcmp(argv[1], "s8") == 0) {
		f = FMT_S8;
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
	cap_fmt = f;
	cap_half = half;
	print_rx(sh);
	return 0;
}

/* slora level: raw 10 bit samples at 16 MS/s over some milliseconds. */
static int cmd_level(const struct shell *sh, size_t argc, char **argv)
{
	struct esp_sdr_iq16 *iq = (struct esp_sdr_iq16 *)(void *)cap_buf;
	uint64_t first_ns;
	int64_t sum_i = 0, sum_q = 0;
	uint64_t sum_sq = 0;
	uint32_t peak_sq = 0, max_abs = 0, n = 0;
	char mean_s[16], peak_s[16];
	float mean_i, mean_q, p;
	int ret;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	ret = rx_up(sh);
	if (ret != 0) {
		return ret;
	}
	for (uint32_t b = 0; b < LEVEL_BURSTS; b++) {
		ret = esp_sdr_rx_capture_iq(ESP_SDR_RATE_16MSPS, ESP_SDR_SAMPLES_MAX, iq, &first_ns);
		if (ret != 0) {
			shell_error(sh, "capture failed: %d", ret);
			return ret;
		}
		for (uint32_t k = 0; k < ESP_SDR_SAMPLES_MAX; k++) {
			int32_t i = iq[k].i, q = iq[k].q;
			uint32_t sq = (uint32_t)(i * i + q * q);

			sum_i += i;
			sum_q += q;
			sum_sq += sq;
			peak_sq = MAX(peak_sq, sq);
			max_abs = MAX(max_abs, (uint32_t)MAX(abs(i), abs(q)));
		}
		n += ESP_SDR_SAMPLES_MAX;
	}
	mean_i = (float)sum_i / (float)n;
	mean_q = (float)sum_q / (float)n;
	/* Power without the DC, against a full scale complex tone (|x| = 512). */
	p = (float)sum_sq / (float)n - (mean_i * mean_i + mean_q * mean_q);
	db_str(mean_s, sizeof(mean_s), p / (float)(RAW_FULL_SCALE * RAW_FULL_SCALE));
	db_str(peak_s, sizeof(peak_s),
	       (float)peak_sq / (float)(RAW_FULL_SCALE * RAW_FULL_SCALE));
	shell_print(sh, "level: samples=%u mean_dbfs=%s peak_dbfs=%s max_abs=%u of %d clip=%u "
			"dc_i=%d dc_q=%d gain=%d wideband=1",
		    U(n), mean_s, peak_s, U(max_abs), RAW_FULL_SCALE - 1, max_abs >= 511U,
		    (int)mean_i, (int)mean_q, rx.gain);
	return 0;
}

/* ---- Capture ---- */

/* The sums of what is copied into the capture buffer. */
struct acc {
	uint32_t n, peak;
	uint64_t sum_sq;
};

static void store_s16(struct acc *a, const uint32_t *w, uint32_t n)
{
	uint32_t *d = (uint32_t *)(void *)(cap_buf + (size_t)a->n * 4U);
	uint32_t peak = a->peak;
	uint64_t sq = a->sum_sq;

	for (uint32_t k = 0; k < n; k++) {
		int32_t i = (int16_t)w[k], q = (int16_t)(w[k] >> 16);

		d[k] = w[k];
		peak = MAX(peak, (uint32_t)MAX(abs(i), abs(q)));
		sq += (uint32_t)(i * i + q * q);
	}
	a->peak = peak;
	a->sum_sq = sq;
	a->n += n;
}

/* The int16 words divided by 64 and clamped: the box4 full scale 8192 becomes 128. */
static void store_s8(struct acc *a, const uint32_t *w, uint32_t n)
{
	int8_t *d = (int8_t *)(cap_buf + (size_t)a->n * 2U);
	uint32_t peak = a->peak;
	uint64_t sq = a->sum_sq;

	for (uint32_t k = 0; k < n; k++) {
		int32_t i = (int16_t)w[k], q = (int16_t)(w[k] >> 16);

		peak = MAX(peak, (uint32_t)MAX(abs(i), abs(q)));
		sq += (uint32_t)(i * i + q * q);
		d[2U * k] = (int8_t)CLAMP(i >> 6, -128, 127);
		d[2U * k + 1U] = (int8_t)CLAMP(q >> 6, -128, 127);
	}
	a->peak = peak;
	a->sum_sq = sq;
	a->n += n;
}

static void ring_stop_wait(void)
{
	int tries = 0;

	atomic_set(&stop_req, 1);
	do {
		esp_sdr_ring_stop();
	} while (k_sem_take(&ring_done, K_MSEC(2)) != 0 && ++tries < 1000);
}

/* slora cap <ms> [send <hex>] */
static int cmd_cap(const struct shell *sh, size_t argc, char **argv)
{
	struct esp_sdr_stage_reader rd;
	struct acc acc = {0};
	const bool send = HAS_SX && argc > 2;
	const uint32_t rate = cap_rate_hz();
	const uint32_t max_samples = (uint32_t)(CAP_BYTES / fmt_bytes(cap_fmt));
	uint32_t want, expect = 0, lapped = 0, bad = 0, gaps = 0, lost = 0, first_gap = NO_GAP;
#if HAS_SX
	const uint32_t trig_at = rate / 1000U * CONFIG_APP_CAP_TX_DELAY_MS;
	uint32_t sent_at = 0;
	bool triggered = false;
#endif
	bool first = true;
	char mean_s[16];
	long ms;
	int64_t t_prog;
	int ret = 0;

	ARG_UNUSED(send);
	if (argc != 2 && !(HAS_SX && argc == 4 && strcmp(argv[2], "send") == 0)) {
		shell_error(sh, HAS_SX ? "usage: slora cap <ms> [send <hex>]" : "usage: slora cap <ms>");
		return -EINVAL;
	}
	if (app_shell_long(sh, argv[1], 1, 1000, &ms) != 0) {
		return -EINVAL;
	}
	want = (uint32_t)ms * (rate / 1000U);
	if (want > max_samples) {
		shell_error(sh, "too long: %u ms at most with %s at %u S/s", U(max_samples / (rate / 1000U)),
			    fmt_name[cap_fmt], U(rate));
		return -EINVAL;
	}
#if HAS_SX
	if (send) {
		size_t len;

		if (sx_need_ready(sh) != 0 ||
		    parse_hex(sh, argv[3], tx_buf, SHELL_PAYLOAD_MAX, &len) != 0) {
			return -EINVAL;
		}
		tx_len = (uint32_t)len;
		if (CONFIG_APP_CAP_TX_DELAY_MS + lora_airtime(lora, tx_len) > (uint32_t)ms) {
			shell_warn(sh, "the capture ends before the packet does (%u ms airtime)",
				   U(lora_airtime(lora, tx_len)));
		}
	}
#endif
	ret = rx_up(sh);
	if (ret != 0) {
		return ret;
	}
	/* The shell thread drains the stage on CPU 0. */
	if (!shell_pinned) {
		app_cpu_pin_self(0);
		shell_pinned = true;
	}
	cap.valid = false;

	esp_sdr_stage_init(cap_half);
	esp_sdr_stage_reader_init(&rd);
	atomic_set(&stop_req, 0);
	k_sem_reset(&ring_done);
#if HAS_SX
	k_sem_reset(&tx_done);
#endif
	k_sem_give(&ring_go);

	t_prog = k_uptime_get();
	while (acc.n < want) {
		const uint32_t *w;
		uint64_t index;
		uint32_t got;

		if (k_sem_count_get(&ring_done) != 0U) {
			if (ring_tot.ret == -EBUSY) {
				shell_error(sh, "ring refused: the radio is busy (arbiter or another run)");
				ret = -EBUSY;
			} else if (ring_tot.status == ESP_SDR_RING_WINDOW) {
				/* Not a failure of the ring: the radio window ended. */
				shell_warn(sh, "radio window ended, capture is short");
				ret = -ECANCELED;
			} else {
				shell_error(sh, "ring ended early: ret=%d status=%d", ring_tot.ret,
					    (int)ring_tot.status);
				ret = -EIO;
			}
			break;
		}
#if HAS_SX
		if (send && !triggered && esp_sdr_stage_written() >= trig_at &&
		    esp_sdr_stage_written() != 0U) {
			triggered = true;
			sent_at = esp_sdr_stage_written();
			k_sem_give(&tx_go);
		}
#endif
		got = esp_sdr_stage_peek(&rd, &w, &index, MIN(DRAIN_CHUNK, want - acc.n));
		if (got == 0U) {
			if (k_uptime_get() - t_prog > 200) {
				shell_error(sh, "no samples for 200 ms");
				ret = -ETIMEDOUT;
				break;
			}
			k_busy_wait(50);
			continue;
		}
		t_prog = k_uptime_get();
		if (!first && index != expect) {
			gaps++;
			lost += (uint32_t)(index - expect);
			first_gap = MIN(first_gap, acc.n);
		}
		if (first) {
			/* The host waits for this line before it commands the SX1280's send. */
			shell_print(sh, "cap: running");
		}
		first = false;
		expect = (uint32_t)index + got;
		if (cap_fmt == FMT_S16) {
			store_s16(&acc, w, got);
		} else {
			store_s8(&acc, w, got);
		}
		if (!esp_sdr_stage_advance(&rd, got)) {
			bad++;
		}
	}
	lapped = rd.lapped;
	ring_stop_wait();
#if HAS_SX
	/* The send may still be on air, or not started if the capture was short. */
	if (send && triggered) {
		(void)k_sem_take(&tx_done, K_MSEC(2U * lora_airtime(lora, tx_len) + 1000U));
	} else if (send) {
		tx_ret = -ECANCELED;
	}
#endif

	cap.samples = acc.n;
	cap.fmt = cap_fmt;
	cap.rate_hz = rate;
	cap.freq_khz = rx.centre_khz;
	cap.gain = rx.gain;
	cap.bytes = acc.n * (uint32_t)fmt_bytes(cap_fmt);
	cap.gaps = gaps + bad;
	cap.first_gap = first_gap;
	cap.crc = crc32_ieee(cap_buf, cap.bytes);
	cap.valid = acc.n != 0U;

	db_str(mean_s, sizeof(mean_s),
	       acc.n != 0U ? (float)acc.sum_sq / (float)acc.n /
				     ((float)STAGE_FULL_SCALE * (float)STAGE_FULL_SCALE)
			   : 0.0f);
	shell_print(sh, "cap: samples=%u fmt=%s rate=%u us=%u gaps=%u lost=%u first_gap=%d "
			"lapped=%u bad=%u",
		    U(acc.n), fmt_name[cap_fmt], U(rate), U((uint64_t)acc.n * 1000000U / rate),
		    U(gaps), U(lost), first_gap == NO_GAP ? -1 : (int)first_gap, U(lapped), U(bad));
	shell_print(sh, "cap: ring_ret=%d status=%d runs=%u units=%u abandoned=%u lost_pairs=%u "
			"late_max=%u cycles_x100=%u",
		    ring_tot.ret, (int)ring_tot.status, U(ring_tot.runs), U(ring_tot.units),
		    U(ring_tot.abandoned), U(ring_tot.lost_pairs), U(ring_tot.late_max),
		    U(ring_tot.cycles_x100));
	shell_print(sh, "cap: peak=%u of %u mean_dbfs=%s centre_khz=%u gain=%d", U(acc.peak),
		    U(STAGE_FULL_SCALE), mean_s, U(rx.centre_khz), rx.gain);
#if HAS_SX
	if (send) {
		shell_print(sh, "cap: send triggered=%u at_sample=%u send_ret=%d len=%u airtime_ms=%u",
			    triggered, U(sent_at), tx_ret, U(tx_len), U(lora_airtime(lora, tx_len)));
	}
#endif
	shell_print(sh, "cap: crc=0x%08x bytes=%u ret=%d", U(cap.crc), U(cap.bytes), ret);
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
	uint8_t h[DUMP_HDR_LEN];

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!cap.valid) {
		shell_error(sh, "no capture");
		return -ENODATA;
	}
	memcpy(h, "LCAP", 4);
	sys_put_le16(1, &h[4]);
	sys_put_le16(DUMP_HDR_LEN, &h[6]);
	sys_put_le32(cap.bytes, &h[8]);
	sys_put_le32(cap.samples, &h[12]);
	sys_put_le32(cap.rate_hz, &h[16]);
	sys_put_le32(cap.freq_khz, &h[20]);
	sys_put_le16((uint16_t)(int16_t)cap.gain, &h[24]);
	h[26] = (uint8_t)cap.fmt;
	h[27] = cap.gaps != 0U ? 1U : 0U;
	sys_put_le32(cap.gaps, &h[28]);
	sys_put_le32(cap.first_gap, &h[32]);
	sys_put_le32(cap.crc, &h[36]);
	sys_put_le32(crc32_ieee(h, 40), &h[40]);
	/* The text before the frame ends the shell's own line handling. */
	shell_print(sh, "dump: bytes=%u", U(cap.bytes));
	z_shell_write(sh, h, sizeof(h));
	for (uint32_t off = 0; off < cap.bytes; off += DUMP_CHUNK) {
		z_shell_write(sh, cap_buf + off, MIN(DUMP_CHUNK, cap.bytes - off));
	}
	shell_print(sh, "\ndump: end");
	return 0;
}

/* ---- Housekeeping ---- */

extern int _ext_ram_bss_start, _ext_ram_bss_end, _ext_ram_heap_start, _ext_ram_heap_end;

static int cmd_mem(const struct shell *sh, size_t argc, char **argv)
{
	extern struct k_heap _system_heap;
	struct sys_memory_stats hs;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (sys_heap_runtime_stats_get(&_system_heap.heap, &hs) != 0) {
		shell_error(sh, "no heap stats");
		return -EIO;
	}
	shell_print(sh, "system heap: %u allocated, %u free, %u peak", U(hs.allocated_bytes),
		    U(hs.free_bytes), U(hs.max_allocated_bytes));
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
	(void)k_thread_cpu_pin(&ring_thread, 1);
	k_thread_start(&ring_thread);

#if HAS_SX
	k_thread_create(&tx_thread, tx_stack, K_KERNEL_STACK_SIZEOF(tx_stack), tx_fn, NULL, NULL,
			NULL, K_PRIO_PREEMPT(5), 0, K_FOREVER);
	k_thread_name_set(&tx_thread, "lora_tx");
	(void)k_thread_cpu_pin(&tx_thread, 0);
	k_thread_start(&tx_thread);
#endif
	return 0;
}
