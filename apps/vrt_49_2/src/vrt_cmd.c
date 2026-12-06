/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The VITA 49.2 command packets of UDP port 4992: see vrt_cmd.h. From the receive-only predecessor of this app (ctl.c).
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <vrt/vrt_init.h>
#include <vrt/vrt_read.h>
#include <vrt/vrt_types.h>
#include <vrt/vrt_util.h>
#include <vrt/vrt_words.h>
#include <vrt/vrt_write.h>

#include "vrt_cmd.h"
#include "vrt_pkt.h"

void vrt_cmd_init(struct vrt_cmd *cmd, uint32_t stream_id)
{
	memset(cmd, 0, sizeof(*cmd));
	cmd->stream_id = stream_id;
}

static int context(uint32_t *buf, size_t words, uint32_t stream_id, uint32_t rate, uint64_t freq_hz, int gain,
		   uint8_t epoch, uint32_t sec, uint64_t picoseconds, bool changed, uint8_t count, bool failed)
{
	struct vrt_packet packet;
	struct vrt_data_packet_payload_format *fmt = &packet.if_context.data_packet_payload_format;
	int32_t width;

	vrt_init_packet(&packet);
	packet.header.packet_type = VRT_PT_IF_CONTEXT;
	packet.header.packet_count = count & 0xfU;
	packet.fields.stream_id = stream_id;
	packet.header.tsi = VRT_TSI_OTHER;
	packet.header.tsf = VRT_TSF_REAL_TIME;
	packet.fields.integer_seconds_timestamp = sec;
	packet.fields.fractional_seconds_timestamp = picoseconds;
	/* CIF1 is a 49.2 feature: declare compliance and mark the packet not 49.0. */
	packet.header.nd0 = true;
	packet.if_context.has.v49_spec_compliance = true;
	packet.if_context.v49_spec_compliance = VRT_V49_2;
	packet.if_context.context_field_change_indicator = changed;
	packet.if_context.has.rf_reference_frequency = true;
	packet.if_context.rf_reference_frequency = (double)freq_hz;
	packet.if_context.has.sample_rate = true;
	packet.if_context.sample_rate = (double)rate;
	/* complex sampling: the band is one sample rate wide */
	packet.if_context.has.bandwidth = true;
	packet.if_context.bandwidth = (double)rate;
	packet.if_context.has.gain = true;
	packet.if_context.gain.stage1 = (float)gain;
	/* CIF0 bit 16: the settings epoch of the run whose data follows, in user bits 7..0 */
	packet.if_context.has.state_and_event_indicators = true;
	packet.if_context.state_and_event_indicators.user_defined = epoch;
	if (failed) {
		/* The Valid Data indicator enabled (bit 30) and clear (bit 18): the run of these settings does not start, and
		 * no data packets follow. The contexts of runs that flow do not enable it. */
		packet.if_context.state_and_event_indicators.has.valid_data = true;
		packet.if_context.state_and_event_indicators.valid_data = false;
	}
	packet.if_context.has.data_packet_payload_format = true;
	fmt->packing_method = VRT_PM_LINK_EFFICIENT;
	fmt->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	fmt->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	fmt->item_packing_field_size = vrt_format_size(rate);
	fmt->data_item_size = vrt_format_size(rate);
	packet.header.packet_size = (uint16_t)vrt_words_packet(&packet);
	width = vrt_write_packet(&packet, buf, words, true);
	if (width < 0) {
		return width;
	}
	vrt_to_big_endian(buf, width);
	return width;
}

int vrt_cmd_context(uint32_t *buf, size_t words, uint32_t stream_id, uint32_t rate, uint64_t freq_hz, int gain,
		    uint8_t epoch, uint32_t sec, uint64_t picoseconds, bool changed, uint8_t count)
{
	return context(buf, words, stream_id, rate, freq_hz, gain, epoch, sec, picoseconds, changed, count, false);
}

int vrt_cmd_context_failed(uint32_t *buf, size_t words, uint32_t stream_id, uint32_t rate, uint64_t freq_hz, int gain,
			   uint8_t epoch, uint32_t sec, uint64_t picoseconds, bool changed, uint8_t count)
{
	return context(buf, words, stream_id, rate, freq_hz, gain, epoch, sec, picoseconds, changed, count, true);
}

enum ack_kind { ACK_EXECUTION, ACK_QUERY, ACK_VALIDATION };

static void send_ack(struct vrt_cmd *cmd, const struct vrt_cmd_ops *ops, void *ctx, const struct peer *destination,
		     enum ack_kind kind, const struct vrt_ack_responses *errors, bool executed)
{
	int32_t words;

	vrt_init_packet(&cmd->ack);
	vrt_init_command(&cmd->ack_cmd);
	cmd->ack.command = &cmd->ack_cmd;
	cmd->ack.header.packet_type = VRT_PT_COMMAND;
	cmd->ack.header.acknowledge = true;
	cmd->ack.fields.stream_id = cmd->pkt.fields.stream_id;
	cmd->ack_cmd.message_id = cmd->cmd.message_id;
	cmd->ack_cmd.cam.controllee_enable = cmd->cmd.cam.controllee_enable;
	cmd->ack_cmd.cam.controllee_format = cmd->cmd.cam.controllee_format;
	cmd->ack_cmd.controllee_id = cmd->cmd.controllee_id;
	memcpy(cmd->ack_cmd.controllee_uuid, cmd->cmd.controllee_uuid, sizeof(cmd->cmd.controllee_uuid));
	cmd->ack_cmd.cam.controller_enable = cmd->cmd.cam.controller_enable;
	cmd->ack_cmd.cam.controller_format = cmd->cmd.cam.controller_format;
	cmd->ack_cmd.controller_id = cmd->cmd.controller_id;
	memcpy(cmd->ack_cmd.controller_uuid, cmd->cmd.controller_uuid, sizeof(cmd->cmd.controller_uuid));

	if (kind == ACK_QUERY) {
		/* Query-state acknowledge: the settings as context fields. */
		struct vrt_cmd_radio radio = {0};
		struct vrt_data_packet_payload_format *format = &cmd->ack.if_context.data_packet_payload_format;

		ops->get(ctx, &radio);
		cmd->ack_cmd.cam.query_state = true;
		cmd->ack.if_context.has.rf_reference_frequency = true;
		cmd->ack.if_context.rf_reference_frequency = (double)(radio.center_hz != 0U ? radio.center_hz : radio.freq_hz);
		cmd->ack.if_context.has.sample_rate = true;
		cmd->ack.if_context.sample_rate = (double)radio.rate_hz;
		cmd->ack.if_context.has.gain = !ops->opts.gain_if_set || radio.gain >= 0;
		cmd->ack.if_context.gain.stage1 = (float)radio.gain;
		if (!ops->opts.no_epoch) {
			/* the epoch of the settings as they are after this command */
			cmd->ack.if_context.has.state_and_event_indicators = true;
			cmd->ack.if_context.state_and_event_indicators.user_defined = radio.epoch;
		}
		cmd->ack.if_context.has.data_packet_payload_format = true;
		format->packing_method = VRT_PM_LINK_EFFICIENT;
		format->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
		format->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
		format->item_packing_field_size = radio.format_size != 0U ? radio.format_size : vrt_format_size(radio.rate_hz);
		format->data_item_size = format->item_packing_field_size;
	} else {
		/* Validation acknowledge (a dry run: nothing was applied) or execution acknowledge. */
		if (kind == ACK_VALIDATION) {
			cmd->ack_cmd.cam.validation = true;
		} else {
			cmd->ack_cmd.cam.execution = true;
			cmd->ack_cmd.cam.scheduled_or_executed = executed;
		}
		cmd->ack_cmd.cam.errors = cmd->cmd.cam.errors && errors != NULL;
		if (cmd->ack_cmd.cam.errors) {
			cmd->ack_cmd.errors = *errors;
		}
	}
	cmd->ack.header.packet_size = (uint16_t)vrt_words_packet(&cmd->ack);
	words = vrt_write_packet(&cmd->ack, cmd->ack_buf, VRT_CMD_ACK_WORDS, true);
	if (words < 0) {
		cmd->st.errors++;
		return;
	}
	vrt_to_big_endian(cmd->ack_buf, words);
	if (ops->send(ctx, destination, cmd->ack_buf, (size_t)words * 4U) != 0) {
		cmd->st.errors++;
	}
}

/* A settings field the receive mode would take but is not running to take: the answer is "field not executed". */
static void not_now(struct vrt_ack_responses *errors, const struct vrt_if_context *context)
{
	if (context->has.rf_reference_frequency) {
		errors->has.rf_reference_frequency = true;
		errors->rf_reference_frequency = VRT_WEF_FIELD_NOT_EXECUTED;
	}
	if (context->has.gain) {
		errors->has.gain = true;
		errors->gain = VRT_WEF_FIELD_NOT_EXECUTED;
	}
	if (context->has.sample_rate) {
		errors->has.sample_rate = true;
		errors->sample_rate = VRT_WEF_FIELD_NOT_EXECUTED;
	}
	if (context->has.data_packet_payload_format) {
		errors->has.data_packet_payload_format = true;
		errors->data_packet_payload_format = VRT_WEF_FIELD_NOT_EXECUTED;
	}
}

/* What a command asks for, checked field by field: the settings to apply, and what is wrong with them. */
struct request {
	struct vrt_ack_responses errors;
	bool any_error;
	uint64_t freq_hz;
	int gain;
	uint32_t rate;
};

static void flag_out_of_range(bool *has, uint32_t *field, struct request *req)
{
	*has = true;
	*field = VRT_WEF_PARAMETER_OUT_OF_RANGE;
	req->any_error = true;
}

static void check_frequency(const struct vrt_cmd_ops *ops, void *ctx, const struct vrt_if_context *context,
			    struct request *req)
{
	const double requested = context->rf_reference_frequency;

	if (requested < 0.0 || requested != floor(requested) || requested > 6e9 ||
	    !ops->freq_ok(ctx, (uint64_t)requested)) {
		flag_out_of_range(&req->errors.has.rf_reference_frequency, &req->errors.rf_reference_frequency, req);
	} else {
		req->freq_hz = (uint64_t)requested;
	}
}

static void check_gain(const struct vrt_cmd_ops *ops, void *ctx, const struct vrt_if_context *context,
		       struct request *req)
{
	const float gain_db = context->gain.stage1;

	if (context->gain.stage2 != 0.0f || gain_db != floorf(gain_db) ||
	    ((ops->opts.no_auto_gain || gain_db != -1.0f) && (gain_db < 0.0f || gain_db > (float)ops->gain_max(ctx)))) {
		flag_out_of_range(&req->errors.has.gain, &req->errors.gain, req);
	} else {
		req->gain = (int)gain_db;
	}
}

/* The rate is checked before the payload format: the format is the one of the rate the data will have. */
static void check_rate(const struct vrt_cmd_ops *ops, void *ctx, const struct vrt_if_context *context,
		       struct request *req)
{
	const double reference = context->sample_rate;
	const bool bad = ops->rate_valid != NULL
				 ? !ops->rate_valid(ctx, reference)
				 : (reference != floor(reference) || reference < 1.0 || reference > 1e9 ||
				    !ops->rate_ok(ctx, (uint32_t)reference));

	if (bad) {
		flag_out_of_range(&req->errors.has.sample_rate, &req->errors.sample_rate, req);
		/* a rate the radio does not have has no format of its own: only the 8 bit one is asked for with it */
		req->rate = 0U;
	} else {
		req->rate = (uint32_t)reference;
	}
}

static void check_format(const struct vrt_cmd_ops *ops, void *ctx, const struct vrt_if_context *context,
			 struct request *req)
{
	const struct vrt_data_packet_payload_format *format = &context->data_packet_payload_format;
	const unsigned int size = vrt_format_size(req->rate);

	/* 8 bit items (sizes 7/7) at every rate but 80 MS/s, which has 4 bit ones (3/3), and only these */
	if (ops->format_ok != NULL ? !ops->format_ok(ctx, format, req->rate) :
	    (format->packing_method != VRT_PM_LINK_EFFICIENT || format->real_or_complex != VRT_ROC_COMPLEX_CARTESIAN ||
	     format->data_item_format != VRT_DIF_SIGNED_FIXED_POINT || format->data_item_size != size ||
	     format->item_packing_field_size != size)) {
		flag_out_of_range(&req->errors.has.data_packet_payload_format,
				  &req->errors.data_packet_payload_format, req);
	}
}

/* A host that is not the subscriber may ask for the state, and ask whether the radio would take settings (a dry
 * run: they are checked as for the subscriber, never applied), in every mode, each within a budget of its own
 * (query_ok, dry_ok). It may not change anything. True: the command is answered or refused, nothing more to do. */
static bool handled_as_guest(struct vrt_cmd *cmd, const struct vrt_cmd_ops *ops, void *ctx, const struct peer *from,
			     bool settings, bool probe)
{
	if (cmd->cmd.cam.query_state && !settings && !cmd->cmd.cam.execution) {
		if (ops->query_ok(ctx, from)) {
			send_ack(cmd, ops, ctx, from, ACK_QUERY, NULL, false);
			cmd->st.queries++;
		} else {
			cmd->st.queries_limited++;
		}
		return true;
	}
	if (!probe) {
		cmd->st.rejected++;
		return true;
	}
	if (!ops->dry_ok(ctx, from)) {
		cmd->st.dry_runs_limited++;
		return true;
	}
	return false;
}

/* The settings that passed their check, handed to the radio; a field it refuses is flagged or counted. */
static void apply_settings(struct vrt_cmd *cmd, const struct vrt_cmd_ops *ops, void *ctx,
			   const struct vrt_if_context *context, struct request *req)
{
	if (context->has.rf_reference_frequency && !req->errors.has.rf_reference_frequency &&
	    ops->set_freq(ctx, req->freq_hz) != 0) {
		flag_out_of_range(&req->errors.has.rf_reference_frequency, &req->errors.rf_reference_frequency, req);
	}
	if (context->has.gain && !req->errors.has.gain && ops->set_gain(ctx, req->gain) != 0) {
		cmd->st.errors++;
	}
	if (context->has.sample_rate && !req->errors.has.sample_rate && ops->set_rate(ctx, req->rate) != 0) {
		cmd->st.errors++;
	}
	if (context->has.data_packet_payload_format && !req->errors.has.data_packet_payload_format &&
	    ops->set_format != NULL && ops->set_format(ctx, &context->data_packet_payload_format) != 0) {
		cmd->st.errors++;
	}
	if (ops->applied != NULL) {
		ops->applied(ctx);
	}
}

static void handle_command(struct vrt_cmd *cmd, const struct vrt_cmd_ops *ops, void *ctx, const struct peer *from,
			   bool is_sub)
{
	const struct vrt_if_context *context = &cmd->pkt.if_context;
	struct vrt_cmd_radio radio = {0};
	struct request req = {0};
	bool executed = false, held = false;
	const bool settings = context->has.rf_reference_frequency || context->has.gain ||
			      context->has.sample_rate || context->has.data_packet_payload_format;
	const bool dry = cmd->cmd.cam.action_mode == VRT_AM_DRY_RUN;
	/* a dry run that asks for a validation acknowledge and nothing else: what a host that is not the subscriber may do */
	const bool probe = dry && cmd->cmd.cam.validation && !cmd->cmd.cam.execution && !cmd->cmd.cam.query_state;
	bool exec;

	ops->get(ctx, &radio);
	req.freq_hz = radio.freq_hz;
	req.gain = radio.gain;
	req.rate = radio.rate_hz;
	cmd->st.commands++;
	if (cmd->pkt.header.acknowledge || cmd->pkt.header.cancellation) {
		/* a cancellation does not stop the stream: VRTX with a cookie does */
		return;
	}
	if (cmd->pkt.fields.stream_id != cmd->stream_id) {
		cmd->st.bad++;
		return;
	}
	if (!is_sub && handled_as_guest(cmd, ops, ctx, from, settings, probe)) {
		return;
	}
	if (context->has.rf_reference_frequency) {
		check_frequency(ops, ctx, context, &req);
	}
	if (context->has.gain) {
		check_gain(ops, ctx, context, &req);
	}
	if (context->has.sample_rate) {
		check_rate(ops, ctx, context, &req);
	}
	if (context->has.data_packet_payload_format) {
		check_format(ops, ctx, context, &req);
	}
	/* a dry run applies nothing, whoever asks (a host that is not the subscriber only gets this far with one) */
	exec = is_sub && cmd->cmd.cam.action_mode == VRT_AM_EXECUTE;
	if (exec && settings) {
		held = ops->exec_begin == NULL || ops->exec_begin(ctx);
		if (!held) {
			/* the receive mode does not run (a transmit run, or no stream): the settings are not changed now */
			memset(&req.errors, 0, sizeof(req.errors));
			not_now(&req.errors, context);
			req.any_error = true;
			exec = false;
			cmd->st.refused_mode++;
		}
	}
	if (exec && (!req.any_error || cmd->cmd.cam.permit_errors)) {
		apply_settings(cmd, ops, ctx, context, &req);
		executed = true;
	}
	if (held && ops->exec_end != NULL) {
		ops->exec_end(ctx);
	}
	if (dry && cmd->cmd.cam.validation && !ops->opts.no_validation) {
		/* before the execution acknowledge, if the subscriber asked for both: the validation comes first */
		send_ack(cmd, ops, ctx, from, ACK_VALIDATION, req.any_error ? &req.errors : NULL, false);
		cmd->st.dry_runs++;
	}
	if (cmd->cmd.cam.execution && (!cmd->cmd.cam.nack_only || req.any_error)) {
		send_ack(cmd, ops, ctx, from, ACK_EXECUTION, req.any_error ? &req.errors : NULL, executed);
	}
	if (cmd->cmd.cam.query_state) {
		send_ack(cmd, ops, ctx, from, ACK_QUERY, NULL, false);
		cmd->st.queries++;
	}
}

void vrt_cmd_handle(struct vrt_cmd *cmd, const struct vrt_cmd_ops *ops, void *ctx, const struct peer *from,
		    const uint8_t *data, size_t len, bool is_sub)
{
	int32_t words, result;

	if (len >= 4U && len > sizeof(cmd->rx_words) && ops->opts.trailing_ok) {
		/* the packet's own length (header word, low 16 bits), the rest of the datagram is padding */
		size_t own = (((size_t)data[2] << 8) | data[3]) * 4U;

		if (own >= 8U && own <= sizeof(cmd->rx_words) && own <= len) {
			len = own;
		}
	}
	if (len > sizeof(cmd->rx_words) || len < 8U || (len % 4U) != 0U) {
		cmd->st.bad++;
		return;
	}
	memcpy(cmd->rx_words, data, len);
	words = (int32_t)(len / 4U);
	vrt_from_big_endian(cmd->rx_words, words);
	vrt_init_packet(&cmd->pkt);
	vrt_init_command(&cmd->cmd);
	cmd->pkt.command = &cmd->cmd;
	result = vrt_read_packet(cmd->rx_words, words, &cmd->pkt, true);
	if (result < 0 || !vrt_is_command(&cmd->pkt.header)) {
		cmd->st.bad++;
		return;
	}
	handle_command(cmd, ops, ctx, from, is_sub);
}
