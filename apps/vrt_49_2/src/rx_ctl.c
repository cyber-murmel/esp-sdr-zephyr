/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The VITA 49.2 command packets of the receive mode, the board's side: the radio behind vrt_cmd.c's ops, the
 * memory its state needs, and the mode gate. From the receive-only predecessor of this app (ctl.c; the decisions are vrt_cmd.c's,
 * plain C, tested on the host).
 *
 * The port, the cookie protocol and the subscriber are net.c's (one port for both directions); this file gets
 * the command packets its dispatcher recognizes. A query of the state is answered in every mode, from any host
 * that is within its budget; settings are changed in the receive mode only (mode_rx_enter(): the owner does not
 * stop the mode while they are inside), at any other time the answer says "field not executed". The
 * acknowledges go out from slots in group 3 (net_reply()): in a transmit run groups 1 and 2 are the DAC's.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>

#include <esp_sdr/esp_sdr_place.h>

#include "mode.h"
#include "net.h"
#include "vrt_app.h"
#include "vrt_cmd.h"
#include "vrt_disp.h"

BUILD_ASSERT(VRT_CMD_MAX_BYTES == VRT_DISP_MSG_MAX, "the dispatcher queues what the command parser takes");

/* Cold, one thread (the control thread) at a time: PSRAM, made at boot (rx_ctl_init()) */
static struct vrt_cmd cmdst ESP_SDR_DATA_F(BULK, cmdst, NOINIT);

static void o_get(void *ctx, struct vrt_cmd_radio *radio)
{
	struct radio_state state;

	ARG_UNUSED(ctx);
	radio_get(&state);
	radio->freq_hz = state.freq_hz;
	radio->center_hz = radio_center_hz(state.freq_hz);
	radio->gain = state.gain;
	radio->rate_hz = state.rate_hz;
	radio->epoch = state.epoch;
}

static bool o_freq_ok(void *ctx, uint64_t freq_hz)
{
	ARG_UNUSED(ctx);
	return radio_freq_ok(freq_hz);
}

static bool o_rate_ok(void *ctx, uint32_t rate_hz)
{
	ARG_UNUSED(ctx);
	return radio_rate_ok(rate_hz);
}

static int o_gain_max(void *ctx)
{
	ARG_UNUSED(ctx);
	return radio_gain_max();
}

static int o_set_freq(void *ctx, uint64_t freq_hz)
{
	ARG_UNUSED(ctx);
	return radio_set_freq(freq_hz);
}

static int o_set_gain(void *ctx, int gain)
{
	ARG_UNUSED(ctx);
	return radio_set_gain(gain);
}

static int o_set_rate(void *ctx, uint32_t rate_hz)
{
	ARG_UNUSED(ctx);
	return radio_set_rate(rate_hz);
}

static bool o_query_ok(void *ctx, const struct peer *from)
{
	ARG_UNUSED(ctx);
	return net_query_ok(from);
}

static bool o_dry_ok(void *ctx, const struct peer *from)
{
	ARG_UNUSED(ctx);
	return net_dry_ok(from);
}

static int o_send(void *ctx, const struct peer *destination, const void *payload, size_t len)
{
	ARG_UNUSED(ctx);
	return net_reply(destination, payload, len);
}

static bool o_exec_begin(void *ctx)
{
	ARG_UNUSED(ctx);
	return mode_rx_enter();
}

static void o_exec_end(void *ctx)
{
	ARG_UNUSED(ctx);
	mode_rx_leave();
}

static const struct vrt_cmd_ops ops = {.get = o_get, .freq_ok = o_freq_ok, .rate_ok = o_rate_ok,
				       .gain_max = o_gain_max, .set_freq = o_set_freq, .set_gain = o_set_gain,
				       .set_rate = o_set_rate, .query_ok = o_query_ok, .dry_ok = o_dry_ok,
				       .send = o_send,
				       .exec_begin = o_exec_begin, .exec_end = o_exec_end};

void rx_ctl_init(void)
{
	vrt_cmd_init(&cmdst, CONFIG_APP_VRT_STREAM_ID);
}

void rx_cmd(const struct peer *from, const uint8_t *data, size_t len, bool is_sub)
{
	vrt_cmd_handle(&cmdst, &ops, NULL, from, data, len, is_sub);
}

void rx_ctl_get_stats(struct vrt_cmd_stats *stats)
{
	*stats = cmdst.st;
}

int rx_ctl_build_context(uint32_t *buf, size_t words, uint32_t rate, uint64_t freq_hz, int gain,
			 uint8_t epoch, uint32_t sec, uint64_t picoseconds, bool changed, uint8_t count)
{
	return vrt_cmd_context(buf, words, CONFIG_APP_VRT_STREAM_ID, rate, freq_hz, gain, epoch, sec, picoseconds, changed,
			       count);
}

int rx_ctl_build_context_failed(uint32_t *buf, size_t words, uint32_t rate, uint64_t freq_hz, int gain,
				uint8_t epoch, uint32_t sec, uint64_t picoseconds, bool changed, uint8_t count)
{
	return vrt_cmd_context_failed(buf, words, CONFIG_APP_VRT_STREAM_ID, rate, freq_hz, gain, epoch, sec, picoseconds, changed,
				      count);
}
