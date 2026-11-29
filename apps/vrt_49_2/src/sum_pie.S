/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ESP32-S31 PIE (xespv2p2, CPU 1 only): the sum of a payload's 16 bit halves, for the UDP checksum (IPv6)
 * that the sender thread on CPU 1 puts on a frame. CPU 0 only copies the node into the cell. Assembled by
 * Espressif's assembler from the preprocessed file (apps/vrt_49_2/sources.cmake), the rest of the image
 * by Zephyr's. Measured on cb1 (S31, 40 MS/s), status ticks a frame to build: 145 with this pass (sum and clip),
 * 184 with the PIE sum plus the strided C clip check, 156 with no PIE (CPU 0 summing).
 *
 * The sum of the 16 bit halves of the words is congruent mod 0xffff to the sum of the words (2^16 = 1), which
 * is all the one's complement sum needs (nf_fold()). The same pass gives the over-range flag over every byte:
 * the signed byte max of all bytes is 0x7f iff one byte is 0x7f, the min is -128 (0x80) iff one is 0x80.
 * Per 16 byte block, six instructions. Not vzip: widening the raw load in registers needs a zeroed partner
 * register each block, 7 instructions, against the one extra load here:
 *
 *   vld.128.ip q2,a0,0   the raw bytes (increment 0)
 *   vldext.u16.ip        the same 8 halfwords to 8 words in q0, q1, address +16
 *   vadd.u32 x2          into q4, q5 (it saturates; the caller keeps 16384 blocks a call, 2^30 a lane at most)
 *   vmax.s8, vmin.s8     q6, q7 over the raw bytes
 *
 * q0..q2 loads (q3 free), q4/q5 the sum (8 lanes), q6/q7 max/min; the four are stored to out[16].
 * Whether the dependent accumulator chains stall the pipe: not measured.
 */

#include <esp_sdr/esp_sdr_place.h>

/* void vrt_sum_pie_enable(void): CSR 0x7f2 on for this core (per core, not saved by the context switch) */
	ESP_SDR_ASM_SECTION(PACED_CHUNK, vrt_sum_pie_enable)
	.align	2
	.global	vrt_sum_pie_enable
	.type	vrt_sum_pie_enable, @function
vrt_sum_pie_enable:
	li	a0, 1
	csrw	0x7f2, a0
	ret
	.size	vrt_sum_pie_enable, . - vrt_sum_pie_enable

/* void vrt_sum_pie(const uint8_t *src, uint32_t blocks16, uint32_t out[16])  a0, a1, a2
 * src and out 16 byte aligned; blocks16 may be 0 (sums 0, no clip) or odd. out: bytes 0..31 eight u32 sum lanes,
 * 32..47 the signed byte max over every byte, 48..63 the signed byte min (both start at 0).
 */
	.macro	PIE_BLOCK
	esp.vld.128.ip	q2, a0, 0
	esp.vldext.u16.ip	q0, q1, a0, 16
	esp.vadd.u32	q4, q4, q0
	esp.vadd.u32	q5, q5, q1
	esp.vmax.s8	q6, q6, q2
	esp.vmin.s8	q7, q7, q2
	.endm

	ESP_SDR_ASM_SECTION(PACED_CHUNK, vrt_sum_pie)
	.align	2
	.global	vrt_sum_pie
	.type	vrt_sum_pie, @function
vrt_sum_pie:
	esp.zero.q	q4
	esp.zero.q	q5
	esp.zero.q	q6
	esp.zero.q	q7
	andi	a3, a1, 1
	beqz	a3, 2f
	PIE_BLOCK
2:
	srli	a1, a1, 1
	beqz	a1, 4f
3:
	PIE_BLOCK
	PIE_BLOCK
	addi	a1, a1, -1
	bnez	a1, 3b
4:
	esp.vst.128.ip	q4, a2, 16
	esp.vst.128.ip	q5, a2, 16
	esp.vst.128.ip	q6, a2, 16
	esp.vst.128.ip	q7, a2, 16
	ret
	.size	vrt_sum_pie, . - vrt_sum_pie
