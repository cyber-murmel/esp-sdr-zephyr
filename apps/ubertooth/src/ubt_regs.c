/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See ubt_regs.h.
 */

#include <string.h>

#include "ubt_regs.h"

void ubt_regs_init(struct ubt_regs *regs)
{
	memset(regs->r, 0, sizeof(regs->r));
	/* What upstream's cc2400_init() leaves programmed that the host tools may look at. */
	regs->r[UBT_REG_MDMCTRL] = 0x0029; /* 160 kHz deviation */
	regs->r[UBT_REG_FREND] = 0x000b;
	regs->r[UBT_REG_FSDIV] = 2441U - 1U;
}

uint16_t ubt_regs_read(const struct ubt_regs *regs, uint8_t reg)
{
	return reg <= UBT_REG_MAX ? regs->r[reg] : 0;
}

void ubt_regs_write(struct ubt_regs *regs, uint8_t reg, uint16_t val)
{
	if (reg > UBT_REG_MAX) {
		return;
	}
	regs->r[reg] = val;
	if (regs->on_write != NULL) {
		regs->on_write(regs->ctx, reg, val);
	}
}

size_t ubt_regs_dump(const struct ubt_regs *regs, uint8_t *buf, size_t max)
{
	size_t count = 0;

	/* Upstream writes 0x2e records but reports 0x2d: keep the host's view. */
	for (unsigned int i = 0; i < UBT_REG_MAX && count + 3U <= max; i++) {
		buf[count++] = (uint8_t)i;
		buf[count++] = (uint8_t)(regs->r[i] >> 8);
		buf[count++] = (uint8_t)regs->r[i];
	}
	return count;
}
