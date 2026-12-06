/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The "vrt" shell command on the UART console (the receive mode's old "stream" command and the mode owner's
 * old "hdx"); the transmit mode's commands are "tx" (tx_shell.c):
 *   vrt status               the mode, the subscriber, the stream's counters
 *   vrt mode                 the mode machine, the switch times of the last runs, the canaries
 *   vrt check                the canaries now (group 3's foot, group 1 above the receive data in the receive mode)
 *   vrt rx start | stop      the receive mode may exist (stop: it ends now, a transmit run is still possible)
 *   vrt mtu [bytes]          the IP packet size the receive stream may use
 * and, with CONFIG_APP_VRT_RX80 (the 80 MS/s mode):
 *   vrt refuse N             a test: the next N starts of the ring at 80 MS/s are refused without trying
 *   vrt edge 0|1|2           diagnosis only: 80 MS/s takes the synchroniser edge 1 (falling) or 2 (rising) without the test
 *                            (the check of the run drops an edge it finds wrong, and the starts look for the clean one again)
 *   vrt level 0|1            diagnosis only: log the level of the first node's nibbles at every 80 MS/s start
 *   vrt lsb auto|2..6        the window of the 80 MS/s items: pinned to bits [N+3:N] of the 10, or auto (the policy: fixed for the AGC,
 *                            the level's estimate plus a step for a fixed gain)
 */

#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/net/net_if.h>
#include <zephyr/shell/shell.h>

#include "mode.h"
#include "net.h"
#include "vrt_app.h"
#include "vrt_cmd.h"

static atomic_t app_up;
static atomic_ptr_t app_failed; /* a string literal: why main() gave up */

void vrt_app_set_up(void)
{
	atomic_set(&app_up, 1);
}

void vrt_app_failed(const char *reason)
{
	atomic_ptr_set(&app_failed, (void *)reason);
}

bool vrt_app_up(const struct shell *sh)
{
	const char *why;

	if (atomic_get(&app_up) != 0) {
		return true;
	}
	why = atomic_ptr_get(&app_failed);
	if (why != NULL) {
		shell_error(sh, "start failed: %s", why);
	} else {
		shell_error(sh, "not started yet");
	}
	return false;
}

static void print_addr(const struct shell *sh, const struct peer *peer)
{
	char text[NET_INET6_ADDRSTRLEN];

	(void)net_addr_ntop(peer->v6 ? NET_AF_INET6 : NET_AF_INET, peer->addr, text, sizeof(text));
	shell_print(sh, "  subscriber %s port %u, MAC %02x:%02x:%02x:%02x:%02x:%02x", text, peer->port,
		    peer->mac[0], peer->mac[1], peer->mac[2], peer->mac[3], peer->mac[4], peer->mac[5]);
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct radio_state state;
	struct rx_stats stats;
	struct vrt_cmd_stats command_stats;
	struct peer peer;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	radio_get(&state);
	rxs_get_stats(&stats);
	rx_ctl_get_stats(&command_stats);
	shell_print(sh, "vrt: mode %s; stream %s, %llu Hz, rate %u S/s, gain %d", vrt_mode_name(mode_state()),
		    state.on ? "on" : "off", state.freq_hz, state.rate_hz, state.gain);
	if (rxs_peer(&peer)) {
		print_addr(sh, &peer);
	} else {
		shell_print(sh, "  no subscriber");
	}
	shell_print(sh, "  MTU %u, packet payload %u bytes", rxs_mtu(), rxs_payload_bytes());
	shell_print(sh, "  packets %u, %llu bytes, context %u (%u of a run that did not start), desc waits %u, errors %u "
			"(counted since the last start)", stats.packets, stats.bytes, stats.context, stats.failed_context, stats.desc_waits,
		    stats.errors);
	shell_print(sh, "  nodes %u, dropped %u (staging full), gaps %u (ring skips %u at the last stop)",
		    radio_nodes(), cells.dropped_nodes, cells.gaps, radio_ring_skips());
	radio_start_print(sh);
	{
		struct radio_prof profile;
		int tx_errors, rx_errors;

		radio_prof_take(&profile);
		radio_errors(&tx_errors, &rx_errors);
		shell_print(sh, "  cycles since the last status: sink %u a node (max %u, %u nodes); build %u a frame; "
				"submit %u a frame; frames through PIE %u (self-check %s)", profile.node_n ? profile.node_total / profile.node_n : 0U,
			    profile.node_max, profile.node_n, stats.build_n ? stats.build_cycles / stats.build_n : 0U,
			    stats.send_n ? stats.send_cycles / stats.send_n : 0U, stats.pie_frames, vrt_sum_pie_state_name());
		shell_print(sh, "  last tune error %d, last ring error %d; VITA commands: %u, %u bad, %u errors, %u refused "
				"(not a subscriber's), %u settings not executed (not in the receive mode), %u state answers "
				"(%u beyond the budget), %u dry runs answered (%u beyond theirs)", tx_errors, rx_errors, command_stats.commands, command_stats.bad, command_stats.errors,
			    command_stats.rejected, command_stats.refused_mode, command_stats.queries, command_stats.queries_limited, command_stats.dry_runs, command_stats.dry_runs_limited);
	}
	shell_print(sh, "  MAC tx underflows %u", rxs_underflows() - stats.underflow_base);
	net_print(sh);
	return 0;
}

static int cmd_mode(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	mode_print(sh);
	radio_print(sh);
	rxs_print(sh);
	return 0;
}

static int cmd_check(const struct shell *sh, size_t argc, char **argv)
{
	const unsigned int bad = mode_check("vrt check");

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "vrt check: %u words changed", bad);
	return bad == 0U ? 0 : -EIO;
}

static int cmd_rx(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	if (strcmp(argv[1], "start") == 0) {
		mode_rx_enable(true);
		shell_print(sh, "receive mode allowed (it runs while a subscriber is there)");
	} else if (strcmp(argv[1], "stop") == 0) {
		mode_rx_enable(false);
		shell_print(sh, "receive mode stopped, none until \"vrt rx start\"; the subscriber stays and may still transmit");
	} else {
		shell_error(sh, "vrt rx start | stop");
		return -EINVAL;
	}
	return 0;
}

#if defined(CONFIG_APP_VRT_RX80)
static int cmd_refuse(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	radio_fake_refuse((unsigned int)strtoul(argv[1], NULL, 0));
	shell_print(sh, "the next %s starts of the ring at 80 MS/s are refused (-EIO) without trying (a test of the retries)", argv[1]);
	return 0;
}

static int cmd_edge(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long edge = strtoul(argv[1], NULL, 0);

	ARG_UNUSED(argc);
	if (edge > 2UL) {
		shell_error(sh, "vrt edge 0|1|2");
		return -EINVAL;
	}
	radio_force_edge((unsigned int)edge);
	shell_print(sh, edge == 0UL ? "the 80 MS/s starts look for the clean synchroniser edge again" :
		    "the 80 MS/s starts take the %s edge without the test (a diagnosis: a wrong edge spoils the samples, but the check "
		    "of the run against the engine, where it is built in, ends such a start and drops the forced edge); a ring "
		    "at 80 MS/s starts again now", edge == 1UL ? "falling" : "rising");
	return 0;
}

static int cmd_lsb(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	if (strcmp(argv[1], "auto") == 0) {
		(void)radio_set_lsb(VRT_LSB_AUTO);
		shell_print(sh, "the 80 MS/s window follows the policy again (fixed %d for the automatic gain, the level's estimate + %d "
				"for a fixed gain)", CONFIG_APP_VRT_RX80_LSB_AGC, VRT_LSB_MARGIN);
		return 0;
	}
	{
		char *end;
		long value = strtol(argv[1], &end, 0);

		if (*end != '\0' || radio_set_lsb((int)value) != 0) {
			shell_error(sh, "vrt lsb auto|%d..%d", VRT_LSB_MIN, VRT_LSB_MAX);
			return -EINVAL;
		}
		shell_print(sh, "the 80 MS/s window is pinned to bits [%ld:%ld] of the 10 (lsb %ld), at the next 80 MS/s start; a ring at "
				"80 MS/s starts again now", value + 3, value, value);
	}
	return 0;
}

static int cmd_level(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	(void)radio_level_log(strtoul(argv[1], NULL, 0) != 0UL);
	shell_print(sh, "the level of the first node is logged at every 80 MS/s start: %s (a diagnosis; the window's mean and spread "
			"of the nibbles)", strtoul(argv[1], NULL, 0) != 0UL ? "on" : "off");
	return 0;
}

#endif /* CONFIG_APP_VRT_RX80 */

static int cmd_mtu(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		rxs_set_mtu((unsigned int)strtoul(argv[1], NULL, 0));
	}
	shell_print(sh, "MTU %u (interface %u, cap)", rxs_mtu(), net_if_get_mtu(net_if_get_default()));
	return 0;
}

/* A command typed while the app is still starting (the shell is up before main() has made what they read) is refused */
#define GUARDED(name)                                                                                   \
	static int g_##name(const struct shell *sh, size_t argc, char **argv)                                 \
	{                                                                                                      \
		if (!vrt_app_up(sh)) {                                                                                \
			return -EAGAIN;                                                                                    \
		}                                                                                                    \
		return name(sh, argc, argv);                                                                         \
	}

GUARDED(cmd_status)
GUARDED(cmd_mode)
GUARDED(cmd_check)
GUARDED(cmd_rx)
GUARDED(cmd_mtu)
#if defined(CONFIG_APP_VRT_RX80)
GUARDED(cmd_refuse)
GUARDED(cmd_edge)
GUARDED(cmd_level)
GUARDED(cmd_lsb)
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(vrt_cmds,
	SHELL_CMD(status, NULL, "Mode, subscriber, rate, packets, drops", g_cmd_status),
	SHELL_CMD(mode, NULL, "The mode machine, switch times, canaries", g_cmd_mode),
	SHELL_CMD(check, NULL, "The canaries now", g_cmd_check),
	SHELL_CMD_ARG(rx, NULL, "start | stop: the receive mode may exist", g_cmd_rx, 2, 0),
#if defined(CONFIG_APP_VRT_RX80)
	SHELL_CMD_ARG(refuse, NULL, "N: refuse the next N starts at 80 MS/s (test of the retry and the failure report)", g_cmd_refuse, 2, 0),
	SHELL_CMD_ARG(edge, NULL, "0|1|2: DIAGNOSIS ONLY: 80 MS/s takes the synchroniser edge 1 falling or 2 rising without the test "
			"(0: looks for the clean one); a wrong edge spoils the samples", g_cmd_edge, 2, 0),
	SHELL_CMD_ARG(lsb, NULL, "auto|2..6: the window of the 80 MS/s items, bits [lsb+3:lsb] of the 10 (auto: fixed for the AGC, the level's "
			"estimate + 1 for a fixed gain); a ring at 80 MS/s starts again", g_cmd_lsb, 2, 0),
	SHELL_CMD_ARG(level, NULL, "0|1: DIAGNOSIS ONLY: log the nibbles' mean and spread of the first node at every 80 MS/s start (the "
			"window lsb is chosen from a burst)", g_cmd_level, 2, 0),
#endif
	SHELL_CMD_ARG(mtu, NULL, "[bytes]: the IP packet size the receive stream may use", g_cmd_mtu, 1, 1),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(vrt, &vrt_cmds, "VITA 49.2 stream over Ethernet", NULL);
