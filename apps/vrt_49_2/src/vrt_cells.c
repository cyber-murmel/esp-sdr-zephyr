/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <errno.h>
#include <string.h>

#include <esp_sdr/esp_sdr_place.h>

#include "netframe.h"
#include "vrt_cells.h"
#include "vrt_pkt.h"

void vrt_cells_init(struct vrt_cells *cells, uint8_t *mem, struct vrt_cell_meta *meta,
		    uint32_t ncells, uint32_t stride)
{
	memset(cells, 0, sizeof(*cells));
	cells->mem = mem;
	cells->meta = meta;
	cells->ncells = ncells;
	cells->stride = stride;
}

void vrt_cells_start(struct vrt_cells *cells, uint32_t payload_len, uint32_t rate, uint64_t freq_hz, int gain,
		     uint8_t epoch, bool sum_on, bool loss)
{
	cells->pl = payload_len;
	cells->rate = rate;
	cells->shift = vrt_bytes_per_sample(rate) == 1U ? 0U : 1U;
	cells->freq_hz = freq_hz;
	cells->gain = (int16_t)gain;
	cells->epoch = epoch;
	cells->run++;
	cells->sum_on = sum_on;
	cells->wr = cells->wr_c = (uint32_t)atomic_get(&cells->ready);
	cells->off = cells->off_c = 0U;
	cells->have_next = false;
	cells->loss_pending = cells->loss_pending_c = loss;
}

/*
 * Copy count words and add them up as 64 bits (sum_low, with a carry counted in sum_high): eight words in
 * registers before the first store, no branch in the loop, 5 instructions a word.
 */
/* Once per sample word: at -O3, the app is -Os. */
static ESP_SDR_CODE(PACED_SAMPLE, copy_sum) __attribute__((optimize("O3")))
uint64_t copy_sum(uint32_t *restrict dest, const uint32_t *restrict source, size_t count)
{
	uint32_t sum_low = 0, sum_high = 0;
	size_t k = 0;

#define STEP(value) \
	do { \
		sum_low += (value); \
		sum_high += sum_low < (value); \
	} while (0)
	for (; k + 8U <= count; k += 8U) {
		uint32_t word0 = source[k], word1 = source[k + 1U], word2 = source[k + 2U], word3 = source[k + 3U];
		uint32_t word4 = source[k + 4U], word5 = source[k + 5U], word6 = source[k + 6U], word7 = source[k + 7U];

		dest[k] = word0;
		dest[k + 1U] = word1;
		dest[k + 2U] = word2;
		dest[k + 3U] = word3;
		dest[k + 4U] = word4;
		dest[k + 5U] = word5;
		dest[k + 6U] = word6;
		dest[k + 7U] = word7;
		STEP(word0);
		STEP(word1);
		STEP(word2);
		STEP(word3);
		STEP(word4);
		STEP(word5);
		STEP(word6);
		STEP(word7);
	}
	for (; k < count; k++) {
		uint32_t value = source[k];

		dest[k] = value;
		STEP(value);
	}
#undef STEP
	return ((uint64_t)sum_high << 32) | sum_low;
}

static void gap(struct vrt_cells *cells)
{
	/* The cell under construction is not a packet: its samples are lost too. */
	cells->wr = cells->wr_c;
	cells->off = 0U;
	cells->off_c = 0U;
	cells->loss_pending = true;
	cells->loss_pending_c = true;
	cells->gaps++;
}

ESP_SDR_CODE(PACED_SAMPLE, vrt_cells_push) __attribute__((optimize("O3")))
int vrt_cells_push(struct vrt_cells *cells, const uint8_t *data, size_t len, uint64_t index)
{
	uint32_t need;
	size_t pos = 0;

	if (cells->have_next && index != cells->next_index) {
		/* The ring skipped nodes. */
		gap(cells);
	}
	cells->next_index = index + (len >> cells->shift);
	cells->have_next = true;
	need = (uint32_t)((cells->off + len + cells->pl - 1U) / cells->pl);
	if (cells->wr + need - (uint32_t)atomic_get(&cells->released) > cells->ncells) {
		gap(cells);
		cells->dropped_nodes++;
		return -ENOSPC;
	}
	while (pos < len) {
		uint32_t room = cells->pl - cells->off;
		size_t chunk = len - pos < room ? len - pos : room;
		uint8_t *cell = vrt_cell_ptr(cells, cells->wr);

		if (cells->off == 0U) {
			struct vrt_cell_meta *meta = &cells->meta[cells->wr & (cells->ncells - 1U)];

			meta->index = index + (pos >> cells->shift);
			meta->loss = cells->loss_pending;
			meta->bytes = (uint16_t)cells->pl;
			meta->rate = cells->rate;
			meta->freq_hz = cells->freq_hz;
			meta->gain = cells->gain;
			meta->epoch = cells->epoch;
			meta->run = cells->run;
			meta->sum = 0;
			meta->sum_valid = cells->sum_on;
			cells->loss_pending = false;
		}
		if (cells->sum_on) {
			/* one pass: copy and the UDP checksum's sum of the words */
			cells->meta[cells->wr & (cells->ncells - 1U)].sum +=
				copy_sum((uint32_t *)__builtin_assume_aligned(cell + cells->off, 4),
					 (const uint32_t *)__builtin_assume_aligned(data + pos, 4),
					 chunk / 4U);
		} else {
			memcpy(cell + cells->off, data + pos, chunk);
		}
		cells->off += (uint32_t)chunk;
		pos += chunk;
		if (cells->off == cells->pl) {
			cells->off = 0U;
			cells->wr++;
		}
	}
	return 0;
}

void vrt_cells_commit(struct vrt_cells *cells)
{
	cells->wr_c = cells->wr;
	cells->off_c = cells->off;
	cells->loss_pending_c = cells->loss_pending;
	atomic_set(&cells->ready, (atomic_val_t)cells->wr);
}

void vrt_cells_abort(struct vrt_cells *cells)
{
	(void)cells->off_c;
	gap(cells);
}
