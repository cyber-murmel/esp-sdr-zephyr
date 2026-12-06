/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ESP32-S3 vector (PIE) ramp for the transmit interpolator: four DAC words per
 * step. Lanes hold I in Q10 and Q in Q20, so one arithmetic shift right by 10
 * puts I's integer part in bits 9:0 and Q's in bits 19:10; two masks and an or
 * give the DAC word. Uses q0-q7 and SAR; the caller enables the coprocessor.
 *
 * void esp_sdr_pie_ramp(uint32_t *dst, uint32_t groups, const int32_t *vec)
 *   dst    16-byte aligned, groups * 4 words written
 *   vec    16-byte aligned: I lanes, Q lanes, I step, Q step, I mask, Q mask
 *          (4 words each)
 *
 * void esp_sdr_pie_interp8(uint32_t *dst, uint32_t *raw, uint32_t nseg, const int16_t *tab,
 *                          int16_t *abuf, int16_t *bbuf)
 *   Linear interpolation by 8 of nseg whole segments, bit for bit the scalar ramp (to_fx,
 *   dac_word in esp_sdr_tx_dac.c). With a = int16 >> 6, b the next input sample's, the 10 bit
 *   output j = 0..7 is ((8a + 4 + j (b - a)) >> 3) & 0x3ff, I and Q alike; every
 *   intermediate fits int16. dst 16-byte aligned, 8 nseg words written.
 *   raw    16-byte aligned, nseg + 1 input words (I << 16 | Q) rounded up to a multiple of 4
 *          readable; clobbered (halves swapped, so lane 0 is I and lane 1 is Q)
 *   abuf, bbuf  16-byte aligned scratch of the same size: a, and 8a + 4 per word
 *   tab    16-byte aligned, eight vectors: 1, 512, 4 in every int16 lane; 0xffff in
 *          every word; 64 j for j = 0..3 and for j = 4..7 (per word, both
 *          lanes); lane weights 512 (I), 8 (Q); 0xfffff in every
 *          word
 *   Per segment: s = 8a + 4 + j d (d = b - a, ee.vmul.s16 by 64 j at SAR 6); then
 *   (s * weight) >> 6 puts s >> 3 in lane bits 9:0 for Q and, as 8 s, in lane bits 15:6 for I;
 *   one ee.vsr.32 by 6 and a 20 bit mask give I in bits 9:0 and Q in bits 19:10. Uses
 *   q0-q7 and SAR, the caller enables the coprocessor.
 */

#include <esp_sdr/esp_sdr_place.h>

	/* IRAM: the transmit hot path must not wait for the flash cache. */
	ESP_SDR_ASM_SECTION(PACED_SAMPLE, esp_sdr_pie)
	.align	4
	.global	esp_sdr_pie_ramp
	.type	esp_sdr_pie_ramp, @function
esp_sdr_pie_ramp:
	entry	a1, 32
	ee.vld.128.ip	q0, a4, 16	/* I lanes */
	ee.vld.128.ip	q1, a4, 16	/* Q lanes */
	ee.vld.128.ip	q2, a4, 16	/* I step, four samples */
	ee.vld.128.ip	q3, a4, 16	/* Q step */
	ee.vld.128.ip	q4, a4, 16	/* 0x3ff */
	ee.vld.128.ip	q5, a4, 16	/* 0xffc00 */
	movi.n	a8, 10
	wsr.sar	a8
	loopnez	a3, .Lramp_end
	ee.vsr.32	q6, q0
	ee.vsr.32	q7, q1
	ee.andq	q6, q6, q4
	ee.andq	q7, q7, q5
	ee.orq	q6, q6, q7
	ee.vst.128.ip	q6, a2, 16
	ee.vadds.s32	q0, q0, q2
	ee.vadds.s32	q1, q1, q3
.Lramp_end:
	retw.n
	.size	esp_sdr_pie_ramp, . - esp_sdr_pie_ramp

	.align	4
	.global	esp_sdr_pie_interp8
	.type	esp_sdr_pie_interp8, @function
esp_sdr_pie_interp8:
	entry	a1, 32
	addi	a8, a4, 4
	srli	a8, a8, 2		/* vectors of the nseg + 1 words */
	/* Swap the halves of every word: SAR 16, (w << 16) | (w >> 16 masked). */
	addi	a13, a5, 48
	ee.vld.128.ip	q3, a13, 0	/* 0xffff */
	movi.n	a9, 16
	wsr.sar	a9
	mov	a10, a3
	mov	a11, a3
	loopnez	a8, .Lsw_end
	ee.vld.128.ip	q0, a10, 16
	ee.vsr.32	q1, q0
	ee.vsl.32	q2, q0
	ee.andq	q1, q1, q3
	ee.orq	q1, q1, q2
	ee.vst.128.ip	q1, a11, 16
.Lsw_end:
	/* a = h >> 6 and 8a + 4 for every word, two lanes each. */
	ee.vld.128.ip	q3, a5, 16	/* 1 */
	ee.vld.128.ip	q4, a5, 16	/* 512 */
	ee.vld.128.ip	q5, a5, 0	/* 4 */
	movi.n	a9, 6
	wsr.sar	a9
	mov	a10, a3
	mov	a11, a6
	mov	a12, a7
	loopnez	a8, .Lab_end
	ee.vld.128.ip	q0, a10, 16
	ee.vmul.s16	q1, q0, q3
	ee.vmul.s16	q2, q1, q4
	ee.vadds.s16	q2, q2, q5
	ee.vst.128.ip	q1, a11, 16
	ee.vst.128.ip	q2, a12, 16
.Lab_end:
	addi	a13, a5, 32		/* a5 is tab + 32 after the loads above */
	ee.vld.128.ip	q0, a13, 16	/* 64 j, j = 0..3 */
	ee.vld.128.ip	q1, a13, 16	/* 64 j, j = 4..7 */
	ee.vld.128.ip	q2, a13, 16	/* lane weights */
	ee.vld.128.ip	q3, a13, 0	/* 0xfffff */
	loopnez	a4, .Lseg_end
	ee.vldbc.32.ip	q4, a7, 4	/* 8a + 4 */
	ee.vldbc.32.ip	q5, a6, 4	/* a */
	ee.vldbc.32.ip	q6, a6, 0	/* b */
	ee.vsubs.s16	q6, q6, q5	/* d */
	ee.vmul.s16	q5, q6, q0
	ee.vmul.s16	q7, q6, q1
	ee.vadds.s16	q5, q5, q4
	ee.vadds.s16	q7, q7, q4
	ee.vmul.s16	q5, q5, q2
	ee.vmul.s16	q7, q7, q2
	ee.vsr.32	q5, q5
	ee.vsr.32	q7, q7
	ee.andq	q5, q5, q3
	ee.andq	q7, q7, q3
	ee.vst.128.ip	q5, a2, 16
	ee.vst.128.ip	q7, a2, 16
.Lseg_end:
	retw.n
	.size	esp_sdr_pie_interp8, . - esp_sdr_pie_interp8
