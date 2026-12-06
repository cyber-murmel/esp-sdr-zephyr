/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief Build a ring of HAL DMA descriptors (cold set-up code, any chip's descriptor type).
 *
 * The AHB and AXI engines read dma_descriptor_t (12 bytes) or dma_descriptor_align8_t (16 bytes),
 * whose control word and chain pointer have the same fields, so these take either type. Macros
 * because a function would need one copy per type.
 *
 * Descriptors are written while the engine is stopped. Owner is still the last field written:
 * once it says DMA, the descriptor is complete, so a reader that looks early (a restart that
 * races the set-up) never takes one whose buffer or next pointer is still stale.
 */

#ifndef ESP_SDR_DMA_DESC_H_
#define ESP_SDR_DMA_DESC_H_

#include <string.h>

#include <hal/dma_types.h>

/**
 * Write one descriptor: buffer @p buf, size @p size_bytes, nothing received yet, chained to
 * @p next_desc, then (last) owned by the DMA. The rest of the descriptor is cleared first.
 */
#define ESP_SDR_DMA_DESC_ARM(desc_ptr, buf, size_bytes, next_desc)                                 \
	do {                                                                                       \
		__typeof__(desc_ptr) _desc = (desc_ptr);                                           \
                                                                                                   \
		memset(_desc, 0, sizeof(*_desc));                                                  \
		_desc->buffer = (buf);                                                             \
		_desc->next = (next_desc);                                                         \
		_desc->dw0.size = (size_bytes);                                                    \
		_desc->dw0.length = 0;                                                             \
		_desc->dw0.owner = DMA_DESCRIPTOR_BUFFER_OWNER_DMA;                                \
	} while (0)

/** The descriptor after element @p index of array @p desc_array of @p count, the last wrapping to the first. */
#define ESP_SDR_DMA_RING_NEXT(desc_array, count, index)                                            \
	({                                                                                         \
		__typeof__(&(desc_array)[0]) _base = (desc_array);                                 \
		__typeof__(count) _count = (count);                                                \
		__typeof__(index) _index = (index);                                                \
		&_base[(_index + 1U) % _count];                                                    \
	})

#endif /* ESP_SDR_DMA_DESC_H_ */
