/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Shell argument parsing shared by the apps: a whole argument as a number in a range (decimal,
 * 0x hex or 0 octal), the error printed on the shell. Header only, so that apps which do not
 * build lib/app_common (wpan on the C6) can use it through the include path alone.
 */

#ifndef APP_SHELL_H_
#define APP_SHELL_H_

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

#include <zephyr/shell/shell.h>

/* text as a long in [min, max] into *out; -EINVAL (printed) otherwise. */
static inline int app_shell_long(const struct shell *sh, const char *text, long min, long max,
				 long *out)
{
	char *end;
	long parsed = strtol(text, &end, 0);

	if (*text == '\0' || *end != '\0' || parsed < min || parsed > max) {
		shell_error(sh, "bad value: %s (%ld to %ld)", text, min, max);
		return -EINVAL;
	}
	*out = parsed;
	return 0;
}

/* text as an unsigned 32-bit number up to max into *out; -EINVAL (printed) otherwise. */
static inline int app_shell_u32(const struct shell *sh, const char *text, uint32_t max,
				uint32_t *out)
{
	char *end;
	unsigned long parsed = strtoul(text, &end, 0);

	if (*text == '\0' || *text == '-' || *end != '\0' || parsed > max) {
		shell_error(sh, "bad value: %s (0 to %u)", text, (unsigned int)max);
		return -EINVAL;
	}
	*out = (uint32_t)parsed;
	return 0;
}

#endif /* APP_SHELL_H_ */
