/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The packet modem (zsdr_fsk.c) in the zsdr module, for the gnuradio.digital stand-ins:
 *
 *   fsk_rx_init(sps, code, code_len, threshold, max_len) -> state
 *                              a receiver (a bytearray); code: 8 bytes, big-endian
 *   fsk_rx(state, buf, start, n) -> [(data, errors, end, phase, dc, amp, var, power, floor)]
 *                              n samples of buf (int16 I, Q) from sample start: the frames
 *                              that ended among them (as digital/_fsk.py's Frame)
 *   fsk_rx_reset(state), fsk_rx_state(state) -> int
 *   fsk_mod(data, nbits, sps, taps, sensitivity, amp, out, phase) -> (samples, phase)
 *                              gfsk_mod into out (int16 I, Q), the rest of out zeroed (a buffer
 *                              used again); taps: float32
 */

#include <stdint.h>
#include <string.h>

#include "py/obj.h"
#include "py/runtime.h"

#include "zsdr_fsk.h"

static struct zsdr_fsk_rx *rx_of(mp_obj_t state_buf)
{
	mp_buffer_info_t buffer_info;
	struct zsdr_fsk_rx *fsk_state;

	mp_get_buffer_raise(state_buf, &buffer_info, MP_BUFFER_RW);
	fsk_state = buffer_info.buf;
	if (buffer_info.len < sizeof(*fsk_state) || ((uintptr_t)buffer_info.buf & 7U) != 0U ||
	    fsk_state->sps < 2U || fsk_state->sps > ZSDR_FSK_SPS_MAX || fsk_state->code_len < 8U ||
	    fsk_state->code_len > 64U ||
	    buffer_info.len < zsdr_fsk_rx_size(fsk_state->sps, fsk_state->code_len)) {
		mp_raise_ValueError(MP_ERROR_TEXT("not an fsk_rx state"));
	}
	return fsk_state;
}

static mp_obj_t zsdr_fsk_rx_init_fn(size_t n_args, const mp_obj_t *args)
{
	mp_buffer_info_t code;
	uint32_t sps = (uint32_t)mp_obj_get_int(args[0]);
	uint32_t code_len = (uint32_t)mp_obj_get_int(args[2]);
	uint64_t code_word = 0;

	ARG_UNUSED(n_args);
	mp_get_buffer_raise(args[1], &code, MP_BUFFER_READ);
	if (code.len != 8U) {
		mp_raise_ValueError(MP_ERROR_TEXT("code: 8 bytes"));
	}
	for (size_t k = 0; k < 8U; k++) {
		code_word = (code_word << 8) | ((const uint8_t *)code.buf)[k];
	}
	if (sps < 2U || sps > ZSDR_FSK_SPS_MAX || code_len < 8U || code_len > 64U) {
		mp_raise_ValueError(MP_ERROR_TEXT("sps 2..32, code 8..64 bits"));
	}
	size_t size = zsdr_fsk_rx_size(sps, code_len);
	uint8_t *mem = m_new0(uint8_t, size);

	if (zsdr_fsk_rx_init((struct zsdr_fsk_rx *)mem, size, sps, code_word, code_len,
			     (uint32_t)mp_obj_get_int(args[3]),
			     (uint32_t)mp_obj_get_int(args[4])) != 0) {
		mp_raise_ValueError(MP_ERROR_TEXT("fsk_rx settings"));
	}
	return mp_obj_new_bytearray_by_ref(size, mem);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_fsk_rx_init_obj, 5, 5, zsdr_fsk_rx_init_fn);

static void emit(void *user, const struct zsdr_fsk_frame *frame)
{
	mp_obj_t items[9] = {
		mp_obj_new_bytes(frame->data, frame->len),
		mp_obj_new_int_from_uint(frame->errors),
		mp_obj_new_int_from_uint(frame->end),
		mp_obj_new_int_from_uint(frame->phase),
		mp_obj_new_float((mp_float_t)frame->dc),
		mp_obj_new_float((mp_float_t)frame->amp),
		mp_obj_new_float((mp_float_t)frame->var),
		mp_obj_new_float((mp_float_t)frame->power),
		mp_obj_new_int_from_uint(frame->floor),
	};

	mp_obj_list_append(MP_OBJ_FROM_PTR(user), mp_obj_new_tuple(9, items));
}

static mp_obj_t zsdr_fsk_rx_fn(size_t n_args, const mp_obj_t *args)
{
	struct zsdr_fsk_rx *fsk_state = rx_of(args[0]);
	mp_buffer_info_t buffer_info;
	mp_int_t start = mp_obj_get_int(args[2]), count_samples = mp_obj_get_int(args[3]);
	mp_obj_t out = mp_obj_new_list(0, NULL);

	ARG_UNUSED(n_args);
	mp_get_buffer_raise(args[1], &buffer_info, MP_BUFFER_READ);
	if (((uintptr_t)buffer_info.buf & 1U) != 0U || start < 0 || count_samples < 0 ||
	    (size_t)(start + count_samples) > buffer_info.len / 4U) {
		mp_raise_ValueError(MP_ERROR_TEXT("fsk_rx: samples outside the buffer"));
	}
	zsdr_fsk_rx_process(fsk_state, (const int16_t *)buffer_info.buf + 2 * start,
			    (size_t)count_samples, emit, MP_OBJ_TO_PTR(out));
	return out;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_fsk_rx_obj, 4, 4, zsdr_fsk_rx_fn);

static mp_obj_t zsdr_fsk_rx_reset_fn(mp_obj_t state_buf)
{
	zsdr_fsk_rx_reset(rx_of(state_buf));
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_1(zsdr_fsk_rx_reset_obj, zsdr_fsk_rx_reset_fn);

static mp_obj_t zsdr_fsk_rx_state_fn(mp_obj_t state_buf)
{
	return mp_obj_new_int_from_uint(zsdr_fsk_rx_state(rx_of(state_buf)));
}
MP_DEFINE_CONST_FUN_OBJ_1(zsdr_fsk_rx_state_obj, zsdr_fsk_rx_state_fn);

static mp_obj_t zsdr_fsk_mod_fn(size_t n_args, const mp_obj_t *args)
{
	mp_buffer_info_t data, taps, out;
	mp_int_t nbits = mp_obj_get_int(args[1]), sps = mp_obj_get_int(args[2]);
	float phase = (float)mp_obj_get_float(args[7]);

	ARG_UNUSED(n_args);
	mp_get_buffer_raise(args[0], &data, MP_BUFFER_READ);
	mp_get_buffer_raise(args[3], &taps, MP_BUFFER_READ);
	mp_get_buffer_raise(args[6], &out, MP_BUFFER_WRITE);
	if (nbits < 0 || (size_t)nbits > 8U * data.len || sps < 2 ||
	    sps > (mp_int_t)ZSDR_FSK_SPS_MAX || ((uintptr_t)taps.buf & 3U) != 0U ||
	    ((uintptr_t)out.buf & 1U) != 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("fsk_mod arguments"));
	}
	size_t written_samples =
		zsdr_fsk_mod(data.buf, (size_t)nbits, (uint32_t)sps, taps.buf, taps.len / 4U,
			     (float)mp_obj_get_float(args[4]), (float)mp_obj_get_float(args[5]),
			     out.buf, out.len / 4U, &phase);

	if (written_samples == 0U && nbits > 0) {
		mp_raise_ValueError(MP_ERROR_TEXT("fsk_mod: out too small"));
	}
	memset((uint8_t *)out.buf + 4U * written_samples, 0, out.len - 4U * written_samples);
	mp_obj_t items[2] = {mp_obj_new_int_from_uint(written_samples),
			     mp_obj_new_float((mp_float_t)phase)};

	return mp_obj_new_tuple(2, items);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_fsk_mod_obj, 8, 8, zsdr_fsk_mod_fn);
