/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * apps/vrt_49_2/src/vrt_cmd.c: the VITA 49.2 command packets. A query of the state is answered in every mode from
 * any host within its budget; settings are executed in the receive mode only, at any other time the answer says
 * "field not executed". The packets are libvrt's own encoding, as vrt_udp and the Soapy module make them.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <vrt/vrt_init.h>
#include <vrt/vrt_read.h>
#include <vrt/vrt_types.h>
#include <vrt/vrt_util.h>
#include <vrt/vrt_words.h>
#include <vrt/vrt_write.h>

#include "vrt_cmd.h"

#define STREAM_ID 0x5d5d0001U

static struct {
	struct vrt_cmd c;
	struct vrt_cmd_radio r;
	/* the mode: settings may be executed (the receive mode runs) */
	bool now;
	bool query_ok;
	unsigned int queries_asked, begins, ends, set_freq, set_gain, set_rate;
	uint64_t last_freq;
	int set_freq_ret;
	struct {
		uint8_t data[VRT_CMD_ACK_BYTES];
		size_t len;
		struct peer to;
	} sent[4];
	unsigned int nsent;
} e;

static void o_get(void *ctx, struct vrt_cmd_radio *r)
{
	ARG_UNUSED(ctx);
	*r = e.r;
}

static bool o_freq_ok(void *ctx, uint64_t hz)
{
	ARG_UNUSED(ctx);
	return hz >= 2200000000ULL && hz <= 2900000000ULL;
}

static bool o_rate_ok(void *ctx, uint32_t hz)
{
	ARG_UNUSED(ctx);
	return hz == 20000000U || hz == 40000000U;
}

static int o_gain_max(void *ctx)
{
	ARG_UNUSED(ctx);
	return 71;
}

static int o_set_freq(void *ctx, uint64_t hz)
{
	ARG_UNUSED(ctx);
	e.set_freq++;
	e.last_freq = hz;
	return e.set_freq_ret;
}

static int o_set_gain(void *ctx, int gain)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(gain);
	e.set_gain++;
	return 0;
}

static int o_set_rate(void *ctx, uint32_t hz)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(hz);
	e.set_rate++;
	return 0;
}

static bool o_query_ok(void *ctx, const struct peer *from)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(from);
	e.queries_asked++;
	return e.query_ok;
}

static int o_send(void *ctx, const struct peer *to, const void *payload, size_t len)
{
	ARG_UNUSED(ctx);
	zassert_true(e.nsent < ARRAY_SIZE(e.sent));
	zassert_true(len <= VRT_CMD_ACK_BYTES, "an acknowledge of %zu bytes does not fit the slot", len);
	memcpy(e.sent[e.nsent].data, payload, len);
	e.sent[e.nsent].len = len;
	e.sent[e.nsent].to = *to;
	e.nsent++;
	return 0;
}

static bool o_exec_begin(void *ctx)
{
	ARG_UNUSED(ctx);
	if (!e.now) {
		return false;
	}
	e.begins++;
	return true;
}

static void o_exec_end(void *ctx)
{
	ARG_UNUSED(ctx);
	e.ends++;
}

static const struct vrt_cmd_ops ops = {.get = o_get, .freq_ok = o_freq_ok, .rate_ok = o_rate_ok,
				       .gain_max = o_gain_max, .set_freq = o_set_freq, .set_gain = o_set_gain,
				       .set_rate = o_set_rate, .query_ok = o_query_ok, .send = o_send,
				       .exec_begin = o_exec_begin, .exec_end = o_exec_end};

static void before(void *unused)
{
	ARG_UNUSED(unused);
	memset(&e, 0, sizeof(e));
	vrt_cmd_init(&e.c, STREAM_ID);
	e.r = (struct vrt_cmd_radio){.freq_hz = 2412000000ULL, .center_hz = 2412000123ULL, .gain = -1,
				     .rate_hz = 20000000U, .epoch = 7};
	e.query_ok = true;
}

ZTEST_SUITE(vrt_cmd, NULL, NULL, before, NULL, NULL);

static struct peer mkpeer(uint8_t id)
{
	struct peer p = {.v6 = false, .port = 5000U + id};

	p.mac[0] = 0x02;
	p.mac[5] = id;
	p.addr[3] = id;
	p.local[3] = 100;
	return p;
}

struct cmd_args {
	bool execution, query, errors, nack_only;
	bool has_freq, has_gain, has_rate, has_format, uuids;
	double freq, gain, rate;
	uint32_t stream_id;
};

/* a command packet as vrt_udp makes it */
static size_t make(uint8_t *out, size_t cap, const struct cmd_args *a)
{
	static uint32_t msg_id = 1;
	uint32_t buf[64];
	struct vrt_packet p;
	struct vrt_command c;
	int32_t w;

	vrt_init_packet(&p);
	vrt_init_command(&c);
	p.command = &c;
	p.header.packet_type = VRT_PT_COMMAND;
	p.fields.stream_id = a->stream_id != 0U ? a->stream_id : STREAM_ID;
	c.message_id = msg_id++;
	c.cam.action_mode = VRT_AM_EXECUTE;
	c.cam.execution = a->execution;
	c.cam.errors = a->errors;
	c.cam.nack_only = a->nack_only;
	c.cam.query_state = a->query;
	if (a->has_freq) {
		p.if_context.has.rf_reference_frequency = true;
		p.if_context.rf_reference_frequency = a->freq;
	}
	if (a->has_gain) {
		p.if_context.has.gain = true;
		p.if_context.gain.stage1 = (float)a->gain;
	}
	if (a->has_rate) {
		p.if_context.has.sample_rate = true;
		p.if_context.sample_rate = a->rate;
	}
	if (a->has_format) {
		struct vrt_data_packet_payload_format *f = &p.if_context.data_packet_payload_format;

		p.if_context.has.data_packet_payload_format = true;
		f->packing_method = VRT_PM_LINK_EFFICIENT;
		f->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
		f->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
		f->item_packing_field_size = 7;
		f->data_item_size = 7;
	}
	if (a->uuids) {
		c.cam.controllee_enable = true;
		c.cam.controllee_format = VRT_IDF_UUID;
		c.cam.controller_enable = true;
		c.cam.controller_format = VRT_IDF_UUID;
		for (int k = 0; k < 4; k++) {
			c.controllee_uuid[k] = 0x11111111U * (uint32_t)(k + 1);
			c.controller_uuid[k] = 0x22222222U * (uint32_t)(k + 1);
		}
	}
	p.header.packet_size = (uint16_t)vrt_words_packet(&p);
	w = vrt_write_packet(&p, buf, ARRAY_SIZE(buf), true);
	zassert_true(w > 0);
	vrt_to_big_endian(buf, w);
	zassert_true((size_t)w * 4U <= cap);
	memcpy(out, buf, (size_t)w * 4U);
	return (size_t)w * 4U;
}

static void run(const struct peer *from, const struct cmd_args *a, bool is_sub)
{
	uint8_t pkt[256];
	size_t len = make(pkt, sizeof(pkt), a);

	e.nsent = 0;
	vrt_cmd_handle(&e.c, &ops, NULL, from, pkt, len, is_sub);
}

static void read_ack(unsigned int i, struct vrt_packet *p, struct vrt_command *c)
{
	uint32_t w[VRT_CMD_ACK_WORDS];

	zassert_true(i < e.nsent);
	memcpy(w, e.sent[i].data, e.sent[i].len);
	vrt_from_big_endian(w, (int32_t)(e.sent[i].len / 4U));
	vrt_init_packet(p);
	vrt_init_command(c);
	p->command = c;
	zassert_true(vrt_read_packet(w, (int32_t)(e.sent[i].len / 4U), p, true) > 0);
}

/* The Soapy module's open probe and vrt_udp's second acknowledge: query-state alone, no settings */
static const struct cmd_args probe = {.query = true};

ZTEST(vrt_cmd, test_a_query_from_another_host_is_answered_in_every_mode)
{
	struct peer b = mkpeer(6);

	for (int mode = 0; mode < 2; mode++) {
		struct vrt_packet p;
		struct vrt_command c;

		e.now = mode == 1; /* idle or transmit (not the receive mode), then the receive mode */
		run(&b, &probe, false);
		zassert_equal(e.nsent, 1U, "mode %d", mode);
		zassert_mem_equal(&e.sent[0].to, &b, sizeof(b), "to the asker");
		read_ack(0, &p, &c);
		zassert_true(c.cam.query_state);
		zassert_true(p.if_context.has.rf_reference_frequency);
		zassert_equal((uint64_t)p.if_context.rf_reference_frequency, 2412000123ULL, "the LO's real frequency");
		zassert_true(p.if_context.has.sample_rate);
		zassert_equal((uint32_t)p.if_context.sample_rate, 20000000U);
		zassert_true(p.if_context.has.gain);
		zassert_equal((int)p.if_context.gain.stage1, -1);
		zassert_true(p.if_context.has.state_and_event_indicators);
		zassert_equal(p.if_context.state_and_event_indicators.user_defined, 7U, "the epoch");
	}
	zassert_equal(e.begins, 0U, "a query needs no mode");
	zassert_equal(e.set_freq + e.set_gain + e.set_rate, 0U);
	zassert_equal(e.c.st.queries, 2U);
}

/* The acknowledges go out of the status slots of net.c, whose body is VRT_CMD_ACK_BYTES: the longest the module makes
 * is a command with both UUIDs and every field, refused for every field; one that did not fit would be an error
 * counted, not a truncated packet */
ZTEST(vrt_cmd, test_the_acks_fit_their_slot_with_every_identifier_and_field)
{
	struct peer a = mkpeer(5);
	const struct cmd_args all = {.execution = true, .errors = true, .query = true, .uuids = true, .has_freq = true,
				     .freq = 2437000000.0, .has_gain = true, .gain = 30.0, .has_rate = true, .rate = 40e6,
				     .has_format = true};
	const struct cmd_args ask = {.query = true, .uuids = true};
	size_t longest = 0;

	for (int mode = 0; mode < 3; mode++) {
		struct cmd_args c = all;

		e.now = mode != 0;
		if (mode == 2) {
			/* in the receive mode, a range error in every field the validation looks at */
			c.freq = 5800e6;
			c.gain = 200.0;
			c.rate = 7e6;
		}
		run(&a, &c, true);
		zassert_equal(e.c.st.errors, 0U, "an acknowledge that did not fit would be an error");
		zassert_true(e.nsent >= 1U);
		for (unsigned int k = 0; k < e.nsent; k++) {
			zassert_true(e.sent[k].len <= VRT_CMD_ACK_BYTES);
			longest = MAX(longest, e.sent[k].len);
		}
	}
	run(&a, &ask, false);
	zassert_equal(e.nsent, 1U);
	longest = MAX(longest, e.sent[0].len);
	run(&a, &probe, false);
	TC_PRINT("longest acknowledge %zu of %u bytes, a plain query acknowledge %zu\n", longest, VRT_CMD_ACK_BYTES,
		 e.sent[0].len);
	zassert_equal(e.c.st.errors, 0U);
}

ZTEST(vrt_cmd, test_another_host_has_a_budget_for_the_query)
{
	struct peer b = mkpeer(6);

	e.query_ok = false;
	run(&b, &probe, false);
	zassert_equal(e.nsent, 0U);
	zassert_equal(e.queries_asked, 1U);
	zassert_equal(e.c.st.queries_limited, 1U);
	e.query_ok = true;
	run(&b, &probe, false);
	zassert_equal(e.nsent, 1U);
}

ZTEST(vrt_cmd, test_another_host_may_only_ask)
{
	struct peer b = mkpeer(6);
	const struct cmd_args set = {.execution = true, .errors = true, .has_freq = true, .freq = 2437000000.0};
	const struct cmd_args ask_and_ack = {.execution = true, .query = true};

	e.now = true;
	run(&b, &set, false);
	zassert_equal(e.nsent, 0U);
	zassert_equal(e.set_freq, 0U, "not the subscriber: nothing is changed");
	run(&b, &ask_and_ack, false);
	zassert_equal(e.nsent, 0U, "a command that wants an execution acknowledge is not a query");
	zassert_equal(e.c.st.rejected, 2U);
	zassert_equal(e.queries_asked, 0U, "no budget spent on what is refused anyway");
}

ZTEST(vrt_cmd, test_the_subscriber_asks_outside_the_receive_mode_too)
{
	struct peer a = mkpeer(5);

	e.now = false;
	run(&a, &probe, true);
	zassert_equal(e.nsent, 1U);
	zassert_equal(e.queries_asked, 0U, "the subscriber has no budget of this kind");
}

ZTEST(vrt_cmd, test_settings_in_the_receive_mode)
{
	struct peer a = mkpeer(5);
	const struct cmd_args set = {.execution = true, .errors = true, .query = true, .has_freq = true,
				     .freq = 2437000000.0, .has_gain = true, .gain = 30.0, .has_rate = true,
				     .rate = 40e6};
	struct vrt_packet p;
	struct vrt_command c;

	e.now = true;
	run(&a, &set, true);
	zassert_equal(e.set_freq, 1U);
	zassert_equal(e.last_freq, 2437000000ULL);
	zassert_equal(e.set_gain, 1U);
	zassert_equal(e.set_rate, 1U);
	zassert_equal(e.begins, 1U);
	zassert_equal(e.ends, 1U, "the mode is let go");
	zassert_equal(e.nsent, 2U, "the execution acknowledge, then the state");
	read_ack(0, &p, &c);
	zassert_true(c.cam.execution && c.cam.scheduled_or_executed && !c.cam.errors);
	read_ack(1, &p, &c);
	zassert_true(c.cam.query_state);
}

ZTEST(vrt_cmd, test_settings_outside_the_receive_mode_are_answered_not_now)
{
	struct peer a = mkpeer(5);
	const struct cmd_args set = {.execution = true, .errors = true, .query = true, .has_freq = true,
				     .freq = 2437000000.0, .has_gain = true, .gain = 30.0};
	const struct cmd_args quiet = {.execution = true, .errors = false, .has_rate = true, .rate = 40e6};
	struct vrt_packet p;
	struct vrt_command c;

	e.now = false;
	run(&a, &set, true);
	zassert_equal(e.set_freq + e.set_gain + e.set_rate, 0U, "nothing is changed");
	zassert_equal(e.begins + e.ends, 0U);
	zassert_equal(e.nsent, 2U, "not silence: the refusal, then the state");
	read_ack(0, &p, &c);
	zassert_true(c.cam.execution);
	zassert_false(c.cam.scheduled_or_executed);
	zassert_true(c.cam.errors);
	zassert_true(c.errors.has.rf_reference_frequency);
	zassert_equal(c.errors.rf_reference_frequency, VRT_WEF_FIELD_NOT_EXECUTED);
	zassert_true(c.errors.has.gain);
	zassert_equal(c.errors.gain, VRT_WEF_FIELD_NOT_EXECUTED);
	zassert_false(c.errors.has.sample_rate, "only the fields it asked for");
	read_ack(1, &p, &c);
	zassert_true(c.cam.query_state);
	zassert_equal(e.c.st.refused_mode, 1U);
	/* a command that did not ask for the error words still hears that it was not executed */
	run(&a, &quiet, true);
	zassert_equal(e.nsent, 1U);
	read_ack(0, &p, &c);
	zassert_true(c.cam.execution);
	zassert_false(c.cam.scheduled_or_executed);
	zassert_false(c.cam.errors);
	zassert_equal(e.set_rate, 0U);
}

ZTEST(vrt_cmd, test_out_of_range_in_the_receive_mode_is_the_old_error)
{
	struct peer a = mkpeer(5);
	const struct cmd_args set = {.execution = true, .errors = true, .has_freq = true, .freq = 5800e6};
	struct vrt_packet p;
	struct vrt_command c;

	e.now = true;
	run(&a, &set, true);
	zassert_equal(e.set_freq, 0U);
	zassert_equal(e.nsent, 1U);
	read_ack(0, &p, &c);
	zassert_true(c.cam.errors);
	zassert_equal(c.errors.rf_reference_frequency, VRT_WEF_PARAMETER_OUT_OF_RANGE);
	zassert_false(c.cam.scheduled_or_executed);
	zassert_equal(e.ends, 1U);
}

ZTEST(vrt_cmd, test_wrong_stream_and_junk)
{
	struct peer a = mkpeer(5);
	struct cmd_args other = probe;
	uint8_t junk[12] = {0x60, 0, 0, 3, 1, 2, 3, 4, 5, 6, 7, 8};

	other.stream_id = 0x12345678U;
	run(&a, &other, true);
	zassert_equal(e.nsent, 0U);
	zassert_equal(e.c.st.bad, 1U);
	vrt_cmd_handle(&e.c, &ops, NULL, &a, junk, 5, true);
	vrt_cmd_handle(&e.c, &ops, NULL, &a, junk, sizeof(junk), true);
	zassert_equal(e.nsent, 0U);
	zassert_true(e.c.st.bad >= 2U);
}

ZTEST(vrt_cmd, test_the_context_carries_the_epoch_and_the_stream)
{
	uint32_t buf[64];
	struct vrt_packet p;
	int w = vrt_cmd_context(buf, ARRAY_SIZE(buf), STREAM_ID, 20000000U, 2412000000ULL, 12, 9, 100U, 5ULL, true, 3);

	zassert_true(w > 0);
	vrt_from_big_endian(buf, w);
	vrt_init_packet(&p);
	zassert_equal(vrt_read_packet(buf, w, &p, true), w);
	zassert_equal(p.fields.stream_id, STREAM_ID);
	zassert_equal(p.if_context.state_and_event_indicators.user_defined, 9U);
	zassert_equal((uint32_t)p.if_context.sample_rate, 20000000U);
	zassert_equal(p.header.packet_count, 3U);
}
