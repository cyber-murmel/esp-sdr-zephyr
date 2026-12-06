/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See ubt_clock.h.
 */

#include "ubt_clock.h"
#include "ubt_proto.h"

#define PPM 1000000LL

void ubt_clock_init(struct ubt_clock *clock, uint32_t cyc_per_100ns, uint64_t now_cyc)
{
	clock->cyc_per_100ns = cyc_per_100ns;
	clock->base_cyc = now_cyc;
	clock->base_t100 = 0;
	clock->drift_ppm = 0;
}

uint64_t ubt_clock_t100(const struct ubt_clock *clock, uint64_t cyc)
{
	int64_t units = (int64_t)((cyc - clock->base_cyc) / clock->cyc_per_100ns);

	/*
	 * A clock that runs too fast is slowed down by its drift, one that is too slow sped up
	 * (a 64 bit division, skipped while there is no drift: this runs per packet and poll).
	 */
	if (clock->drift_ppm != 0) {
		units -= units * clock->drift_ppm / PPM;
	}
	return clock->base_t100 + (uint64_t)units;
}

uint64_t ubt_clock_cyc_at(const struct ubt_clock *clock, uint64_t t100)
{
	int64_t units = (int64_t)(t100 - clock->base_t100);

	units = units * PPM / (PPM - clock->drift_ppm);
	return clock->base_cyc + (uint64_t)units * clock->cyc_per_100ns;
}

void ubt_clock_rebase(struct ubt_clock *clock, uint64_t now_cyc)
{
	clock->base_t100 = ubt_clock_t100(clock, now_cyc);
	clock->base_cyc = now_cyc;
}

uint32_t ubt_clock_clkn(const struct ubt_clock *clock, uint64_t cyc)
{
	return (uint32_t)(ubt_clock_t100(clock, cyc) / UBT_CLK100NS_PER_CLKN);
}

void ubt_clock_split(uint64_t t100, uint8_t *clkn_high, uint32_t *clk100ns)
{
	uint32_t clkn = (uint32_t)(t100 / UBT_CLK100NS_PER_CLKN);
	uint32_t sub = (uint32_t)(t100 % UBT_CLK100NS_PER_CLKN);

	*clkn_high = (uint8_t)((clkn >> 20) & 0xffU);
	*clk100ns = UBT_CLK100NS_PER_CLKN * (clkn & 0xfffffU) + sub;
}

void ubt_clock_set_clkn(struct ubt_clock *clock, uint64_t now_cyc, uint32_t clkn)
{
	uint64_t ticks = ubt_clock_t100(clock, now_cyc);

	clock->base_cyc = now_cyc;
	clock->base_t100 = (uint64_t)UBT_CLK100NS_PER_CLKN * clkn + ticks % UBT_CLK100NS_PER_CLKN;
}

void ubt_clock_trim(struct ubt_clock *clock, uint64_t now_cyc, uint16_t offset)
{
	int32_t delay = offset <= 3124U ? (int32_t)offset : (int32_t)offset - 6250;

	ubt_clock_rebase(clock, now_cyc);
	clock->base_t100 -= (uint64_t)(int64_t)delay;
}

void ubt_clock_skew(struct ubt_clock *clock, uint64_t now_cyc, uint32_t clkn_offset, uint16_t offset)
{
	ubt_clock_rebase(clock, now_cyc);
	clock->base_t100 += (uint64_t)UBT_CLK100NS_PER_CLKN * clkn_offset;
	ubt_clock_trim(clock, now_cyc, offset);
}

void ubt_clock_fix_drift(struct ubt_clock *clock, uint64_t now_cyc, int16_t ppm)
{
	int32_t sum = clock->drift_ppm + ppm;

	ubt_clock_rebase(clock, now_cyc);
	if (sum > INT16_MAX) {
		sum = INT16_MAX;
	} else if (sum < INT16_MIN) {
		sum = INT16_MIN;
	}
	clock->drift_ppm = sum;
}
