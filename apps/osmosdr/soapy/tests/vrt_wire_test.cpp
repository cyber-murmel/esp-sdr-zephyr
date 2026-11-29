// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * vrt_wire_test: ../vrt_wire.h against libvrt (the codec the board uses): the command packets the
 * module builds are decoded by libvrt and must say what was asked, and the acknowledges, query
 * states and context packets libvrt writes (as apps/vrt_49_2/src/vrt_cmd.c does) must be understood.
 * Prints "ok" lines, exits 1 on the first difference.
 *
 *   L=modules/lib/libvrt; for f in $L/src/vrt_*.c $L/src/timestamp_to_calendar.c; do
 *     gcc -O1 -c -I$L/include -I$L/src $f -o objs/$(basename $f).o; done
 *   g++ -std=c++17 -Wall -o vrt_wire_test vrt_wire_test.cpp objs/vrt_*.o -I$L/include -I..
 */
extern "C" {
#include <vrt/vrt_init.h>
#include <vrt/vrt_read.h>
#include <vrt/vrt_types.h>
#include <vrt/vrt_util.h>
#include <vrt/vrt_words.h>
#include <vrt/vrt_write.h>
}
#include <cstdio>
#include <cstdlib>

#include "../vrt_wire.h"

static int fails;

#define CHECK(c)                                                                                   \
	do {                                                                                       \
		if (!(c)) {                                                                        \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                         \
			fails++;                                                                   \
		}                                                                                  \
	} while (0)

static void decode_cmd(const uint8_t *b, size_t n, vrt_packet &p, vrt_command &c)
{
	uint32_t w[64];

	memcpy(w, b, n);
	vrt_from_big_endian(w, (int32_t)(n / 4));
	vrt_init_packet(&p);
	vrt_init_command(&c);
	p.command = &c;
	CHECK(vrt_read_packet(w, (int32_t)(n / 4), &p, true) >= 0);
}

static void settings_case(bool f, bool g, bool r, double hz, int gain, double rate)
{
	vrtwire::Settings s;
	uint8_t b[vrtwire::CMD_MAX_BYTES];

	s.hasFreq = f;
	s.hasGain = g;
	s.hasRate = r;
	s.freqHz = hz;
	s.gain = gain;
	s.rateHz = rate;
	size_t n = vrtwire::buildCommand(b, sizeof(b), 77, s);
	vrt_packet p;
	vrt_command c;

	CHECK(n != 0);
	decode_cmd(b, n, p, c);
	CHECK(vrt_is_command(&p.header));
	CHECK(p.fields.stream_id == vrtwire::STREAM_ID);
	CHECK(c.message_id == 77);
	CHECK(c.cam.action_mode == VRT_AM_EXECUTE);
	CHECK(c.cam.execution == (f || g || r));
	CHECK(c.cam.errors == (f || g || r));
	CHECK(c.cam.query_state); /* with settings too: the second acknowledge carries the epoch */
	CHECK(p.if_context.has.rf_reference_frequency == f);
	CHECK(p.if_context.has.gain == g);
	CHECK(p.if_context.has.sample_rate == r);
	if (f) {
		CHECK(p.if_context.rf_reference_frequency == hz);
	}
	if (g) {
		CHECK(p.if_context.gain.stage1 == (float)gain);
		CHECK(p.if_context.gain.stage2 == 0.0f);
	}
	if (r) {
		CHECK(p.if_context.sample_rate == rate);
	}
	/* and libvrt's own encoder gives the same bytes */
	vrt_packet q;
	vrt_command qc;
	uint32_t w[64];

	vrt_init_packet(&q);
	vrt_init_command(&qc);
	q.command = &qc;
	q.header.packet_type = VRT_PT_COMMAND;
	q.fields.stream_id = vrtwire::STREAM_ID;
	qc.message_id = 77;
	qc.cam.action_mode = VRT_AM_EXECUTE;
	qc.cam.execution = f || g || r;
	qc.cam.errors = f || g || r;
	qc.cam.query_state = true;
	q.if_context.has.rf_reference_frequency = f;
	q.if_context.rf_reference_frequency = hz;
	q.if_context.has.gain = g;
	q.if_context.gain.stage1 = (float)gain;
	q.if_context.has.sample_rate = r;
	q.if_context.sample_rate = rate;
	q.header.packet_size = (uint16_t)vrt_words_packet(&q);
	int32_t wn = vrt_write_packet(&q, w, 64, true);

	vrt_to_big_endian(w, wn);
	CHECK((size_t)wn * 4U == n);
	CHECK(memcmp(w, b, n) == 0);
	printf("ok   command f=%d g=%d r=%d (%zu bytes)\n", f, g, r, n);
}

/* The probe for 80 MS/s: a dry run with a validation acknowledge, the rate and the 4 bit payload format. */
static void probe_case(void)
{
	uint8_t b[vrtwire::CMD_MAX_BYTES];
	size_t n = vrtwire::buildProbe80(b, sizeof(b), 41);
	vrt_packet p;
	vrt_command c;

	CHECK(n == 36);
	CHECK(vrtwire::buildProbe80(b, 35, 41) == 0);
	decode_cmd(b, n, p, c);
	CHECK(vrt_is_command(&p.header) && !p.header.acknowledge);
	CHECK(p.fields.stream_id == vrtwire::STREAM_ID);
	CHECK(c.message_id == 41);
	CHECK(c.cam.action_mode == VRT_AM_DRY_RUN);
	CHECK(c.cam.validation && c.cam.errors && !c.cam.execution && !c.cam.query_state);
	CHECK(p.if_context.has.sample_rate && p.if_context.sample_rate == 80e6);
	CHECK(!p.if_context.has.rf_reference_frequency && !p.if_context.has.gain);
	CHECK(p.if_context.has.data_packet_payload_format);

	const vrt_data_packet_payload_format *f = &p.if_context.data_packet_payload_format;

	CHECK(f->packing_method == VRT_PM_LINK_EFFICIENT && f->real_or_complex == VRT_ROC_COMPLEX_CARTESIAN &&
	      f->data_item_format == VRT_DIF_SIGNED_FIXED_POINT && f->item_packing_field_size == 3 && f->data_item_size == 3);
	/* and libvrt's own encoder gives the same bytes */
	vrt_packet q;
	vrt_command qc;
	uint32_t w[64];

	vrt_init_packet(&q);
	vrt_init_command(&qc);
	q.command = &qc;
	q.header.packet_type = VRT_PT_COMMAND;
	q.fields.stream_id = vrtwire::STREAM_ID;
	qc.message_id = 41;
	qc.cam.action_mode = VRT_AM_DRY_RUN;
	qc.cam.validation = true;
	qc.cam.errors = true;
	q.if_context.has.sample_rate = true;
	q.if_context.sample_rate = 80e6;
	q.if_context.has.data_packet_payload_format = true;
	q.if_context.data_packet_payload_format.packing_method = VRT_PM_LINK_EFFICIENT;
	q.if_context.data_packet_payload_format.real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	q.if_context.data_packet_payload_format.data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	q.if_context.data_packet_payload_format.item_packing_field_size = 3;
	q.if_context.data_packet_payload_format.data_item_size = 3;
	q.header.packet_size = (uint16_t)vrt_words_packet(&q);
	int32_t wn = vrt_write_packet(&q, w, 64, true);

	vrt_to_big_endian(w, wn);
	CHECK((size_t)wn * 4U == n);
	CHECK(memcmp(w, b, n) == 0);
	printf("ok   probe for 80 MS/s (%zu bytes)\n", n);
	/* the validation acknowledges: clean, and refusing the rate and the format as out of range */
	for (int v = 0; v < 3; v++) {
		vrt_packet a;
		vrt_command ac;
		uint32_t aw[48];

		vrt_init_packet(&a);
		vrt_init_command(&ac);
		a.command = &ac;
		a.header.packet_type = VRT_PT_COMMAND;
		a.header.acknowledge = true;
		a.fields.stream_id = vrtwire::STREAM_ID;
		ac.message_id = 41;
		ac.cam.validation = true;
		if (v > 0) {
			ac.cam.errors = true;
			ac.errors.has.sample_rate = v == 1;
			ac.errors.sample_rate = VRT_WEF_PARAMETER_OUT_OF_RANGE;
			ac.errors.has.data_packet_payload_format = v == 2;
			ac.errors.data_packet_payload_format = VRT_WEF_PARAMETER_OUT_OF_RANGE;
		}
		a.header.packet_size = (uint16_t)vrt_words_packet(&a);
		int32_t an = vrt_write_packet(&a, aw, 48, true);

		vrt_to_big_endian(aw, an);
		vrtwire::Ack ack;

		CHECK(vrtwire::parseAck((const uint8_t *)aw, (size_t)an * 4U, ack));
		CHECK(ack.messageId == 41 && ack.validation && !ack.execution && !ack.query);
		CHECK(ack.errors == (v > 0));
		CHECK(ack.errRate == (v == 1) && ack.errFormat == (v == 2) && !ack.errFreq && !ack.errGain);
		if (v > 0) {
			CHECK((v == 1 ? ack.codeRate : ack.codeFormat) == 0x10000000U);
		}
		printf("ok   validation acknowledge %d\n", v);
	}
}

static void ack_cases(void)
{
	/* v 0 executed, 1 refused, 2 query state at 16 MS/s (8 bit items), 3 query state at 80 MS/s (4 bit items) */
	for (int v = 0; v < 4; v++) {
		vrt_packet p;
		vrt_command c;
		uint32_t w[48];

		vrt_init_packet(&p);
		vrt_init_command(&c);
		p.command = &c;
		p.header.packet_type = VRT_PT_COMMAND;
		p.header.acknowledge = true;
		p.fields.stream_id = vrtwire::STREAM_ID;
		c.message_id = 9;
		if (v >= 2) {
			vrt_data_packet_payload_format *f = &p.if_context.data_packet_payload_format;

			c.cam.query_state = true;
			p.if_context.has.state_and_event_indicators = true;
			p.if_context.state_and_event_indicators.user_defined = 200;
			p.if_context.has.rf_reference_frequency = true;
			p.if_context.rf_reference_frequency = 2437e6;
			p.if_context.has.sample_rate = true;
			p.if_context.sample_rate = v == 3 ? 80e6 : 16e6;
			p.if_context.has.gain = true;
			p.if_context.gain.stage1 = 33;
			p.if_context.has.data_packet_payload_format = true;
			f->packing_method = VRT_PM_LINK_EFFICIENT;
			f->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
			f->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
			f->item_packing_field_size = v == 3 ? 3 : 7;
			f->data_item_size = v == 3 ? 3 : 7;
		} else {
			c.cam.execution = true;
			c.cam.scheduled_or_executed = v == 0;
			if (v == 1) {
				c.cam.errors = true;
				c.errors.has.rf_reference_frequency = true;
				c.errors.rf_reference_frequency = VRT_WEF_PARAMETER_OUT_OF_RANGE;
				c.errors.has.sample_rate = true;
				c.errors.sample_rate = VRT_WEF_DEVICE_FAILURE;
			}
		}
		p.header.packet_size = (uint16_t)vrt_words_packet(&p);
		int32_t n = vrt_write_packet(&p, w, 48, true);

		vrt_to_big_endian(w, n);
		vrtwire::Ack a;

		CHECK(vrtwire::parseAck((const uint8_t *)w, (size_t)n * 4U, a));
		CHECK(a.messageId == 9);
		CHECK(a.execution == (v < 2));
		CHECK(a.query == (v >= 2));
		CHECK(a.executed == (v == 0));
		if (v == 1) {
			CHECK(a.errors && a.errFreq && a.codeFreq == 0x10000000U);
			CHECK(a.errRate && a.codeRate == 0x40000000U);
			CHECK(!a.errGain && !a.errFormat && !a.errOther);
		}
		if (v >= 2) {
			CHECK(a.state.hasEpoch && a.state.epoch == 200);
			CHECK(a.state.hasFreq && a.state.freqHz == 2437e6);
			CHECK(a.state.hasRate && a.state.rateHz == (v == 3 ? 80e6 : 16e6));
			CHECK(a.state.hasGain && a.state.gain == 33);
			/* the payload format: item sizes 7/7 are 8 bit items, 3/3 are 4 bit ones */
			CHECK(a.state.hasFormat);
			CHECK(a.state.formatBitsPerItem == (v == 3 ? 4U : 8U));
			CHECK(a.state.formatWord == (v == 3 ? vrtwire::FORMAT_I4 : vrtwire::FORMAT_I8));
		} else {
			CHECK(!a.state.hasFormat);
		}
		printf("ok   ack %d\n", v);
	}
}

/* item_field: the item packing field size and data item size written (7: 8 bit items, 3: 4 bit ones; -1: no field) */
static void context_case(double gain, bool changed, double rate, int item_field)
{
	vrt_packet p;
	uint32_t w[32];
	vrt_data_packet_payload_format *f = &p.if_context.data_packet_payload_format;

	vrt_init_packet(&p);
	p.header.packet_type = VRT_PT_IF_CONTEXT;
	p.fields.stream_id = vrtwire::STREAM_ID;
	p.header.tsi = VRT_TSI_OTHER;
	p.header.tsf = VRT_TSF_REAL_TIME;
	p.fields.integer_seconds_timestamp = 1234;
	p.fields.fractional_seconds_timestamp = 567890123456ULL;
	p.header.nd0 = true;
	p.if_context.has.v49_spec_compliance = true;
	p.if_context.v49_spec_compliance = VRT_V49_2;
	p.if_context.context_field_change_indicator = changed;
	p.if_context.has.state_and_event_indicators = true;
	p.if_context.state_and_event_indicators.user_defined = 37;
	p.if_context.has.rf_reference_frequency = true;
	p.if_context.rf_reference_frequency = 2412e6;
	p.if_context.has.sample_rate = true;
	p.if_context.sample_rate = rate;
	p.if_context.has.bandwidth = true;
	p.if_context.bandwidth = rate;
	p.if_context.has.gain = true;
	p.if_context.gain.stage1 = (float)gain;
	if (item_field >= 0) {
		p.if_context.has.data_packet_payload_format = true;
		f->packing_method = VRT_PM_LINK_EFFICIENT;
		f->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
		f->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
		f->item_packing_field_size = (uint8_t)item_field;
		f->data_item_size = (uint8_t)item_field;
	}
	p.header.packet_size = (uint16_t)vrt_words_packet(&p);
	int32_t n = vrt_write_packet(&p, w, 32, true);

	vrt_to_big_endian(w, n);
	vrtwire::Context c;

	CHECK(vrtwire::parseContext((const uint8_t *)w, (size_t)n * 4U, c));
	CHECK(c.state.hasEpoch && c.state.epoch == 37);
	CHECK(c.hasTime && c.sec == 1234 && c.ps == 567890123456ULL);
	CHECK(c.state.hasFreq && c.state.freqHz == 2412e6);
	CHECK(c.state.hasRate && c.state.rateHz == rate);
	CHECK(c.state.hasBw && c.state.bwHz == rate);
	CHECK(c.state.hasGain && c.state.gain == (int)gain);
	CHECK(c.state.hasFormat == (item_field >= 0));
	if (item_field >= 0) {
		if (item_field == 3 || item_field == 7) {
			/* the words the firmware's libvrt call writes: the constants of the module */
			CHECK(c.state.formatWord == (item_field == 3 ? vrtwire::FORMAT_I4 : vrtwire::FORMAT_I8));
		}
		CHECK(c.state.formatBitsPerItem == (item_field == 3 ? 4U : item_field == 7 ? 8U : 0U));
	}
	printf("ok   context (rate %.0f, gain %.0f, changed %d, item field %d: %u bit)\n", rate, gain, changed,
	       item_field, c.state.formatBitsPerItem);
}

/*
 * The payload format words of every combination libvrt can write around the two layouts of the board: only 7/7 and 3/3
 * of a link efficient, complex cartesian, signed fixed point format are layouts the module decodes (formatBits 8 and 4),
 * and the words are the constants FORMAT_I8 and FORMAT_I4 (the firmware's, vrt_cmd.c).
 */
static void format_cases(void)
{
	for (int pm = 0; pm < 2; pm++) {
		for (int roc = 0; roc < 3; roc++) {
			for (int dif = 0; dif < 2; dif++) {
				for (int pack = 0; pack < 16; pack++) {
					for (int item = 0; item < 16; item++) {
						vrt_data_packet_payload_format f;
						bool want = pm == 1 && roc == 1 && dif == 0 && pack == item &&
							    (item == 3 || item == 7);

						f.packing_method = (vrt_packing_method)pm;
						f.real_or_complex = (vrt_real_complex)roc;
						f.data_item_format = (vrt_data_item_format)(dif == 0 ? VRT_DIF_SIGNED_FIXED_POINT
												 : VRT_DIF_UNSIGNED_FIXED_POINT);
						f.sample_component_repeat = false;
						f.event_tag_size = 0;
						f.channel_tag_size = 0;
						f.item_packing_field_size = (uint8_t)pack;
						f.data_item_size = (uint8_t)item;
						f.repeat_count = 0;
						f.vector_size = 0;
						/* libvrt's own encoder of the field, through a context packet */
						vrt_packet p;
						uint32_t pw[32];

						vrt_init_packet(&p);
						p.header.packet_type = VRT_PT_IF_CONTEXT;
						p.fields.stream_id = vrtwire::STREAM_ID;
						p.if_context.has.sample_rate = true;
						p.if_context.sample_rate = 1e6;
						p.if_context.has.data_packet_payload_format = true;
						p.if_context.data_packet_payload_format = f;
						p.header.packet_size = (uint16_t)vrt_words_packet(&p);
						int32_t n = vrt_write_packet(&p, pw, 32, true);

						CHECK(n > 0);
						vrt_to_big_endian(pw, n);
						vrtwire::Context c;

						CHECK(vrtwire::parseContext((const uint8_t *)pw, (size_t)n * 4U, c));
						CHECK(c.state.hasFormat);
						CHECK(c.state.formatBitsPerItem == (want ? (item == 3 ? 4U : 8U) : 0U));
					}
				}
			}
		}
	}
	CHECK(vrtwire::formatBits(vrtwire::FORMAT_I8) == 8 && vrtwire::formatBits(vrtwire::FORMAT_I4) == 4);
	CHECK(vrtwire::formatBits(0) == 0 && vrtwire::formatBits(vrtwire::FORMAT_I4 | 1U << 23) == 0);
	CHECK(vrtwire::samplesIn(1440, 8) == 720 && vrtwire::samplesIn(1440, 4) == 1440);
	printf("ok   payload formats: only 7/7 and 3/3 of link efficient complex cartesian signed are layouts\n");
}

/*
 * The context of a run that does not start (apps/vrt_49_2/src/vrt_cmd.c vrt_cmd_context_failed()): an ordinary context of the
 * failed run with the Valid Data indicator enabled (state and event word, bit 30) and clear (bit 18); the epoch is in the
 * word's low byte. The firmware's golden bytes (80e6, 2440e6, gain -1, epoch 7, seconds 123, ps 456000000, changed, count 5).
 */
static const char *const GOLDEN_FAILED_HEX =
	"42e500125d5d00010000007b000000001b2e0200a8a180020000000800004c4b40000000000916f7200000000000ff8000004c4b4000000040000007a00000c3"
	"0000000000000004";

static int context_bytes(uint8_t *out, size_t cap, bool has_valid, bool valid)
{
	vrt_packet p;
	uint32_t w[32];
	vrt_data_packet_payload_format *f = &p.if_context.data_packet_payload_format;

	vrt_init_packet(&p);
	p.header.packet_type = VRT_PT_IF_CONTEXT;
	p.header.packet_count = 5;
	p.fields.stream_id = vrtwire::STREAM_ID;
	p.header.tsi = VRT_TSI_OTHER;
	p.header.tsf = VRT_TSF_REAL_TIME;
	p.fields.integer_seconds_timestamp = 123;
	p.fields.fractional_seconds_timestamp = 456000000ULL;
	p.header.nd0 = true;
	p.if_context.has.v49_spec_compliance = true;
	p.if_context.v49_spec_compliance = VRT_V49_2;
	p.if_context.context_field_change_indicator = true;
	p.if_context.has.rf_reference_frequency = true;
	p.if_context.rf_reference_frequency = 2440e6;
	p.if_context.has.sample_rate = true;
	p.if_context.sample_rate = 80e6;
	p.if_context.has.bandwidth = true;
	p.if_context.bandwidth = 80e6;
	p.if_context.has.gain = true;
	p.if_context.gain.stage1 = -1.0f;
	p.if_context.has.state_and_event_indicators = true;
	p.if_context.state_and_event_indicators.user_defined = 7;
	p.if_context.state_and_event_indicators.has.valid_data = has_valid;
	p.if_context.state_and_event_indicators.valid_data = valid;
	p.if_context.has.data_packet_payload_format = true;
	f->packing_method = VRT_PM_LINK_EFFICIENT;
	f->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	f->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	f->item_packing_field_size = 3;
	f->data_item_size = 3;
	p.header.packet_size = (uint16_t)vrt_words_packet(&p);
	int32_t n = vrt_write_packet(&p, w, 32, true);

	vrt_to_big_endian(w, n);
	CHECK((size_t)n * 4U <= cap);
	memcpy(out, w, (size_t)n * 4U);
	return (int)n * 4;
}

static void failed_context_case(void)
{
	uint8_t b[128], g[128];
	size_t gn = strlen(GOLDEN_FAILED_HEX) / 2;

	for (size_t k = 0; k < gn; k++) {
		unsigned v;

		sscanf(GOLDEN_FAILED_HEX + 2 * k, "%2x", &v);
		g[k] = (uint8_t)v;
	}
	/* enabled and clear: libvrt writes the firmware's golden bytes, and the module reads a failed run, the epoch and the rest */
	int n = context_bytes(b, sizeof(b), true, false);

	CHECK((size_t)n == gn && memcmp(b, g, gn) == 0);
	vrtwire::Context c;

	CHECK(vrtwire::parseContext(b, (size_t)n, c));
	CHECK(c.state.hasEpoch && c.state.epoch == 7 && c.state.validEnabled && !c.state.validIndicator && c.state.runFailed());
	CHECK(c.state.hasRate && c.state.rateHz == 80e6 && c.state.hasFreq && c.state.freqHz == 2440e6 && c.state.gain == -1);
	CHECK(c.state.hasFormat && c.state.formatBitsPerItem == 4U);
	/* the context of a run that flows differs in that word only (0x00000007 against 0x40000007) */
	uint8_t nb[128];
	int nn = context_bytes(nb, sizeof(nb), false, false);

	CHECK(nn == n);
	size_t diffs = 0;

	for (int k = 0; k < n; k++) {
		diffs += b[k] != nb[k];
	}
	CHECK(diffs == 1 && vrtwire::get32(nb + 4 * 14) == 7U && vrtwire::get32(b + 4 * 14) == 0x40000007U);
	vrtwire::Context ok;

	CHECK(vrtwire::parseContext(nb, (size_t)nn, ok));
	CHECK(ok.state.hasEpoch && ok.state.epoch == 7 && !ok.state.validEnabled && !ok.state.runFailed());
	/* the indicator enabled and set: the data is valid, no failure */
	uint8_t vb[128];
	int vn = context_bytes(vb, sizeof(vb), true, true);
	vrtwire::Context vc;

	CHECK(vrtwire::parseContext(vb, (size_t)vn, vc));
	CHECK(vc.state.validEnabled && vc.state.validIndicator && !vc.state.runFailed());
	printf("ok   context of a run that does not start (the firmware's golden bytes, Valid Data enabled and clear)\n");
}

static void data_case(void)
{
	uint8_t b[24 + 1440];
	uint32_t trailer = (1U << 30) | (1U << 28) | (1U << 25) | (1U << 24) | (1U << 12);

	vrtwire::put32(b, (1U << 28) | (1U << 26) | (3U << 22) | (2U << 20) | (5U << 16) | (uint32_t)(24 + 1440) / 4);
	vrtwire::put32(b + 4, vrtwire::STREAM_ID);
	vrtwire::put32(b + 8, 12);
	vrtwire::put32(b + 12, 0);
	vrtwire::put32(b + 16, 500000);
	for (int k = 0; k < 1440; k++) {
		b[20 + k] = (uint8_t)k;
	}
	vrtwire::put32(b + 20 + 1440, trailer);
	vrtwire::Data d;

	CHECK(vrtwire::parseData(b, sizeof(b), d));
	CHECK(d.count == 5 && d.sec == 12 && d.ps == 500000 && d.bodyBytes == 1440 && d.body == b + 20);
	CHECK(d.loss && !d.over);
	CHECK(vrtwire::sampleIndex(d, 40000000) == 12ULL * 40000000 + 20);
	b[2] ^= 1; /* wrong size */
	CHECK(!vrtwire::parseData(b, sizeof(b), d));
	printf("ok   data header, trailer, index\n");
}

int main()
{
	settings_case(true, true, true, 2412e6, -1, 40e6);
	settings_case(true, false, false, 2900e6, 0, 0);
	settings_case(false, true, false, 0, 71, 0);
	settings_case(false, false, true, 0, 0, 640e3);
	settings_case(false, false, false, 0, 0, 0);
	ack_cases();
	probe_case();
	context_case(-1, false, 40e6, 7);
	context_case(40, true, 40e6, 7);
	context_case(-1, true, 80e6, 3);  /* the S31's 80 MS/s: 4 bit items */
	context_case(-1, false, 20e6, -1); /* a context without the field: the module takes it as 8 bit items */
	context_case(-1, false, 20e6, 15); /* a layout it does not know */
	failed_context_case();
	format_cases();
	data_case();
	printf(fails ? "FAILED: %d\n" : "all ok\n", fails);
	return fails ? 1 : 0;
}
