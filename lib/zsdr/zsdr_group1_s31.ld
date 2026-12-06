/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * CONFIG_ZSDR_S31_GROUP1 without CONFIG_ZSDR (with it zsdr_bank_s31.ld does this): the
 * image ends below TCM group 1, the libc arena takes what is left of group 0.
 */

_heap_sentry = 0x2F020000;
_libc_heap_size = _heap_sentry - _end;

ASSERT(_end <= 0x2F020000, "zsdr: image end is not below TCM group 1")
