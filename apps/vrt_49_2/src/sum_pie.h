/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The UDP checksum's payload sum with the S31's PIE vector unit (CPU 1 only), in the sender thread. Until
 * the self-check has passed, CPU 0 sums while it copies the cells (vrt_cells.c) as before.
 */

#ifndef VRT_SUM_PIE_H_
#define VRT_SUM_PIE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/atomic.h>

enum vrt_sum_pie_state {
	VRT_SUM_PIE_UNTESTED = 0,
	VRT_SUM_PIE_OK,
	VRT_SUM_PIE_BAD,
};

#if defined(CONFIG_APP_VRT_SUM_PIE)
extern atomic_t vrt_sum_pie_state;
/** The self-check passed: the sender sums with PIE, CPU 0 need not. */
static inline bool vrt_sum_pie_ok(void)
{
	return atomic_get(&vrt_sum_pie_state) == VRT_SUM_PIE_OK;
}
/**
 * The sender could not be pinned to CPU 1: it may run on CPU 0 at any time, where PIE is an illegal instruction.
 * "failed" for the rest of the boot, CPU 0 sums and the C check runs.
 */
static inline void vrt_sum_pie_refuse(void)
{
	atomic_set(&vrt_sum_pie_state, VRT_SUM_PIE_BAD);
}
/** "untested", "ok" or "failed" (always "off" without CONFIG_APP_VRT_SUM_PIE). */
const char *vrt_sum_pie_state_name(void);
/** Sender thread on CPU 1, before its loop: PIE on for this core, and the self-check once per boot. */
void vrt_sum_pie_start(void);
/** Frames whose payload the sender passed through the PIE kernel (sum and/or over-range flag). */
uint32_t vrt_sum_pie_frames(void);
void vrt_sum_pie_count(void);
/**
 * Sum of the 16 lanes of the largest multiple of 16 bytes of `bytes` (16 byte aligned): congruent mod 0xffff to
 * nf_sum() of those bytes. *done_bytes is that length. *clip: one byte of all len_bytes (the tail checked in C too)
 * is 0x7f or 0x80, from the same pass. CPU 1 with PIE on only.
 */
uint64_t vrt_sum_pie_bytes(const uint8_t *bytes, size_t len_bytes, size_t *done_bytes, bool *clip);
#else
static inline const char *vrt_sum_pie_state_name(void)
{
	return "off";
}
static inline bool vrt_sum_pie_ok(void)
{
	return false;
}
static inline void vrt_sum_pie_start(void)
{
}
static inline void vrt_sum_pie_refuse(void)
{
}
static inline uint32_t vrt_sum_pie_frames(void)
{
	return 0U;
}
static inline void vrt_sum_pie_count(void)
{
}
static inline uint64_t vrt_sum_pie_bytes(const uint8_t *bytes, size_t len_bytes, size_t *done_bytes,
					 bool *clip)
{
	ARG_UNUSED(bytes);
	ARG_UNUSED(len_bytes);
	*done_bytes = 0U;
	*clip = false;
	return 0U;
}
#endif

#endif /* VRT_SUM_PIE_H_ */
