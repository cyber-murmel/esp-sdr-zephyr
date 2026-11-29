/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * apps/vrt_49_2/src/s3 on the host: what the S3 build answers to command packets and which esp_sdr
 * calls it makes (vrt_tx_datagram()), and the context and signal data packets of the receive stream
 * (vrt_rx_burst()). The expected replies, calls and packets in golden.h are what the code produced
 * when they were captured; a case without or with a differing entry fails and prints the line to
 * paste ("GOLDEN|group|name|replies|calls|stats").
 * Commands are libvrt's own encoding, as the host side makes them.
 */

#include <stdio.h>
#include <string.h>

#include <zephyr/sys/crc.h>
#include <zephyr/ztest.h>

#include <vrt/vrt_init.h>
#include <vrt/vrt_read.h>
#include <vrt/vrt_types.h>
#include <vrt/vrt_util.h>
#include <vrt/vrt_words.h>
#include <vrt/vrt_write.h>

#include "stubs.h"
#include "vrt_rx.h"
#include "vrt_tx.h"

#define RX_ID 0x5d5d0001U
#define TX_ID 0x5d5d0002U

struct golden {
	const char *group;   /* the test that checks it */
	const char *name;
	const char *replies; /* hex of each reply, joined by ',', "-" for none */
	const char *calls;   /* the radio calls made, then the item size and transmit settings */
	const char *stats;   /* the counters the case moved (cmds, acks, bad, err, data) */
};

static const struct golden goldens[] = {
#include "golden.h"
};
static bool used[ARRAY_SIZE(goldens)];
static const char *group;

struct cmd_args {
	const char *name;
	uint32_t sid;
	bool dry, validation, execution, errors, nack_only, query, permit;
	bool has_freq, has_gain, has_rate;
	double freq, rate;
	float gain, gain2;
	/* payload format: item size field (bits - 1), 0: none */
	uint8_t fmt;
	/* ignored input */
	bool ack, cancel;
	/* action mode no action */
	bool noaction;
	/* controllee and controller: 0 none, 1 word ids, 2 UUIDs, 3 word controllee, UUID controller */
	int ids;
	/* payload format flaw: 1 processing efficient, 2 real, 3 unsigned, 4 packing size differs */
	int fmt_kind;
	unsigned int pad_words;
	/* the radio before the command */
	bool tx_active;
	int set_freq_ret, rx_gain_ret, rate_ret, tx_gain_ret;
};

static const struct sockaddr_in6 host = {
	.sin6_family = AF_INET6,
	.sin6_port = 0x1234,
	.sin6_addr = {{{0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 7}}},
};

static uint32_t msg_id;
static unsigned int failures;

static void hex(char *out, const uint8_t *d, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		sprintf(out + 2 * i, "%02x", d[i]);
	}
}

/* Compare a case with its golden entry; print the GOLDEN line for a new or differing one. */
static void check(const char *name, const char *replies, const char *calls, const char *stats)
{
	bool ok = false, found = false;

	for (size_t i = 0; i < ARRAY_SIZE(goldens); i++) {
		if (strcmp(goldens[i].name, name) != 0) {
			continue;
		}
		found = true;
		used[i] = true;
		ok = true;
		if (strcmp(goldens[i].replies, replies) != 0) {
			printf("DIFF %s: replies\n", name);
			ok = false;
		}
		if (strcmp(goldens[i].calls, calls) != 0) {
			printf("DIFF %s: calls or state\n", name);
			ok = false;
		}
		if (strcmp(goldens[i].stats, stats) != 0) {
			printf("DIFF %s: counters\n", name);
			ok = false;
		}
		break;
	}
	if (!ok) {
		if (!found) {
			printf("MISSING %s\n", name);
		}
		printf("GOLDEN|%s|%s|%s|%s|%s\n", group, name, replies, calls, stats);
		failures++;
	}
}

/* The state after a case: item size and transmit settings. */
static void note_state(char *out, size_t cap)
{
	uint64_t f;
	uint32_t r;
	size_t n = strlen(out);

	vrt_tx_get_settings(&f, &r);
	snprintf(out + n, cap - n, "bits=%u;tx=%llu/%u", vrt_rx_get_bits(), (unsigned long long)f, r);
}

/* The counters a case moved. */
static void note_stats(char *out, size_t cap, const struct vrt_tx_stats *before)
{
	struct vrt_tx_stats s;

	vrt_tx_get_stats(&s);
	snprintf(out, cap, "cmds+%u,acks+%u,bad+%u,err+%u,data+%u", s.commands - before->commands,
		 s.acks - before->acks, s.bad - before->bad, s.errors - before->errors,
		 s.data - before->data);
}

/* The command as the host encodes it, network order; returns bytes. */
static size_t make(uint8_t *out, size_t cap, const struct cmd_args *a)
{
	uint32_t buf[160];
	struct vrt_packet p;
	struct vrt_command c;
	int32_t w;

	vrt_init_packet(&p);
	vrt_init_command(&c);
	p.command = &c;
	p.header.packet_type = VRT_PT_COMMAND;
	p.header.acknowledge = a->ack;
	p.header.cancellation = a->cancel;
	p.fields.stream_id = a->sid != 0U ? a->sid : RX_ID;
	/* A case's message id is the checksum of its name: adding a case renumbers no other. */
	c.message_id = a->name != NULL ? crc32_ieee((const uint8_t *)a->name, strlen(a->name))
				       : msg_id++;
	c.cam.action_mode = a->noaction ? VRT_AM_NO_ACTION
					: a->dry ? VRT_AM_DRY_RUN : VRT_AM_EXECUTE;
	c.cam.validation = a->validation;
	c.cam.execution = a->execution;
	c.cam.errors = a->errors;
	c.cam.nack_only = a->nack_only;
	c.cam.query_state = a->query;
	c.cam.permit_errors = a->permit;
	if (a->ids != 0) {
		c.cam.controllee_enable = true;
		c.cam.controller_enable = true;
		c.cam.controllee_format = a->ids == 2 ? VRT_IDF_UUID : VRT_IDF_WORD;
		c.cam.controller_format = a->ids >= 2 ? VRT_IDF_UUID : VRT_IDF_WORD;
		c.controllee_id = 0x0badc0deU;
		c.controller_id = 0x1badc0deU;
		for (int k = 0; k < 4; k++) {
			c.controllee_uuid[k] = 0x11111111U * (uint32_t)(k + 1);
			c.controller_uuid[k] = 0x22222222U * (uint32_t)(k + 1);
		}
	}
	if (a->has_freq) {
		p.if_context.has.rf_reference_frequency = true;
		p.if_context.rf_reference_frequency = a->freq;
	}
	if (a->has_gain) {
		p.if_context.has.gain = true;
		p.if_context.gain.stage1 = a->gain;
		p.if_context.gain.stage2 = a->gain2;
	}
	if (a->has_rate) {
		p.if_context.has.sample_rate = true;
		p.if_context.sample_rate = a->rate;
	}
	if (a->fmt != 0U) {
		struct vrt_data_packet_payload_format *f = &p.if_context.data_packet_payload_format;

		p.if_context.has.data_packet_payload_format = true;
		f->packing_method = a->fmt_kind == 1 ? VRT_PM_PROCESSING_EFFICIENT
						     : VRT_PM_LINK_EFFICIENT;
		f->real_or_complex = a->fmt_kind == 2 ? VRT_ROC_REAL : VRT_ROC_COMPLEX_CARTESIAN;
		f->data_item_format = a->fmt_kind == 3 ? VRT_DIF_UNSIGNED_FIXED_POINT
						       : VRT_DIF_SIGNED_FIXED_POINT;
		f->item_packing_field_size = a->fmt_kind == 4 ? 15 : a->fmt;
		f->data_item_size = a->fmt;
	}
	p.header.packet_size = (uint16_t)vrt_words_packet(&p);
	w = vrt_write_packet(&p, buf, ARRAY_SIZE(buf), true);
	zassert_true(w > 0);
	/* Trailing words after the packet: the datagram is longer than the packet says. */
	zassert_true((unsigned int)w + a->pad_words <= ARRAY_SIZE(buf));
	for (unsigned int i = 0; i < a->pad_words; i++) {
		buf[w + (int)i] = 0xa5a5a500U + i;
	}
	vrt_to_big_endian(buf, w + (int)a->pad_words);
	w += (int32_t)a->pad_words;
	zassert_true((size_t)w * 4U <= cap);
	memcpy(out, buf, (size_t)w * 4U);
	return (size_t)w * 4U;
}

/* The radio and the transmit settings as at power on, no records. */
static void baseline(void)
{
	static const struct cmd_args reset = {.sid = TX_ID, .has_freq = true, .freq = 2412e6,
					      .has_gain = true, .gain = 0, .has_rate = true,
					      .rate = 100000, .fmt = 15};
	static uint32_t rx[64];
	uint8_t pkt[128];
	uint32_t keep = msg_id;
	size_t len = make(pkt, sizeof(pkt), &reset);

	msg_id = keep;
	stub_reset();
	vrt_rx_set_bits(16);
	memcpy(rx, pkt, len);
	vrt_tx_datagram(rx, len, (const struct sockaddr *)&host, sizeof(host));
	stub_reset();
}

/* Feed one datagram, then check the replies and calls against the golden entry of name. */
static void feed(const char *name, const uint8_t *dgram, size_t len, const struct cmd_args *a)
{
	struct vrt_tx_stats before;
	static uint32_t rx[375]; /* a 1500 byte datagram, as vrt_tx.c's rx_buf */
	char replies[MAX_REPLIES * 2 * 160 + 8] = "";
	char calls[sizeof(st.log) + 160];
	char stats[64];
	size_t n = 0;

	baseline();
	vrt_tx_get_stats(&before);
	if (a != NULL) {
		st.tx_active = a->tx_active;
		st.set_freq_ret = a->set_freq_ret;
		st.rx_gain_ret = a->rx_gain_ret;
		st.rate_ret = a->rate_ret;
		st.tx_gain_ret = a->tx_gain_ret;
	}
	zassert_true(len <= sizeof(rx));
	memcpy(rx, dgram, len);
	vrt_tx_datagram(rx, len, (const struct sockaddr *)&host, sizeof(host));
	for (unsigned int i = 0; i < st.nreply; i++) {
		zassert_equal(st.reply[i].to_len, sizeof(host), "reply %s", name);
		zassert_mem_equal(&st.reply[i].to, &host, sizeof(host), "reply %s", name);
		n += (size_t)sprintf(replies + n, "%s", i ? "," : "");
		hex(replies + n, st.reply[i].data, st.reply[i].len);
		n += 2 * st.reply[i].len;
	}
	if (st.nreply == 0U) {
		strcpy(replies, "-");
	}
	snprintf(calls, sizeof(calls), "%s|", st.log);
	note_state(calls, sizeof(calls));
	note_stats(stats, sizeof(stats), &before);
	check(name, replies, calls, stats);
}

static void run(const struct cmd_args *a)
{
	uint8_t pkt[640];
	size_t len = make(pkt, sizeof(pkt), a);

	feed(a->name, pkt, len, a);
}

#define HZM(x) ((x) * 1e6)
#define EXEC .execution = true
#define FS     16000000.0

/* A test starts: its golden group, no failures yet. */
static void begin(const char *name)
{
	group = name;
	failures = 0;
}

/*
 * The test ends: it fails if a case differed (all its cases ran first, so every GOLDEN line is
 * printed), or if an entry of its group in golden.h was not used.
 */
static void finish(void)
{
	unsigned int n = failures;

	for (size_t i = 0; i < ARRAY_SIZE(goldens); i++) {
		if (strcmp(goldens[i].group, group) == 0 && !used[i]) {
			printf("UNUSED golden %s/%s\n", group, goldens[i].name);
			n++;
		}
	}
	failures = 0;
	zassert_equal(n, 0, "%u cases differ from or lack their entry in golden.h", n);
}

ZTEST_SUITE(vrt_49_2_s3, NULL, NULL, NULL, NULL, NULL);

ZTEST(vrt_49_2_s3, test_rx_freq)
{
	begin("test_rx_freq");
	static const struct cmd_args cases[] = {
		{.name = "rx_freq_ok", EXEC, .has_freq = true, .freq = HZM(2437)},
		{.name = "rx_freq_same", EXEC, .has_freq = true, .freq = HZM(2412)},
		{.name = "rx_freq_fraction", EXEC, .errors = true, .has_freq = true,
		 .freq = HZM(2437) + 500e3},
		{.name = "rx_freq_below", EXEC, .errors = true, .has_freq = true, .freq = HZM(99)},
		{.name = "rx_freq_above", EXEC, .errors = true, .has_freq = true,
			.freq = HZM(6001)},
		{.name = "rx_freq_min", EXEC, .has_freq = true, .freq = HZM(100)},
		{.name = "rx_freq_max", EXEC, .has_freq = true, .freq = HZM(6000)},
		{.name = "rx_freq_fail", EXEC, .errors = true, .has_freq = true, .freq = HZM(2437),
		 .set_freq_ret = -5},
		{.name = "rx_freq_bad_no_errors_bit", EXEC, .has_freq = true, .freq = HZM(50)},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		run(&cases[i]);
	}
	finish();
}

ZTEST(vrt_49_2_s3, test_rx_gain)
{
	begin("test_rx_gain");
	static const struct cmd_args cases[] = {
		{.name = "rx_gain_ok", EXEC, .has_gain = true, .gain = 5},
		{.name = "rx_gain_zero", EXEC, .has_gain = true, .gain = 0},
		{.name = "rx_gain_max", EXEC, .has_gain = true, .gain = 10},
		{.name = "rx_gain_auto", EXEC, .errors = true, .has_gain = true, .gain = -1},
		{.name = "rx_gain_stage2", EXEC, .errors = true, .has_gain = true, .gain = 5,
		 .gain2 = 1},
		{.name = "rx_gain_above", EXEC, .errors = true, .has_gain = true, .gain = 11},
		{.name = "rx_gain_fraction", EXEC, .errors = true, .has_gain = true, .gain = 2.5f},
		{.name = "rx_gain_set_fails", EXEC, .errors = true, .has_gain = true, .gain = 5,
		 .rx_gain_ret = -5},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		run(&cases[i]);
	}
	finish();
}

ZTEST(vrt_49_2_s3, test_rx_rate)
{
	begin("test_rx_rate");
	static const struct cmd_args cases[] = {
		{.name = "rx_rate_fs", EXEC, .has_rate = true, .rate = FS},
		{.name = "rx_rate_fs16", EXEC, .has_rate = true, .rate = FS / 16},
		{.name = "rx_rate_fs160", EXEC, .has_rate = true, .rate = FS / 160},
		{.name = "rx_rate_ratio8", EXEC, .errors = true, .has_rate = true, .rate = FS / 8},
		{.name = "rx_rate_ratio200", EXEC, .errors = true, .has_rate = true,
			.rate = FS / 200},
		{.name = "rx_rate_941176_not_divisor", EXEC, .errors = true, .has_rate = true,
		 .rate = 941176},
		{.name = "rx_rate_not_divisor", EXEC, .errors = true, .has_rate = true,
		 .rate = 1000001},
		{.name = "rx_rate_zero", EXEC, .errors = true, .has_rate = true, .rate = 0},
		{.name = "rx_rate_above_fs", EXEC, .errors = true, .has_rate = true,
			.rate = 2 * FS},
		{.name = "rx_rate_fraction", EXEC, .errors = true, .has_rate = true,
			.rate = 1e6 + 0.5},
		{.name = "rx_rate_ratio20", EXEC, .has_rate = true, .rate = FS / 20},
		{.name = "rx_rate_ratio100", EXEC, .has_rate = true, .rate = FS / 100},
		{.name = "rx_rate_ratio17", EXEC, .errors = true, .has_rate = true,
		 .rate = FS / 17},
		{.name = "rx_rate_set_fails", EXEC, .errors = true, .has_rate = true,
		 .rate = FS / 16, .rate_ret = -22},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		run(&cases[i]);
	}
	finish();
}

ZTEST(vrt_49_2_s3, test_rx_format)
{
	begin("test_rx_format");
	static const struct cmd_args cases[] = {
		{.name = "rx_fmt_8", EXEC, .fmt = 7},
		{.name = "rx_fmt_12", EXEC, .fmt = 11},
		{.name = "rx_fmt_16", EXEC, .fmt = 15},
		{.name = "rx_fmt_invalid", EXEC, .errors = true, .fmt = 5},
		{.name = "rx_fmt_invalid_32", EXEC, .errors = true, .fmt = 31},
		{.name = "rx_fmt_8_query", EXEC, .query = true, .fmt = 7},
		{.name = "rx_fmt_12_query", EXEC, .query = true, .fmt = 11},
		{.name = "rx_fmt_16_query", EXEC, .query = true, .fmt = 15},
		{.name = "rx_fmt_processing", EXEC, .errors = true, .fmt = 7, .fmt_kind = 1},
		{.name = "rx_fmt_real", EXEC, .errors = true, .fmt = 7, .fmt_kind = 2},
		{.name = "rx_fmt_unsigned", EXEC, .errors = true, .fmt = 7, .fmt_kind = 3},
		{.name = "rx_fmt_packing_differs", EXEC, .errors = true, .fmt = 7, .fmt_kind = 4},
		{.name = "rx_fmt_processing_noerr", EXEC, .fmt = 7, .fmt_kind = 1},
		{.name = "rx_fmt_dry", .dry = true, EXEC, .errors = true, .fmt = 7, .has_gain = true,
		 .gain = 3, .has_rate = true, .rate = FS / 16},
		{.name = "rx_fmt_bad_freq_no_permit", EXEC, .errors = true, .fmt = 7,
		 .has_gain = true, .gain = 3, .has_rate = true, .rate = FS / 16, .has_freq = true,
		 .freq = HZM(50)},
		{.name = "rx_fmt_good_gain_bad_permit", EXEC, .errors = true, .permit = true,
		 .fmt = 7, .has_gain = true, .gain = 99},
		{.name = "rx_fmt_bad_gain_good_permit", EXEC, .errors = true, .permit = true,
		 .fmt = 5, .has_gain = true, .gain = 3},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		run(&cases[i]);
	}
	finish();
}

ZTEST(vrt_49_2_s3, test_rx_combined)
{
	begin("test_rx_combined");
	static const struct cmd_args cases[] = {
		{.name = "rx_all_ok", EXEC, .errors = true, .has_freq = true, .freq = HZM(2437),
		 .has_gain = true, .gain = 3, .has_rate = true, .rate = FS / 16, .fmt = 11},
		{.name = "rx_one_bad", EXEC, .errors = true, .has_freq = true, .freq = HZM(2437),
		 .has_gain = true, .gain = 99, .has_rate = true, .rate = FS / 16, .fmt = 11},
		{.name = "rx_one_bad_permit", EXEC, .errors = true, .permit = true,
		 .has_freq = true, .freq = HZM(2437), .has_gain = true, .gain = 99,
		 .has_rate = true, .rate = FS / 16, .fmt = 11},
		{.name = "rx_one_bad_permit_noerr", EXEC, .permit = true, .has_freq = true,
		 .freq = HZM(2437), .has_gain = true, .gain = 99, .has_rate = true,
		 .rate = FS / 16, .fmt = 11},
		{.name = "rx_all_bad", EXEC, .errors = true, .has_freq = true, .freq = HZM(1),
		 .has_gain = true, .gain = 99, .has_rate = true, .rate = 3, .fmt = 5},
		{.name = "rx_all_bad_permit", EXEC, .errors = true, .permit = true,
		 .has_freq = true, .freq = HZM(1), .has_gain = true, .gain = 99, .has_rate = true,
		 .rate = 3, .fmt = 5},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		run(&cases[i]);
	}
	finish();
}

ZTEST(vrt_49_2_s3, test_rx_modes)
{
	begin("test_rx_modes");
	static const struct cmd_args cases[] = {
		{.name = "rx_dry", .dry = true, EXEC, .errors = true, .has_freq = true,
		 .freq = HZM(2437)},
		{.name = "rx_dry_validation", .dry = true, .validation = true, EXEC, .errors = true,
		 .has_freq = true, .freq = HZM(2437)},
		{.name = "rx_dry_validation_bad", .dry = true, .validation = true, EXEC,
		 .errors = true, .has_freq = true, .freq = HZM(50)},
		{.name = "rx_dry_validation_only", .dry = true, .validation = true, .errors = true,
		 .has_freq = true, .freq = HZM(2437)},
		{.name = "rx_nack_only_ok", EXEC, .nack_only = true, .errors = true,
		 .has_freq = true, .freq = HZM(2437)},
		{.name = "rx_nack_only_bad", EXEC, .nack_only = true, .errors = true,
		 .has_freq = true, .freq = HZM(50)},
		{.name = "rx_no_execution_ack", .has_freq = true, .freq = HZM(2437)},
		{.name = "rx_no_execution_ack_bad", .errors = true, .has_freq = true,
		 .freq = HZM(50)},
		{.name = "rx_query", .query = true},
		{.name = "rx_query_exec", EXEC, .query = true, .has_freq = true, .freq = HZM(2437),
		 .has_gain = true, .gain = 4, .has_rate = true, .rate = FS / 16, .fmt = 7},
		{.name = "rx_query_exec_bad", EXEC, .errors = true, .query = true, .has_freq = true,
		 .freq = HZM(50)},
		{.name = "rx_no_action", .noaction = true, EXEC, .errors = true, .has_freq = true,
		 .freq = HZM(2437), .has_gain = true, .gain = 3},
		{.name = "rx_no_action_query", .noaction = true, EXEC, .query = true,
		 .has_freq = true, .freq = HZM(2437)},
		{.name = "rx_ids_word", EXEC, .ids = 1, .has_freq = true, .freq = HZM(2437)},
		{.name = "rx_ids_uuid", EXEC, .ids = 2, .has_freq = true, .freq = HZM(2437)},
		{.name = "rx_ids_mixed", EXEC, .ids = 3, .has_freq = true, .freq = HZM(2437)},
		{.name = "rx_ids_word_query", .ids = 1, .query = true},
		{.name = "rx_ids_uuid_query", .ids = 2, .query = true},
		{.name = "rx_ids_uuid_error", EXEC, .ids = 2, .errors = true, .has_freq = true,
		 .freq = HZM(50)},
		{.name = "rx_ids_uuid_largest", EXEC, .ids = 2, .errors = true, .query = true,
		 .has_freq = true, .freq = HZM(2437), .has_gain = true, .gain = 3,
		 .has_rate = true, .rate = FS / 16, .fmt = 11},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		run(&cases[i]);
	}
	finish();
}

ZTEST(vrt_49_2_s3, test_rx_twice)
{
	begin("test_rx_twice");
	struct cmd_args a = {.name = "rx_twice", EXEC, .has_freq = true, .freq = HZM(2437)};
	uint8_t pkt[256];
	size_t len = make(pkt, sizeof(pkt), &a);
	static uint32_t rx[64];
	char replies[2 * 2 * 160 + 8];
	char calls[sizeof(st.log) + 160];
	char stats[64];
	struct vrt_tx_stats before;
	size_t n = 0;

	/* the same command twice in a row: the radio is told once, both are answered */
	baseline();
	vrt_tx_get_stats(&before);
	for (int i = 0; i < 2; i++) {
		memcpy(rx, pkt, len);
		vrt_tx_datagram(rx, len, (const struct sockaddr *)&host, sizeof(host));
	}
	zassert_equal(st.nreply, 2U);
	for (unsigned int i = 0; i < st.nreply; i++) {
		n += (size_t)sprintf(replies + n, "%s", i ? "," : "");
		hex(replies + n, st.reply[i].data, st.reply[i].len);
		n += 2 * st.reply[i].len;
	}
	snprintf(calls, sizeof(calls), "%s|", st.log);
	note_state(calls, sizeof(calls));
	note_stats(stats, sizeof(stats), &before);
	check("rx_twice", replies, calls, stats);
	finish();
}

ZTEST(vrt_49_2_s3, test_tx)
{
	begin("test_tx");
	static const struct cmd_args cases[] = {
		{.name = "tx_query_initial", .sid = TX_ID, .query = true},
		{.name = "tx_freq_ok", .sid = TX_ID, EXEC, .has_freq = true, .freq = HZM(2437)},
		{.name = "tx_freq_fraction", .sid = TX_ID, EXEC, .errors = true, .has_freq = true,
		 .freq = HZM(2437) + 500e3},
		{.name = "tx_freq_below", .sid = TX_ID, EXEC, .errors = true, .has_freq = true,
		 .freq = HZM(99)},
		{.name = "tx_freq_above", .sid = TX_ID, EXEC, .errors = true, .has_freq = true,
		 .freq = HZM(6001)},
		{.name = "tx_rate_ok", .sid = TX_ID, EXEC, .has_rate = true, .rate = 40e6 / 8},
		{.name = "tx_rate_max", .sid = TX_ID, EXEC, .has_rate = true, .rate = 20e6},
		{.name = "tx_rate_above", .sid = TX_ID, EXEC, .errors = true, .has_rate = true,
		 .rate = 40e6},
		{.name = "tx_rate_not_divisor", .sid = TX_ID, EXEC, .errors = true,
			.has_rate = true,
		 .rate = 3e6},
		{.name = "tx_rate_zero", .sid = TX_ID, EXEC, .errors = true, .has_rate = true,
		 .rate = 0},
		{.name = "tx_gain_ok", .sid = TX_ID, EXEC, .has_gain = true, .gain = 4},
		{.name = "tx_gain_max", .sid = TX_ID, EXEC, .has_gain = true, .gain = 8},
		{.name = "tx_gain_above", .sid = TX_ID, EXEC, .errors = true, .has_gain = true,
		 .gain = 9},
		{.name = "tx_gain_negative", .sid = TX_ID, EXEC, .errors = true, .has_gain = true,
		 .gain = -1},
		{.name = "tx_gain_stage2", .sid = TX_ID, EXEC, .errors = true, .has_gain = true,
		 .gain = 1, .gain2 = 1},
		{.name = "tx_fmt_8", .sid = TX_ID, EXEC, .fmt = 7},
		{.name = "tx_fmt_12", .sid = TX_ID, EXEC, .fmt = 11},
		{.name = "tx_fmt_16", .sid = TX_ID, EXEC, .fmt = 15},
		{.name = "tx_fmt_invalid", .sid = TX_ID, EXEC, .errors = true, .fmt = 5},
		{.name = "tx_all", .sid = TX_ID, EXEC, .errors = true, .query = true,
			.has_freq = true,
		 .freq = HZM(2462), .has_gain = true, .gain = 2, .has_rate = true, .rate = 40e6 / 4,
		 .fmt = 11},
		{.name = "tx_one_bad_permit", .sid = TX_ID, EXEC, .errors = true, .permit = true,
		 .has_freq = true, .freq = HZM(2412), .has_gain = true, .gain = 99},
		{.name = "tx_dry", .sid = TX_ID, .dry = true, .validation = true, EXEC,
			.errors = true,
		 .has_freq = true, .freq = HZM(2437)},
		{.name = "tx_nack_only_ok", .sid = TX_ID, EXEC, .nack_only = true, .errors = true,
		 .has_freq = true, .freq = HZM(2437)},
		{.name = "tx_nack_only_bad", .sid = TX_ID, EXEC, .nack_only = true, .errors = true,
		 .has_freq = true, .freq = HZM(50)},
		/* the transmitter running: a changed setting stops it */
		{.name = "tx_active_changed", .sid = TX_ID, EXEC, .has_freq = true,
		 .freq = HZM(2472), .tx_active = true},
		{.name = "tx_active_same", .sid = TX_ID, EXEC, .has_freq = true, .freq = HZM(2412),
		 .tx_active = true},
		{.name = "tx_query_final", .sid = TX_ID, .query = true},
		{.name = "tx_other_id", .sid = 0x12345678, EXEC, .has_freq = true,
			.freq = HZM(2437)},
		{.name = "tx_fmt_8_query", .sid = TX_ID, EXEC, .query = true, .fmt = 7},
		{.name = "tx_fmt_12_query", .sid = TX_ID, EXEC, .query = true, .fmt = 11},
		{.name = "tx_fmt_16_query", .sid = TX_ID, EXEC, .query = true, .fmt = 15},
		{.name = "tx_fmt_dry", .sid = TX_ID, .dry = true, EXEC, .errors = true, .fmt = 7,
		 .has_gain = true, .gain = 3, .has_rate = true, .rate = 40e6 / 8},
		{.name = "tx_fmt_processing", .sid = TX_ID, EXEC, .errors = true, .fmt = 7,
		 .fmt_kind = 1},
		{.name = "tx_fmt_real", .sid = TX_ID, EXEC, .errors = true, .fmt = 7, .fmt_kind = 2},
		{.name = "tx_fmt_unsigned", .sid = TX_ID, EXEC, .errors = true, .fmt = 7,
		 .fmt_kind = 3},
		{.name = "tx_fmt_packing_differs", .sid = TX_ID, EXEC, .errors = true, .fmt = 7,
		 .fmt_kind = 4},
		{.name = "tx_fmt_bad_freq_no_permit", .sid = TX_ID, EXEC, .errors = true, .fmt = 7,
		 .has_gain = true, .gain = 3, .has_rate = true, .rate = 40e6 / 8, .has_freq = true,
		 .freq = HZM(50)},
		{.name = "tx_fmt_good_gain_bad_permit", .sid = TX_ID, EXEC, .errors = true,
		 .permit = true, .fmt = 7, .has_gain = true, .gain = 99},
		{.name = "tx_no_action", .sid = TX_ID, .noaction = true, EXEC, .errors = true,
		 .has_freq = true, .freq = HZM(2437), .has_gain = true, .gain = 3},
		{.name = "tx_no_action_query", .sid = TX_ID, .noaction = true, EXEC, .query = true},
		{.name = "tx_rate_fraction", .sid = TX_ID, EXEC, .has_rate = true, .rate = 2.5},
		{.name = "tx_freq_min", .sid = TX_ID, EXEC, .has_freq = true, .freq = HZM(100)},
		{.name = "tx_freq_max", .sid = TX_ID, EXEC, .has_freq = true, .freq = HZM(6000)},
		{.name = "tx_gain_fraction", .sid = TX_ID, EXEC, .errors = true, .has_gain = true,
		 .gain = 2.5f},
		{.name = "tx_no_execution_ack", .sid = TX_ID, .has_freq = true, .freq = HZM(2437)},
		{.name = "tx_no_execution_ack_bad", .sid = TX_ID, .errors = true, .has_freq = true,
		 .freq = HZM(50)},
		{.name = "tx_permit_noerr_bit", .sid = TX_ID, EXEC, .permit = true, .has_freq = true,
		 .freq = HZM(2437), .has_gain = true, .gain = 99},
		{.name = "tx_all_bad", .sid = TX_ID, EXEC, .errors = true, .has_freq = true,
		 .freq = HZM(1), .has_gain = true, .gain = 99, .has_rate = true, .rate = 3,
		 .fmt = 5},
		{.name = "tx_all_bad_permit", .sid = TX_ID, EXEC, .errors = true, .permit = true,
		 .has_freq = true, .freq = HZM(1), .has_gain = true, .gain = 99, .has_rate = true,
		 .rate = 3, .fmt = 5},
		{.name = "tx_gain_set_fails", .sid = TX_ID, EXEC, .errors = true, .has_gain = true,
		 .gain = 4, .tx_gain_ret = -5},
		{.name = "tx_ids_word", .sid = TX_ID, EXEC, .ids = 1, .has_freq = true,
		 .freq = HZM(2437)},
		{.name = "tx_ids_uuid", .sid = TX_ID, EXEC, .ids = 2, .has_freq = true,
		 .freq = HZM(2437)},
		{.name = "tx_ids_mixed", .sid = TX_ID, EXEC, .ids = 3, .has_freq = true,
		 .freq = HZM(2437)},
		{.name = "tx_ids_word_query", .sid = TX_ID, .ids = 1, .query = true},
		{.name = "tx_ids_uuid_query", .sid = TX_ID, .ids = 2, .query = true},
		{.name = "tx_ids_uuid_largest", .sid = TX_ID, EXEC, .ids = 2, .errors = true,
		 .query = true, .has_freq = true, .freq = HZM(2437), .has_gain = true, .gain = 3,
		 .has_rate = true, .rate = 40e6 / 8, .fmt = 11},
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		run(&cases[i]);
	}
	finish();
}

ZTEST(vrt_49_2_s3, test_ignored)
{
	begin("test_ignored");
	static const struct cmd_args ack = {.name = "ign_ack", .ack = true, EXEC, .has_freq = true,
					    .freq = HZM(2437)};
	static const struct cmd_args cancel = {.name = "ign_cancel", .cancel = true, EXEC,
					       .has_freq = true, .freq = HZM(2437)};
	static const struct cmd_args ack_tx = {.name = "ign_ack_tx", .sid = TX_ID, .ack = true,
					       EXEC, .has_freq = true, .freq = HZM(2437)};
	static const struct cmd_args padded = {.name = "ign_padded_20", EXEC, .has_freq = true,
					       .freq = HZM(2437), .pad_words = 20};
	static const struct cmd_args padded2 = {.name = "ign_padded_80", EXEC, .has_freq = true,
						.freq = HZM(2437), .pad_words = 80};
	static const struct cmd_args padded3 = {.name = "ign_padded_80_tx", .sid = TX_ID, EXEC,
						.has_freq = true, .freq = HZM(2437),
						.pad_words = 80};
	uint8_t pkt[640];
	size_t len;
	uint32_t w[16];
	struct vrt_packet p;

	run(&ack);
	run(&cancel);
	run(&ack_tx);
	run(&padded);
	run(&padded2);
	run(&padded3);

	/* a datagram that is not whole words */
	len = make(pkt, sizeof(pkt), &(struct cmd_args){EXEC, .has_freq = true, .freq = HZM(2437)});
	feed("ign_cmd_odd_length", pkt, len - 1U, NULL);
	feed("ign_cmd_odd_length_2", pkt, 7, NULL);
	feed("ign_empty", pkt, 0, NULL);
	feed("ign_one_word", pkt, 4, NULL);
	/* a command cut short on a word boundary */
	feed("ign_cmd_short", pkt, len - 4U, NULL);

	/* a data packet, whole and cut to a length that is not a multiple of 4 */
	vrt_init_packet(&p);
	p.header.packet_type = VRT_PT_IF_DATA_WITH_STREAM_ID;
	p.fields.stream_id = TX_ID;
	w[8] = 0x01020304U;
	w[9] = 0x05060708U;
	p.body = &w[8];
	p.words_body = 2;
	p.header.packet_size = (uint16_t)vrt_words_packet(&p);
	zassert_true(vrt_write_packet(&p, w, ARRAY_SIZE(w), true) > 0);
	len = (size_t)p.header.packet_size * 4U;
	vrt_to_big_endian(w, (int32_t)p.header.packet_size);
	memcpy(pkt, w, len);
	feed("ign_data_odd_length", pkt, len - 1U, NULL);
	feed("ign_data_ok", pkt, len, NULL);

	/* an IF context packet: neither data nor command */
	vrt_init_packet(&p);
	p.header.packet_type = VRT_PT_IF_CONTEXT;
	p.fields.stream_id = TX_ID;
	p.if_context.has.rf_reference_frequency = true;
	p.if_context.rf_reference_frequency = HZM(2437);
	p.header.packet_size = (uint16_t)vrt_words_packet(&p);
	zassert_true(vrt_write_packet(&p, w, ARRAY_SIZE(w), true) > 0);
	len = (size_t)p.header.packet_size * 4U;
	vrt_to_big_endian(w, (int32_t)p.header.packet_size);
	memcpy(pkt, w, len);
	feed("ign_context_packet", pkt, len, NULL);
	finish();
}

/* One packet as golden text: length, crc of all of it, the first and last words in hex. */
static void pkt_text(char *out, size_t cap, unsigned int i, bool full)
{
	size_t n = (size_t)snprintf(out, cap, "%zu/%08x/", st.pkt[i].len,
				    (unsigned int)crc32_ieee(st.pkt[i].data, st.pkt[i].len));

	if (full || st.pkt[i].len <= 64U) {
		hex(out + n, st.pkt[i].data, st.pkt[i].len);
	} else {
		hex(out + n, st.pkt[i].data, 32);
		n += 64;
		out[n++] = '.';
		hex(out + n, st.pkt[i].data + st.pkt[i].len - 16, 16);
	}
}

static struct vrt_rx_burst burst;

static void fill_burst(uint32_t count, uint32_t rate_hz, int gain, int32_t full_scale)
{
	memset(&burst, 0, sizeof(burst));
	burst.seq = 1;
	burst.count = count;
	burst.timestamp_ns = 1234567891234ULL;
	burst.freq_mhz = 2412;
	burst.rate_hz = rate_hz;
	burst.gain = gain;
	burst.full_scale = full_scale;
	for (uint32_t i = 0; i < count; i++) {
		burst.iq[i].i = (int16_t)((int32_t)(i * 37U % 1000U) - 500);
		burst.iq[i].q = (int16_t)((int32_t)(i * 91U % 1000U) - 500);
	}
	/* a clipped sample at the end, and a lone full scale one */
	burst.iq[count - 1].i = (int16_t)(full_scale - 1);
}

static void burst_check(const char *name, const struct vrt_rx_burst *b)
{
	char text[MAX_PKTS * 3400];
	size_t n = 0;

	stub_reset();
	/* the stubs' reset cleared the records, not the stream's own state */
	vrt_rx_burst(b);
	text[0] = '\0';
	for (unsigned int i = 0; i < st.npkt; i++) {
		n += (size_t)sprintf(text + n, "%s", i ? "," : "");
		pkt_text(text + n, sizeof(text) - n, i, st.pkt[i].len <= 200U);
		n = strlen(text);
	}
	if (st.npkt == 0U) {
		strcpy(text, "-");
	}
	check(name, text, "-", "-");
}

ZTEST(vrt_49_2_s3, test_rx_stream)
{
	begin("test_rx_stream");
	/* a clock for vrt_rx.c: the first context is due at once, then each 1000 ms */
	fake_ms = 5000;
	/* each bit size changes the context; 40 samples keep the data in one small packet */
	static const unsigned int sizes[] = {16, 8, 12};
	char name[48];

	for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
		zassert_equal(vrt_rx_set_bits(sizes[i]), 0);
		fill_burst(40, 16000000U, ESP_SDR_RX_GAIN_AUTO, 512);
		snprintf(name, sizeof(name), "burst_%u_first", sizes[i]);
		burst_check(name, &burst);
		/* the same burst again: data only, no context */
		snprintf(name, sizeof(name), "burst_%u_again", sizes[i]);
		burst_check(name, &burst);
	}

	/* a change of rate: a context with the field change indicator, then data */
	zassert_equal(vrt_rx_set_bits(16), 0);
	fill_burst(40, 16000000U, 3, 512);
	burst_check("burst_16_after_bits", &burst);
	fill_burst(40, 1000000U, 3, 32768);
	burst_check("burst_rate_change", &burst);
	burst_check("burst_rate_same", &burst);
	/* the context period: not yet due at 999 ms, due at 1000 ms (no change: indicator off) */
	fake_ms += 999;
	burst_check("burst_period_999", &burst);
	fake_ms += 1;
	burst_check("burst_period_1000", &burst);
	burst_check("burst_period_again", &burst);
	/* a change of frequency */
	burst.freq_mhz = 2437;
	burst_check("burst_freq_change", &burst);

	/* a full burst: several packets per bit size */
	for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
		zassert_equal(vrt_rx_set_bits(sizes[i]), 0);
		fill_burst(1404, 16000000U, 3, 512);
		snprintf(name, sizeof(name), "burst_full_%u", sizes[i]);
		burst_check(name, &burst);
	}
	/* a burst that is not a whole quantum at 12 bit */
	zassert_equal(vrt_rx_set_bits(12), 0);
	fill_burst(1403, 16000000U, 3, 512);
	burst_check("burst_full_12_odd", &burst);
	fill_burst(3, 16000000U, 3, 512);
	burst_check("burst_12_tiny", &burst);
	finish();
}
