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

static void print_addr(const struct shell *sh, const struct peer *p)
{
	char s[NET_INET6_ADDRSTRLEN];

	(void)net_addr_ntop(p->v6 ? NET_AF_INET6 : NET_AF_INET, p->addr, s, sizeof(s));
	shell_print(sh, "  subscriber %s port %u, MAC %02x:%02x:%02x:%02x:%02x:%02x", s, p->port,
		    p->mac[0], p->mac[1], p->mac[2], p->mac[3], p->mac[4], p->mac[5]);
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct radio_state rs;
	struct rx_stats ts;
	struct vrt_cmd_stats cs;
	struct peer p;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	radio_get(&rs);
	rxs_get_stats(&ts);
	rx_ctl_get_stats(&cs);
	shell_print(sh, "vrt: mode %s; stream %s, %llu Hz, rate %u S/s, gain %d", vrt_mode_name(mode_state()),
		    rs.on ? "on" : "off", rs.freq_hz, rs.rate_hz, rs.gain);
	if (rxs_peer(&p)) {
		print_addr(sh, &p);
	} else {
		shell_print(sh, "  no subscriber");
	}
	shell_print(sh, "  MTU %u, packet payload %u bytes", rxs_mtu(), rxs_payload_bytes());
	shell_print(sh, "  packets %u, %llu bytes, context %u, desc waits %u, errors %u (counted since the last start)",
		    ts.packets, ts.bytes, ts.context, ts.desc_waits, ts.errors);
	shell_print(sh, "  nodes %u, dropped %u (staging full), gaps %u (ring skips %u at the last stop)",
		    radio_nodes(), cells.dropped_nodes, cells.gaps, radio_ring_skips());
	{
		struct radio_prof rp;
		int te, re;

		radio_prof_take(&rp);
		radio_errors(&te, &re);
		shell_print(sh, "  cycles since the last status: sink %u a node (max %u, %u nodes); build %u a frame; "
				"submit %u a frame", rp.node_n ? rp.node_total / rp.node_n : 0U, rp.node_max, rp.node_n,
			    ts.build_n ? ts.build_cycles / ts.build_n : 0U, ts.send_n ? ts.send_cycles / ts.send_n : 0U);
		shell_print(sh, "  last tune error %d, last ring error %d; VITA commands: %u, %u bad, %u errors, %u refused "
				"(not a subscriber's), %u settings not executed (not in the receive mode), %u state answers "
				"(%u beyond the budget)", te, re, cs.commands, cs.bad, cs.errors, cs.rejected, cs.refused_mode,
			    cs.queries, cs.queries_limited);
	}
	shell_print(sh, "  MAC tx underflows %u", rxs_underflows() - ts.underflow_base);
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

SHELL_STATIC_SUBCMD_SET_CREATE(vrt_cmds,
	SHELL_CMD(status, NULL, "Mode, subscriber, rate, packets, drops", g_cmd_status),
	SHELL_CMD(mode, NULL, "The mode machine, switch times, canaries", g_cmd_mode),
	SHELL_CMD(check, NULL, "The canaries now", g_cmd_check),
	SHELL_CMD_ARG(rx, NULL, "start | stop: the receive mode may exist", g_cmd_rx, 2, 0),
	SHELL_CMD_ARG(mtu, NULL, "[bytes]: the IP packet size the receive stream may use", g_cmd_mtu, 1, 1),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(vrt, &vrt_cmds, "VITA 49.2 stream over Ethernet", NULL);
