/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * apps/vrt_49_2/src/vrt_cmd.c: the VITA 49.2 command packets. A query of the state is answered in every mode from
 * any host within its budget; settings are executed in the receive mode only, at any other time the answer says
 * "field not executed". A dry run (action mode dry run, validation acknowledge) is answered by any host within the same
 * budget, with the errors of the checks an execute would make and nothing applied: the Soapy module's probe for 80 MS/s
 * (item sizes 3/3 only together with 80e6, 7/7 with every other rate). The packets are libvrt's own encoding, as vrt_udp
 * and the Soapy module make them; the probe, its acknowledges and the context of 80 MS/s are the bytes of the host's
 * golden_gen.c (apps/vrt_49_2/gnuradio/selftest.py).
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <vrt/vrt_init.h>
#include <vrt/vrt_read.h>
#include <vrt/vrt_types.h>
#include <vrt/vrt_util.h>
#include <vrt/vrt_words.h>
#include <vrt/vrt_write.h>

#include "ctlproto.h"
#include "vrt_cmd.h"

#define STREAM_ID 0x5d5d0001U

static struct {
	struct vrt_cmd c;
	struct vrt_cmd_radio r;
	/* the mode: settings may be executed (the receive mode runs) */
	bool now;
	/* an image without the 80 MS/s mode */
	bool no80;
	bool query_ok, dry_ok;
	unsigned int queries_asked, dry_asked, begins, ends, set_freq, set_gain, set_rate;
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
	return hz == 20000000U || hz == 40000000U || (hz == 80000000U && !e.no80);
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

static bool o_dry_ok(void *ctx, const struct peer *from)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(from);
	e.dry_asked++;
	return e.dry_ok;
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
				       .set_rate = o_set_rate, .query_ok = o_query_ok, .dry_ok = o_dry_ok, .send = o_send,
				       .exec_begin = o_exec_begin, .exec_end = o_exec_end};

static void before(void *unused)
{
	ARG_UNUSED(unused);
	memset(&e, 0, sizeof(e));
	vrt_cmd_init(&e.c, STREAM_ID);
	e.r = (struct vrt_cmd_radio){.freq_hz = 2412000000ULL, .center_hz = 2412000123ULL, .gain = -1,
				     .rate_hz = 20000000U, .epoch = 7};
	e.query_ok = true;
	e.dry_ok = true;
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
	/* action mode dry run instead of execute, and asking for a validation acknowledge */
	bool dry, validation;
	double freq, gain, rate;
	/* the payload format's item and item packing field sizes (wire value): 0 is 7, 8 bit items */
	unsigned int fmt;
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
	c.cam.action_mode = a->dry ? VRT_AM_DRY_RUN : VRT_AM_EXECUTE;
	c.cam.validation = a->validation;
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
		f->item_packing_field_size = a->fmt != 0U ? a->fmt : 7U;
		f->data_item_size = a->fmt != 0U ? a->fmt : 7U;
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
	{
		/* a dry run with both UUIDs and a refusal for every field, and the subscriber's with the other two acknowledges */
		struct cmd_args v = {.dry = true, .validation = true, .errors = true, .uuids = true, .has_freq = true,
				     .freq = 5800e6, .has_gain = true, .gain = 200.0, .has_rate = true, .rate = 7e6,
				     .has_format = true, .fmt = 3U};

		run(&a, &v, false);
		zassert_equal(e.nsent, 1U);
		longest = MAX(longest, e.sent[0].len);
		v.execution = true;
		v.query = true;
		run(&a, &v, true);
		zassert_equal(e.nsent, 3U);
		for (unsigned int k = 0; k < e.nsent; k++) {
			longest = MAX(longest, e.sent[k].len);
		}
	}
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

/* ---- 80 MS/s: the dry run of a host that is not the subscriber, the payload format of each rate ---- */

static void hex(uint8_t *out, size_t n, const char *s)
{
	for (size_t k = 0; k < n; k++) {
		unsigned int v;

		zassert_equal(sscanf(s + 2U * k, "%2x", &v), 1);
		out[k] = (uint8_t)v;
	}
}

/* The Soapy module's open probe, apps/vrt_49_2/gnuradio/selftest.py GOLDEN_PROBE_80: a dry run, validation and errors
 * asked for, sample rate 80e6, payload format 0xa00000c3; message ID 7 */
#define GOLDEN_PROBE_80 "600000095d5d000100910000000000070020800000004c4b40000000a00000c300000000"
#define GOLDEN_VALIDATION_CLEAN "640000045d5d00010010000000000007"
#define GOLDEN_VALIDATION_REFUSED "640000075d5d00010011000000000007002080001000000010000000"

static void run_probe_bytes(const struct peer *from, bool is_sub)
{
	uint8_t pkt[sizeof(GOLDEN_PROBE_80) / 2U];

	hex(pkt, sizeof(pkt), GOLDEN_PROBE_80);
	e.nsent = 0;
	vrt_cmd_handle(&e.c, &ops, NULL, from, pkt, sizeof(pkt), is_sub);
}

static void zassert_ack_is(const char *golden)
{
	uint8_t want[VRT_CMD_ACK_BYTES];
	size_t n = strlen(golden) / 2U;

	hex(want, n, golden);
	zassert_equal(e.nsent, 1U);
	zassert_equal(e.sent[0].len, n, "acknowledge of %zu bytes", e.sent[0].len);
	zassert_mem_equal(e.sent[0].data, want, n);
}

/* nothing was applied or asked of the mode */
static void zassert_nothing_applied(void)
{
	zassert_equal(e.set_freq + e.set_gain + e.set_rate, 0U, "nothing is applied");
	zassert_equal(e.begins + e.ends, 0U, "the mode is not asked for");
}

ZTEST(vrt_cmd, test_the_probe_of_the_soapy_module_is_answered_clean_for_any_host)
{
	struct peer b = mkpeer(6);

	for (int mode = 0; mode < 2; mode++) {
		e.now = mode == 1; /* not the receive mode, then the receive mode: the dry run does not care */
		run_probe_bytes(&b, false);
		zassert_ack_is(GOLDEN_VALIDATION_CLEAN);
		zassert_mem_equal(&e.sent[0].to, &b, sizeof(b), "to the asker");
		zassert_nothing_applied();
	}
	zassert_equal(e.dry_asked, 2U, "the budget of the dry runs");
	zassert_equal(e.queries_asked, 0U, "not the budget of the queries");
	zassert_equal(e.c.st.dry_runs, 2U);
	zassert_equal(e.c.st.rejected, 0U);
	/* the subscriber's own dry run gets the same answer, and no budget is spent */
	e.dry_asked = 0;
	run_probe_bytes(&b, true);
	zassert_ack_is(GOLDEN_VALIDATION_CLEAN);
	zassert_equal(e.dry_asked + e.queries_asked, 0U);
	zassert_nothing_applied();
}

ZTEST(vrt_cmd, test_an_image_without_80_ms_s_names_the_rate_and_the_format)
{
	struct peer b = mkpeer(6);

	e.no80 = true;
	run_probe_bytes(&b, false);
	zassert_ack_is(GOLDEN_VALIDATION_REFUSED);
	zassert_nothing_applied();
}

ZTEST(vrt_cmd, test_a_dry_run_is_validated_as_an_execute_is_and_nothing_is_applied)
{
	struct peer b = mkpeer(6);
	const struct {
		const char *what;
		struct cmd_args a;
		bool bad_rate, bad_format;
	} cases[] = {
		{"4 bit at 80e6", {.has_rate = true, .rate = 80e6, .has_format = true, .fmt = 3U}, false, false},
		{"8 bit at 80e6", {.has_rate = true, .rate = 80e6, .has_format = true}, false, true},
		{"4 bit at 20e6", {.has_rate = true, .rate = 20e6, .has_format = true, .fmt = 3U}, false, true},
		{"8 bit at 20e6", {.has_rate = true, .rate = 20e6, .has_format = true}, false, false},
		{"4 bit at 40e6", {.has_rate = true, .rate = 40e6, .has_format = true, .fmt = 3U}, false, true},
		{"80e6 alone", {.has_rate = true, .rate = 80e6}, false, false},
		{"4 bit only: the radio is at 20e6", {.has_format = true, .fmt = 3U}, false, true},
		{"8 bit only: the radio is at 20e6", {.has_format = true}, false, false},
		{"a rate the radio does not have, 8 bit", {.has_rate = true, .rate = 7e6, .has_format = true}, true, false},
		{"a rate the radio does not have, 4 bit", {.has_rate = true, .rate = 7e6, .has_format = true, .fmt = 3U}, true,
		 true},
		{"a fraction of 80e6, 4 bit", {.has_rate = true, .rate = 80e6 + 0.5, .has_format = true, .fmt = 3U}, true, true},
		{"another item size", {.has_rate = true, .rate = 80e6, .has_format = true, .fmt = 4U}, false, true},
	};

	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		struct cmd_args a = cases[k].a;
		struct vrt_packet p;
		struct vrt_command c;

		a.dry = a.validation = a.errors = true;
		for (int who = 0; who < 2; who++) {
			/* the same answer for a host that is not the subscriber and for the subscriber, in and out of the mode */
			e.now = who == 1;
			run(&b, &a, who == 1);
			zassert_equal(e.nsent, 1U, "%s", cases[k].what);
			read_ack(0, &p, &c);
			zassert_true(c.cam.validation, "%s", cases[k].what);
			zassert_false(c.cam.execution || c.cam.query_state || c.cam.scheduled_or_executed, "%s", cases[k].what);
			zassert_equal(c.cam.errors, cases[k].bad_rate || cases[k].bad_format, "%s", cases[k].what);
			zassert_equal(c.errors.has.sample_rate, cases[k].bad_rate, "%s", cases[k].what);
			zassert_equal(c.errors.has.data_packet_payload_format, cases[k].bad_format, "%s", cases[k].what);
			if (cases[k].bad_rate) {
				zassert_equal(c.errors.sample_rate, VRT_WEF_PARAMETER_OUT_OF_RANGE, "%s", cases[k].what);
			}
			if (cases[k].bad_format) {
				zassert_equal(c.errors.data_packet_payload_format, VRT_WEF_PARAMETER_OUT_OF_RANGE, "%s",
					      cases[k].what);
			}
			zassert_false(c.errors.has.rf_reference_frequency || c.errors.has.gain, "%s", cases[k].what);
			zassert_nothing_applied();
		}
	}
	/* the errors only when it asked for them */
	{
		struct cmd_args a = {.dry = true, .validation = true, .has_rate = true, .rate = 20e6, .has_format = true,
				     .fmt = 3U};
		struct vrt_packet p;
		struct vrt_command c;

		run(&b, &a, false);
		read_ack(0, &p, &c);
		zassert_true(c.cam.validation);
		zassert_false(c.cam.errors, "the errors were not asked for");
	}
	/* the other fields are checked too: frequency, gain */
	{
		struct cmd_args a = {.dry = true, .validation = true, .errors = true, .has_freq = true, .freq = 5800e6,
				     .has_gain = true, .gain = 200.0, .has_rate = true, .rate = 80e6, .has_format = true,
				     .fmt = 3U};
		struct vrt_packet p;
		struct vrt_command c;

		run(&b, &a, false);
		read_ack(0, &p, &c);
		zassert_true(c.cam.errors);
		zassert_equal(c.errors.rf_reference_frequency, VRT_WEF_PARAMETER_OUT_OF_RANGE);
		zassert_equal(c.errors.gain, VRT_WEF_PARAMETER_OUT_OF_RANGE);
		zassert_false(c.errors.has.sample_rate || c.errors.has.data_packet_payload_format);
	}
}

ZTEST(vrt_cmd, test_a_dry_run_has_a_budget_of_its_own_apart_from_the_queries)
{
	struct peer b = mkpeer(6);

	e.dry_ok = false;
	run_probe_bytes(&b, false);
	zassert_equal(e.nsent, 0U);
	zassert_equal(e.dry_asked, 1U);
	zassert_equal(e.queries_asked, 0U, "a dry run does not spend a query's budget");
	zassert_equal(e.c.st.dry_runs_limited, 1U);
	zassert_equal(e.c.st.dry_runs, 0U);
	zassert_nothing_applied();
	/* the queries are not held up by it */
	run(&b, &probe, false);
	zassert_equal(e.nsent, 1U);
	zassert_equal(e.queries_asked, 1U);
	zassert_equal(e.dry_asked, 1U, "a query does not spend a dry run's budget");
	e.dry_ok = true;
	run_probe_bytes(&b, false);
	zassert_ack_is(GOLDEN_VALIDATION_CLEAN);
	zassert_equal(e.c.st.dry_runs, 1U);
	/* and the other way round: no query budget left, the dry run is still answered */
	e.query_ok = false;
	e.queries_asked = 0;
	run(&b, &probe, false);
	zassert_equal(e.nsent, 0U);
	run_probe_bytes(&b, false);
	zassert_ack_is(GOLDEN_VALIDATION_CLEAN);
	zassert_equal(e.queries_asked, 1U, "only the query asked the query budget");
}

/* The application's budgets (ctlproto.c), as net.c calls them: 2 a second to a source and 10 in all, each its own */
ZTEST(vrt_cmd, test_the_budgets_of_the_state_and_of_the_dry_run_are_apart)
{
	static const uint8_t key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	static struct ctl_proto cp;
	struct peer b = mkpeer(6), c = mkpeer(7);
	int64_t t = 100000;

	ctl_proto_init(&cp, key, 1U, 30000);
	/* the probe at device open is sent twice, 125 ms apart (a lost one), and a query in between */
	zassert_true(ctl_proto_dry_ok(&cp, &b, t));
	zassert_true(ctl_proto_query_ok(&cp, &b, t + 50));
	zassert_true(ctl_proto_dry_ok(&cp, &b, t + 125), "a probe sent again is answered");
	zassert_true(ctl_proto_query_ok(&cp, &b, t + 130));
	zassert_false(ctl_proto_dry_ok(&cp, &b, t + 200), "2 a second to a source");
	zassert_false(ctl_proto_query_ok(&cp, &b, t + 200));
	/* another source has its own */
	zassert_true(ctl_proto_dry_ok(&cp, &c, t + 200));
	/* the next second */
	zassert_true(ctl_proto_dry_ok(&cp, &b, t + 1000));
	zassert_true(ctl_proto_query_ok(&cp, &b, t + 1000));
	/* and 10 in all, for the dry runs and, apart, for the queries */
	{
		unsigned int dry = 0, qry = 0;

		for (uint8_t k = 10; k < 30; k++) {
			struct peer o = mkpeer(k);

			dry += ctl_proto_dry_ok(&cp, &o, t + 5000);
			qry += ctl_proto_query_ok(&cp, &o, t + 5000);
		}
		zassert_equal(dry, 10U);
		zassert_equal(qry, 10U);
	}
}

ZTEST(vrt_cmd, test_another_host_still_may_not_execute_or_ask_for_more_than_the_validation)
{
	struct peer b = mkpeer(6);
	const struct cmd_args rate80 = {.has_rate = true, .rate = 80e6, .has_format = true, .fmt = 3U, .errors = true};
	struct cmd_args a;

	e.now = true;
	/* the execute of the probe's fields, with and without a validation acknowledge asked for */
	a = rate80;
	a.execution = true;
	run(&b, &a, false);
	zassert_equal(e.nsent, 0U);
	a = rate80;
	a.validation = true;
	run(&b, &a, false);
	zassert_equal(e.nsent, 0U, "execute with a validation acknowledge");
	/* a dry run that asks for an execution acknowledge or the state too is not the probe */
	a = rate80;
	a.dry = a.validation = a.execution = true;
	run(&b, &a, false);
	zassert_equal(e.nsent, 0U);
	a = rate80;
	a.dry = a.validation = a.query = true;
	run(&b, &a, false);
	zassert_equal(e.nsent, 0U);
	/* a dry run that asks for no acknowledge at all is no question */
	a = rate80;
	a.dry = true;
	run(&b, &a, false);
	zassert_equal(e.nsent, 0U);
	zassert_equal(e.c.st.rejected, 5U);
	zassert_equal(e.queries_asked + e.dry_asked, 0U, "no budget spent on what is refused anyway");
	zassert_equal(e.c.st.dry_runs, 0U);
	zassert_nothing_applied();
}

ZTEST(vrt_cmd, test_the_subscriber_dry_run_comes_before_the_execution_acknowledge)
{
	struct peer a = mkpeer(5);
	const struct cmd_args both = {.dry = true, .validation = true, .execution = true, .errors = true, .has_rate = true,
				      .rate = 80e6, .has_format = true, .fmt = 3U};
	struct vrt_packet p;
	struct vrt_command c;

	e.now = true;
	run(&a, &both, true);
	zassert_equal(e.nsent, 2U);
	read_ack(0, &p, &c);
	zassert_true(c.cam.validation && !c.cam.execution && !c.cam.errors);
	read_ack(1, &p, &c);
	zassert_true(c.cam.execution && !c.cam.scheduled_or_executed && !c.cam.validation, "a dry run is not executed");
	zassert_nothing_applied();
}

ZTEST(vrt_cmd, test_the_subscriber_sets_80_ms_s_with_the_4_bit_format_and_not_without_the_mode)
{
	struct peer a = mkpeer(5);
	struct cmd_args set = {.execution = true, .errors = true, .has_rate = true, .rate = 80e6, .has_format = true,
			       .fmt = 3U};
	struct vrt_packet p;
	struct vrt_command c;

	e.now = true;
	run(&a, &set, true);
	zassert_equal(e.set_rate, 1U);
	read_ack(0, &p, &c);
	zassert_true(c.cam.scheduled_or_executed && !c.cam.errors);
	/* 8 bit items asked for at 80 MS/s: refused, nothing applied */
	set.fmt = 0U;
	run(&a, &set, true);
	zassert_equal(e.set_rate, 1U);
	read_ack(0, &p, &c);
	zassert_true(c.cam.errors && !c.cam.scheduled_or_executed);
	zassert_true(c.errors.has.data_packet_payload_format && !c.errors.has.sample_rate);
	/* an image without the mode refuses 80e6 */
	e.no80 = true;
	set.fmt = 3U;
	run(&a, &set, true);
	zassert_equal(e.set_rate, 1U);
	read_ack(0, &p, &c);
	zassert_true(c.errors.has.sample_rate && c.errors.has.data_packet_payload_format);
}

ZTEST(vrt_cmd, test_the_context_and_the_query_acknowledge_say_4_bit_items_at_80_ms_s)
{
	/* the host's golden_gen.c: rate, freq, gain, epoch, seconds, ps, changed, count */
	static const char *const golden_8 =
		"42e500125d5d00010000007b000000001b2e0200a8a1800200000008000007a120000000000916f7200000000000ff8000"
		"0007a12000000000000007a00001c70000000000000004";
	static const char *const golden_80 =
		"42e500125d5d00010000007b000000001b2e0200a8a180020000000800004c4b40000000000916f7200000000000ff8000"
		"004c4b4000000000000007a00000c30000000000000004";
	const uint32_t rates[] = {8000000U, 80000000U};
	const char *const golden[] = {golden_8, golden_80};
	struct peer b = mkpeer(6);

	for (int k = 0; k < 2; k++) {
		uint32_t buf[64];
		uint8_t want[sizeof(buf)];
		int w = vrt_cmd_context(buf, ARRAY_SIZE(buf), STREAM_ID, rates[k], 2440000000ULL, -1, 7, 123, 456000000ULL,
					true, 5);
		struct vrt_packet p;
		struct vrt_command c;

		zassert_equal((size_t)w * 4U, strlen(golden[k]) / 2U, "the context of %u S/s", rates[k]);
		hex(want, (size_t)w * 4U, golden[k]);
		zassert_mem_equal(buf, want, (size_t)w * 4U, "the context of %u S/s is the host's golden packet", rates[k]);

		/* the query acknowledge says the same of the radio's rate */
		e.r.rate_hz = rates[k];
		run(&b, &probe, false);
		read_ack(0, &p, &c);
		zassert_true(p.if_context.has.data_packet_payload_format);
		zassert_equal(p.if_context.data_packet_payload_format.data_item_size, k == 0 ? 7U : 3U);
		zassert_equal(p.if_context.data_packet_payload_format.item_packing_field_size, k == 0 ? 7U : 3U);
		zassert_equal((uint32_t)p.if_context.sample_rate, rates[k]);
	}
}

/* The context of a run whose ring gave up (rx_radio.c, rx_send.c): the settings of that run, and the Valid Data indicator
 * enabled (state and event word bit 30) and clear (bit 18) */
ZTEST(vrt_cmd, test_the_context_of_a_failed_run_enables_and_clears_valid_data)
{
	uint32_t buf[64], ok[64], want[64];
	struct vrt_packet p;
	int w = vrt_cmd_context_failed(buf, ARRAY_SIZE(buf), STREAM_ID, 80000000U, 2440000000ULL, -1, 7, 123, 456000000ULL,
				       true, 5);
	int n_ok = vrt_cmd_context(ok, ARRAY_SIZE(ok), STREAM_ID, 80000000U, 2440000000ULL, -1, 7, 123, 456000000ULL,
				   true, 5);
	int n, differ = 0;
	char hexs[2 * sizeof(buf) + 1] = {0};

	zassert_true(w > 0);

	/* the packet field by field through libvrt's encoder, independent of vrt_cmd.c */
	vrt_init_packet(&p);
	p.header.packet_type = VRT_PT_IF_CONTEXT;
	p.header.packet_count = 5;
	p.fields.stream_id = STREAM_ID;
	p.header.tsi = VRT_TSI_OTHER;
	p.header.tsf = VRT_TSF_REAL_TIME;
	p.fields.integer_seconds_timestamp = 123;
	p.fields.fractional_seconds_timestamp = 456000000ULL;
	p.header.nd0 = true;
	p.if_context.has.v49_spec_compliance = true;
	p.if_context.v49_spec_compliance = VRT_V49_2;
	p.if_context.context_field_change_indicator = true;
	p.if_context.has.rf_reference_frequency = true;
	p.if_context.rf_reference_frequency = 2440000000.0;
	p.if_context.has.sample_rate = true;
	p.if_context.sample_rate = 80000000.0;
	p.if_context.has.bandwidth = true;
	p.if_context.bandwidth = 80000000.0;
	p.if_context.has.gain = true;
	p.if_context.gain.stage1 = -1.0f;
	p.if_context.has.state_and_event_indicators = true;
	p.if_context.state_and_event_indicators.user_defined = 7;
	p.if_context.state_and_event_indicators.has.valid_data = true;
	p.if_context.state_and_event_indicators.valid_data = false;
	p.if_context.has.data_packet_payload_format = true;
	p.if_context.data_packet_payload_format.packing_method = VRT_PM_LINK_EFFICIENT;
	p.if_context.data_packet_payload_format.real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	p.if_context.data_packet_payload_format.data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	p.if_context.data_packet_payload_format.item_packing_field_size = 3;
	p.if_context.data_packet_payload_format.data_item_size = 3;
	p.header.packet_size = (uint16_t)vrt_words_packet(&p);
	n = vrt_write_packet(&p, want, ARRAY_SIZE(want), true);
	vrt_to_big_endian(want, n);
	zassert_equal(w, n);
	zassert_mem_equal(buf, want, (size_t)n * 4U, "the bytes are libvrt's encoding of the fields");
	for (int k = 0; k < 4 * w && 2 * k + 3 <= (int)sizeof(hexs); k++) {
		snprintf(hexs + 2 * k, 3, "%02x", ((const uint8_t *)buf)[k]);
	}
	TC_PRINT("failed run context (%d words, big endian): %s\n", w, hexs);

	/* it differs from the context of a run that flows in one word only, the state and event word */
	zassert_equal(n_ok, w);
	vrt_from_big_endian(buf, w);
	vrt_from_big_endian(ok, n_ok);
	for (int k = 0; k < w; k++) {
		if (buf[k] != ok[k]) {
			differ++;
			zassert_equal(buf[k] ^ ok[k], 0x40000000U, "enable bit 30 of the indicators, the indicator bit 18 stays clear");
			zassert_equal(buf[k], 0x40000007U, "enable bit and the epoch in the user bits");
		}
	}
	zassert_equal(differ, 1);

	/* and reads back as valid data enabled and clear, with the rest of the run's settings */
	vrt_init_packet(&p);
	zassert_equal(vrt_read_packet(buf, w, &p, true), w);
	zassert_true(p.if_context.state_and_event_indicators.has.valid_data);
	zassert_false(p.if_context.state_and_event_indicators.valid_data);
	zassert_equal(p.if_context.state_and_event_indicators.user_defined, 7U);
	zassert_equal((uint32_t)p.if_context.sample_rate, 80000000U);
	zassert_equal(p.if_context.data_packet_payload_format.data_item_size, 3U);
	zassert_true(p.if_context.context_field_change_indicator);
	/* the context of a run that flows does not mention validity */
	vrt_init_packet(&p);
	zassert_equal(vrt_read_packet(ok, n_ok, &p, true), n_ok);
	zassert_false(p.if_context.state_and_event_indicators.has.valid_data);
}
