/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The "chancap" shell command: the grid and detector settings, start and stop, status,
 * the plan and the bench. Settings apply at the next start; gates and thresholds also to
 * the running capture.
 */

#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/sys_heap.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_rx.h>
#include <esp_sdr/esp_sdr_chancap.h>

#include "app.h"
#include "app_shell.h"

extern struct k_heap _system_heap;

static int parse_onoff(const struct shell *sh, const char *text, bool *out)
{
	if (strcmp(text, "on") == 0 || strcmp(text, "1") == 0) {
		*out = true;
		return 0;
	}
	if (strcmp(text, "off") == 0 || strcmp(text, "0") == 0) {
		*out = false;
		return 0;
	}
	shell_error(sh, "%s: on or off", text);
	return -EINVAL;
}

static int cmd_start(const struct shell *sh, size_t argc, char **argv)
{
	int ret = cc_start();

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (ret != 0) {
		shell_error(sh, "start: %d", ret);
		return ret;
	}
	shell_print(sh, "started");
	return 0;
}

static int cmd_stop(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	cc_stop();
	shell_print(sh, "stopped");
	return 0;
}

static void print_settings(const struct shell *sh, const struct cc_settings *active)
{
	const struct esp_sdr_chancap_cfg *cfg = &active->cfg;

	shell_print(sh, "%s: %u channels from %u Hz every %u Hz at %u S/s; gates wb %s ch %s, "
		    "thresholds %d / %d dB, lookback %u hang %u max %u us; rxgain %d, bw %d MHz",
		    esp_sdr_chancap_active() ? "running" : "stopped", cfg->n_channels,
		    cfg->first_freq_hz, cfg->spacing_hz, cfg->channel_rate_hz,
		    cfg->wb_gate ? "on" : "off", cfg->ch_gate ? "on" : "off",
		    cfg->wb_threshold_db, cfg->ch_threshold_db, cfg->lookback_us, cfg->hang_us,
		    cfg->max_capture_us, active->rx_gain, active->rx_bw_mhz);
}

static void print_plan(const struct shell *sh, const struct esp_sdr_chancap_plan *plan)
{
	shell_print(sh, "plan: %s m %u d %u, %u taps, LO %llu Hz", plan->pfb ? "pfb" : "ddc",
		    plan->m, plan->d, plan->taps, (unsigned long long)plan->lo_hz);
}

static void print_chancap_stats(const struct shell *sh, const struct esp_sdr_chancap_stats *stats)
{
	shell_print(sh, "pairs %llu, channelized %llu, captures %u (%u truncated, %u dropped), "
		    "overruns %u, gaps %u, %u.%02u cycles per pair, block max %u, lag max %u, "
		    "buffers %u (peak %u)",
		    (unsigned long long)stats->pairs, (unsigned long long)stats->pairs_run,
		    stats->captures, stats->truncated, stats->dropped, stats->overruns, stats->gaps,
		    stats->cycles_x100 / 100U, stats->cycles_x100 % 100U, stats->block_max,
		    stats->lag_max, stats->bufs_used, stats->bufs_peak);
	shell_print(sh, "ring: status %d detail 0x%08x, %u units, %u abandoned, %u lost pairs, "
		    "late max %u, %u.%02u cycles per pair",
		    stats->ring.status, stats->ring.detail, stats->ring.units,
		    stats->ring.abandoned, stats->ring.lost_pairs, stats->ring.late_max,
		    stats->ring.cycles_x100 / 100U, stats->ring.cycles_x100 % 100U);
}

static void print_ring_detail(const struct shell *sh, const struct esp_sdr_chancap_stats *stats)
{
	struct esp_sdr_stats rx_stats;

	esp_sdr_get_stats(&rx_stats);
	shell_print(sh, "ring detail: %llu pairs, %u irq windows (lines 0x%08x), %u stalls, "
		    "slice max %u; gain re-forced %u in the ring, %u in all (last %u us)",
		    (unsigned long long)stats->ring.pairs, stats->ring.irq_windows,
		    stats->ring.irq_lines, stats->ring.stalls, stats->ring.slice_max,
		    stats->ring.gain_refreshed, rx_stats.gain_refreshed, rx_stats.gain_apply_us);
}

static void print_vrt_stats(const struct shell *sh, const struct vrt_cc_stats *vrt_stats)
{
	shell_print(sh, "vrt: %u captures, %u data, %u context packets, %u blocks, %u kB, "
		    "%u dropped, %u errors, %u blocks free",
		    vrt_stats->captures, vrt_stats->packets, vrt_stats->context, vrt_stats->blocks,
		    vrt_stats->bytes / 1024U, vrt_stats->dropped, vrt_stats->errors,
		    vrt_stats->blocks_free);
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct esp_sdr_chancap_stats stats;
	struct esp_sdr_chancap_plan plan;
	struct vrt_cc_stats vrt_stats;
	struct sys_memory_stats heap_stats;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	esp_sdr_chancap_get_stats(&stats);
	esp_sdr_chancap_get_plan(&plan);
	vrt_cc_get_stats(&vrt_stats);
	print_settings(sh, cc_settings());
	print_plan(sh, &plan);
	print_chancap_stats(sh, &stats);
	print_ring_detail(sh, &stats);
	print_vrt_stats(sh, &vrt_stats);
	if (sys_heap_runtime_stats_get(&_system_heap.heap, &heap_stats) == 0) {
		shell_print(sh, "system heap: %u allocated, %u free, %u peak",
			    (unsigned int)heap_stats.allocated_bytes,
			    (unsigned int)heap_stats.free_bytes,
			    (unsigned int)heap_stats.max_allocated_bytes);
	}
	return 0;
}

static int cmd_bench(const struct shell *sh, size_t argc, char **argv)
{
	struct esp_sdr_chancap_bench_result result;
	long pairs = 8192;
	int ret;

	if (argc > 1 && app_shell_long(sh, argv[1], 512, 1 << 20, &pairs) != 0) {
		return -EINVAL;
	}
	ret = esp_sdr_chancap_bench(&cc_settings()->cfg, (uint32_t)(pairs & ~511L), &result);
	if (ret != 0) {
		shell_error(sh, "bench: %d", ret);
		return ret;
	}
	shell_print(sh, "bench%s: ring CPU %u.%02u, channelizer CPU %u.%02u cycles per input pair "
		    "(15 available each); C engines alone: pfb frame %u.%02u, ddc channel %u.%02u",
		    result.fast ? " (both CPUs)" : "", result.ring_x100 / 100U,
		    result.ring_x100 % 100U, result.block_x100 / 100U, result.block_x100 % 100U,
		    result.pfb_x100 / 100U, result.pfb_x100 % 100U,
		    result.ddc_x100 / 100U, result.ddc_x100 % 100U);
	if (result.fast) {
		shell_print(sh, "kernels per call: sums %u (a frame), post %u (8 frames), power %u; "
			    "%s (%u mismatches)",
			    result.sums_cyc, result.post_cyc, result.power_cyc,
			    result.kernels_match ? "match the C reference" : "MISMATCH",
			    result.mismatches);
	}
	return 0;
}

static int set_first(const struct shell *sh, const char *value_text)
{
	char *end;
	/* Beyond a 32-bit long; the field is 32 bits, so 4 GHz at most. */
	unsigned long long value = strtoull(value_text, &end, 0);

	if (*value_text == '\0' || *end != '\0' || value < 100000000ULL || value > 4000000000ULL) {
		shell_error(sh, "bad value: %s (100 MHz to 4 GHz)", value_text);
		return -EINVAL;
	}
	cc_settings()->cfg.first_freq_hz = (uint32_t)value;
	return 0;
}

static int set_spacing(const struct shell *sh, const char *value_text)
{
	long value;

	if (app_shell_long(sh, value_text, 1000, 16000000, &value) != 0) {
		return -EINVAL;
	}
	cc_settings()->cfg.spacing_hz = (uint32_t)value;
	return 0;
}

static int set_channels(const struct shell *sh, const char *value_text)
{
	long value;

	if (app_shell_long(sh, value_text, 1, ESP_SDR_CHANCAP_CHANNELS_MAX, &value) != 0) {
		return -EINVAL;
	}
	cc_settings()->cfg.n_channels = (uint16_t)value;
	return 0;
}

static int set_rate(const struct shell *sh, const char *value_text)
{
	long value;

	if (app_shell_long(sh, value_text, 1000, 16000000, &value) != 0) {
		return -EINVAL;
	}
	cc_settings()->cfg.channel_rate_hz = (uint32_t)value;
	return 0;
}

static int set_db(const struct shell *sh, const char *value_text, int16_t *out)
{
	long value;

	if (app_shell_long(sh, value_text, 0, 60, &value) != 0) {
		return -EINVAL;
	}
	*out = (int16_t)value;
	return 0;
}

static int push_thresholds_to_running_capture(const struct cc_settings *active)
{
	if (!esp_sdr_chancap_active()) {
		return 0;
	}
	return esp_sdr_chancap_set_thresholds(active->cfg.wb_threshold_db,
					      active->cfg.ch_threshold_db);
}

static int set_wb(const struct shell *sh, const char *value_text)
{
	struct cc_settings *active = cc_settings();
	int ret = set_db(sh, value_text, &active->cfg.wb_threshold_db);

	return ret == 0 ? push_thresholds_to_running_capture(active) : ret;
}

static int set_ch(const struct shell *sh, const char *value_text)
{
	struct cc_settings *active = cc_settings();
	int ret = set_db(sh, value_text, &active->cfg.ch_threshold_db);

	return ret == 0 ? push_thresholds_to_running_capture(active) : ret;
}

static int set_us(const struct shell *sh, const char *value_text, uint32_t *out, long max)
{
	long value;

	if (app_shell_long(sh, value_text, 0, max, &value) != 0) {
		return -EINVAL;
	}
	*out = (uint32_t)value;
	return 0;
}

static int set_lookback(const struct shell *sh, const char *value_text)
{
	return set_us(sh, value_text, &cc_settings()->cfg.lookback_us, 200);
}

static int set_hang(const struct shell *sh, const char *value_text)
{
	return set_us(sh, value_text, &cc_settings()->cfg.hang_us, 10000);
}

static int set_max(const struct shell *sh, const char *value_text)
{
	return set_us(sh, value_text, &cc_settings()->cfg.max_capture_us, 20000);
}

static int set_gate(const struct shell *sh, const char *value_text, bool *out)
{
	struct cc_settings *active = cc_settings();
	int ret = parse_onoff(sh, value_text, out);

	if (ret == 0 && esp_sdr_chancap_active()) {
		ret = esp_sdr_chancap_set_gates(active->cfg.wb_gate, active->cfg.ch_gate);
	}
	return ret;
}

static int set_wbgate(const struct shell *sh, const char *value_text)
{
	return set_gate(sh, value_text, &cc_settings()->cfg.wb_gate);
}

static int set_chgate(const struct shell *sh, const char *value_text)
{
	return set_gate(sh, value_text, &cc_settings()->cfg.ch_gate);
}

static int set_rxgain(const struct shell *sh, const char *value_text)
{
	long gain_index = -1;

	if (strcmp(value_text, "auto") != 0 &&
	    app_shell_long(sh, value_text, 0, esp_sdr_rx_gain_max(), &gain_index) != 0) {
		return -EINVAL;
	}
	cc_settings()->rx_gain = (int)gain_index;
	return 0;
}

static int set_bw(const struct shell *sh, const char *value_text)
{
	long value;

	if (app_shell_long(sh, value_text, -1, 69, &value) != 0) {
		return -EINVAL;
	}
	cc_settings()->rx_bw_mhz = (int)value;
	return 0;
}

static const struct setting {
	const char *key, *help;
	int (*set)(const struct shell *sh, const char *value);
} settings[] = {
	{"first", "<Hz>: centre of channel 0", set_first},
	{"spacing", "<Hz>: channel spacing", set_spacing},
	{"channels", "<n>: channels", set_channels},
	{"rate", "<Hz>: per-channel sample rate", set_rate},
	{"wb", "<dB>: wideband gate threshold above the noise floor (live)", set_wb},
	{"ch", "<dB>: per-channel threshold above the noise floor (live)", set_ch},
	{"lookback", "<us>: samples before a trigger kept", set_lookback},
	{"hang", "<us>: hold after the power drops", set_hang},
	{"max", "<us>: longest capture / chunk length", set_max},
	{"wbgate", "on|off: wideband gate (live)", set_wbgate},
	{"chgate", "on|off: per-channel gate, off streams chunks (live)", set_chgate},
	{"rxgain", "auto|<index>: hardware AGC or a fixed gain index", set_rxgain},
	{"bw", "<MHz>: receive filter bandwidth, 0 widest, -1 the PHY's", set_bw},
};

/* set [<key> <value> ...]: settings, applied in order; without arguments the keys. */
static int cmd_set(const struct shell *sh, size_t argc, char **argv)
{
	if (argc == 1) {
		ARRAY_FOR_EACH(settings, k) {
			shell_print(sh, "  %-9s %s", settings[k].key, settings[k].help);
		}
		return 0;
	}
	if ((argc - 1U) % 2U != 0U) {
		shell_error(sh, "usage: set <key> <value> [<key> <value> ...]");
		return -EINVAL;
	}
	for (size_t arg = 1; arg + 1U < argc; arg += 2U) {
		const struct setting *setting = NULL;
		int ret;

		ARRAY_FOR_EACH(settings, k) {
			if (strcmp(argv[arg], settings[k].key) == 0) {
				setting = &settings[k];
			}
		}
		if (setting == NULL) {
			shell_error(sh, "unknown key %s (chancap set lists them)", argv[arg]);
			return -EINVAL;
		}
		ret = setting->set(sh, argv[arg + 1U]);
		shell_print(sh, "%s %s: %d", argv[arg], argv[arg + 1U], ret);
		if (ret != 0) {
			return ret;
		}
	}
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(chancap_cmds,
			       SHELL_CMD(start, NULL, "tune to the grid and capture", cmd_start),
			       SHELL_CMD(stop, NULL, "stop capturing", cmd_stop),
			       SHELL_CMD(status, NULL, "settings, plan and counters", cmd_status),
			       SHELL_CMD_ARG(bench, NULL, "[pairs]: time the channelizer (stopped)",
					     cmd_bench, 1, 1),
			       SHELL_CMD_ARG(set, NULL,
					     "[<key> <value> ...]: settings (without arguments: the keys)",
					     cmd_set, 1, 16),
			       SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(chancap, &chancap_cmds, "channelized burst capture", NULL);
