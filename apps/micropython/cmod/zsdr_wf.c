/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The waterfall's picture (zsdr_wf.h). Row by row: the lines are blended while the row they cross
 * is still in the cache (at the WHY badge's 1440 bytes a row, a column at a time would miss on
 * nearly every pixel of the PSRAM).
 */

#include <stddef.h>
#include <string.h>

#include "zsdr_wf.h"

#define LINE_COLUMN 0x7FFFU

/* Half way from px to colour: a line never hides what it crosses. */
static inline uint16_t lean(uint16_t pixel, uint16_t colour)
{
	return (uint16_t)(((pixel & 0xF7DEU) >> 1) + ((colour & 0xF7DEU) >> 1));
}

static void copy_row(uint16_t *dst, const uint16_t *src, int width_px, int shift, uint16_t fill)
{
	int from = shift > 0 ? shift : 0;
	int to_col = shift < 0 ? width_px + shift : width_px;
	int column;

	for (column = 0; column < from; column++) {
		dst[column] = fill;
	}
	if (to_col > from) {
		memcpy(&dst[from], &src[from - shift], (size_t)(to_col - from) * sizeof(*dst));
	}
	for (column = to_col > from ? to_col : from; column < width_px; column++) {
		dst[column] = fill;
	}
}

void zsdr_wf_compose(uint16_t *dst, int stride, const struct zsdr_wf_src *source)
{
	const int width_px = source->w;
	int ring_row = source->head;

	for (int row = 0; row < source->rows; row++, dst += stride) {
		/* Clamped: a row a whole width away or more shows nothing, however far. */
		int64_t far = (int64_t)source->col0[ring_row] - (int64_t)source->view;
		int shift = far <= -(int64_t)width_px  ? -width_px
			    : far >= (int64_t)width_px ? width_px
						       : (int)far;

		copy_row(dst, &source->img[(size_t)ring_row * (size_t)width_px], width_px, shift,
			 source->fill);

		if (source->marks[ring_row] == ZSDR_WF_MARK_COARSE) {
			for (int column = 0; column < width_px; column++) {
				dst[column] = lean(dst[column], source->coarse);
			}
		} else if (source->marks[ring_row] == ZSDR_WF_MARK_FINE) {
			for (int column = 0; column < width_px; column += 2) {
				dst[column] = lean(dst[column], source->fine);
			}
		}
		for (int k = 0; k < source->nlines; k++) {
			uint16_t line = source->lines[k];
			int column = (int)(line & LINE_COLUMN);

			if (column >= width_px) {
				continue;
			}
			if ((line & ZSDR_WF_LINE_COARSE) != 0U) {
				dst[column] = lean(dst[column], source->coarse);
			} else if ((row & 1) == 0) {
				dst[column] = lean(dst[column], source->fine);
			}
		}
		ring_row = ring_row + 1 == source->rows ? 0 : ring_row + 1;
	}
}
