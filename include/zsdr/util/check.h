/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief Error propagation for functions that return a negative errno.
 */

#ifndef ZSDR_UTIL_CHECK_H_
#define ZSDR_UTIL_CHECK_H_

/**
 * @brief Evaluate @p expr once and return its value from the calling function if it is negative.
 *
 * Replaces `ret = f(); if (ret < 0) { return ret; }`. Positive and zero results continue, as
 * they do in the code it replaces. Meant for int and ssize_t errno-style calls: the result is held
 * in the type of @p expr, so it is never narrowed. The local is named so that it cannot clash
 * with the caller's.
 */
#define ZSDR_RETURN_IF_ERROR(expr)                                                              \
	do {                                                                                       \
		__typeof__(expr) _zsdr_result = (expr);                                         \
		if (_zsdr_result < 0) {                                                         \
			return _zsdr_result;                                                    \
		}                                                                                  \
	} while (0)

#endif /* ZSDR_UTIL_CHECK_H_ */
