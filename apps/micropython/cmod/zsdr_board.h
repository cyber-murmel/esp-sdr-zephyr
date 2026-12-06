/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The zsdr module's board functions (zsdr_board.c), for the module tables.
 */

#ifndef ZSDR_BOARD_H
#define ZSDR_BOARD_H

#include "py/obj.h"

#include "zsdr_defs.h"

/* Clears the home gesture; zsdr_port_init() calls it at every (soft) start. */
void zsdr_board_init(void);

/* Raises OSError for a negative errno. */
void zsdr_check(int ret);

/* The data of the buffer @p obj (@p flags: MP_BUFFER_READ or _WRITE) and its length in bytes;
 * ValueError unless aligned to @p align bytes. */
void *zsdr_buffer(mp_obj_t obj, size_t *len, mp_uint_t flags, size_t align);

/* The generator settings of the tuple @p t, (wave, cycles, amp, dc_i, dc_q); ValueError else. */
void zsdr_gen_from(struct zsdr_gen *g, mp_obj_t t);

extern const mp_obj_fun_builtin_fixed_t zsdr_fc32_to_sc16_obj, zsdr_sc16_to_fc32_obj,
	zsdr_display_size_obj, zsdr_reset_reason_obj, zsdr_home_obj, zsdr_shift_obj,
	zsdr_has_touch_obj;
extern const mp_obj_fun_builtin_var_t zsdr_next_app_obj;
/* panel_quiet([on]): with a panel on LCD-CAM (ZSDR_PANEL_BLANK, zsdr_mon.h). */
extern const mp_obj_fun_builtin_var_t zsdr_panel_quiet_obj;
/* crash() (zsdr_crash.c, where lib/app_common's app_crash.c is built: the S3 and the P4). */
extern const mp_obj_fun_builtin_fixed_t zsdr_crash_obj;
/* shell(cmd): with the shell's dummy backend (CONFIG_SHELL_BACKEND_DUMMY). */
extern const mp_obj_fun_builtin_fixed_t zsdr_shell_obj;
#if defined(ZSDR_STACKS)
extern const mp_obj_fun_builtin_fixed_t zsdr_stacks_obj;
#endif

#endif /* ZSDR_BOARD_H */
