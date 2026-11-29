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
uint64_t vrt_sum_pie_bytes(const uint8_t *p, size_t len_bytes, size_t *done_bytes, bool *clip)
{
	uint32_t out[OUT_WORDS] __aligned(16);
	const int8_t *mm = (const int8_t *)&out[LANES];
	size_t blocks = len_bytes / 16U;
	uint64_t acc = 0U;
	bool hit = false;

	*done_bytes = blocks * 16U;
	while (blocks != 0U) {
		uint32_t n = MIN(blocks, (size_t)CHUNK_BLOCKS);

		vrt_sum_pie(p, n, out);
		for (unsigned int k = 0; k < LANES; k++) {
			acc += out[k];
		}
		for (unsigned int k = 0; k < 16U; k++) {
			/* max is 0x7f iff a byte was 0x7f, min is -128 iff a byte was 0x80 (both start at 0) */
			hit |= mm[k] == 0x7f || mm[16U + k] == -128;
		}
		p += (size_t)n * 16U;
		blocks -= n;
	}
	/* the bytes past the last full block, all of them */
	for (size_t k = *done_bytes; k < len_bytes; k++) {
		hit |= p[k - *done_bytes] == 0x7fU || p[k - *done_bytes] == 0x80U;
	}
	*clip = hit;
	return acc;
}

static bool ref_clip(const uint8_t *p, size_t len)
{
	for (size_t k = 0; k < len; k++) {
		if (p[k] == 0x7fU || p[k] == 0x80U) {
			return true;
		}
	}
	return false;
}

static bool check_one(const uint8_t *p, size_t len_bytes)
{
	size_t done;
	bool clip;
	uint64_t pie = vrt_sum_pie_bytes(p, len_bytes, &done, &clip);
	uint64_t want = nf_sum(p, len_bytes, 0U);
	uint64_t got = nf_sum(p + done, len_bytes - done, pie);

	return nf_fold(got) == nf_fold(want) && clip == ref_clip(p, len_bytes);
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
			size_t at = pos[j];
			bool clip;
			size_t done;

			if (at >= lens[i]) {
				continue;
			}
			chk_buf[at] = val;
			(void)vrt_sum_pie_bytes(chk_buf, lens[i], &done, &clip);
			chk_buf[at] = 0x00U;
			if (!clip) {
				return false;
			}
		}
	}
	return true;
}

static void check_run(void)
{
	static const size_t lens[] = {16, 32, 48, 1440, 1472, 1437, 1471, 15, 0};
	uint32_t x = 12345U;
	bool ok = true;

	/* patterns: 0xff, the LCG (clip cases there too), the LCG with 0x7f and 0x80 remapped (never clips),
	 * the neighbours 0x7e 0x81 0x00 0xff in turn */
	for (unsigned int pat = 0; pat < 4U && ok; pat++) {
		for (size_t k = 0; k < sizeof(chk_buf); k++) {
			uint8_t v;

			x = x * 1664525U + 1013904223U;
			v = (uint8_t)(x >> 24);
			switch (pat) {
			case 0:
				v = 0xffU;
				break;
			case 1:
				break;
			case 2:
				if (v == 0x7fU || v == 0x80U) {
					v ^= 0x03U; /* 0x7c, 0x83 */
				}
				break;
			default:
				v = (uint8_t)(k & 3U) == 0U ? 0x7eU : (k & 3U) == 1U ? 0x81U :
					(k & 3U) == 2U ? 0x00U : 0xffU;
				break;
			}
			chk_buf[k] = v;
		}
		for (unsigned int k = 0; k < ARRAY_SIZE(lens) && ok; k++) {
			ok = check_one(chk_buf, lens[k]);
		}
	}
	if (ok) {
		/* a lone 0x7f, then a lone 0x80, in a buffer of 0x00 */
		memset(chk_buf, 0, sizeof(chk_buf));
		ok = check_clip_pos(0x7fU) && check_clip_pos(0x80U);
	}
	if (ok) {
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
