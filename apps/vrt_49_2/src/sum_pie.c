/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * C side of sum_pie.S: the sum of a payload's lanes, the self-check that decides whether the sender sums with
 * PIE, and the count of frames it did.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr_place.h>

#include "netframe.h"
#include "sum_pie.h"

LOG_MODULE_DECLARE(vrt, LOG_LEVEL_INF);

/* out[16]: 8 sum lanes, then 16 bytes of signed max, 16 of signed min (sum_pie.S) */
#define LANES 8U
#define OUT_WORDS 16U
/* blocks of 16 bytes a kernel call: a lane gets at most 16384 * 0xffff < 2^30, far from saturating */
#define CHUNK_BLOCKS 16384U
#define CHECK_BYTES 1472U

void vrt_sum_pie_enable(void);
void vrt_sum_pie(const uint8_t *src, uint32_t blocks16, uint32_t out[OUT_WORDS]);

atomic_t vrt_sum_pie_state = ATOMIC_INIT(VRT_SUM_PIE_UNTESTED);
static atomic_t frames;
static uint8_t chk_buf[CHECK_BYTES] __aligned(16) ESP_SDR_DATA_F(RXMODE, chk_buf, NOINIT);

const char *vrt_sum_pie_state_name(void)
{
	switch (atomic_get(&vrt_sum_pie_state)) {
	case VRT_SUM_PIE_OK:
		return "ok";
	case VRT_SUM_PIE_BAD:
		return "failed";
	default:
		return "untested";
	}
}

uint32_t vrt_sum_pie_frames(void)
{
	return (uint32_t)atomic_get(&frames);
}

void vrt_sum_pie_count(void)
{
	atomic_inc(&frames);
}

ESP_SDR_CODE(PACED_CHUNK, vrt_sum_pie_bytes)
uint64_t vrt_sum_pie_bytes(const uint8_t *bytes, size_t len_bytes, size_t *done_bytes, bool *clip)
{
	uint32_t out[OUT_WORDS] __aligned(16);
	const int8_t *messages = (const int8_t *)&out[LANES];
	size_t blocks = len_bytes / 16U;
	uint64_t acc = 0U;
	bool hit = false;

	*done_bytes = blocks * 16U;
	while (blocks != 0U) {
		uint32_t count = MIN(blocks, (size_t)CHUNK_BLOCKS);

		vrt_sum_pie(bytes, count, out);
		for (unsigned int k = 0; k < LANES; k++) {
			acc += out[k];
		}
		for (unsigned int k = 0; k < 16U; k++) {
			/* max is 0x7f iff a byte was 0x7f, min is -128 iff a byte was 0x80 (both start at 0) */
			hit |= messages[k] == 0x7f || messages[16U + k] == -128;
		}
		bytes += (size_t)count * 16U;
		blocks -= count;
	}
	/* the bytes past the last full block, all of them */
	for (size_t k = *done_bytes; k < len_bytes; k++) {
		hit |= bytes[k - *done_bytes] == 0x7fU || bytes[k - *done_bytes] == 0x80U;
	}
	*clip = hit;
	return acc;
}

static bool ref_clip(const uint8_t *bytes, size_t len)
{
	for (size_t k = 0; k < len; k++) {
		if (bytes[k] == 0x7fU || bytes[k] == 0x80U) {
			return true;
		}
	}
	return false;
}

static bool check_one(const uint8_t *bytes, size_t len_bytes)
{
	size_t done;
	bool clip;
	uint64_t pie = vrt_sum_pie_bytes(bytes, len_bytes, &done, &clip);
	uint64_t want = nf_sum(bytes, len_bytes, 0U);
	uint64_t got = nf_sum(bytes + done, len_bytes - done, pie);

	return nf_fold(got) == nf_fold(want) && clip == ref_clip(bytes, len_bytes);
}

/* A buffer with no 0x7f and no 0x80, one byte of `val` at each position tried: the flag must be set */
static bool check_clip_pos(uint8_t val)
{
	/* every offset of the first block, the first and last of 1 and of 3 (odd) blocks, the tail, the end */
	static const size_t pos[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 31, 32, 47,
				     48, 1423, 1424, 1439, 1440, 1456, 1471};
	static const size_t lens[] = {16, 48, 1440, 1471, 1472};

	for (unsigned int i = 0; i < ARRAY_SIZE(lens); i++) {
		for (unsigned int j = 0; j < ARRAY_SIZE(pos); j++) {
			size_t position = pos[j];
			bool clip;
			size_t done;

			if (position >= lens[i]) {
				continue;
			}
			chk_buf[position] = val;
			(void)vrt_sum_pie_bytes(chk_buf, lens[i], &done, &clip);
			chk_buf[position] = 0x00U;
			if (!clip) {
				return false;
			}
		}
	}
	return true;
}

/* Fill chk_buf with pattern `pattern` of the self-check; `lcg` is the generator state, carried over. */
static uint32_t fill_pattern(unsigned int pattern, uint32_t lcg)
{
	for (size_t k = 0; k < sizeof(chk_buf); k++) {
		uint8_t value;

		lcg = lcg * 1664525U + 1013904223U;
		value = (uint8_t)(lcg >> 24);
		switch (pattern) {
		case 0:
			value = 0xffU;
			break;
		case 1:
			break;
		case 2:
			if (value == 0x7fU || value == 0x80U) {
				value ^= 0x03U; /* 0x7c, 0x83 */
			}
			break;
		default:
			value = (uint8_t)(k & 3U) == 0U ? 0x7eU : (k & 3U) == 1U ? 0x81U :
				(k & 3U) == 2U ? 0x00U : 0xffU;
			break;
		}
		chk_buf[k] = value;
	}
	return lcg;
}

static void check_run(void)
{
	static const size_t lens[] = {16, 32, 48, 1440, 1472, 1437, 1471, 15, 0};
	uint32_t lcg = 12345U;
	bool accepted = true;

	/* patterns: 0xff, the LCG (clip cases there too), the LCG with 0x7f and 0x80 remapped (never clips),
	 * the neighbours 0x7e 0x81 0x00 0xff in turn */
	for (unsigned int pattern = 0; pattern < 4U && accepted; pattern++) {
		lcg = fill_pattern(pattern, lcg);
		for (unsigned int k = 0; k < ARRAY_SIZE(lens) && accepted; k++) {
			accepted = check_one(chk_buf, lens[k]);
		}
	}
	if (accepted) {
		/* a lone 0x7f, then a lone 0x80, in a buffer of 0x00 */
		memset(chk_buf, 0, sizeof(chk_buf));
		accepted = check_clip_pos(0x7fU) && check_clip_pos(0x80U);
	}
	if (accepted) {
		atomic_set(&vrt_sum_pie_state, VRT_SUM_PIE_OK);
		LOG_INF("UDP checksum: payload sum with PIE in the sender (self-check passed)");
	} else {
		atomic_set(&vrt_sum_pie_state, VRT_SUM_PIE_BAD);
		LOG_ERR("UDP checksum: PIE self-check FAILED, CPU 0 sums the payload");
	}
}

void vrt_sum_pie_start(void)
{
	/* PIE is an illegal instruction on CPU 0; whether the CSR write is legal there is not known: touch nothing */
	if (arch_curr_cpu()->id != 1) {
		atomic_set(&vrt_sum_pie_state, VRT_SUM_PIE_BAD);
		LOG_ERR("UDP checksum: the sender is not on CPU 1, no PIE");
		return;
	}
	if (atomic_get(&vrt_sum_pie_state) == VRT_SUM_PIE_BAD) {
		return; /* failed self-check or no pin (vrt_sum_pie_refuse): PIE stays unused */
	}
	vrt_sum_pie_enable();
	if (atomic_get(&vrt_sum_pie_state) == VRT_SUM_PIE_UNTESTED) {
		check_run();
	}
}
