/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Z-Stack MT framing: see include/zigbee/mt.h.
 */
#include <stdbool.h>
#include <string.h>

#include <zigbee/mt.h>

void mt_parser_init(struct mt_parser *parser)
{
	memset(parser, 0, sizeof(*parser));
}

static uint8_t xor_bytes(const uint8_t *bytes, size_t len)
{
	uint8_t checksum = 0;

	while (len-- > 0U) {
		checksum ^= *bytes++;
	}
	return checksum;
}

/* Take one byte; MT_FEED_FRAME when raw[] holds a good frame (copied to parser->frame). */
static int push(struct mt_parser *parser, uint8_t byte)
{
	if (parser->n == 0U) {
		if (byte == MT_SOF) {
			parser->raw[parser->n++] = byte;
		}
		return MT_FEED_MORE;
	}

	parser->raw[parser->n++] = byte;
	if (parser->n == 2U && parser->raw[1] > MT_MAX_PAYLOAD) {
		return -1;
	}
	if (parser->n < 2U || parser->n < (uint16_t)parser->raw[1] + 5U) {
		return MT_FEED_MORE;
	}

	uint8_t len = parser->raw[1];

	if (xor_bytes(&parser->raw[1], (size_t)len + 3U) != parser->raw[len + 4U]) {
		return -1;
	}
	parser->frame.len = len;
	parser->frame.type = parser->raw[2] >> 5;
	parser->frame.sub = parser->raw[2] & 0x1F;
	parser->frame.cmd = parser->raw[3];
	memcpy(parser->frame.data, &parser->raw[4], len);
	parser->n = 0;
	return MT_FEED_FRAME;
}

enum mt_feed mt_parser_feed(struct mt_parser *parser, uint8_t byte)
{
	int pushed = push(parser, byte);

	if (pushed >= 0) {
		return (enum mt_feed)pushed;
	}

	/*
	 * Bad frame: the real SOF may sit inside what was swallowed, so run the bytes after the
	 * failed SOF through the parser again; a failure while doing so restarts after the SOF
	 * it started at (strictly later each time). A frame found that way is returned, bytes
	 * of a frame still in flight behind it are dropped (the next SOF resyncs).
	 */
	uint8_t tmp[MT_MAX_WIRE];
	uint16_t raw_len = parser->n;
	uint16_t i = 1, sof = 0;

	memcpy(tmp, parser->raw, raw_len);
	parser->n = 0;
	parser->errors++;
	while (i < raw_len) {
		bool idle = parser->n == 0U;

		pushed = push(parser, tmp[i]);
		if (idle && parser->n == 1U) {
			sof = i;
		}
		if (pushed == MT_FEED_FRAME) {
			return MT_FEED_FRAME;
		}
		if (pushed < 0) {
			parser->n = 0;
			parser->errors++;
			i = sof + 1U;
			continue;
		}
		i++;
	}
	return MT_FEED_MORE;
}

size_t mt_encode(const struct mt_frame *frame, uint8_t *out)
{
	out[0] = MT_SOF;
	out[1] = frame->len;
	out[2] = (uint8_t)((frame->type << 5) | (frame->sub & 0x1F));
	out[3] = frame->cmd;
	memcpy(&out[4], frame->data, frame->len);
	out[4 + frame->len] = xor_bytes(&out[1], (size_t)frame->len + 3U);
	return (size_t)frame->len + 5U;
}
