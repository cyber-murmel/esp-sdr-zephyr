/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * "sdr" shell commands: settings and counters.
 */

#include <stdlib.h>

#include <zephyr/shell/shell.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_ring.h>

#include "sdr.h"

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct sdr_settings settings;
	struct esdr_stats stats;
	struct esp_sdr_stats ring_stats;
	uint32_t late_hist[ESP_SDR_RING_LATE_BINS];
	char lhs[160];

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	sdr_get_settings(&settings);
	sdr_get_stats(&stats);
	esp_sdr_get_stats(&ring_stats);
	shell_print(sh, "mode %u, %u bit, %u Hz at %llu Hz, gain %u, digital %u dB, bw %u Hz, "
		    "corr %d ppb, opt 0x%x",
		    settings.mode, settings.bits, settings.rate_hz, (unsigned long long)settings.freq_hz, settings.rx_gain,
		    sdr_dgain_db(&settings), settings.bandwidth_hz, settings.corr_ppb, settings.options);
	shell_print(sh, "rx: %llu samples, %u blocks, %llu overflowed (%u times), %llu restart gap",
		    (unsigned long long)stats.rx_samples, stats.rx_blocks,
		    (unsigned long long)stats.rx_overflow_samples, stats.rx_overflows,
		    (unsigned long long)stats.rx_restart_samples);
	shell_print(sh, "ring: %u runs, %u errors (last %u/0x%08x), %u abandoned, %llu pairs lost, "
		    "late max %u, %u.%02u cycles/pair, gain re-forced %u",
		    stats.ring_runs, stats.ring_errors, stats.ring_last_status, stats.ring_last_detail,
		    stats.ring_abandoned, (unsigned long long)stats.rx_ring_lost_pairs, stats.ring_late_max,
		    stats.ring_cycles_x100 / 100U, stats.ring_cycles_x100 % 100U, stats.ring_gain_refreshed);
	sdr_get_late_hist(late_hist);
	esp_sdr_ring_late_hist_str(late_hist, lhs, sizeof(lhs));
	shell_print(sh, "ring switch lateness, pairs:units: %s", lhs);
	shell_print(sh, "usb: %llu bytes in, %llu bytes out", (unsigned long long)stats.usb_in_bytes,
		    (unsigned long long)stats.usb_out_bytes);
	return 0;
}

static int cmd_bench(const struct shell *sh, size_t argc, char **argv)
{
	unsigned int decim = argc > 1 ? strtoul(argv[1], NULL, 0) : 64U;
	struct esp_sdr_ring_bench_result result;

	for (int variant = 0; variant < 3; variant++) {
		int ret = sdr_bench(decim, variant == 1, variant == 2, &result);

		if (ret != 0) {
			shell_error(sh, "bench: %d", ret);
			return ret;
		}
		shell_print(sh, "%-10s %u.%02u cycles/pair: unpack %u.%02u, stage 1 %u.%02u, "
			    "stage 2 %u.%02u, sink %u.%02u (%u samples)",
			    variant == 0 ? "null sink" : variant == 1 ? "real sink" : "fs/4 mix",
			    result.cycles_x100 / 100U, result.cycles_x100 % 100U, result.stage_x100[0] / 100U,
			    result.stage_x100[0] % 100U, result.stage_x100[1] / 100U, result.stage_x100[1] % 100U,
			    result.stage_x100[2] / 100U, result.stage_x100[2] % 100U, result.stage_x100[3] / 100U,
			    result.stage_x100[3] % 100U, result.samples);
	}
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sdr_cmds,
	SHELL_CMD_ARG(bench, NULL, "[decimation]: filter cycles per input pair", cmd_bench, 1, 1),
	SHELL_CMD(status, NULL, "Settings and counters", cmd_status),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(sdr, &sdr_cmds, "USB SDR", NULL);
