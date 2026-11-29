/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The VITA 49.2 command packets of the receive mode, from apps/stream_eth/src/ctl.c: settings come as command
 * packets to the stream ID (frequency in Hz, gain stage 1 as the PHY's gain index or -1 for automatic, sample
 * rate, 8 bit payload format), acknowledged as in apps/stream, and only from the live subscriber. Any other
 * host may ask for the state, ten answers a second in all (net.c's budget).
 *
 * The port, the cookie protocol and the subscriber are net.c's (one port for both directions); this file gets
 * the command packets its dispatcher recognizes. A command is executed in the receive mode only: in a
 * transmit run groups 1 and 2 are the DAC's, and the frames of the acknowledges live there.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <vrt/vrt_init.h>
#include <vrt/vrt_read.h>
#include <vrt/vrt_types.h>
#include <vrt/vrt_util.h>
#include <vrt/vrt_words.h>
#include <vrt/vrt_write.h>

#include <esp_sdr/esp_sdr_place.h>

#include "mode.h"
#include "vrt_app.h"
#include "vrt_disp.h"

LOG_MODULE_DECLARE(vrt, LOG_LEVEL_INF);

#define ACK_WORDS 48

/* Cold, one thread (the control thread) at a time: PSRAM, made once at boot */
static uint32_t rx_words[VRT_DISP_MSG_MAX / 4] __aligned(4) ESP_SDR_DATA_F(BULK, rx_words, NOINIT);
static uint32_t ack_buf[ACK_WORDS] ESP_SDR_DATA_F(BULK, ack_buf, NOINIT);
static struct vrt_packet pkt ESP_SDR_DATA_F(BULK, pkt, NOINIT);
static struct vrt_packet ack ESP_SDR_DATA_F(BULK, ack, NOINIT);
static struct vrt_command cmd ESP_SDR_DATA_F(BULK, cmd, NOINIT);
static struct vrt_command ack_cmd ESP_SDR_DATA_F(BULK, ack_cmd, NOINIT);
static struct rx_ctl_stats stats;

void rx_ctl_get_stats(struct rx_ctl_stats *o)
{
	*o = stats;
}

int rx_ctl_build_context(uint32_t *buf, size_t words, uint32_t rate, uint64_t freq_hz, int gain,
		      uint8_t epoch, uint32_t sec, uint64_t ps, bool changed, uint8_t count)
{
	struct vrt_packet p;
	struct vrt_data_packet_payload_format *fmt = &p.if_context.data_packet_payload_format;
	int32_t w;

	vrt_init_packet(&p);
	p.header.packet_type = VRT_PT_IF_CONTEXT;
	p.header.packet_count = count & 0xfU;
	p.fields.stream_id = CONFIG_APP_VRT_STREAM_ID;
	p.header.tsi = VRT_TSI_OTHER;
	p.header.tsf = VRT_TSF_REAL_TIME;
	p.fields.integer_seconds_timestamp = sec;
	p.fields.fractional_seconds_timestamp = ps;
	/* CIF1 is a 49.2 feature: declare compliance and mark the packet not 49.0. */
	p.header.nd0 = true;
	p.if_context.has.v49_spec_compliance = true;
	p.if_context.v49_spec_compliance = VRT_V49_2;
	p.if_context.context_field_change_indicator = changed;
	p.if_context.has.rf_reference_frequency = true;
	p.if_context.rf_reference_frequency = (double)freq_hz;
	p.if_context.has.sample_rate = true;
	p.if_context.sample_rate = (double)rate;
	/* complex sampling: the band is one sample rate wide */
	p.if_context.has.bandwidth = true;
	p.if_context.bandwidth = (double)rate;
	p.if_context.has.gain = true;
	p.if_context.gain.stage1 = (float)gain;
	/* CIF0 bit 16: the settings epoch of the run whose data follows, in user bits 7..0 */
	p.if_context.has.state_and_event_indicators = true;
	p.if_context.state_and_event_indicators.user_defined = epoch;
	p.if_context.has.data_packet_payload_format = true;
	fmt->packing_method = VRT_PM_LINK_EFFICIENT;
	fmt->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	fmt->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	fmt->item_packing_field_size = 7;
	fmt->data_item_size = 7;
	p.header.packet_size = (uint16_t)vrt_words_packet(&p);
	w = vrt_write_packet(&p, buf, words, true);
	if (w < 0) {
		return w;
	}
	vrt_to_big_endian(buf, w);
	return w;
}

static void send_ack(const struct peer *to, bool query, const struct vrt_ack_responses *errors,
		     bool executed)
{
	int32_t words;

	vrt_init_packet(&ack);
	vrt_init_command(&ack_cmd);
	ack.command = &ack_cmd;
	ack.header.packet_type = VRT_PT_COMMAND;
	ack.header.acknowledge = true;
	ack.fields.stream_id = pkt.fields.stream_id;
	ack_cmd.message_id = cmd.message_id;
	ack_cmd.cam.controllee_enable = cmd.cam.controllee_enable;
	ack_cmd.cam.controllee_format = cmd.cam.controllee_format;
	ack_cmd.controllee_id = cmd.controllee_id;
	memcpy(ack_cmd.controllee_uuid, cmd.controllee_uuid, sizeof(cmd.controllee_uuid));
	ack_cmd.cam.controller_enable = cmd.cam.controller_enable;
	ack_cmd.cam.controller_format = cmd.cam.controller_format;
	ack_cmd.controller_id = cmd.controller_id;
	memcpy(ack_cmd.controller_uuid, cmd.controller_uuid, sizeof(cmd.controller_uuid));

	if (query) {
		/* Query-state acknowledge: the settings as context fields. */
		struct radio_state rs;
		uint64_t center;
		struct vrt_data_packet_payload_format *f = &ack.if_context.data_packet_payload_format;

		radio_get(&rs);
		center = radio_center_hz(rs.freq_hz);
		ack_cmd.cam.query_state = true;
		ack.if_context.has.rf_reference_frequency = true;
		ack.if_context.rf_reference_frequency = (double)(center != 0U ? center : rs.freq_hz);
		ack.if_context.has.sample_rate = true;
		ack.if_context.sample_rate = (double)rs.rate_hz;
		ack.if_context.has.gain = true;
		ack.if_context.gain.stage1 = (float)rs.gain;
		/* the epoch of the settings as they are after this command */
		ack.if_context.has.state_and_event_indicators = true;
		ack.if_context.state_and_event_indicators.user_defined = rs.epoch;
		ack.if_context.has.data_packet_payload_format = true;
		f->packing_method = VRT_PM_LINK_EFFICIENT;
		f->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
		f->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
		f->item_packing_field_size = 7;
		f->data_item_size = 7;
	} else {
		ack_cmd.cam.execution = true;
		ack_cmd.cam.scheduled_or_executed = executed;
		ack_cmd.cam.errors = cmd.cam.errors && errors != NULL;
		if (ack_cmd.cam.errors) {
			ack_cmd.errors = *errors;
		}
	}
	ack.header.packet_size = (uint16_t)vrt_words_packet(&ack);
	words = vrt_write_packet(&ack, ack_buf, ARRAY_SIZE(ack_buf), true);
	if (words < 0) {
		stats.errors++;
		return;
	}
	vrt_to_big_endian(ack_buf, words);
	if (rxs_send_ctl(to, ack_buf, (size_t)words * 4U) != 0) {
		stats.errors++;
	}
}

static void handle_command(const struct peer *from, bool is_sub)
{
	struct vrt_ack_responses errors = {0};
	const struct vrt_if_context *c = &pkt.if_context;
	struct radio_state rs;
	uint64_t hz;
	int gain;
	uint32_t rate;
	bool any_error = false, executed = false;
	bool settings = c->has.rf_reference_frequency || c->has.gain || c->has.sample_rate ||
			c->has.data_packet_payload_format;

	radio_get(&rs);
	hz = rs.freq_hz;
	gain = rs.gain;
	rate = rs.rate_hz;
	stats.commands++;
	if (pkt.header.acknowledge) {
		return;
	}
	if (pkt.header.cancellation) {
		/* a cancellation does not stop the stream: VRTX with a cookie does */
		return;
	}
	if (pkt.fields.stream_id != CONFIG_APP_VRT_STREAM_ID) {
		stats.bad++;
		return;
	}
	if (!is_sub) {
		/* a host that is not the subscriber may only ask for the state */
		if (cmd.cam.query_state && !settings && !cmd.cam.execution &&
		    net_query_ok(from)) {
			send_ack(from, true, NULL, false);
		} else {
			stats.rejected++;
		}
		return;
	}
	if (c->has.rf_reference_frequency) {
		double f = c->rf_reference_frequency;

		if (f < 0.0 || f != floor(f) || f > 6e9 || !radio_freq_ok((uint64_t)f)) {
			errors.has.rf_reference_frequency = true;
			errors.rf_reference_frequency = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			any_error = true;
		} else {
			hz = (uint64_t)f;
		}
	}
	if (c->has.gain) {
		float g = c->gain.stage1;

		if (c->gain.stage2 != 0.0f || g != floorf(g) ||
		    (g != -1.0f && (g < 0.0f || g > (float)radio_gain_max()))) {
			errors.has.gain = true;
			errors.gain = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			any_error = true;
		} else {
			gain = (int)g;
		}
	}
	if (c->has.data_packet_payload_format) {
		const struct vrt_data_packet_payload_format *f = &c->data_packet_payload_format;

		if (f->packing_method != VRT_PM_LINK_EFFICIENT ||
		    f->real_or_complex != VRT_ROC_COMPLEX_CARTESIAN ||
		    f->data_item_format != VRT_DIF_SIGNED_FIXED_POINT || f->data_item_size != 7 ||
		    f->item_packing_field_size != 7) {
			errors.has.data_packet_payload_format = true;
			errors.data_packet_payload_format = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			any_error = true;
		}
	}
	if (c->has.sample_rate) {
		double r = c->sample_rate;

		if (r != floor(r) || r < 1.0 || r > 1e9 || !radio_rate_ok((uint32_t)r)) {
			errors.has.sample_rate = true;
			errors.sample_rate = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			any_error = true;
		} else {
			rate = (uint32_t)r;
		}
	}
	if (cmd.cam.action_mode == VRT_AM_EXECUTE && (!any_error || cmd.cam.permit_errors)) {
		if (c->has.rf_reference_frequency && !errors.has.rf_reference_frequency &&
		    radio_set_freq(hz) != 0) {
			errors.has.rf_reference_frequency = true;
			errors.rf_reference_frequency = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			any_error = true;
		}
		if (c->has.gain && !errors.has.gain && radio_set_gain(gain) != 0) {
			stats.errors++;
		}
		if (c->has.sample_rate && !errors.has.sample_rate && radio_set_rate(rate) != 0) {
			stats.errors++;
		}
		executed = true;
	}
	if (cmd.cam.execution && (!cmd.cam.nack_only || any_error)) {
		send_ack(from, false, any_error ? &errors : NULL, executed);
	}
	if (cmd.cam.query_state) {
		send_ack(from, true, NULL, false);
	}
}


void rx_cmd(const struct peer *from, const uint8_t *data, size_t len, bool is_sub)
{
	int32_t words, rv;

	if (len > sizeof(rx_words) || len < 8U || (len % 4U) != 0U) {
		stats.bad++;
		return;
	}
	if (!mode_rx_enter()) {
		/* not in the receive mode (a transmit run, or no stream): the settings and the frames are not reachable */
		stats.refused_mode++;
		return;
	}
	memcpy(rx_words, data, len);
	words = (int32_t)(len / 4U);
	vrt_from_big_endian(rx_words, words);
	vrt_init_packet(&pkt);
	vrt_init_command(&cmd);
	pkt.command = &cmd;
	rv = vrt_read_packet(rx_words, words, &pkt, true);
	if (rv < 0 || !vrt_is_command(&pkt.header)) {
		stats.bad++;
	} else {
		handle_command(from, is_sub);
	}
	mode_rx_leave();
}
