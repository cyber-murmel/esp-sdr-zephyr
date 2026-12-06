/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The sampling profiler's module functions (zsdr_mp_prof.c, CONFIG_APP_PROF).
 */

#ifndef ZSDR_PROF_H
#define ZSDR_PROF_H

#include "py/obj.h"

extern const mp_obj_fun_builtin_fixed_t zsdr_prof_start_obj, zsdr_prof_stop_obj,
	zsdr_prof_read_obj, zsdr_prof_locks_obj;

#endif /* ZSDR_PROF_H */
