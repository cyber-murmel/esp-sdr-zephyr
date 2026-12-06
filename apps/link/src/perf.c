/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * iperf style throughput test over the MAC, on the "link" shell command:
 *
 *   link server [-i <s>] | link server stop
 *   link client <addr> [-t <s>] [-m qpsk|16qam|...|4096qam] [-f rs|hamming|none] [-s <us>]
 *               [-n <units>] [-w 1|2]
 *               [-b <kbit/s>] [-i <s>]
 *   link stop | status | cal | set <key> <value> | dump [<ms>]
 *
 * The client sends test frames as fast as the MAC goes (or at -b), the
 * server counts what arrives; both print one line per interval and a total.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/sys_heap.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_place.h>

#include <esp_attr.h>

#include "app_crash.h"
#include "mac.h"
#include "ofdm_frame.h"
#include "qam.h"

static const char *const fec_names[QAM_FECS] = {"rs", "hamming", "none"};
static const char *const mod_names[QAM_MODS] = {"qpsk",   "16qam",   "64qam",
							      "256qam", "1024qam", "4096qam"};

enum role {
	ROLE_NONE,
	ROLE_CLIENT,
	ROLE_SERVER,
};

static struct {
	enum role role;
	const struct shell *sh;
	uint32_t interval_ms;
	int64_t start_ms, last_ms;
	struct mac_stats first, prev;
} rep;

/*
 * Reports print from their own thread: shell output blocks while the host
 * does not read the port, which must not stall the system work queue (USB
 * runs there, and the liveness watchdog is fed from it).
 */
#define REPORT_STACK_SIZE 2048
#define REPORT_PRIORITY   K_PRIO_PREEMPT(13)

K_THREAD_STACK_DEFINE(report_stack, REPORT_STACK_SIZE);
static struct k_thread report_thread;
static K_SEM_DEFINE(report_kick, 0, 1);

static double mbit(uint64_t bytes, int64_t elapsed_ms)
{
	return elapsed_ms > 0 ? (double)bytes * 8.0 / (double)elapsed_ms / 1000.0 : 0.0;
}

static void print_client(const struct mac_stats *first, const struct mac_stats *last, int64_t from_ms,
			 int64_t to_ms, const char *tag)
{
	uint64_t bytes = last->tx_bytes_acked - first->tx_bytes_acked;
	uint32_t sent = last->tx_attempts - first->tx_attempts, acked = last->tx_acked - first->tx_acked;

	shell_print(rep.sh,
		    "[client]%s %5.1f-%5.1f s %8.1f KB %7.3f Mbit/s  acked %u/%u sent, "
		    "dropped %u, busy %u, backoff %u",
		    tag, (double)(from_ms - rep.start_ms) / 1000.0, (double)(to_ms - rep.start_ms) / 1000.0,
		    (double)bytes / 1000.0, mbit(bytes, to_ms - from_ms), acked, sent,
		    last->tx_dropped - first->tx_dropped, last->cca_busy - first->cca_busy,
		    last->backoff_slots - first->backoff_slots);
}

static void print_server(const struct mac_stats *first, const struct mac_stats *last, int64_t from_ms,
			 int64_t to_ms, const char *tag)
{
	uint64_t bytes = last->rx_bytes - first->rx_bytes;
	uint32_t received = last->rx_ok - first->rx_ok, lost = last->rx_lost - first->rx_lost;
	uint32_t mer_count = last->mer_n - first->mer_n;
	double mer = mer_count ? (double)(last->mer_cdb_sum - first->mer_cdb_sum) / 100.0 / mer_count : 0.0;
	double cfo = mer_count ? (double)(last->cfo_hz_sum - first->cfo_hz_sum) / 1000.0 / mer_count : 0.0;

	shell_print(rep.sh,
		    "[server]%s %5.1f-%5.1f s %8.1f KB %7.3f Mbit/s  frames %u, lost %u (%.1f%%), "
		    "dup %u, errors %u hdr %u data, MER %.1f dB, cfo %.1f kHz, FEC fixed %u",
		    tag, (double)(from_ms - rep.start_ms) / 1000.0, (double)(to_ms - rep.start_ms) / 1000.0,
		    (double)bytes / 1000.0, mbit(bytes, to_ms - from_ms), received, lost,
		    received + lost ? 100.0 * lost / (received + lost) : 0.0, last->rx_dup - first->rx_dup,
		    last->rx_hdr_err - first->rx_hdr_err, last->rx_data_err - first->rx_data_err, mer, cfo,
		    last->corrected - first->corrected);
}

/* One report; false once the role has ended. */
static bool report(void)
{
	struct mac_stats now;
	int64_t now_ms = k_uptime_get();

	if (rep.role == ROLE_NONE) {
		return false;
	}
	link_mac_get_stats(&now);
	if (rep.role == ROLE_CLIENT) {
		print_client(&rep.prev, &now, rep.last_ms, now_ms, "");
		if (!link_mac_client_active()) {
			/* The last frame went out before this report: end there. */
			print_client(&rep.first, &now, rep.start_ms,
				     MIN(now_ms, link_mac_client_end_ms()), " total");
			rep.role = ROLE_NONE;
			return false;
		}
	} else {
		print_server(&rep.prev, &now, rep.last_ms, now_ms, "");
	}
	rep.prev = now;
	rep.last_ms = now_ms;
	return true;
}

static void report_loop(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		int64_t next;

		(void)k_sem_take(&report_kick, K_FOREVER);
		next = rep.start_ms;
		do {
			next += rep.interval_ms;
			/* A kick restarts the schedule (new role or stop). */
			if (k_sem_take(&report_kick, K_TIMEOUT_ABS_MS(next)) == 0) {
				k_sem_give(&report_kick);
				break;
			}
		} while (report());
	}
}

static void report_start(const struct shell *sh, enum role role, uint32_t interval_ms)
{
	rep.role = role;
	rep.sh = sh;
	rep.interval_ms = interval_ms;
	rep.start_ms = rep.last_ms = k_uptime_get();
	link_mac_get_stats(&rep.first);
	rep.prev = rep.first;
	k_sem_give(&report_kick);
}

static int parse_u32(const char *text, uint32_t *value)
{
	char *end;
	unsigned long parsed = strtoul(text, &end, 0);

	if (*text == '\0' || *end != '\0') {
		return -EINVAL;
	}
	*value = (uint32_t)parsed;
	return 0;
}

/* Seconds with an optional fraction, as ms. */
static int parse_ms(const char *text, uint32_t *millis)
{
	char *end;
	double seconds = strtod(text, &end);

	if (*text == '\0' || *end != '\0' || seconds < 0.0 || seconds > 86400.0) {
		return -EINVAL;
	}
	*millis = (uint32_t)(seconds * 1000.0);
	return 0;
}

static int cmd_server(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t interval = 1000;
	struct mac_cfg config;

	if (argc > 1 && strcmp(argv[1], "stop") == 0) {
		if (rep.role == ROLE_SERVER) {
			struct mac_stats now;

			link_mac_get_stats(&now);
			/* Up to the last frame: the client stopped before the server. */
			print_server(&rep.first, &now, rep.start_ms,
				     now.rx_last_ms > rep.start_ms ? now.rx_last_ms : k_uptime_get(),
				     " total");
			rep.role = ROLE_NONE;
		}
		return 0;
	}
	for (size_t i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-i") == 0 && i + 1 < argc &&
		    parse_ms(argv[++i], &interval) == 0 && interval >= 100) {
			continue;
		}
		shell_error(sh, "bad argument %s", argv[i]);
		return -EINVAL;
	}
	link_mac_get_cfg(&config);
	shell_print(sh, "server on address 0x%02x, reports every %u ms", config.addr, interval);
	report_start(sh, ROLE_SERVER, interval);
	return 0;
}

struct client_opts {
	uint32_t dst, duration, interval, ncw, rate, window, stream;
	enum qam_mod mod;
	unsigned int fec;
};

static int parse_fec(enum mac_phy phy, const char *val, unsigned int *fec)
{
	if (phy == MAC_PHY_OFDM) {
		/* The OFDM codes: rs, none, bch<t>-<bytes> (ofdm_frame.h). */
		int code = ofdm_fec_parse(val);

		if (code < 0) {
			return -EINVAL;
		}
		*fec = (unsigned int)code;
		return 0;
	}
	for (int code = 0; code < QAM_FECS; code++) {
		if (strcmp(val, fec_names[code]) == 0) {
			*fec = (unsigned int)code;
			return 0;
		}
	}
	return -EINVAL;
}

static int parse_mod(const char *val, enum qam_mod *mod)
{
	for (int index = 0; index < QAM_MODS; index++) {
		if (strcmp(val, mod_names[index]) == 0) {
			*mod = (enum qam_mod)index;
			return 0;
		}
	}
	return -EINVAL;
}

/* One "-x value" option of "link client". */
static int parse_client_opt(enum mac_phy phy, const char *opt, const char *val,
			    struct client_opts *opts)
{
	int ret;

	if (val == NULL) {
		return -EINVAL;
	}
	if (strcmp(opt, "-t") == 0) {
		return parse_ms(val, &opts->duration);
	} else if (strcmp(opt, "-i") == 0) {
		ret = parse_ms(val, &opts->interval);
		return ret == 0 && opts->interval < 100 ? -EINVAL : ret;
	} else if (strcmp(opt, "-n") == 0) {
		return parse_u32(val, &opts->ncw);
	} else if (strcmp(opt, "-w") == 0) {
		return parse_u32(val, &opts->window);
	} else if (strcmp(opt, "-b") == 0) {
		return parse_u32(val, &opts->rate);
	} else if (strcmp(opt, "-s") == 0) {
		return parse_u32(val, &opts->stream);
	} else if (strcmp(opt, "-f") == 0) {
		return parse_fec(phy, val, &opts->fec);
	} else if (strcmp(opt, "-m") == 0) {
		return parse_mod(val, &opts->mod);
	}
	return -EINVAL;
}

static void print_client_start(const struct shell *sh, enum mac_phy phy,
			       const struct client_opts *opts)
{
	const char *tail = opts->duration == 0 ? " (until stopped)" : "";

	if (phy == MAC_PHY_OFDM) {
		shell_print(sh, "client to 0x%02x: OFDM %s, %s, %u B per frame, %u ms%s", opts->dst,
			    mod_names[opts->mod], ofdm_fec_name(opts->fec),
			    (unsigned int)link_mac_frame_bytes_fec(opts->mod, opts->fec), opts->duration, tail);
	} else {
		struct qam_hdr header = {.mod = opts->mod, .fec = (uint8_t)opts->fec, .ncw = opts->ncw,
				    .full = opts->ncw == 0, .pair = opts->window == 2};

		shell_print(sh, "client to 0x%02x: %s, %s, %s, %u x %u B per transmission, %u ms%s",
			    opts->dst, mod_names[opts->mod], fec_names[opts->fec],
			    opts->ncw == 0 ? "full frames" : "whole units", opts->window,
			    (unsigned int)qam_hdr_payload_bytes(&header), opts->duration, tail);
	}
}

static int cmd_client(const struct shell *sh, size_t argc, char **argv)
{
	struct client_opts opts = {.duration = 10000, .interval = 1000, .window = 2,
				.mod = QAM_QAM16, .fec = QAM_FEC_RS};
	struct mac_cfg config;
	int ret;

	link_mac_get_cfg(&config);
	if (argc < 2 || parse_u32(argv[1], &opts.dst) != 0 || opts.dst > 0xff) {
		shell_error(sh, "usage: link client <addr> [-t s] [-m mod] [-f fec] [-n units] [-w 1|2] [-b kbit/s] [-s us] [-i s]");
		return -EINVAL;
	}
	for (size_t i = 2; i < argc; i += 2) {
		const char *val = i + 1 < argc ? argv[i + 1] : NULL;

		if (parse_client_opt(config.phy, argv[i], val, &opts) != 0) {
			shell_error(sh, "bad argument %s", argv[i]);
			return -EINVAL;
		}
	}
	ret = link_mac_client_start((uint8_t)opts.dst, opts.mod, opts.fec, opts.ncw, opts.window, opts.duration,
				    opts.rate, opts.stream);
	if (ret != 0 && config.phy == MAC_PHY_OFDM) {
		shell_error(sh, "no OFDM frame for %s with %s (ofdm set: the layout)",
			    mod_names[opts.mod], ofdm_fec_name(opts.fec));
		return ret;
	} else if (ret != 0) {
		shell_error(sh, "%s with %s takes 1 to %u units, window 1 or 2", mod_names[opts.mod],
			    fec_names[opts.fec], qam_ncw_max(opts.mod, (enum qam_fec)opts.fec));
		return ret;
	}
	print_client_start(sh, config.phy, &opts);
	report_start(sh, ROLE_CLIENT, opts.interval);
	return 0;
}

static int cmd_stop(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	link_mac_client_stop();
	if (rep.role == ROLE_SERVER) {
		return cmd_server(sh, 2, (char *[]){"server", "stop"});
	}
	return 0;
}

ESP_SDR_CODE(COLD, cmd_status)
static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct mac_cfg config;
	struct mac_stats stats;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	link_mac_get_cfg(&config);
	link_mac_get_stats(&stats);
	uint32_t cause = 0;

	(void)hwinfo_get_reset_cause(&cause);
	shell_print(sh, "addr 0x%02x, %u MHz, tx gain %d, rx gain %d, bw %d MHz, cbw %d, amp %d, "
		    "%u samples/symbol, up %lld s, reset cause 0x%x",
		    config.addr, config.freq_mhz, config.tx_gain, config.rx_gain, config.bw_mhz, config.cbw, config.amp, QAM_SPS,
		    k_uptime_get() / 1000, cause);
	shell_print(sh, "air data %u us, ack %u us, ack timeout %u us, cca +%d dB over %.1f",
		    config.data_air_us, config.ack_air_us, config.ack_timeout_us, config.cca_db,
		    (double)link_mac_noise_floor());
	shell_print(sh, "difs %u, cw %u..%u, retries %u, turnaround %u us%s", config.difs, config.cw_min,
		    config.cw_max, config.retries, config.turn_us, config.turn_retune ? " with retune" : "");
	shell_print(sh, "tx: frames %u, sent %u, acked %u, dropped %u, %llu B acked",
		    stats.tx_frames, stats.tx_attempts, stats.tx_acked, stats.tx_dropped, stats.tx_bytes_acked);
	shell_print(sh, "rx: triggers %u, none %u, hdr err %u, data err %u, ok %u, dup %u, "
		    "lost %u, other %u, acks sent %u rx %u",
		    stats.rx_triggers, stats.rx_none, stats.rx_hdr_err, stats.rx_data_err, stats.rx_ok, stats.rx_dup,
		    stats.rx_lost, stats.rx_other, stats.acks_sent, stats.acks_rx);
	shell_print(sh, "timing: build %llu us, decode %llu us avg %u max, tx on %llu off %llu us, "
		    "sense %llu us",
		    stats.build_n ? stats.build_us_sum / stats.build_n : 0,
		    stats.decode_n ? stats.decode_us_sum / stats.decode_n : 0, stats.decode_us_max,
		    stats.tx_switches ? stats.tx_on_us_sum / stats.tx_switches : 0,
		    stats.tx_switches ? stats.tx_off_us_sum / stats.tx_switches : 0,
		    stats.sense_n ? stats.sense_us_sum / stats.sense_n : 0);
	if (stats.pair_n > 0) {
		shell_print(sh, "pairs %u: second frame (this CPU) %llu us, first payload (other CPU) %llu us, both %llu us", stats.pair_n,
			    stats.pair_a_us_sum / stats.pair_n, stats.pair_b_us_sum / stats.pair_n,
			    stats.pair_us_sum / stats.pair_n);
	}
	{
		struct esp_sdr_stats engine;

		esp_sdr_get_stats(&engine);
		shell_print(sh, "engine: %u transmissions, rx gain re-forced %u times (%u us each)",
			    engine.dac_sessions, engine.gain_refreshed, engine.gain_apply_us);
	}
	if (stats.build_prof_n > 0 && config.phy == MAC_PHY_OFDM) {
		shell_print(sh, "build stages avg us (OFDM): coding %llu, symbols %llu (the rest of the "
			    "build: the test data)",
			    stats.build_prof_us[0] / stats.build_prof_n, stats.build_prof_us[1] / stats.build_prof_n);
	}
	if (stats.decode_n > 0 && config.phy == MAC_PHY_OFDM) {
		shell_print(sh, "decode stages avg us (OFDM): search %llu, channel+header %llu, "
			    "payload %llu, fec %llu; engine window %u us",
			    stats.prof_us[0] / stats.decode_n, stats.prof_us[1] / stats.decode_n,
			    stats.prof_us[4] / stats.decode_n, stats.prof_us[5] / stats.decode_n,
			    stats.window_engine_us);
	} else if (stats.decode_n > 0) {
		shell_print(sh, "decode stages avg us: search %llu, fine %llu, train %llu, header %llu, "
			    "payload %llu, fec %llu; engine sense %u window %u us",
			    stats.prof_us[0] / stats.decode_n, stats.prof_us[1] / stats.decode_n,
			    stats.prof_us[2] / stats.decode_n, stats.prof_us[3] / stats.decode_n,
			    stats.prof_us[4] / stats.decode_n, stats.prof_us[5] / stats.decode_n,
			    stats.sense_engine_us, stats.window_engine_us);
	}
	(void)app_crash_print(sh);
	for (int mod_index = 0; mod_index < QAM_MODS; mod_index++) {
		char line[128];
		int len = snprintf(line, sizeof(line), "%-7s", mod_names[mod_index]);

		for (int fec_index = 0; fec_index < QAM_FECS && len < (int)sizeof(line); fec_index++) {
			unsigned int units = qam_ncw_max((enum qam_mod)mod_index, (enum qam_fec)fec_index);

			len += snprintf(&line[len], sizeof(line) - len, "  %s %4u B (%u units %u B)",
					fec_names[fec_index],
					(unsigned int)qam_full_payload_bytes((enum qam_mod)mod_index,
									     (enum qam_fec)fec_index),
					units, (unsigned int)qam_payload_bytes((enum qam_fec)fec_index, units));
		}
		shell_print(sh, "%s", line);
	}
	return 0;
}

static int cmd_clear(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(sh);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	link_mac_clear_stats();
	return 0;
}

static int cmd_cal(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (link_mac_calibrate() != 0) {
		shell_error(sh, "calibration timed out");
		return -ETIMEDOUT;
	}
	shell_print(sh, "noise floor %.1f", (double)link_mac_noise_floor());
	return 0;
}

static int cmd_set(const struct shell *sh, size_t argc, char **argv)
{
	struct mac_cfg config;
	long value;
	char *end;

	if (argc == 1 || (argc - 1U) % 2U != 0U) {
		shell_print(sh, "usage: set <key> <value> [<key> <value> ...], applied together; keys:");
		shell_print(sh, "  phy (0 qam, 1 ofdm) freq txgain rxgain (auto|<index>) avg bw cbw txlpf "
				"txlpf2 amp air ackair acktimeout turn retune cca difs cwmin cwmax retries addr");
		return argc == 1 ? 0 : -EINVAL;
	}
	link_mac_get_cfg(&config);
	for (size_t arg = 1; arg + 1U < argc; arg += 2U) {
		const char *key = argv[arg], *val = argv[arg + 1U];

		if (strcmp(key, "rxgain") == 0 && strcmp(val, "auto") == 0) {
			value = -1; /* the hardware AGC */
		} else {
			value = strtol(val, &end, 0);
			if (*val == '\0' || *end != '\0') {
				shell_error(sh, "bad value %s for %s", val, key);
				return -EINVAL;
			}
		}
		if (strcmp(key, "freq") == 0) {
			config.freq_mhz = (uint32_t)value;
		} else if (strcmp(key, "txgain") == 0) {
			config.tx_gain = (int)value;
		} else if (strcmp(key, "rxgain") == 0) {
			config.rx_gain = (int)value;
		} else if (strcmp(key, "txlpf") == 0) {
			config.tx_lpf_a = (int)value;
		} else if (strcmp(key, "txlpf2") == 0) {
			config.tx_lpf_b = (int)value;
		} else if (strcmp(key, "phy") == 0) {
			config.phy = (int)value;
		} else if (strcmp(key, "avg") == 0) {
			config.avg = (int)value;
		} else if (strcmp(key, "cbw") == 0) {
			config.cbw = (int)value;
		} else if (strcmp(key, "bw") == 0) {
			config.bw_mhz = (int)value;
		} else if (strcmp(key, "amp") == 0) {
			config.amp = (int)value;
		} else if (strcmp(key, "air") == 0) {
			config.data_air_us = (uint32_t)value;
		} else if (strcmp(key, "ackair") == 0) {
			config.ack_air_us = (uint32_t)value;
		} else if (strcmp(key, "acktimeout") == 0) {
			config.ack_timeout_us = (uint32_t)value;
		} else if (strcmp(key, "turn") == 0) {
			config.turn_us = (uint32_t)value;
		} else if (strcmp(key, "retune") == 0) {
			config.turn_retune = value != 0;
		} else if (strcmp(key, "cca") == 0) {
			config.cca_db = (int)value;
		} else if (strcmp(key, "difs") == 0) {
			config.difs = (uint8_t)value;
		} else if (strcmp(key, "cwmin") == 0) {
			config.cw_min = (uint16_t)value;
		} else if (strcmp(key, "cwmax") == 0) {
			config.cw_max = (uint16_t)value;
		} else if (strcmp(key, "retries") == 0) {
			config.retries = (uint8_t)value;
		} else if (strcmp(key, "addr") == 0 && value >= 0 && value < MAC_ADDR_BROADCAST) {
			config.addr = (uint8_t)value;
		} else {
			shell_error(sh, "unknown key %s", key);
			return -EINVAL;
		}
	}
	if (link_mac_set_cfg(&config) != 0) {
		shell_error(sh, "rejected");
		return -EINVAL;
	}
	return 0;
}

/* Internal RAM read speed: 4096 reads over 1024 words. */
static ESP_SDR_DATA(SCRATCH, bench_ram) uint32_t bench_ram[1024];
static ESP_SDR_DATA_F(SCRATCH, bench_high, NOINIT) uint32_t bench_high[1024];

struct noise_decode {
	const struct esp_sdr_rx_burst *b;
	struct qam_rx_info info;
	uint32_t cycles;
	int ret;
};

/* A decode of noise on the paused MAC thread (link_mac_run_paused()), with the decoder's stack. */
static void noise_decode(void *arg)
{
	/* PSRAM: internal RAM is short with both dump banks reserved. */
	static ESP_SDR_DATA(BULK, rx) struct qam_rx rx;
	static ESP_SDR_DATA(BULK, cw) uint8_t cw[QAM_RX_CW_BYTES];
	struct noise_decode *job = arg;
	struct qam_hdr header;
	uint32_t start;

	rx.cw = cw;
	start = k_cycle_get_32();
	job->ret = qam_rx_decode(&rx, job->b->words, job->b->count, &header, &job->info);
	job->cycles = k_cycle_get_32() - start;
}

static uint32_t bench_reads(const struct shell *sh, const char *what, const volatile uint32_t *src,
			    uint32_t acc)
{
	uint32_t start = k_cycle_get_32();

	for (int i = 0; i < 4096; i++) {
		acc += src[i & 1023];
	}
	shell_print(sh, "4096 %s: %u cycles", what, k_cycle_get_32() - start);
	return acc;
}

static void bench_capture(const struct shell *sh, struct esp_sdr_rx_burst *burst)
{
	uint32_t start = k_cycle_get_32();
	int ret = esp_sdr_rx_capture(ESP_SDR_RATE_80MSPS, 1024, burst);
	uint32_t stop = k_cycle_get_32();

	shell_print(sh, "capture 1024: %u us (engine %u us, ret %d)",
		    k_cyc_to_us_floor32(stop - start), burst->elapsed_us, ret);
	start = k_cycle_get_32();
	(void)esp_sdr_rx_capture(ESP_SDR_RATE_80MSPS, 16380, burst);
	stop = k_cycle_get_32();
	shell_print(sh, "capture 16380: %u us (engine %u us)", k_cyc_to_us_floor32(stop - start),
		    burst->elapsed_us);
}

/* Bank, RAM and float timings; the bank and RAM reads sum into one value so they stay live. */
static void bench_memory(const struct shell *sh, const struct esp_sdr_rx_burst *burst)
{
	volatile float factor = 1.0001f;
	float value = 1.0f;
	uint32_t acc = 0, start, stop;

	start = k_cycle_get_32();
	for (int i = 0; i < 4096; i++) {
		acc += burst->words[i * 4];
	}
	stop = k_cycle_get_32();
	shell_print(sh, "4096 bank reads: %u cycles (%u)", stop - start, acc);
	acc = bench_reads(sh, "ram reads", (volatile uint32_t *)bench_ram, acc);
	acc = bench_reads(sh, "high ram reads", (volatile uint32_t *)bench_high, acc);
	{
		uint32_t key = arch_irq_lock();

		start = k_cycle_get_32();
		for (int i = 0; i < 4096; i++) {
			acc += ((volatile uint32_t *)bench_ram)[i & 1023];
		}
		stop = k_cycle_get_32();
		arch_irq_unlock(key);
		shell_print(sh, "4096 ram reads, irqs locked: %u cycles", stop - start);
	}
	start = k_cycle_get_32();
	for (int i = 0; i < 4096; i++) {
		value = value * factor + 0.5f;
	}
	stop = k_cycle_get_32();
	shell_print(sh, "4096 float madd: %u cycles (%d)", stop - start, (int)value);
	start = k_cycle_get_32();
	value = qam_rx_power(burst->words, 1024);
	stop = k_cycle_get_32();
	shell_print(sh, "power 1024: %u cycles (%d)", stop - start, (int)value);
	start = k_cycle_get_32();
	for (int i = 0; i < 4096; i++) {
		acc += burst->words[i * 4];
	}
	stop = k_cycle_get_32();
	shell_print(sh, "4096 bank reads again: %u cycles (%u)", stop - start, acc);
}

/* bench <rate 0|1> <us>: one loop session on bank 1 at 80 or 40 MS/s. */
static void bench_tx_loop(const struct shell *sh, size_t argc, char **argv)
{
	enum esp_sdr_rate rate = argv[1][0] == '1' ? ESP_SDR_RATE_40MSPS : ESP_SDR_RATE_80MSPS;
	uint32_t wait_us = argc > 2 ? (uint32_t)atoi(argv[2]) : 700U;
	size_t words;
	uint32_t *bank = esp_sdr_tx_loop_buf(1, &words);
	uint32_t start, stop;
	int ret;

	for (size_t i = 0; i < 4096; i++) {
		bank[i] = 0;
	}
	start = k_cycle_get_32();
	ret = esp_sdr_tx_loop_begin(rate);
	stop = k_cycle_get_32();
	shell_print(sh, "tx begin %d: %u us", ret, k_cyc_to_us_floor32(stop - start));
	if (ret == 0) {
		(void)esp_sdr_tx_loop_start(1, 4096);
		k_busy_wait(wait_us);
		start = k_cycle_get_32();
		esp_sdr_tx_loop_end();
		stop = k_cycle_get_32();
		shell_print(sh, "tx end: %u us", k_cyc_to_us_floor32(stop - start));
	}
}

static int cmd_bench(const struct shell *sh, size_t argc, char **argv)
{
	struct esp_sdr_rx_burst burst;
	struct noise_decode job = {.b = &burst};
	int ret;

	link_mac_pause(true);
	bench_capture(sh, &burst);
	bench_memory(sh, &burst);
	(void)esp_sdr_rx_capture(ESP_SDR_RATE_80MSPS, 16380, &burst);
	ret = link_mac_run_paused(noise_decode, &job);
	if (ret == 0) {
		ret = job.ret;
	}
	shell_print(sh, "decode noise: %u us, ret %d, stages %u %u cycles",
		    k_cyc_to_us_floor32(job.cycles), ret, job.info.prof[0], job.info.prof[1]);
	shell_print(sh, "cycle clock %u Hz, cpu %d", sys_clock_hw_cycles_per_sec(),
		    arch_curr_cpu()->id);
	if (argc > 1) {
		bench_tx_loop(sh, argc, argv);
	}
	link_mac_pause(false);
	return 0;
}

static int cmd_decode(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	link_mac_pause(true);
	for (int mod_index = 0; mod_index < QAM_MODS; mod_index++) {
		struct qam_rx_info info = {0};
		uint32_t build_us = 0, decode_us = 0;
		int ret = link_mac_bench_decode((enum qam_mod)mod_index, &info, &build_us, &decode_us);

		if (ret == -ENODEV || ret == -ETIMEDOUT) {
			shell_error(sh, "the MAC thread runs the decoder and is not running (%d)", ret);
			break;
		}
		shell_print(sh, "%-7s build %5u us, decode %5u us (ret %d, MER %.1f dB): search %u "
			    "fine %u train %u header %u payload %u fec %u us",
			    mod_names[mod_index], build_us, decode_us, ret, (double)info.mer_db,
			    k_cyc_to_us_floor32(info.prof[0]), k_cyc_to_us_floor32(info.prof[1]),
			    k_cyc_to_us_floor32(info.prof[2]), k_cyc_to_us_floor32(info.prof[3]),
			    k_cyc_to_us_floor32(info.prof[4]), k_cyc_to_us_floor32(info.prof[5]));
	}
	link_mac_pause(false);
	return 0;
}

static int cmd_mem(const struct shell *sh, size_t argc, char **argv)
{
	struct sys_memory_stats stats;
	extern struct sys_heap _system_heap;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (sys_heap_runtime_stats_get(&_system_heap, &stats) == 0) {
		shell_print(sh, "system heap: %u used, %u free, %u peak", (unsigned int)stats.allocated_bytes,
			    (unsigned int)stats.free_bytes, (unsigned int)stats.max_allocated_bytes);
	}
	return 0;
}

static int cmd_reg(const struct shell *sh, size_t argc, char **argv)
{
	if (argc == 3) {
		esp_sdr_bbtop_write((unsigned int)strtoul(argv[1], NULL, 0),
				    (unsigned int)strtoul(argv[2], NULL, 0));
		return 0;
	}
	for (unsigned int reg = 0; reg < 0x39; reg += 8) {
		char line[64];
		int len = snprintf(line, sizeof(line), "%02x:", reg);

		for (unsigned int k = reg; k < MIN(reg + 8U, 0x39U); k++) {
			len += snprintf(&line[len], sizeof(line) - len, " %02x", esp_sdr_bbtop_read(k));
		}
		shell_print(sh, "%s", line);
	}
	return 0;
}

static int cmd_dump(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t millis = 2000;
	const uint32_t *words;
	size_t count;
	bool decoded = false;

	for (size_t i = 1; i < argc; i++) {
		if (strcmp(argv[i], "ok") == 0) {
			decoded = true;
		} else if (parse_u32(argv[i], &millis) != 0) {
			return -EINVAL;
		}
	}
	if (link_mac_dump_take(&words, &count, decoded, K_MSEC(millis)) != 0) {
		shell_error(sh, "nothing above the carrier sense threshold");
		return -EAGAIN;
	}
	shell_print(sh, "dump %u words", (unsigned int)count);
	for (size_t i = 0; i < count; i += 8) {
		shell_print(sh, "%08x %08x %08x %08x %08x %08x %08x %08x", words[i], words[i + 1], words[i + 2],
			    words[i + 3], words[i + 4], words[i + 5], words[i + 6], i + 7 < count ? words[i + 7] : 0U);
	}
	shell_print(sh, "dump end");
	link_mac_dump_release();
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(link_cmds,
	SHELL_CMD(server, NULL, "Count received test frames: [-i <s>] | stop", cmd_server),
	SHELL_CMD_ARG(client, NULL,
		      "Send test frames: <addr> [-t <s>] [-m qpsk|16qam|...|4096qam] [-f rs|hamming|none] [-n <units>] [-w 1|2] "
		      "[-b <kbit/s>] [-i <s>]",
		      cmd_client, 2, 14),
	SHELL_CMD(stop, NULL, "Stop the client and the server report", cmd_stop),
	SHELL_CMD(status, NULL, "Settings, counters, timing", cmd_status),
	SHELL_CMD(cal, NULL, "Measure the noise floor again", cmd_cal),
	SHELL_CMD(clear, NULL, "Zero the counters", cmd_clear),
	SHELL_CMD_ARG(set, NULL, "[<key> <value> ...]: settings, applied together (no arguments: the keys)",
		      cmd_set, 1, 16),
	SHELL_CMD(mem, NULL, "System heap use", cmd_mem),
	SHELL_CMD_ARG(reg, NULL, "Analog baseband registers (I2C 0x67): dump | <reg> <value>",
		      cmd_reg, 1, 2),
	SHELL_CMD(decode, NULL, "Build and decode one frame per modulation, no radio", cmd_decode),
	SHELL_CMD_ARG(bench, NULL, "Time captures and inner loops [<0: 80 MS/s | 1: 40> <us>]",
		      cmd_bench, 1, 2),
	SHELL_CMD_ARG(dump, NULL, "Hex dump of the next busy capture: [ok] [<timeout ms>]",
		      cmd_dump, 1, 2),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(link, &link_cmds, "ESP-SDR QAM link", NULL);

static int perf_init(void)
{
	k_thread_create(&report_thread, report_stack, K_THREAD_STACK_SIZEOF(report_stack),
			report_loop, NULL, NULL, NULL, REPORT_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&report_thread, "link_report");
	return 0;
}

SYS_INIT(perf_init, APPLICATION, 0);
