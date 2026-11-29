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

void vrt_cmd_init(struct vrt_cmd *c, uint32_t stream_id)
{
	memset(c, 0, sizeof(*c));
	c->stream_id = stream_id;
}

static int context(uint32_t *buf, size_t words, uint32_t stream_id, uint32_t rate, uint64_t freq_hz, int gain,
		   uint8_t epoch, uint32_t sec, uint64_t ps, bool changed, uint8_t count, bool failed)
{
	struct vrt_packet p;
	struct vrt_data_packet_payload_format *fmt = &p.if_context.data_packet_payload_format;
	int32_t w;

	vrt_init_packet(&p);
	p.header.packet_type = VRT_PT_IF_CONTEXT;
	p.header.packet_count = count & 0xfU;
	p.fields.stream_id = stream_id;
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
	if (failed) {
		/* The Valid Data indicator enabled (bit 30) and clear (bit 18): the run of these settings does not start, and
		 * no data packets follow. The contexts of runs that flow do not enable it. */
		p.if_context.state_and_event_indicators.has.valid_data = true;
		p.if_context.state_and_event_indicators.valid_data = false;
	}
	p.if_context.has.data_packet_payload_format = true;
	fmt->packing_method = VRT_PM_LINK_EFFICIENT;
	fmt->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	fmt->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	fmt->item_packing_field_size = vrt_format_size(rate);
	fmt->data_item_size = vrt_format_size(rate);
	p.header.packet_size = (uint16_t)vrt_words_packet(&p);
	w = vrt_write_packet(&p, buf, words, true);
	if (w < 0) {
		return w;
	}
	vrt_to_big_endian(buf, w);
	return w;
}

int vrt_cmd_context(uint32_t *buf, size_t words, uint32_t stream_id, uint32_t rate, uint64_t freq_hz, int gain,
		    uint8_t epoch, uint32_t sec, uint64_t ps, bool changed, uint8_t count)
{
	return context(buf, words, stream_id, rate, freq_hz, gain, epoch, sec, ps, changed, count, false);
}

int vrt_cmd_context_failed(uint32_t *buf, size_t words, uint32_t stream_id, uint32_t rate, uint64_t freq_hz, int gain,
			   uint8_t epoch, uint32_t sec, uint64_t ps, bool changed, uint8_t count)
{
	return context(buf, words, stream_id, rate, freq_hz, gain, epoch, sec, ps, changed, count, true);
}

enum ack_kind { ACK_EXECUTION, ACK_QUERY, ACK_VALIDATION };

static void send_ack(struct vrt_cmd *c, const struct vrt_cmd_ops *ops, void *ctx, const struct peer *to,
		     enum ack_kind kind, const struct vrt_ack_responses *errors, bool executed)
{
	int32_t words;

	vrt_init_packet(&c->ack);
	vrt_init_command(&c->ack_cmd);
	c->ack.command = &c->ack_cmd;
	c->ack.header.packet_type = VRT_PT_COMMAND;
	c->ack.header.acknowledge = true;
	c->ack.fields.stream_id = c->pkt.fields.stream_id;
	c->ack_cmd.message_id = c->cmd.message_id;
	c->ack_cmd.cam.controllee_enable = c->cmd.cam.controllee_enable;
	c->ack_cmd.cam.controllee_format = c->cmd.cam.controllee_format;
	c->ack_cmd.controllee_id = c->cmd.controllee_id;
	memcpy(c->ack_cmd.controllee_uuid, c->cmd.controllee_uuid, sizeof(c->cmd.controllee_uuid));
	c->ack_cmd.cam.controller_enable = c->cmd.cam.controller_enable;
	c->ack_cmd.cam.controller_format = c->cmd.cam.controller_format;
	c->ack_cmd.controller_id = c->cmd.controller_id;
	memcpy(c->ack_cmd.controller_uuid, c->cmd.controller_uuid, sizeof(c->cmd.controller_uuid));

	if (kind == ACK_QUERY) {
		/* Query-state acknowledge: the settings as context fields. */
		struct vrt_cmd_radio rs = {0};
		struct vrt_data_packet_payload_format *f = &c->ack.if_context.data_packet_payload_format;

		ops->get(ctx, &rs);
		c->ack_cmd.cam.query_state = true;
		c->ack.if_context.has.rf_reference_frequency = true;
		c->ack.if_context.rf_reference_frequency = (double)(rs.center_hz != 0U ? rs.center_hz : rs.freq_hz);
		c->ack.if_context.has.sample_rate = true;
		c->ack.if_context.sample_rate = (double)rs.rate_hz;
		c->ack.if_context.has.gain = !ops->opts.gain_if_set || rs.gain >= 0;
		c->ack.if_context.gain.stage1 = (float)rs.gain;
		if (!ops->opts.no_epoch) {
			/* the epoch of the settings as they are after this command */
			c->ack.if_context.has.state_and_event_indicators = true;
			c->ack.if_context.state_and_event_indicators.user_defined = rs.epoch;
		}
		c->ack.if_context.has.data_packet_payload_format = true;
		f->packing_method = VRT_PM_LINK_EFFICIENT;
		f->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
		f->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
		f->item_packing_field_size = rs.format_size != 0U ? rs.format_size : vrt_format_size(rs.rate_hz);
		f->data_item_size = f->item_packing_field_size;
	} else {
		/* Validation acknowledge (a dry run: nothing was applied) or execution acknowledge. */
		if (kind == ACK_VALIDATION) {
			c->ack_cmd.cam.validation = true;
		} else {
			c->ack_cmd.cam.execution = true;
			c->ack_cmd.cam.scheduled_or_executed = executed;
		}
		c->ack_cmd.cam.errors = c->cmd.cam.errors && errors != NULL;
		if (c->ack_cmd.cam.errors) {
			c->ack_cmd.errors = *errors;
		}
	}
	c->ack.header.packet_size = (uint16_t)vrt_words_packet(&c->ack);
	words = vrt_write_packet(&c->ack, c->ack_buf, VRT_CMD_ACK_WORDS, true);
	if (words < 0) {
		c->st.errors++;
		return;
	}
	vrt_to_big_endian(c->ack_buf, words);
	if (ops->send(ctx, to, c->ack_buf, (size_t)words * 4U) != 0) {
		c->st.errors++;
	}
}

/* A settings field the receive mode would take but is not running to take: the answer is "field not executed". */
static void not_now(struct vrt_ack_responses *e, const struct vrt_if_context *c)
{
	if (c->has.rf_reference_frequency) {
		e->has.rf_reference_frequency = true;
		e->rf_reference_frequency = VRT_WEF_FIELD_NOT_EXECUTED;
	}
	if (c->has.gain) {
		e->has.gain = true;
		e->gain = VRT_WEF_FIELD_NOT_EXECUTED;
	}
	if (c->has.sample_rate) {
		e->has.sample_rate = true;
		e->sample_rate = VRT_WEF_FIELD_NOT_EXECUTED;
	}
	if (c->has.data_packet_payload_format) {
		e->has.data_packet_payload_format = true;
		e->data_packet_payload_format = VRT_WEF_FIELD_NOT_EXECUTED;
	}
}

static void handle_command(struct vrt_cmd *c, const struct vrt_cmd_ops *ops, void *ctx, const struct peer *from,
			   bool is_sub)
{
	struct vrt_ack_responses errors = {0};
	const struct vrt_if_context *fc = &c->pkt.if_context;
	struct vrt_cmd_radio rs = {0};
	uint64_t hz;
	int gain;
	uint32_t rate;
	bool any_error = false, executed = false, exec, held = false;
	bool settings = fc->has.rf_reference_frequency || fc->has.gain || fc->has.sample_rate ||
			fc->has.data_packet_payload_format;
	bool dry = c->cmd.cam.action_mode == VRT_AM_DRY_RUN;
	/* a dry run that asks for a validation acknowledge and nothing else: what a host that is not the subscriber may do */
	bool probe = dry && c->cmd.cam.validation && !c->cmd.cam.execution && !c->cmd.cam.query_state;

	ops->get(ctx, &rs);
	hz = rs.freq_hz;
	gain = rs.gain;
	rate = rs.rate_hz;
	c->st.commands++;
	if (c->pkt.header.acknowledge) {
		return;
	}
	if (c->pkt.header.cancellation) {
		/* a cancellation does not stop the stream: VRTX with a cookie does */
		return;
	}
	if (c->pkt.fields.stream_id != c->stream_id) {
		c->st.bad++;
		return;
	}
	if (!is_sub) {
		/*
		 * A host that is not the subscriber may ask for the state, and ask whether the radio would take settings (a
		 * dry run: they are checked as for the subscriber, never applied), in every mode, each within a budget of its
		 * own (query_ok, dry_ok). It may not change anything.
		 */
		if (c->cmd.cam.query_state && !settings && !c->cmd.cam.execution) {
			if (ops->query_ok(ctx, from)) {
				send_ack(c, ops, ctx, from, ACK_QUERY, NULL, false);
				c->st.queries++;
			} else {
				c->st.queries_limited++;
			}
			return;
		}
		if (!probe) {
			c->st.rejected++;
			return;
		}
		if (!ops->dry_ok(ctx, from)) {
			c->st.dry_runs_limited++;
			return;
		}
	}
	if (fc->has.rf_reference_frequency) {
		double f = fc->rf_reference_frequency;

		if (f < 0.0 || f != floor(f) || f > 6e9 || !ops->freq_ok(ctx, (uint64_t)f)) {
			errors.has.rf_reference_frequency = true;
			errors.rf_reference_frequency = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			any_error = true;
		} else {
			hz = (uint64_t)f;
		}
	}
	if (fc->has.gain) {
		float g = fc->gain.stage1;

		if (fc->gain.stage2 != 0.0f || g != floorf(g) ||
		    ((ops->opts.no_auto_gain || g != -1.0f) && (g < 0.0f || g > (float)ops->gain_max(ctx)))) {
			errors.has.gain = true;
			errors.gain = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			any_error = true;
		} else {
			gain = (int)g;
		}
	}
	/* The rate first: the payload format is the one of the rate the data will have (of this command's, else the radio's) */
	if (fc->has.sample_rate) {
		double r = fc->sample_rate;

		bool bad = ops->rate_valid != NULL
				   ? !ops->rate_valid(ctx, r)
				   : (r != floor(r) || r < 1.0 || r > 1e9 || !ops->rate_ok(ctx, (uint32_t)r));

		if (bad) {
			errors.has.sample_rate = true;
			errors.sample_rate = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			any_error = true;
			/* a rate the radio does not have has no format of its own: only the 8 bit one is asked for with it */
			rate = 0U;
		} else {
			rate = (uint32_t)r;
		}
	}
	if (fc->has.data_packet_payload_format) {
		const struct vrt_data_packet_payload_format *f = &fc->data_packet_payload_format;
		const unsigned int size = vrt_format_size(rate);

		/* 8 bit items (sizes 7/7) at every rate but 80 MS/s, which has 4 bit ones (3/3), and only these */
		if (ops->format_ok != NULL ? !ops->format_ok(ctx, f, rate) :
		    (f->packing_method != VRT_PM_LINK_EFFICIENT ||
		     f->real_or_complex != VRT_ROC_COMPLEX_CARTESIAN ||
		     f->data_item_format != VRT_DIF_SIGNED_FIXED_POINT || f->data_item_size != size ||
		     f->item_packing_field_size != size)) {
			errors.has.data_packet_payload_format = true;
			errors.data_packet_payload_format = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			any_error = true;
		}
	}
	/* a dry run applies nothing, whoever asks (a host that is not the subscriber only gets this far with one) */
	exec = is_sub && c->cmd.cam.action_mode == VRT_AM_EXECUTE;
	if (exec && settings) {
		held = ops->exec_begin == NULL || ops->exec_begin(ctx);
		if (!held) {
			/* the receive mode does not run (a transmit run, or no stream): the settings are not changed now */
			memset(&errors, 0, sizeof(errors));
			not_now(&errors, fc);
			any_error = true;
			exec = false;
			c->st.refused_mode++;
		}
	}
	if (exec && (!any_error || c->cmd.cam.permit_errors)) {
		if (fc->has.rf_reference_frequency && !errors.has.rf_reference_frequency &&
		    ops->set_freq(ctx, hz) != 0) {
			errors.has.rf_reference_frequency = true;
			errors.rf_reference_frequency = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			any_error = true;
		}
		if (fc->has.gain && !errors.has.gain && ops->set_gain(ctx, gain) != 0) {
			c->st.errors++;
		}
		if (fc->has.sample_rate && !errors.has.sample_rate && ops->set_rate(ctx, rate) != 0) {
			c->st.errors++;
		}
		if (fc->has.data_packet_payload_format && !errors.has.data_packet_payload_format &&
		    ops->set_format != NULL && ops->set_format(ctx, &fc->data_packet_payload_format) != 0) {
			c->st.errors++;
		}
		if (ops->applied != NULL) {
			ops->applied(ctx);
		}
		executed = true;
	}
	if (held && ops->exec_end != NULL) {
		ops->exec_end(ctx);
	}
	if (dry && c->cmd.cam.validation && !ops->opts.no_validation) {
		/* before the execution acknowledge, if the subscriber asked for both: the validation comes first */
		send_ack(c, ops, ctx, from, ACK_VALIDATION, any_error ? &errors : NULL, false);
		c->st.dry_runs++;
	}
	if (c->cmd.cam.execution && (!c->cmd.cam.nack_only || any_error)) {
		send_ack(c, ops, ctx, from, ACK_EXECUTION, any_error ? &errors : NULL, executed);
	}
	if (c->cmd.cam.query_state) {
		send_ack(c, ops, ctx, from, ACK_QUERY, NULL, false);
		c->st.queries++;
	}
}

void vrt_cmd_handle(struct vrt_cmd *c, const struct vrt_cmd_ops *ops, void *ctx, const struct peer *from,
		    const uint8_t *data, size_t len, bool is_sub)
{
	int32_t words, rv;

	if (len >= 4U && len > sizeof(c->rx_words) && ops->opts.trailing_ok) {
		/* the packet's own length (header word, low 16 bits), the rest of the datagram is padding */
		size_t own = (((size_t)data[2] << 8) | data[3]) * 4U;

		if (own >= 8U && own <= sizeof(c->rx_words) && own <= len) {
			len = own;
		}
	}
	if (len > sizeof(c->rx_words) || len < 8U || (len % 4U) != 0U) {
		c->st.bad++;
		return;
	}
	memcpy(c->rx_words, data, len);
	words = (int32_t)(len / 4U);
	vrt_from_big_endian(c->rx_words, words);
	vrt_init_packet(&c->pkt);
	vrt_init_command(&c->cmd);
	c->pkt.command = &c->cmd;
	rv = vrt_read_packet(c->rx_words, words, &c->pkt, true);
	if (rv < 0 || !vrt_is_command(&c->pkt.header)) {
		c->st.bad++;
		return;
	}
	handle_command(c, ops, ctx, from, is_sub);
}
