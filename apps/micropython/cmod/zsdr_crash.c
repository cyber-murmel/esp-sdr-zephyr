/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The zsdr module's crash(), where lib/app_common's crash records are built (app_crash.c with
 * common.cmake): the S3 (modzsdr.c) and the P4 (zsdr_mp_radio.c) put it in their module tables.
 */

#include <string.h>

#include "py/obj.h"
#include "py/runtime.h"

#include "app_crash.h"
#include "zsdr_board.h"

/* crash() -> dict or None: the fatal error, watchdog reset or double exception that ended
 * the previous boot (lib/app_common app_crash.h; the console on USB loses the dump itself). */
static mp_obj_t zsdr_crash(void)
{
	struct app_crash crash;
	struct app_crash_dx double_exc;
	mp_obj_t report;

#define PUT(name, val) mp_obj_dict_store(report, MP_OBJ_NEW_QSTR(MP_QSTR_##name), (val))
	if (app_crash_dx_last(&double_exc)) {
		report = mp_obj_new_dict(8);
		PUT(kind, MP_OBJ_NEW_QSTR(MP_QSTR_double_exception));
		PUT(depc, mp_obj_new_int_from_uint(double_exc.depc));
		PUT(exccause, mp_obj_new_int_from_uint(double_exc.exccause));
		PUT(excvaddr, mp_obj_new_int_from_uint(double_exc.excvaddr));
		PUT(epc1, mp_obj_new_int_from_uint(double_exc.epc1));
		PUT(ps, mp_obj_new_int_from_uint(double_exc.ps));
		PUT(sp, mp_obj_new_int_from_uint(double_exc.a1));
		PUT(cpu, mp_obj_new_int_from_uint(double_exc.prid));
		return report;
	}
	if (!app_crash_last(&crash)) {
		return mp_const_none;
	}
	report = mp_obj_new_dict(10);
	PUT(kind, crash.reason == APP_CRASH_WATCHDOG ? MP_OBJ_NEW_QSTR(MP_QSTR_watchdog)
						     : MP_OBJ_NEW_QSTR(MP_QSTR_fatal));
	PUT(reason, mp_obj_new_int_from_uint(crash.reason));
	PUT(pc, mp_obj_new_int_from_uint(crash.pc));
	PUT(a0, mp_obj_new_int_from_uint(crash.a0));
	PUT(ps, mp_obj_new_int_from_uint(crash.ps));
	PUT(exccause, mp_obj_new_int_from_uint(crash.exccause));
	PUT(excvaddr, mp_obj_new_int_from_uint(crash.excvaddr));
	PUT(cpu, mp_obj_new_int_from_uint(crash.cpu));
	PUT(uptime_ms, mp_obj_new_int_from_uint(crash.uptime_ms));
	PUT(thread, mp_obj_new_str(crash.thread, strnlen(crash.thread, sizeof(crash.thread))));
#undef PUT
	return report;
}
MP_DEFINE_CONST_FUN_OBJ_0(zsdr_crash_obj, zsdr_crash);
