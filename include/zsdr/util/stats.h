/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief Counters and maxima in statistics structs.
 */

#ifndef ZSDR_UTIL_STATS_H_
#define ZSDR_UTIL_STATS_H_

/*
 * These are macros because the field is a token: a function would need the field's address and
 * type. Each argument is evaluated once, and no type is fixed, so 32-bit and 64-bit counters
 * share them.
 */

/** @brief Count one event in @p field of the struct pointed to by @p stats. */
#define ZSDR_STAT_INC(stats, field) ZSDR_STAT_ADD(stats, field, 1)

/** @brief Add @p amount to @p field of the struct pointed to by @p stats. */
#define ZSDR_STAT_ADD(stats, field, amount)                                                     \
	do {                                                                                       \
		__typeof__(&(stats)->field) _zsdr_stat = &(stats)->field;                       \
		*_zsdr_stat += (amount);                                                        \
	} while (0)

/**
 * @brief Raise @p field of the struct pointed to by @p stats to @p value if that is larger.
 *
 * Compares as `value > field` does in the plain `if (v > max) max = v;`, with the usual integer
 * promotions, so converted sites keep their behaviour (a negative int never beats a narrow
 * unsigned field). @p value is evaluated once into a local of its own type.
 */
#define ZSDR_STAT_MAX(stats, field, value)                                                      \
	do {                                                                                       \
		__typeof__(value) _zsdr_value = (value);                                        \
		__typeof__(&(stats)->field) _zsdr_stat = &(stats)->field;                       \
		if (_zsdr_value > *_zsdr_stat) {                                             \
			*_zsdr_stat = _zsdr_value;                                           \
		}                                                                                  \
	} while (0)

#endif /* ZSDR_UTIL_STATS_H_ */
