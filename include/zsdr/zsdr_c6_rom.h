/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The ESP32-C6 ROM loader's serial protocol (esptool's: SLIP frames, 8 byte request and response
 * headers), the part that needs no hardware: framing, request payloads, response parsing, the
 * image check. zsdr_c6_flash.c drives it over the P4's UART; tests/unit/zsdr_c6_flash covers it.
 */

#ifndef ZSDR_C6_ROM_H_
#define ZSDR_C6_ROM_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The ROM's commands. */
#define ZSDR_C6_CMD_FLASH_BEGIN 0x02U
#define ZSDR_C6_CMD_FLASH_DATA 0x03U
#define ZSDR_C6_CMD_FLASH_END 0x04U
#define ZSDR_C6_CMD_SYNC 0x08U
#define ZSDR_C6_CMD_SPI_SET_PARAMS 0x0bU
#define ZSDR_C6_CMD_SPI_ATTACH 0x0dU
#define ZSDR_C6_CMD_CHANGE_BAUDRATE 0x0fU
#define ZSDR_C6_CMD_SPI_FLASH_MD5 0x13U

/* The ROM writes flash in blocks of this size; the last one is padded with 0xff. */
#define ZSDR_C6_BLOCK 0x400U
/* The checksum of FLASH_DATA starts from this. */
#define ZSDR_C6_CHECKSUM_SEED 0xefU
/* The ROM answers SPI_FLASH_MD5 with 32 hex characters. */
#define ZSDR_C6_MD5_HEX 32U

#define ZSDR_C6_REQ_HDR 8U
#define ZSDR_C6_SYNC_LEN 36U
#define ZSDR_C6_FLASH_BEGIN_LEN 20U
#define ZSDR_C6_FLASH_DATA_HDR 16U
#define ZSDR_C6_SPI_PARAMS_LEN 24U

/* The most a SLIP frame of a payload of n bytes takes: every byte escaped, two delimiters. */
#define ZSDR_C6_FRAME_MAX(n) (2U * (ZSDR_C6_REQ_HDR + (n)) + 2U)

/* SLIP frame (delimiters, escapes) of a request: header and payload. Bytes in out, or 0 when out_size is
 * too small. chk is the header's checksum word (FLASH_DATA only, else 0). */
size_t zsdr_c6_req_frame(uint8_t *out, size_t out_size, uint8_t cmd, uint32_t chk,
			 const uint8_t *data, size_t len);

/* esptool's checksum of a FLASH_DATA block: XOR of the bytes, from the seed. */
uint32_t zsdr_c6_checksum(const uint8_t *data, size_t len);

/* Payloads. Each returns the bytes written to out (which holds the documented length). */
size_t zsdr_c6_pl_sync(uint8_t out[ZSDR_C6_SYNC_LEN]);
size_t zsdr_c6_pl_baud(uint8_t out[8], uint32_t baud);
size_t zsdr_c6_pl_spi_attach(uint8_t out[8]);
size_t zsdr_c6_pl_spi_params(uint8_t out[ZSDR_C6_SPI_PARAMS_LEN], uint32_t flash_size);
size_t zsdr_c6_pl_md5(uint8_t out[16], uint32_t offset, uint32_t size);
size_t zsdr_c6_pl_flash_begin(uint8_t out[ZSDR_C6_FLASH_BEGIN_LEN], uint32_t size, uint32_t offset);
size_t zsdr_c6_pl_flash_end(uint8_t out[4], bool reboot);
/* FLASH_DATA payload: header, then block (ZSDR_C6_BLOCK bytes, or len of them padded with 0xff).
 * out holds ZSDR_C6_FLASH_DATA_HDR + ZSDR_C6_BLOCK. chk gets the checksum for the request header. */
size_t zsdr_c6_pl_flash_data(uint8_t *out, const uint8_t *block, size_t len, uint32_t seq,
			     uint32_t *chk);
/* Blocks of an image of size bytes. */
uint32_t zsdr_c6_blocks(uint32_t size);

/* A SLIP frame being received. */
struct zsdr_c6_rx {
	uint8_t *buf;
	size_t size;
	size_t len;
	bool in_frame;
	bool esc;
};

#define ZSDR_C6_RX_MORE 0
#define ZSDR_C6_RX_FRAME 1

/* One received byte. ZSDR_C6_RX_FRAME: buf holds a frame of len bytes, and the next byte starts a
 * new one. Outside a frame bytes are ignored (the ROM's boot text). Negative: -EPROTO a bad
 * escape, -EMSGSIZE a frame over size; the frame is dropped. */
int zsdr_c6_rx_feed(struct zsdr_c6_rx *rx_state, uint8_t byte);

struct zsdr_c6_resp {
	uint8_t cmd;
	uint32_t value;
	const uint8_t *data; /* after the header: the reply's data, then the status bytes */
	size_t len;
};

/* A frame as a response: -EBADMSG if it is not one. */
int zsdr_c6_resp_parse(const uint8_t *frame, size_t len, struct zsdr_c6_resp *resp);

/* The status bytes after data_len bytes of reply data: 0 for success, -EIO if the ROM reports a
 * failure (its reason in *err when given), -EBADMSG for a reply too short to hold them. */
int zsdr_c6_resp_status(const struct zsdr_c6_resp *resp, size_t data_len, uint8_t *err);

/* 32 hex characters (either case) to 16 bytes: -EINVAL otherwise. */
int zsdr_c6_md5_parse(const uint8_t *hex, size_t len, uint8_t md5[16]);

/* The image's header: 0xe9 and chip id 13 (ESP32-C6) at byte 12. -EINVAL otherwise. */
int zsdr_c6_image_check(const uint8_t *img, size_t len);

#endif /* ZSDR_C6_ROM_H_ */
