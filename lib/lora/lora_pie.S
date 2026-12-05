/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Vector kernels (ESP32-S3 PIE) of the soft LoRa receiver. Planar int16 data (I and Q apart), the
 * accumulator is ACCX, 40 bits: no product sum overflows. The sums are rounded (the ACCX shifted
 * by 14, plus 1, shifted by 1); the elementwise products of the dechirp and the front end are
 * floored (ee.vmul.s16). lora_pie_model.c has every kernel in C, bit for bit. The callers have the vector unit enabled
 * and interrupts off (lora_pie_begin()); no vector register lives across a call.
 *
 * void lora_pie_rs(const int16_t *xi, const int16_t *xq, const int16_t *h, uint32_t nvec,
 *                  int16_t *oi, int16_t *oq);
 *   One output of the input resampler: oi = sat16((sum h[n] xi[n] + 16384) >> 15), oq likewise, over
 *   8 nvec taps. xi, xq: any alignment (the same for both), reads up to one vector past the taps.
 *   h: 16 byte aligned, zero past the taps.
 *
 * void lora_pie_rs_g(struct lora_pie_rsg *job): resampler outputs in a row, see below.
 *
 * uint64_t lora_pie_pkscan(const int16_t *x, uint32_t n);
 *   The strongest of n complex bins (interleaved int16, any alignment to 2 bytes, n >= 1): the low
 *   word of the result is its power re^2 + im^2 (capped at 2^31 - 1), the high word its index; the
 *   first of equal powers wins. A scalar loop without branches (conditional moves).
 *
 * void lora_pie_wdot(const int16_t *xi, const int16_t *xq, const int16_t *row, uint32_t n,
 *                    int16_t *zi, int16_t *zq);
 *   The interpolator over a window: zi[k] = sat16((sum_{i<9} h[i] xi[k + i] + 16384) >> 15), zq likewise,
 *   for k < n (a multiple of 8). row: 16 byte aligned, 40 int16: 8 zeros, h[0..8] (the taps
 *   past the filter's zeros), zeros. zi, zq 16 byte aligned. xi, xq any alignment (the same),
 *   read up to 16 samples past the n + 8. Two data vectors a class: 9 taps and the 7 of the
 *   alignment make 16.
 *   The outputs are done in 8 classes (k mod 8), so that the data vectors are aligned loads and
 *   the taps shifted by the class' alignment (funnel loads of the row, once a class).
 *
 * void lora_pie_dechirp(const int16_t *zi, const int16_t *zq, const int16_t *cc, const int16_t *cs,
 *                       int16_t *out, uint32_t n_up);
 *   out (interleaved re, im) = z * (cc - j cs) if up, else z * (cc + j cs), Q15, all 16 byte
 *   aligned. n_up = n | up << 31, n a multiple of 8 (six arguments are all the registers take).
 */

#include <esp_sdr/esp_sdr_place.h>
	ESP_SDR_ASM_SECTION(PACED_SAMPLE, lora_pie)
	.align	4
	.global	lora_pie_rs
	.type	lora_pie_rs, @function
lora_pie_rs:
	entry	a1, 32
	movi	a8, 14
	/* I */
	ee.zero.accx
	mov	a9, a2
	mov	a10, a4
	ee.ld.128.usar.ip	q0, a9, 16
	loopnez	a5, .Lrs_i
	ee.ld.128.usar.ip	q1, a9, 16
	ee.vld.128.ip	q2, a10, 16
	ee.src.q.qup	q3, q0, q1
	ee.vmulas.s16.accx	q3, q2
.Lrs_i:
	ee.srs.accx	a11, a8, 0
	addi	a11, a11, 1
	srai	a11, a11, 1
	clamps	a11, a11, 15
	s16i	a11, a6, 0
	/* Q */
	ee.zero.accx
	mov	a9, a3
	mov	a10, a4
	ee.ld.128.usar.ip	q0, a9, 16
	loopnez	a5, .Lrs_q
	ee.ld.128.usar.ip	q1, a9, 16
	ee.vld.128.ip	q2, a10, 16
	ee.src.q.qup	q3, q0, q1
	ee.vmulas.s16.accx	q3, q2
.Lrs_q:
	ee.srs.accx	a11, a8, 0
	addi	a11, a11, 1
	srai	a11, a11, 1
	clamps	a11, a11, 15
	s16i	a11, a7, 0
	retw.n
	.size	lora_pie_rs, . - lora_pie_rs

/*
 * void lora_pie_rs_g(struct lora_pie_rsg *job);  (struct in lora_dsp.h)
 *   The resampler's outputs in a row, the positions worked out here. A position is one word: the
 *   input index mod 1024 in bits 22 to 31, the fraction in bits 0 to 21; output k is at pos, its
 *   tap phase is the top 8 bits of the fraction, plus 1, halved (0 to 128), the history index is
 *   the index mod 512. Then pos += step. It stops after nmax outputs or when
 *   (int32)(pos - pmax) > 0 (the callers keep the span of a call below 512 samples). Taps 8 nvec,
 *   as lora_pie_rs. The data vectors come through the fused load and funnel shift
 *   (ee.vmulas.accx.ld.ip.qup): one vector instruction and one tap load a vector of taps. nvec
 *   2, 3 and 4 keep the taps in registers for both planes and loop without a counter register.
 *   job: 0 pos (out), 4 step, 8 pmax, 12 nmax, 16 hbi, 20 hbq, 24 taps, 28 nvec, 32 oi, 36 oq,
 *   40 n (out).
 *   The tap table is read up to 16 bytes past its last row (the last vector load of a phase), so
 *   the table must be padded by 16 bytes (lora_phy_mem_regions() does).
 */
	.macro	RSG_END
	s32i	a3, a2, 0
	sub	a5, a8, a5
	srli	a5, a5, 1
	s32i	a5, a2, 40
	retw.n
	.endm

	.macro	RSG_SRS op
	ee.srs.accx	a10, a14, 0
	addi	a10, a10, 1
	srai	a10, a10, 1
	clamps	a10, a10, 15
	s16i	a10, \op, 0
	addi	\op, \op, 2
	.endm

	.macro	RSG_PLANE2 hb, op
	add	a10, \hb, a11
	ee.ld.128.usar.ip	q1, a10, 16
	ee.ld.128.usar.ip	q2, a10, 16
	ee.src.q.ld.ip	q3, a10, 16, q1, q2
	ee.zero.accx
	ee.vmulas.s16.accx.ld.ip.qup	q4, a10, 16, q5, q1, q2, q3
	ee.vmulas.s16.accx.ld.ip.qup	q1, a10, 16, q6, q2, q3, q4
	RSG_SRS	\op
	.endm

	.macro	RSG_PLANE3 hb, op
	add	a10, \hb, a11
	ee.ld.128.usar.ip	q1, a10, 16
	ee.ld.128.usar.ip	q2, a10, 16
	ee.src.q.ld.ip	q3, a10, 16, q1, q2
	ee.zero.accx
	ee.vmulas.s16.accx.ld.ip.qup	q4, a10, 16, q5, q1, q2, q3
	ee.vmulas.s16.accx.ld.ip.qup	q1, a10, 16, q6, q2, q3, q4
	ee.vmulas.s16.accx.ld.ip.qup	q2, a10, 16, q7, q3, q4, q1
	RSG_SRS	\op
	.endm

	.macro	RSG_PLANE4 hb, op
	add	a10, \hb, a11
	ee.ld.128.usar.ip	q1, a10, 16
	ee.ld.128.usar.ip	q2, a10, 16
	ee.src.q.ld.ip	q3, a10, 16, q1, q2
	ee.zero.accx
	ee.vmulas.s16.accx.ld.ip.qup	q4, a10, 16, q5, q1, q2, q3
	ee.vmulas.s16.accx.ld.ip.qup	q1, a10, 16, q6, q2, q3, q4
	ee.vmulas.s16.accx.ld.ip.qup	q2, a10, 16, q7, q3, q4, q1
	ee.vmulas.s16.accx.ld.ip.qup	q3, a10, 16, q0, q4, q1, q2
	RSG_SRS	\op
	.endm

	/* one plane, any nvec: a11 the byte offset, a13 the tap row; a10 the data pointer, a12 the tap
	 * pointer, a15 a counter */
	.macro	RSG_PLANEN hbo, op
	l32i	a10, a2, \hbo
	add	a10, a10, a11
	mov	a12, a13
	ee.ld.128.usar.ip	q1, a10, 16
	ee.ld.128.usar.ip	q2, a10, 16
	ee.src.q.ld.ip	q3, a10, 16, q1, q2
	ee.zero.accx
	ee.vld.128.ip	q0, a12, 16
	l32i	a15, a2, 28
	srli	a15, a15, 2
	loopnez	a15, 2f
	ee.vld.128.ip	q5, a12, 16
	ee.vmulas.s16.accx.ld.ip.qup	q4, a10, 16, q0, q1, q2, q3
	ee.vld.128.ip	q0, a12, 16
	ee.vmulas.s16.accx.ld.ip.qup	q1, a10, 16, q5, q2, q3, q4
	ee.vld.128.ip	q5, a12, 16
	ee.vmulas.s16.accx.ld.ip.qup	q2, a10, 16, q0, q3, q4, q1
	ee.vld.128.ip	q0, a12, 16
	ee.vmulas.s16.accx.ld.ip.qup	q3, a10, 16, q5, q4, q1, q2
2:
	l32i	a15, a2, 28
	extui	a15, a15, 0, 2
	beqz	a15, 3f
	ee.vld.128.ip	q5, a12, 16
	ee.vmulas.s16.accx.ld.ip.qup	q4, a10, 16, q0, q1, q2, q3
	addi	a15, a15, -1
	beqz	a15, 3f
	ee.vld.128.ip	q0, a12, 16
	ee.vmulas.s16.accx.ld.ip.qup	q1, a10, 16, q5, q2, q3, q4
	addi	a15, a15, -1
	beqz	a15, 3f
	ee.vld.128.ip	q5, a12, 16
	ee.vmulas.s16.accx.ld.ip.qup	q2, a10, 16, q0, q3, q4, q1
3:
	RSG_SRS	\op
	.endm

	.align	4
	.global	lora_pie_rs_g
	.type	lora_pie_rs_g, @function
lora_pie_rs_g:
	entry	a1, 32
	l32i	a3, a2, 0		/* pos */
	l32i	a4, a2, 4		/* step */
	l32i	a7, a2, 8		/* pmax */
	l32i	a6, a2, 12		/* nmax */
	l32i	a8, a2, 32		/* oi */
	l32i	a9, a2, 36		/* oq */
	l32i	a10, a2, 28		/* nvec */
	l32i	a12, a2, 16		/* hbi */
	l32i	a13, a2, 20		/* hbq */
	l32i	a15, a2, 24		/* taps */
	mov	a5, a8			/* the first output, for the count */
	movi	a14, 14
	beqz	a6, .Lrg_end
	beqi	a10, 2, .Lrg2
	beqi	a10, 3, .Lrg3
	beqi	a10, 4, .Lrg4
	/* any nvec: a11 byte offset, a13 tap row */
.Lrgn_top:
	sub	a10, a3, a7
	bgei	a10, 1, .Lrg_end
	extui	a10, a3, 14, 8
	addi	a10, a10, 1
	srli	a10, a10, 1
	l32i	a11, a2, 28
	slli	a11, a11, 4
	mull	a10, a10, a11
	l32i	a13, a2, 24
	add	a13, a13, a10
	extui	a11, a3, 22, 9
	slli	a11, a11, 1
	RSG_PLANEN 16, a8
	RSG_PLANEN 20, a9
	add	a3, a3, a4
	addi	a6, a6, -1
	bnez	a6, .Lrgn_top
.Lrg_end:
	RSG_END

.Lrg2:
	loop	a6, .Lrg2_end
	sub	a10, a3, a7
	bgei	a10, 1, .Lrg2_out
	extui	a10, a3, 14, 8
	addi	a10, a10, 1
	srli	a10, a10, 1
	slli	a10, a10, 5
	add	a10, a10, a15
	ee.vld.128.ip	q5, a10, 16
	ee.vld.128.ip	q6, a10, 16
	extui	a11, a3, 22, 9
	slli	a11, a11, 1
	RSG_PLANE2 a12, a8
	RSG_PLANE2 a13, a9
	add	a3, a3, a4
.Lrg2_end:
	nop
.Lrg2_out:
	RSG_END

.Lrg3:
	loop	a6, .Lrg3_end
	sub	a10, a3, a7
	bgei	a10, 1, .Lrg3_out
	extui	a10, a3, 14, 8
	addi	a10, a10, 1
	srli	a10, a10, 1
	addx2	a10, a10, a10
	slli	a10, a10, 4
	add	a10, a10, a15
	ee.vld.128.ip	q5, a10, 16
	ee.vld.128.ip	q6, a10, 16
	ee.vld.128.ip	q7, a10, 16
	extui	a11, a3, 22, 9
	slli	a11, a11, 1
	RSG_PLANE3 a12, a8
	RSG_PLANE3 a13, a9
	add	a3, a3, a4
.Lrg3_end:
	nop
.Lrg3_out:
	RSG_END

.Lrg4:
	loop	a6, .Lrg4_end
	sub	a10, a3, a7
	bgei	a10, 1, .Lrg4_out
	extui	a10, a3, 14, 8
	addi	a10, a10, 1
	srli	a10, a10, 1
	slli	a10, a10, 6
	add	a10, a10, a15
	ee.vld.128.ip	q5, a10, 16
	ee.vld.128.ip	q6, a10, 16
	ee.vld.128.ip	q7, a10, 16
	ee.vld.128.ip	q0, a10, 16
	extui	a11, a3, 22, 9
	slli	a11, a11, 1
	RSG_PLANE4 a12, a8
	RSG_PLANE4 a13, a9
	add	a3, a3, a4
.Lrg4_end:
	nop
.Lrg4_out:
	RSG_END
	.size	lora_pie_rs_g, . - lora_pie_rs_g

	.align	4
	.global	lora_pie_pkscan
	.type	lora_pie_pkscan, @function
lora_pie_pkscan:
	entry	a1, 16
	movi	a4, 0			/* best power */
	movi	a5, 0			/* its index */
	movi	a6, 0			/* index */
	movi	a9, -1
	srli	a9, a9, 1		/* 2^31 - 1 */
	beqz	a3, .Lpk_out		/* n = 0: a zero count would run the loop 2^32 times */
	loop	a3, .Lpk_end
	l16si	a7, a2, 0
	l16si	a8, a2, 2
	addi	a2, a2, 4
	mull	a7, a7, a7
	mull	a8, a8, a8
	add	a7, a7, a8
	minu	a7, a7, a9
	sub	a8, a4, a7
	movltz	a4, a7, a8
	movltz	a5, a6, a8
	addi	a6, a6, 1
.Lpk_end:
	nop
.Lpk_out:
	mov	a2, a4
	mov	a3, a5
	retw.n
	.size	lora_pie_pkscan, . - lora_pie_pkscan

	.align	4
	.global	lora_pie_wdot
	.type	lora_pie_wdot, @function
/* a2 xi, a3 xq, a4 row, a5 n, a6 zi, a7 zq; a12 outputs a class, a13 classes left */
lora_pie_wdot:
	entry	a1, 32
	srli	a12, a5, 3
	movi	a8, 14
	movi	a13, 8
.Lw_class:
	/* the taps shifted by the data's alignment a (in samples): T_j = row[8 + 8 j - a ...] */
	extui	a9, a2, 1, 3
	slli	a9, a9, 1
	addi	a10, a4, 16
	sub	a10, a10, a9
	ee.ld.128.usar.ip	q0, a10, 16
	ee.ld.128.usar.ip	q1, a10, 16
	ee.src.q.qup	q4, q0, q1
	ee.ld.128.usar.ip	q1, a10, 16
	ee.src.q.qup	q5, q0, q1
	/* I */
	mov	a9, a2
	mov	a10, a6
	loopnez	a12, .Lw_i
	ee.zero.accx
	ee.vld.128.ip	q0, a9, 16
	ee.vmulas.s16.accx.ld.ip	q1, a9, 16, q0, q4
	ee.vmulas.s16.accx	q1, q5
	addi	a9, a9, -16
	ee.srs.accx	a11, a8, 0
	addi	a11, a11, 1
	srai	a11, a11, 1
	clamps	a11, a11, 15
	s16i	a11, a10, 0
	addi	a10, a10, 16
.Lw_i:
	/* Q */
	mov	a9, a3
	mov	a10, a7
	loopnez	a12, .Lw_q
	ee.zero.accx
	ee.vld.128.ip	q0, a9, 16
	ee.vmulas.s16.accx.ld.ip	q1, a9, 16, q0, q4
	ee.vmulas.s16.accx	q1, q5
	addi	a9, a9, -16
	ee.srs.accx	a11, a8, 0
	addi	a11, a11, 1
	srai	a11, a11, 1
	clamps	a11, a11, 15
	s16i	a11, a10, 0
	addi	a10, a10, 16
.Lw_q:
	addi	a2, a2, 2
	addi	a3, a3, 2
	addi	a6, a6, 2
	addi	a7, a7, 2
	addi	a13, a13, -1
	bnez	a13, .Lw_class
	retw.n
	.size	lora_pie_wdot, . - lora_pie_wdot

	.align	4
	.global	lora_pie_dechirp
	.type	lora_pie_dechirp, @function
/* a2 zi, a3 zq, a4 cc, a5 cs, a6 out, a7 n_up */
lora_pie_dechirp:
	entry	a1, 32
	srli	a8, a7, 31
	slli	a7, a7, 1
	srli	a7, a7, 4
	ssai	15
	beqz	a8, .Ld_down
	loopnez	a7, .Ld_up_end
	ee.vld.128.ip	q0, a2, 16	/* zr */
	ee.vld.128.ip	q1, a3, 16	/* zi */
	ee.vld.128.ip	q2, a4, 16	/* c */
	ee.vld.128.ip	q3, a5, 16	/* s */
	ee.vmul.s16	q4, q0, q2
	ee.vmul.s16	q5, q1, q3
	ee.vadds.s16	q4, q4, q5	/* zr c + zi s */
	ee.vmul.s16	q5, q1, q2
	ee.vmul.s16	q6, q0, q3
	ee.vsubs.s16	q5, q5, q6	/* zi c - zr s */
	ee.vzip.16	q4, q5
	ee.vst.128.ip	q4, a6, 16
	ee.vst.128.ip	q5, a6, 16
.Ld_up_end:
	retw.n
.Ld_down:
	loopnez	a7, .Ld_down_end
	ee.vld.128.ip	q0, a2, 16
	ee.vld.128.ip	q1, a3, 16
	ee.vld.128.ip	q2, a4, 16
	ee.vld.128.ip	q3, a5, 16
	ee.vmul.s16	q4, q0, q2
	ee.vmul.s16	q5, q1, q3
	ee.vsubs.s16	q4, q4, q5	/* zr c - zi s */
	ee.vmul.s16	q5, q0, q3
	ee.vmul.s16	q6, q1, q2
	ee.vadds.s16	q5, q5, q6	/* zr s + zi c */
	ee.vzip.16	q4, q5
	ee.vst.128.ip	q4, a6, 16
	ee.vst.128.ip	q5, a6, 16
.Ld_down_end:
	retw.n
	.size	lora_pie_dechirp, . - lora_pie_dechirp

/*
 * void lora_pie_fe(const struct lora_pie_fe *job);  (struct in lora_dsp.h)
 *   The front end on blocks of 8 samples: iq (interleaved int16, 4 byte aligned, any alignment
 *   to a vector) to the planes hbi and hbq (16 byte aligned, every block written again `mirror` samples
 *   on, the history's 512 or 0): x less the DC (saturating), clamped to the range whose gain does not overflow,
 *   times the gain (Q8, SAR 8, floored), rotated by exp(-j phi) with phi = the block's phase
 *   (table lookup, a broadcast phasor) + the 8 sample phases within the block (a vector of
 *   phasors), Q inverted. The constants (each 8 lanes, 16 byte aligned): XLP, XLN, KI, KQ, G,
 *   C8, S8. The rotation is skipped when bit 1 of flags is 0, Q is inverted when bit 0 is 1.
 *   Reads past the end: the realigning loads fetch the vector after the one holding the last
 *   sample, so up to 16 bytes (12 beyond the last sample's own vector pair) past iq + 4 * 8 *
 *   blocks are read and their values dropped. The caller keeps that memory mapped (the S3 maps
 *   whole 16 byte lines, so only an iq buffer ending at the end of a memory region would fault).
 */
	.align	4
	.global	lora_pie_fe
	.type	lora_pie_fe, @function
lora_pie_fe:
	entry	a1, 32
	l32i	a3, a2, 0		/* iq */
	l32i	a4, a2, 4		/* blocks */
	l32i	a5, a2, 8		/* hbi */
	l32i	a6, a2, 12		/* hbq */
	l32i	a7, a2, 16		/* flags */
	l32i	a8, a2, 20		/* phase of the first block */
	l32i	a9, a2, 24		/* phase step a block */
	l32i	a10, a2, 28		/* cos table, 1024 int16 */
	l32i	a11, a2, 32		/* constants */
	l32i	a2, a2, 36		/* the mirror's offset, samples */
	slli	a2, a2, 1		/* bytes */
	beqz	a4, .Lfe_done
	movi	a14, 1
	slli	a14, a14, 21
	ee.ld.128.usar.ip	q0, a3, 16
.Lfe_blk:
	ee.ld.128.usar.ip	q1, a3, 16
	ee.src.q.qup	q2, q0, q1
	ee.ld.128.usar.ip	q1, a3, 16
	ee.src.q.qup	q3, q0, q1
	ee.vunzip.16	q2, q3			/* q2: I of the 8 samples, q3: Q */
	mov	a12, a11
	ee.vld.128.ip	q4, a12, 16		/* XLP */
	ee.vld.128.ip	q5, a12, 16		/* XLN */
	ee.vld.128.ip	q6, a12, 16		/* KI: the DC */
	ee.vld.128.ip	q7, a12, 16		/* KQ */
	ee.vsubs.s16	q2, q2, q6		/* x - dc (saturating), then the range of the gain */
	ee.vsubs.s16	q3, q3, q7
	ee.vmin.s16	q2, q2, q4
	ee.vmin.s16	q3, q3, q4
	ee.vmax.s16	q2, q2, q5
	ee.vmax.s16	q3, q3, q5
	ssai	8
	ee.vld.128.ip	q4, a12, 16		/* G */
	ee.vmul.s16	q2, q2, q4
	ee.vmul.s16	q3, q3, q4
	bbci	a7, 1, .Lfe_nonco
	ssai	15
	ee.vld.128.ip	q4, a12, 16		/* C8 */
	ee.vld.128.ip	q5, a12, 16		/* S8 */
	ee.vmul.s16	q6, q2, q4
	ee.vmul.s16	q7, q3, q5
	ee.vadds.s16	q6, q6, q7		/* yr = I C + Q S */
	ee.vmul.s16	q7, q3, q4
	ee.vmul.s16	q4, q2, q5
	ee.vsubs.s16	q7, q7, q4		/* yi = Q C - I S */
	add	a13, a8, a14
	srli	a13, a13, 22
	extui	a13, a13, 0, 10
	addi	a15, a13, -256
	extui	a15, a15, 0, 10
	addx2	a13, a13, a10
	addx2	a15, a15, a10
	ee.vldbc.16.ip	q4, a13, 0		/* cos of the block phase */
	ee.vldbc.16.ip	q5, a15, 0		/* sin */
	ee.vmul.s16	q2, q6, q4
	ee.vmul.s16	q3, q7, q5
	ee.vadds.s16	q2, q2, q3		/* zr */
	ee.vmul.s16	q3, q7, q4
	ee.vmul.s16	q4, q6, q5
	ee.vsubs.s16	q3, q3, q4		/* zi */
	add	a8, a8, a9
.Lfe_nonco:
	bbci	a7, 0, .Lfe_noinv
	ee.zero.q	q4
	ee.vsubs.s16	q3, q4, q3
.Lfe_noinv:
	add	a13, a5, a2
	add	a15, a6, a2
	ee.vst.128.ip	q2, a13, 0
	ee.vst.128.ip	q3, a15, 0
	ee.vst.128.ip	q2, a5, 16
	ee.vst.128.ip	q3, a6, 16
	addi	a4, a4, -1
	bnez	a4, .Lfe_blk
.Lfe_done:
	retw.n
	.size	lora_pie_fe, . - lora_pie_fe

/*
 * void lora_pie_cp(const int16_t *si, const int16_t *sq, int16_t *di, int16_t *dq, uint32_t n);
 *   n blocks of 8 samples of two planes (all four pointers 16 byte aligned) to di and dq, and again
 *   at di + 512 and dq + 512 samples (the receiver's mirrored history, HBUF).
 */
	.align	4
	.global	lora_pie_cp
	.type	lora_pie_cp, @function
lora_pie_cp:
	entry	a1, 16
	addmi	a7, a4, 1024
	addmi	a8, a5, 1024
	beqz	a6, .Lcp_done
	loop	a6, .Lcp_end
	ee.vld.128.ip	q0, a2, 16
	ee.vld.128.ip	q1, a3, 16
	ee.vst.128.ip	q0, a4, 16
	ee.vst.128.ip	q0, a7, 16
	ee.vst.128.ip	q1, a5, 16
	ee.vst.128.ip	q1, a8, 16
.Lcp_end:
.Lcp_done:
	retw.n
	.size	lora_pie_cp, . - lora_pie_cp

/*
 * uint32_t lora_pie_powsum(const int16_t *x, uint32_t n);
 *   the sum of the squares of the 2 n int16 (16 byte aligned, n a multiple of 4), exact up to
 *   2^31 - 1 and that from there on (ee.srs.accx saturates).
 */
	.align	4
	.global	lora_pie_powsum
	.type	lora_pie_powsum, @function
lora_pie_powsum:
	entry	a1, 32
	srli	a3, a3, 2
	movi	a4, 0
	ee.zero.accx
	loopnez	a3, .Lps_end
	ee.vld.128.ip	q0, a2, 16
	ee.vmulas.s16.accx	q0, q0
.Lps_end:
	ee.srs.accx	a2, a4, 0
	retw.n
	.size	lora_pie_powsum, . - lora_pie_powsum
