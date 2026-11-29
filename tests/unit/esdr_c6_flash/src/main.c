/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The C6 ROM loader's protocol (lib/esdr/src/esdr_c6_rom.c): framing, payloads, replies.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <esp_sdr/esdr_c6_rom.h>

/* Feed a frame's bytes; the result of the last one. */
static int feed_all(struct esdr_c6_rx *rx, const uint8_t *in, size_t len)
{
	int ret = 0;

	for (size_t i = 0; i < len; i++) {
		ret = esdr_c6_rx_feed(rx, in[i]);
		if (ret != ESDR_C6_RX_MORE) {
			break;
		}
	}
	return ret;
}

ZTEST(esdr_c6_flash, test_frame_header_and_delimiters)
{
	uint8_t out[64];
	const uint8_t pl[] = {1, 2, 3};
	size_t n = esdr_c6_req_frame(out, sizeof(out), ESDR_C6_CMD_SPI_ATTACH, 0x11223344, pl,
				     sizeof(pl));
	const uint8_t want[] = {0xc0, 0x00, 0x0d, 0x03, 0x00, 0x44, 0x33, 0x22, 0x11, 1, 2, 3, 0xc0};

	zassert_equal(n, sizeof(want));
	zassert_mem_equal(out, want, sizeof(want));
}

ZTEST(esdr_c6_flash, test_frame_escapes_both_ways)
{
	uint8_t out[64];
	/* 0xc0 and 0xdb in the payload and in the checksum word. */
	const uint8_t pl[] = {0xc0, 0xdb, 0x55};
	size_t n = esdr_c6_req_frame(out, sizeof(out), ESDR_C6_CMD_FLASH_DATA, 0x000000c0, pl,
				     sizeof(pl));
	const uint8_t want[] = {0xc0, 0x00, 0x03, 0x03, 0x00, 0xdb, 0xdc, 0x00, 0x00, 0x00,
				0xdb, 0xdc, 0xdb, 0xdd, 0x55, 0xc0};
	uint8_t rbuf[32];
	struct esdr_c6_rx rx = {.buf = rbuf, .size = sizeof(rbuf)};

	zassert_equal(n, sizeof(want));
	zassert_mem_equal(out, want, sizeof(want));
	/* The receiver undoes it. */
	zassert_equal(feed_all(&rx, out, n), ESDR_C6_RX_FRAME);
	zassert_equal(rx.len, ESDR_C6_REQ_HDR + sizeof(pl));
	zassert_equal(rx.buf[ESDR_C6_REQ_HDR], 0xc0);
	zassert_equal(rx.buf[ESDR_C6_REQ_HDR + 1], 0xdb);
	zassert_equal(rx.buf[4], 0xc0);
}

ZTEST(esdr_c6_flash, test_frame_does_not_fit)
{
	uint8_t out[10];
	const uint8_t pl[4] = {0};

	zassert_equal(esdr_c6_req_frame(out, sizeof(out), ESDR_C6_CMD_SYNC, 0, pl, sizeof(pl)), 0);
}

ZTEST(esdr_c6_flash, test_rx_ignores_text_before_a_frame)
{
	uint8_t rbuf[32];
	struct esdr_c6_rx rx = {.buf = rbuf, .size = sizeof(rbuf)};
	/* The ROM's boot text, then a response with a short value. */
	const uint8_t in[] = {'w', 'a', 'i', 't', '\n', 0xc0, 0x01, 0x08, 0x04, 0x00, 0x07, 0x07,
			      0x12, 0x20, 0x00, 0x00, 0x00, 0x00, 0xc0};
	struct esdr_c6_resp resp;

	zassert_equal(feed_all(&rx, in, sizeof(in)), ESDR_C6_RX_FRAME);
	zassert_ok(esdr_c6_resp_parse(rbuf, rx.len, &resp));
	zassert_equal(resp.cmd, ESDR_C6_CMD_SYNC);
	zassert_equal(resp.value, 0x20120707U);
	zassert_equal(resp.len, 4U);
	zassert_ok(esdr_c6_resp_status(&resp, 0, NULL));
}

ZTEST(esdr_c6_flash, test_rx_errors_and_frame_after_frame)
{
	uint8_t rbuf[4];
	struct esdr_c6_rx rx = {.buf = rbuf, .size = sizeof(rbuf)};
	const uint8_t bad_escape[] = {0xc0, 0xdb, 0x01};
	const uint8_t too_long[] = {0xc0, 1, 2, 3, 4, 5};
	const uint8_t two[] = {0xc0, 1, 0xc0, 0xc0, 2, 3, 0xc0};

	zassert_equal(feed_all(&rx, bad_escape, sizeof(bad_escape)), -EPROTO);
	zassert_equal(feed_all(&rx, too_long, sizeof(too_long)), -EMSGSIZE);
	/* After an error the next delimiter starts a new frame. */
	zassert_equal(feed_all(&rx, &two[0], 3), ESDR_C6_RX_FRAME);
	zassert_equal(rx.len, 1U);
	zassert_equal(rbuf[0], 1);
	zassert_equal(feed_all(&rx, &two[3], 4), ESDR_C6_RX_FRAME);
	zassert_equal(rx.len, 2U);
	zassert_equal(rbuf[1], 3);
}

ZTEST(esdr_c6_flash, test_checksum)
{
	const uint8_t d[] = {0x01, 0x02, 0x04};

	zassert_equal(esdr_c6_checksum(NULL, 0), 0xefU);
	zassert_equal(esdr_c6_checksum(d, sizeof(d)), 0xefU ^ 0x07U);
}

ZTEST(esdr_c6_flash, test_flash_data_pads_and_checksums)
{
	static uint8_t out[ESDR_C6_FLASH_DATA_HDR + ESDR_C6_BLOCK];
	const uint8_t blk[] = {0xa5, 0x5a, 0x01};
	uint32_t chk = 0;
	size_t n = esdr_c6_pl_flash_data(out, blk, sizeof(blk), 7, &chk);

	zassert_equal(n, sizeof(out));
	/* The length word is the whole block, the sequence number follows. */
	zassert_equal(out[0], 0x00);
	zassert_equal(out[1], 0x04);
	zassert_equal(out[4], 7);
	zassert_equal(out[ESDR_C6_FLASH_DATA_HDR], 0xa5);
	zassert_equal(out[ESDR_C6_FLASH_DATA_HDR + 3], 0xff);
	zassert_equal(out[sizeof(out) - 1], 0xff);
	/* 0xef ^ a5 ^ 5a ^ 01, the 1021 bytes of 0xff cancel in pairs but one: ^ 0xff. */
	zassert_equal(chk, 0xefU ^ 0xa5U ^ 0x5aU ^ 0x01U ^ 0xffU);
	zassert_equal(esdr_c6_pl_flash_data(out, blk, ESDR_C6_BLOCK + 1U, 0, &chk), 0);
}

ZTEST(esdr_c6_flash, test_payloads)
{
	uint8_t pl[ESDR_C6_SYNC_LEN];

	zassert_equal(esdr_c6_pl_sync(pl), 36U);
	zassert_equal(pl[0], 0x07);
	zassert_equal(pl[3], 0x20);
	zassert_equal(pl[35], 0x55);

	zassert_equal(esdr_c6_pl_baud(pl, 2000000), 8U);
	zassert_equal(sys_get_le32(pl), 2000000U);
	zassert_equal(sys_get_le32(pl + 4), 0U);

	/* 270000 bytes: 264 blocks of 1 KiB, the last partial; 5 words with the encryption flag. */
	zassert_equal(esdr_c6_blocks(270000), 264U);
	zassert_equal(esdr_c6_blocks(1024), 1U);
	zassert_equal(esdr_c6_blocks(1025), 2U);
	zassert_equal(esdr_c6_pl_flash_begin(pl, 270000, 0), 20U);
	zassert_equal(sys_get_le32(pl), 270000U);
	zassert_equal(sys_get_le32(pl + 4), 264U);
	zassert_equal(sys_get_le32(pl + 8), 1024U);
	zassert_equal(sys_get_le32(pl + 12), 0U);
	zassert_equal(sys_get_le32(pl + 16), 0U);

	/* Builder only: the flasher does not send FLASH_END (1 runs the app, 0 reboots). */
	zassert_equal(esdr_c6_pl_flash_end(pl, false), 4U);
	zassert_equal(sys_get_le32(pl), 1U);
	(void)esdr_c6_pl_flash_end(pl, true);
	zassert_equal(sys_get_le32(pl), 0U);

	zassert_equal(esdr_c6_pl_md5(pl, 0, 270000), 16U);
	zassert_equal(sys_get_le32(pl + 4), 270000U);

	zassert_equal(esdr_c6_pl_spi_params(pl, 8U << 20), 24U);
	zassert_equal(sys_get_le32(pl + 4), 8U << 20);
	zassert_equal(sys_get_le32(pl + 8), 65536U);
	zassert_equal(sys_get_le32(pl + 20), 0xffffU);

	zassert_equal(esdr_c6_pl_spi_attach(pl), 8U);
	zassert_equal(sys_get_le32(pl), 0U);
}

ZTEST(esdr_c6_flash, test_response_status)
{
	/* Reply to FLASH_BEGIN: header, then status 0, error 0 and two reserved bytes. */
	const uint8_t ok[] = {0x01, 0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0, 0, 0, 0};
	/* The same failing: status 1, error 0x05 (invalid command). */
	const uint8_t fail[] = {0x01, 0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 1, 5, 0, 0};
	const uint8_t shortr[] = {0x01, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0};
	const uint8_t request[] = {0x00, 0x02, 0x00, 0x00, 0, 0, 0, 0};
	struct esdr_c6_resp r;
	uint8_t err = 0xff;

	zassert_ok(esdr_c6_resp_parse(ok, sizeof(ok), &r));
	zassert_equal(r.len, 4U);
	zassert_ok(esdr_c6_resp_status(&r, 0, &err));
	zassert_equal(err, 0);
	zassert_ok(esdr_c6_resp_parse(fail, sizeof(fail), &r));
	zassert_equal(esdr_c6_resp_status(&r, 0, &err), -EIO);
	zassert_equal(err, 5);
	zassert_ok(esdr_c6_resp_parse(shortr, sizeof(shortr), &r));
	zassert_equal(esdr_c6_resp_status(&r, 0, NULL), -EBADMSG);
	/* A request, or a stub of a frame, is no response. */
	zassert_equal(esdr_c6_resp_parse(request, sizeof(request), &r), -EBADMSG);
	zassert_equal(esdr_c6_resp_parse(ok, 7, &r), -EBADMSG);
}

ZTEST(esdr_c6_flash, test_md5_reply)
{
	/* SPI_FLASH_MD5 reply: 32 hex characters, then the status bytes. */
	uint8_t reply[ESDR_C6_REQ_HDR + 32 + 4] = {0x01, 0x13, 36, 0};
	const char *hex = "00112233445566778899aAbBcCdDeEfF";
	const uint8_t want[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
				  0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
	struct esdr_c6_resp r;
	uint8_t md5[16];

	memcpy(&reply[ESDR_C6_REQ_HDR], hex, 32);
	zassert_ok(esdr_c6_resp_parse(reply, sizeof(reply), &r));
	zassert_ok(esdr_c6_resp_status(&r, ESDR_C6_MD5_HEX, NULL));
	zassert_ok(esdr_c6_md5_parse(r.data, r.len, md5));
	zassert_mem_equal(md5, want, sizeof(want));

	/* The ROM failing the command: status after the data is nonzero. */
	reply[ESDR_C6_REQ_HDR + 32] = 1;
	reply[ESDR_C6_REQ_HDR + 33] = 0x07;
	zassert_ok(esdr_c6_resp_parse(reply, sizeof(reply), &r));
	zassert_equal(esdr_c6_resp_status(&r, ESDR_C6_MD5_HEX, NULL), -EIO);

	zassert_equal(esdr_c6_md5_parse((const uint8_t *)"00112233445566778899aabbccddeefg", 32, md5),
		      -EINVAL);
	zassert_equal(esdr_c6_md5_parse((const uint8_t *)"0011", 4, md5), -EINVAL);
}

ZTEST(esdr_c6_flash, test_image_check)
{
	uint8_t img[32] = {0xe9, 0x03, 0x02, 0x40};

	/* ESP32-C6: chip id 13 as a 16 bit word at byte 12. */
	img[12] = 13;
	zassert_ok(esdr_c6_image_check(img, sizeof(img)));
	img[12] = 9; /* ESP32-S3 */
	zassert_equal(esdr_c6_image_check(img, sizeof(img)), -EINVAL);
	img[12] = 13;
	img[13] = 1;
	zassert_equal(esdr_c6_image_check(img, sizeof(img)), -EINVAL);
	img[13] = 0;
	img[0] = 0x7f;
	zassert_equal(esdr_c6_image_check(img, sizeof(img)), -EINVAL);
	img[0] = 0xe9;
	zassert_ok(esdr_c6_image_check(img, 14));
	zassert_equal(esdr_c6_image_check(img, 13), -EINVAL);
}

ZTEST_SUITE(esdr_c6_flash, NULL, NULL, NULL, NULL, NULL);
