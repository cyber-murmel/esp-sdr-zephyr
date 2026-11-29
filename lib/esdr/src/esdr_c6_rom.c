/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The ESP32-C6 ROM loader's protocol without the hardware (esdr_c6_rom.h). The framing, payloads
 * and checksum are esptool's loader.py for a ROM that is not the ESP32's: FLASH_BEGIN with the
 * extra encryption word, status bytes after the reply's data.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>

#include <esp_sdr/esdr_c6_rom.h>

#define SLIP_END 0xc0U
#define SLIP_ESC 0xdbU
#define SLIP_ESC_END 0xdcU
#define SLIP_ESC_ESC 0xddU

#define IMAGE_MAGIC 0xe9U
#define IMAGE_CHIP_ID_OFFSET 12U
#define IMAGE_CHIP_ID_ESP32C6 13U

struct sink {
	uint8_t *out;
	size_t size;
	size_t len;
	bool full;
};

static void put(struct sink *s, uint8_t b)
{
	if (s->len >= s->size) {
		s->full = true;
		return;
	}
	s->out[s->len++] = b;
}

static void put_escaped(struct sink *s, uint8_t b)
{
	if (b == SLIP_END) {
		put(s, SLIP_ESC);
		put(s, SLIP_ESC_END);
	} else if (b == SLIP_ESC) {
		put(s, SLIP_ESC);
		put(s, SLIP_ESC_ESC);
	} else {
		put(s, b);
	}
}

size_t esdr_c6_req_frame(uint8_t *out, size_t out_size, uint8_t cmd, uint32_t chk,
			 const uint8_t *data, size_t len)
{
	struct sink s = {.out = out, .size = out_size};
	uint8_t hdr[ESDR_C6_REQ_HDR];

	if (len > UINT16_MAX) {
		return 0;
	}
	hdr[0] = 0x00;
	hdr[1] = cmd;
	sys_put_le16((uint16_t)len, &hdr[2]);
	sys_put_le32(chk, &hdr[4]);

	put(&s, SLIP_END);
	for (size_t i = 0; i < sizeof(hdr); i++) {
		put_escaped(&s, hdr[i]);
	}
	for (size_t i = 0; i < len; i++) {
		put_escaped(&s, data[i]);
	}
	put(&s, SLIP_END);
	return s.full ? 0 : s.len;
}

uint32_t esdr_c6_checksum(const uint8_t *data, size_t len)
{
	uint32_t state = ESDR_C6_CHECKSUM_SEED;

	for (size_t i = 0; i < len; i++) {
		state ^= data[i];
	}
	return state;
}

size_t esdr_c6_pl_sync(uint8_t out[ESDR_C6_SYNC_LEN])
{
	static const uint8_t head[4] = {0x07, 0x07, 0x12, 0x20};

	memcpy(out, head, sizeof(head));
	memset(out + sizeof(head), 0x55, ESDR_C6_SYNC_LEN - sizeof(head));
	return ESDR_C6_SYNC_LEN;
}

size_t esdr_c6_pl_baud(uint8_t out[8], uint32_t baud)
{
	sys_put_le32(baud, &out[0]);
	/* The old baud rate, which only the stub reads. */
	sys_put_le32(0, &out[4]);
	return 8;
}

size_t esdr_c6_pl_spi_attach(uint8_t out[8])
{
	/* The default pins, and the "is legacy" word of the ROM. */
	memset(out, 0, 8);
	return 8;
}

size_t esdr_c6_pl_spi_params(uint8_t out[ESDR_C6_SPI_PARAMS_LEN], uint32_t flash_size)
{
	sys_put_le32(0, &out[0]);          /* id */
	sys_put_le32(flash_size, &out[4]); /* total size */
	sys_put_le32(64U * 1024U, &out[8]);
	sys_put_le32(4U * 1024U, &out[12]);
	sys_put_le32(256U, &out[16]);
	sys_put_le32(0xffffU, &out[20]); /* status mask */
	return ESDR_C6_SPI_PARAMS_LEN;
}

size_t esdr_c6_pl_md5(uint8_t out[16], uint32_t offset, uint32_t size)
{
	sys_put_le32(offset, &out[0]);
	sys_put_le32(size, &out[4]);
	sys_put_le32(0, &out[8]);
	sys_put_le32(0, &out[12]);
	return 16;
}

uint32_t esdr_c6_blocks(uint32_t size)
{
	return (size + ESDR_C6_BLOCK - 1U) / ESDR_C6_BLOCK;
}

size_t esdr_c6_pl_flash_begin(uint8_t out[ESDR_C6_FLASH_BEGIN_LEN], uint32_t size, uint32_t offset)
{
	/* The ROM erases erase_size, which for the C6 is the image's size. */
	sys_put_le32(size, &out[0]);
	sys_put_le32(esdr_c6_blocks(size), &out[4]);
	sys_put_le32(ESDR_C6_BLOCK, &out[8]);
	sys_put_le32(offset, &out[12]);
	/* Not encrypted: the word the ESP32's ROM does not take. */
	sys_put_le32(0, &out[16]);
	return ESDR_C6_FLASH_BEGIN_LEN;
}

size_t esdr_c6_pl_flash_end(uint8_t out[4], bool reboot)
{
	/* The ROM loader takes 0 to reboot and 1 to run the app (esptool: int(not reboot)); the
	 * flasher never sends it, the image is verified by MD5 in the loader instead. */
	sys_put_le32(reboot ? 0U : 1U, &out[0]);
	return 4;
}

size_t esdr_c6_pl_flash_data(uint8_t *out, const uint8_t *block, size_t len, uint32_t seq,
			     uint32_t *chk)
{
	if (len > ESDR_C6_BLOCK) {
		return 0;
	}
	/* The ROM takes whole blocks; the padding counts in the length and the checksum. */
	sys_put_le32(ESDR_C6_BLOCK, &out[0]);
	sys_put_le32(seq, &out[4]);
	sys_put_le32(0, &out[8]);
	sys_put_le32(0, &out[12]);
	memcpy(out + ESDR_C6_FLASH_DATA_HDR, block, len);
	memset(out + ESDR_C6_FLASH_DATA_HDR + len, 0xff, ESDR_C6_BLOCK - len);
	*chk = esdr_c6_checksum(out + ESDR_C6_FLASH_DATA_HDR, ESDR_C6_BLOCK);
	return ESDR_C6_FLASH_DATA_HDR + ESDR_C6_BLOCK;
}

int esdr_c6_rx_feed(struct esdr_c6_rx *rx, uint8_t byte)
{
	if (!rx->in_frame) {
		if (byte == SLIP_END) {
			rx->in_frame = true;
			rx->esc = false;
			rx->len = 0;
		}
		return ESDR_C6_RX_MORE;
	}
	if (rx->esc) {
		rx->esc = false;
		if (byte == SLIP_ESC_END) {
			byte = SLIP_END;
		} else if (byte == SLIP_ESC_ESC) {
			byte = SLIP_ESC;
		} else {
			rx->in_frame = false;
			return -EPROTO;
		}
	} else if (byte == SLIP_ESC) {
		rx->esc = true;
		return ESDR_C6_RX_MORE;
	} else if (byte == SLIP_END) {
		if (rx->len == 0) {
			/* Back-to-back delimiters: the next frame's start. */
			return ESDR_C6_RX_MORE;
		}
		rx->in_frame = false;
		return ESDR_C6_RX_FRAME;
	}
	if (rx->len >= rx->size) {
		rx->in_frame = false;
		return -EMSGSIZE;
	}
	rx->buf[rx->len++] = byte;
	return ESDR_C6_RX_MORE;
}

int esdr_c6_resp_parse(const uint8_t *frame, size_t len, struct esdr_c6_resp *resp)
{
	if (len < ESDR_C6_REQ_HDR || frame[0] != 0x01) {
		return -EBADMSG;
	}
	resp->cmd = frame[1];
	resp->value = sys_get_le32(&frame[4]);
	resp->data = frame + ESDR_C6_REQ_HDR;
	resp->len = len - ESDR_C6_REQ_HDR;
	return 0;
}

int esdr_c6_resp_status(const struct esdr_c6_resp *resp, size_t data_len, uint8_t *err)
{
	if (err != NULL) {
		*err = 0;
	}
	if (resp->len < data_len + 2U) {
		/* Esptool: a short reply still tells a failure by its first byte. */
		if (resp->len >= 2U && resp->data[0] != 0) {
			if (err != NULL) {
				*err = resp->data[1];
			}
			return -EIO;
		}
		return -EBADMSG;
	}
	if (resp->data[data_len] != 0) {
		if (err != NULL) {
			*err = resp->data[data_len + 1U];
		}
		return -EIO;
	}
	return 0;
}

static int hex_val(uint8_t c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

int esdr_c6_md5_parse(const uint8_t *hex, size_t len, uint8_t md5[16])
{
	if (len < ESDR_C6_MD5_HEX) {
		return -EINVAL;
	}
	for (size_t i = 0; i < 16U; i++) {
		int hi = hex_val(hex[2U * i]);
		int lo = hex_val(hex[2U * i + 1U]);

		if (hi < 0 || lo < 0) {
			return -EINVAL;
		}
		md5[i] = (uint8_t)((hi << 4) | lo);
	}
	return 0;
}

int esdr_c6_image_check(const uint8_t *img, size_t len)
{
	if (len < IMAGE_CHIP_ID_OFFSET + 2U || img[0] != IMAGE_MAGIC) {
		return -EINVAL;
	}
	if (sys_get_le16(&img[IMAGE_CHIP_ID_OFFSET]) != IMAGE_CHIP_ID_ESP32C6) {
		return -EINVAL;
	}
	return 0;
}
