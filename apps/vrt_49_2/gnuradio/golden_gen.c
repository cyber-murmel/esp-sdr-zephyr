/* SPDX-License-Identifier: GPL-3.0-or-later
 * Prints the board's context packets (as vrt_cmd_context() in src/vrt_cmd.c builds them: 8 bit items, and at 80 MS/s
 * 4 bit ones, item sizes 3/3), the command
 * packets of vrt_udp.c's send_cmd() (errors requested), the probe for 80 MS/s of the SoapySDR module (a dry run with a
 * validation acknowledge) with its acknowledges, and the acknowledges of ctl.c send_ack(), encoded
 * by libvrt, as hex: the golden packets of selftest.py.
 *   gcc -I$LIBVRT/include golden_gen.c $LIBVRT/src/*.c -lm -o golden_gen && ./golden_gen
 */
#include <stdio.h>
#include <vrt/vrt_init.h>
#include <vrt/vrt_types.h>
#include <vrt/vrt_util.h>
#include <vrt/vrt_words.h>
#include <vrt/vrt_write.h>

static void dump(const char *name, uint32_t *buf, int32_t width)
{
	vrt_to_big_endian(buf, width);
	printf("%s = \"", name);
	for (int i = 0; i < width * 4; i++) {
		printf("%02x", ((unsigned char *)buf)[i]);
	}
	printf("\"\n");
}

static void context(const char *name, uint32_t rate, uint64_t freq, int gain, int epoch, uint32_t sec, uint64_t picoseconds,
		    int changed, int count, int item_size, int failed)
{
	struct vrt_packet packet;
	struct vrt_data_packet_payload_format *fmt = &packet.if_context.data_packet_payload_format;
	uint32_t buf[64];

	vrt_init_packet(&packet);
	packet.header.packet_type = VRT_PT_IF_CONTEXT;
	packet.header.packet_count = count & 0xf;
	packet.fields.stream_id = 0x5d5d0001;
	packet.header.tsi = VRT_TSI_OTHER;
	packet.header.tsf = VRT_TSF_REAL_TIME;
	packet.fields.integer_seconds_timestamp = sec;
	packet.fields.fractional_seconds_timestamp = picoseconds;
	packet.header.nd0 = true;
	packet.if_context.has.v49_spec_compliance = true;
	packet.if_context.v49_spec_compliance = VRT_V49_2;
	packet.if_context.context_field_change_indicator = changed;
	packet.if_context.has.rf_reference_frequency = true;
	packet.if_context.rf_reference_frequency = (double)freq;
	packet.if_context.has.sample_rate = true;
	packet.if_context.sample_rate = (double)rate;
	packet.if_context.has.bandwidth = true;
	packet.if_context.bandwidth = (double)rate;
	packet.if_context.has.gain = true;
	packet.if_context.gain.stage1 = (float)gain;
	packet.if_context.has.state_and_event_indicators = true;
	packet.if_context.state_and_event_indicators.user_defined = epoch;
	if (failed) {
		/* a run that does not start (vrt_cmd_context_failed()): Valid Data enabled (bit 30) and clear (bit 18) */
		packet.if_context.state_and_event_indicators.has.valid_data = true;
		packet.if_context.state_and_event_indicators.valid_data = false;
	}
	packet.if_context.has.data_packet_payload_format = true;
	fmt->packing_method = VRT_PM_LINK_EFFICIENT;
	fmt->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	fmt->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	fmt->item_packing_field_size = item_size;
	fmt->data_item_size = item_size;
	packet.header.packet_size = (uint16_t)vrt_words_packet(&packet);
	dump(name, buf, vrt_write_packet(&packet, buf, 64, true));
}

static void command(const char *name, uint32_t id, int has_f, double frequency_hz, int has_g, double gain_db, int has_r, double reference)
{
	struct vrt_packet packet;
	struct vrt_command cmd;
	uint32_t buf[64];

	vrt_init_packet(&packet);
	vrt_init_command(&cmd);
	packet.command = &cmd;
	packet.header.packet_type = VRT_PT_COMMAND;
	packet.fields.stream_id = 0x5d5d0001;
	cmd.message_id = id;
	cmd.cam.action_mode = VRT_AM_EXECUTE;
	cmd.cam.execution = true;
	cmd.cam.errors = true;		/* as vrt_udp.c send_cmd(): ask for the error words */
	cmd.cam.query_state = true;	/* and the state after it, with the settings epoch */
	packet.if_context.has.rf_reference_frequency = has_f;
	packet.if_context.rf_reference_frequency = frequency_hz;
	packet.if_context.has.gain = has_g;
	packet.if_context.gain.stage1 = (float)gain_db;
	packet.if_context.has.sample_rate = has_r;
	packet.if_context.sample_rate = reference;
	packet.header.packet_size = (uint16_t)vrt_words_packet(&packet);
	dump(name, buf, vrt_write_packet(&packet, buf, 64, true));
}

/* send_ack() of src/vrt_cmd.c for a command that asked for errors: executed or refused (rate and frequency) */
static void ack(const char *name, uint32_t id, int refused)
{
	struct vrt_packet packet;
	struct vrt_command command;
	uint32_t buf[64];

	vrt_init_packet(&packet);
	vrt_init_command(&command);
	packet.command = &command;
	packet.header.packet_type = VRT_PT_COMMAND;
	packet.header.acknowledge = true;
	packet.fields.stream_id = 0x5d5d0001;
	command.message_id = id;
	command.cam.execution = true;
	command.cam.scheduled_or_executed = !refused;
	command.cam.errors = refused;
	if (refused) {
		command.errors.has.rf_reference_frequency = true;
		command.errors.rf_reference_frequency = VRT_WEF_PARAMETER_OUT_OF_RANGE;
		command.errors.has.sample_rate = true;
		command.errors.sample_rate = VRT_WEF_PARAMETER_OUT_OF_RANGE;
	}
	packet.header.packet_size = (uint16_t)vrt_words_packet(&packet);
	dump(name, buf, vrt_write_packet(&packet, buf, 64, true));
}

/* the SoapySDR module's probe for 80 MS/s: a dry run, validation acknowledge and errors asked for, rate 80e6, 4 bit format */
static void probe(const char *name, uint32_t id)
{
	struct vrt_packet packet;
	struct vrt_command command;
	struct vrt_data_packet_payload_format *fmt = &packet.if_context.data_packet_payload_format;
	uint32_t buf[64];

	vrt_init_packet(&packet);
	vrt_init_command(&command);
	packet.command = &command;
	packet.header.packet_type = VRT_PT_COMMAND;
	packet.fields.stream_id = 0x5d5d0001;
	command.message_id = id;
	command.cam.action_mode = VRT_AM_DRY_RUN;
	command.cam.validation = true;
	command.cam.errors = true;
	packet.if_context.has.sample_rate = true;
	packet.if_context.sample_rate = 80e6;
	packet.if_context.has.data_packet_payload_format = true;
	fmt->packing_method = VRT_PM_LINK_EFFICIENT;
	fmt->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	fmt->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	fmt->item_packing_field_size = 3;
	fmt->data_item_size = 3;
	packet.header.packet_size = (uint16_t)vrt_words_packet(&packet);
	dump(name, buf, vrt_write_packet(&packet, buf, 64, true));
}

/* the validation acknowledge of the probe: clean, or naming the rate (and the format) as out of range */
static void validation_ack(const char *name, uint32_t id, int refused)
{
	struct vrt_packet packet;
	struct vrt_command command;
	uint32_t buf[64];

	vrt_init_packet(&packet);
	vrt_init_command(&command);
	packet.command = &command;
	packet.header.packet_type = VRT_PT_COMMAND;
	packet.header.acknowledge = true;
	packet.fields.stream_id = 0x5d5d0001;
	command.message_id = id;
	command.cam.validation = true;
	command.cam.errors = refused;
	if (refused) {
		command.errors.has.sample_rate = true;
		command.errors.sample_rate = VRT_WEF_PARAMETER_OUT_OF_RANGE;
		command.errors.has.data_packet_payload_format = true;
		command.errors.data_packet_payload_format = VRT_WEF_PARAMETER_OUT_OF_RANGE;
	}
	packet.header.packet_size = (uint16_t)vrt_words_packet(&packet);
	dump(name, buf, vrt_write_packet(&packet, buf, 64, true));
}

/* the query-state acknowledge of src/vrt_cmd.c send_ack(): frequency, gain, rate, the settings epoch and the payload format */
static void query_ack(const char *name, uint32_t id, uint64_t freq, uint32_t rate, int gain, int epoch, int item_size)
{
	struct vrt_packet packet;
	struct vrt_command command;
	struct vrt_data_packet_payload_format *format = &packet.if_context.data_packet_payload_format;
	uint32_t buf[64];

	vrt_init_packet(&packet);
	vrt_init_command(&command);
	packet.command = &command;
	packet.header.packet_type = VRT_PT_COMMAND;
	packet.header.acknowledge = true;
	packet.fields.stream_id = 0x5d5d0001;
	command.message_id = id;
	command.cam.query_state = true;
	packet.if_context.has.rf_reference_frequency = true;
	packet.if_context.rf_reference_frequency = (double)freq;
	packet.if_context.has.sample_rate = true;
	packet.if_context.sample_rate = (double)rate;
	packet.if_context.has.gain = true;
	packet.if_context.gain.stage1 = (float)gain;
	packet.if_context.has.state_and_event_indicators = true;
	packet.if_context.state_and_event_indicators.user_defined = epoch;
	packet.if_context.has.data_packet_payload_format = true;
	format->packing_method = VRT_PM_LINK_EFFICIENT;
	format->real_or_complex = VRT_ROC_COMPLEX_CARTESIAN;
	format->data_item_format = VRT_DIF_SIGNED_FIXED_POINT;
	format->item_packing_field_size = item_size;
	format->data_item_size = item_size;
	packet.header.packet_size = (uint16_t)vrt_words_packet(&packet);
	dump(name, buf, vrt_write_packet(&packet, buf, 64, true));
}

int main(void)
{
	context("CONTEXT", 8000000, 2440000000ULL, -1, 7, 123, 456000000ULL, 1, 5, 7, 0);
	context("CONTEXT_80", 80000000, 2440000000ULL, -1, 7, 123, 456000000ULL, 1, 5, 3, 0);
	context("CONTEXT_FAILED", 80000000, 2440000000ULL, -1, 7, 123, 456000000ULL, 1, 5, 3, 1);
	command("COMMAND_ALL", 1, 1, 2440000000.0, 1, 30, 1, 8000000.0);
	command("COMMAND_AUTO", 2, 0, 0, 1, -1, 1, 40000000.0);
	command("COMMAND_FREQ", 3, 1, 2412000000.0, 0, 0, 0, 0);
	ack("ACK_EXECUTED", 1, 0);
	ack("ACK_REFUSED", 2, 1);
	probe("PROBE_80", 7);
	validation_ack("VALIDATION_CLEAN", 7, 0);
	validation_ack("VALIDATION_REFUSED", 7, 1);
	query_ack("QUERY_ACK", 5, 2440000000ULL, 8000000, -1, 3, 7);
	query_ack("QUERY_ACK_80", 5, 2412000000ULL, 80000000, 12, 200, 3);
	return 0;
}
