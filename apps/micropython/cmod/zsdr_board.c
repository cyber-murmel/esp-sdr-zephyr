/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The zsdr module's board functions, the same wherever the radio is: the launcher's next app
 * and home gesture (the knob, a key held, or a touch screen's top left corner held), the display's
 * size, the reset reason, and the sample format converters. modzsdr.c (the S3), zsdr_mp_radio.c (the P4, the ESP32) and zsdr_c5.c
 * (the C5: no knob, no display) put them in their module tables (zsdr_board.h), and share the
 * helpers of their radio bindings. The SD card, where there is one, is never formatted.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/display.h>
#include <zephyr/fs/fs.h>
#include <zephyr/init.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#if defined(CONFIG_SHELL_BACKEND_DUMMY)
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_dummy.h>
#endif
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/reboot.h>

#include <esp_system.h>

#include "py/mphal.h"
#include "py/obj.h"
#include "py/runtime.h"
#include "shared/runtime/interrupt_char.h"

#include "zsdr_board.h"
#include "zsdr_mon.h"

/*
 * ---- the launcher (modules/launcher.py) ----
 *
 * The app to start survives the soft reset launcher.start() makes, outside the heap. Holding
 * the knob (the LVGL encoder's switch, or APP_HOME_CODE on keys that drive LVGL as a keypad) for
 * KNOB_HOME_MS ends what runs as Ctrl-C does, flagged so that the launcher shows its menu
 * rather than the REPL. When no Ctrl-C can help (the REPL waits for input, keyboard interrupts
 * are off, what runs ignored a hold KNOB_AGAIN_MS ago), holding the knob restarts the board.
 * A hold counts for the launcher for KNOB_FRESH_MS: a hold whose Ctrl-C an app swallowed does
 * not turn a later Ctrl-C from the console into one.
 */

#define KNOB_HOME_MS  1500
#define KNOB_AGAIN_MS 5000
#define KNOB_FRESH_MS 15000
#define KNOB_NODE     DT_COMPAT_GET_ANY_STATUS_OKAY(zephyr_lvgl_encoder_input)
#define KEYPAD_NODE   DT_COMPAT_GET_ANY_STATUS_OKAY(zephyr_lvgl_keypad_input)

#define POINTER_NODE  DT_COMPAT_GET_ANY_STATUS_OKAY(zephyr_lvgl_pointer_input)

#if DT_NODE_EXISTS(KNOB_NODE)
#define HOME_CODE DT_PROP(KNOB_NODE, button_input_code)
#elif DT_NODE_EXISTS(KEYPAD_NODE) || DT_NODE_EXISTS(POINTER_NODE)
#define HOME_CODE CONFIG_APP_HOME_CODE
#endif

/* A touch screen is its own knob: the top left corner of this size, held, goes home too. */
#define HOME_CORNER_PX 72

static char next_app[128];
static atomic_t knob_home;
static int64_t knob_time;

#ifdef HOME_CODE
static void knob_held(struct k_work *work)
{
	int64_t now = k_uptime_get();

	ARG_UNUSED(work);
	if (mp_interrupt_char < 0 ||
	    (atomic_get(&knob_home) != 0 && now - knob_time < KNOB_AGAIN_MS)) {
		sys_reboot(SYS_REBOOT_COLD);
	}
	knob_time = now;
	(void)atomic_set(&knob_home, 1);
	mp_hal_signal_event();
	mp_sched_keyboard_interrupt();
}

static K_WORK_DELAYABLE_DEFINE(knob_work, knob_held);

static void knob_input(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);
	if (evt->type != INPUT_EV_KEY || evt->code != HOME_CODE) {
		return;
	}
	if (evt->value != 0) {
		(void)k_work_reschedule(&knob_work, K_MSEC(KNOB_HOME_MS));
	} else {
		(void)k_work_cancel_delayable(&knob_work);
	}
}
INPUT_CALLBACK_DEFINE(NULL, knob_input, NULL);

#if DT_NODE_EXISTS(POINTER_NODE)
static void corner_input(struct input_event *evt, void *user_data)
{
	static int32_t touch_x_px, touch_y_px;
	static bool held;

	ARG_UNUSED(user_data);
	if (evt->type == INPUT_EV_ABS) {
		if (evt->code == INPUT_ABS_X) {
			touch_x_px = evt->value;
		} else if (evt->code == INPUT_ABS_Y) {
			touch_y_px = evt->value;
		}
		return;
	}
	if (evt->type != INPUT_EV_KEY || evt->code != INPUT_BTN_TOUCH) {
		return;
	}
	/* A touch repeats while it lasts: a finger that slides out cancels. */
	bool in_corner =
		evt->value != 0 && touch_x_px < HOME_CORNER_PX && touch_y_px < HOME_CORNER_PX;

	if (in_corner && !held) {
		(void)k_work_reschedule(&knob_work, K_MSEC(KNOB_HOME_MS));
	} else if (!in_corner && held) {
		(void)k_work_cancel_delayable(&knob_work);
	}
	held = in_corner;
}
INPUT_CALLBACK_DEFINE(NULL, corner_input, NULL);
#endif
#endif

void zsdr_board_init(void)
{
	(void)atomic_clear(&knob_home);
#if defined(CONFIG_DISPLAY_ESP32_LCD_RGB)
	/* The backlight is the driver's, and the LVGL binding's init does not ask for it. */
	(void)display_blanking_off(DEVICE_DT_GET(DT_CHOSEN(zephyr_display)));
#endif
}

#if DT_NODE_EXISTS(DT_NODELABEL(sd_fs))
FS_FSTAB_DECLARE_ENTRY(DT_NODELABEL(sd_fs));

/* The SD card (fstab sd_fs): one that does not mount is left alone, never formatted
 * (FS_FATFS_MOUNT_MKFS formats the other volumes on first use, and fat_fs.c refuses the
 * property while it does); before MicroPython mounts the volumes. */
static int sd_no_format(void)
{
	FS_FSTAB_ENTRY(DT_NODELABEL(sd_fs)).flags |= FS_MOUNT_FLAG_NO_FORMAT;
	return 0;
}
SYS_INIT(sd_no_format, APPLICATION, 0);
#endif

/* ---- the radio's bindings ---- */

void zsdr_check(int ret)
{
	if (ret < 0) {
		mp_raise_OSError(-ret);
	}
}

void *zsdr_buffer(mp_obj_t obj, size_t *len, mp_uint_t flags, size_t align)
{
	mp_buffer_info_t buffer_info;

	mp_get_buffer_raise(obj, &buffer_info, flags);
	if (((uintptr_t)buffer_info.buf & (align - 1U)) != 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("unaligned buffer"));
	}
	*len = buffer_info.len;
	return buffer_info.buf;
}

void zsdr_gen_from(struct zsdr_gen *gen, mp_obj_t tuple_obj)
{
	mp_obj_t *items;
	size_t len;

	mp_obj_get_array(tuple_obj, &len, &items);
	if (len != 5) {
		mp_raise_ValueError(MP_ERROR_TEXT("gen: (wave, cycles, amp, dc_i, dc_q)"));
	}
	mp_int_t wave = mp_obj_get_int(items[0]);

	/* gnuradio.analog's GR_CONST_WAVE .. GR_SAW_WAVE are 100 .. 105. */
	gen->wave = (enum zsdr_wave)(wave >= 100 ? wave - 100 : wave);
	gen->cycles = (float)mp_obj_get_float(items[1]);
	gen->amp = (float)mp_obj_get_float(items[2]);
	gen->dc_i = (float)mp_obj_get_float(items[3]);
	gen->dc_q = (float)mp_obj_get_float(items[4]);
}

/* fc32_to_sc16(src, dst, scale): float32 pairs times scale to clipped int16 pairs, as many as
 * both hold; returns that count of samples. */
static mp_obj_t zsdr_fc32_to_sc16(mp_obj_t src_in, mp_obj_t dst_in, mp_obj_t scale_in)
{
	mp_buffer_info_t src, dst;
	float scale = (float)mp_obj_get_float(scale_in);

	mp_get_buffer_raise(src_in, &src, MP_BUFFER_READ);
	mp_get_buffer_raise(dst_in, &dst, MP_BUFFER_WRITE);
	size_t element_count = MIN(src.len / 4U, dst.len / 2U) & ~1U;
	const float *src_floats = src.buf;
	int16_t *dst_samples = dst.buf;

	if ((((uintptr_t)src_floats) & 3U) != 0U || (((uintptr_t)dst_samples) & 1U) != 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("unaligned buffer"));
	}
	for (size_t k = 0; k < element_count; k++) {
		float scaled = src_floats[k] * scale;

		dst_samples[k] =
			(int16_t)(scaled > 32767.0f ? 32767
						    : (scaled < -32767.0f ? -32767 : (int)scaled));
	}
	return mp_obj_new_int_from_uint(element_count / 2U);
}
MP_DEFINE_CONST_FUN_OBJ_3(zsdr_fc32_to_sc16_obj, zsdr_fc32_to_sc16);

/* sc16_to_fc32(src, dst, scale): as many pairs as both hold; returns that count. */
static mp_obj_t zsdr_sc16_to_fc32(mp_obj_t src_in, mp_obj_t dst_in, mp_obj_t scale_in)
{
	mp_buffer_info_t src, dst;
	float scale = (float)mp_obj_get_float(scale_in);

	mp_get_buffer_raise(src_in, &src, MP_BUFFER_READ);
	mp_get_buffer_raise(dst_in, &dst, MP_BUFFER_WRITE);
	size_t element_count = MIN(src.len / 2U, dst.len / 4U);
	const int16_t *src_samples = src.buf;
	float *dst_floats = dst.buf;

	if ((((uintptr_t)src_samples) & 1U) != 0U || (((uintptr_t)dst_floats) & 3U) != 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("unaligned buffer"));
	}
	for (size_t k = 0; k < element_count; k++) {
		dst_floats[k] = (float)src_samples[k] * scale;
	}
	return mp_obj_new_int_from_uint(element_count / 2U);
}
MP_DEFINE_CONST_FUN_OBJ_3(zsdr_sc16_to_fc32_obj, zsdr_sc16_to_fc32);

/* display_size() -> (width, height): the panel LVGL draws on (chosen zephyr,display), (0, 0)
 * without one. Known before LVGL starts, for the layouts; a panel turned by 90 or 270 degrees
 * (the MCH2022 badge's ILI9341: 240x320 at rotation 90) is as wide as its height. */
#if DT_HAS_CHOSEN(zephyr_display)
#define DISPLAY_TURNED (DT_PROP_OR(DT_CHOSEN(zephyr_display), rotation, 0) % 180 == 90)
#define DISPLAY_W (DISPLAY_TURNED ? DT_PROP(DT_CHOSEN(zephyr_display), height)                     \
				  : DT_PROP(DT_CHOSEN(zephyr_display), width))
#define DISPLAY_H (DISPLAY_TURNED ? DT_PROP(DT_CHOSEN(zephyr_display), width)                      \
				  : DT_PROP(DT_CHOSEN(zephyr_display), height))
#else
#define DISPLAY_W 0
#define DISPLAY_H 0
#endif

static mp_obj_t zsdr_display_size(void)
{
	mp_obj_t size[2] = {MP_OBJ_NEW_SMALL_INT(DISPLAY_W), MP_OBJ_NEW_SMALL_INT(DISPLAY_H)};

	return mp_obj_new_tuple(2, size);
}
MP_DEFINE_CONST_FUN_OBJ_0(zsdr_display_size_obj, zsdr_display_size);

/* has_touch() -> bool: LVGL's pointer is a touch screen: rows a finger can hit. */
static mp_obj_t zsdr_has_touch(void)
{
	return mp_obj_new_bool(DT_NODE_EXISTS(POINTER_NODE));
}
MP_DEFINE_CONST_FUN_OBJ_0(zsdr_has_touch_obj, zsdr_has_touch);

#if ZSDR_PANEL_BLANK
/* panel_quiet([on]) -> bool: whether bursts wait for the panel's blanking (zsdr_mon.h). */
static mp_obj_t zsdr_panel_quiet_fn(size_t n_args, const mp_obj_t *args)
{
	if (n_args > 0) {
		zsdr_panel_quiet = mp_obj_is_true(args[0]);
	}
	return mp_obj_new_bool(zsdr_panel_quiet);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_panel_quiet_obj, 0, 1, zsdr_panel_quiet_fn);
#endif

/* reset_reason() -> str: why the chip last started (esp_reset_reason()). Catches what crash()
 * cannot: power-on, brownout, the hardware watchdogs, a USB or JTAG reset. */
static mp_obj_t zsdr_reset_reason(void)
{
	static const char *const names[] = {
		"unknown", "power-on", "external pin", "software", "panic", "interrupt watchdog",
		"task watchdog", "other watchdog", "deep sleep", "brownout", "sdio", "usb", "jtag",
		"efuse", "power glitch", "cpu lockup",
	};
	unsigned int reason = (unsigned int)esp_reset_reason();

	return mp_obj_new_str_from_cstr(reason < ARRAY_SIZE(names) ? names[reason] : "?");
}
MP_DEFINE_CONST_FUN_OBJ_0(zsdr_reset_reason_obj, zsdr_reset_reason);

/* next_app([path]) -> str: with a path, the app main.py starts after the next soft reset;
 * without, that app ("" for none), forgotten. */
static mp_obj_t zsdr_next_app(size_t n_args, const mp_obj_t *args)
{
	char out[sizeof(next_app)];
	const char *path;
	size_t len;

	if (n_args == 0) {
		/* Forgotten first: whatever the string does, the next soft reset starts the menu. */
		strcpy(out, next_app);
		next_app[0] = '\0';
		return mp_obj_new_str_from_cstr(out);
	}
	if (!mp_obj_is_str(args[0])) {
		mp_raise_TypeError(MP_ERROR_TEXT("path must be a str"));
	}
	path = mp_obj_str_get_data(args[0], &len);
	if (len >= sizeof(next_app) || memchr(path, '\0', len) != NULL) {
		mp_raise_ValueError(MP_ERROR_TEXT("path too long or with a NUL"));
	}
	memcpy(next_app, path, len);
	next_app[len] = '\0';
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_next_app_obj, 0, 1, zsdr_next_app);

/* home() -> bool: the knob was held since the last call, recently enough that the Ctrl-C
 * which ended the app was the knob's: "back to the launcher". */
static mp_obj_t zsdr_home(void)
{
	bool held = atomic_clear(&knob_home) != 0;

	return mp_obj_new_bool(held && k_uptime_get() - knob_time < KNOB_FRESH_MS);
}
MP_DEFINE_CONST_FUN_OBJ_0(zsdr_home_obj, zsdr_home);

/*
 * shift() -> bool: a Shift key is held (a keyboard that reports INPUT_KEY_LEFTSHIFT or
 * INPUT_KEY_RIGHTSHIFT); LVGL's keypad does not carry modifiers, the GUI's sliders take
 * bigger steps with it.
 */
static atomic_t shift_keys;

#ifdef CONFIG_INPUT
static void shift_input(struct input_event *evt, void *user_data)
{
	atomic_val_t bit;

	ARG_UNUSED(user_data);
	if (evt->type != INPUT_EV_KEY) {
		return;
	}
	if (evt->code == INPUT_KEY_LEFTSHIFT) {
		bit = BIT(0);
	} else if (evt->code == INPUT_KEY_RIGHTSHIFT) {
		bit = BIT(1);
	} else {
		return;
	}
	if (evt->value != 0) {
		(void)atomic_or(&shift_keys, bit);
	} else {
		(void)atomic_and(&shift_keys, ~bit);
	}
}
INPUT_CALLBACK_DEFINE(NULL, shift_input, NULL);
#endif

static mp_obj_t zsdr_shift(void)
{
	return mp_obj_new_bool(atomic_get(&shift_keys) != 0);
}
MP_DEFINE_CONST_FUN_OBJ_0(zsdr_shift_obj, zsdr_shift);

#if defined(ZSDR_STACKS)
/* stacks() -> (python stack, its peak, flash worker's stack, its peak, libc arena free, libc arena allocated) in bytes:
 * the numbers the stack sizes and the arena's use come from */
static mp_obj_t zsdr_stacks(void)
{
	size_t stack_sizes[6] = {0};
	mp_obj_t items[6];

	ZSDR_STACKS(stack_sizes);
	for (int i = 0; i < 6; i++) {
		items[i] = mp_obj_new_int_from_uint(stack_sizes[i]);
	}
	return mp_obj_new_tuple(6, items);
}
MP_DEFINE_CONST_FUN_OBJ_0(zsdr_stacks_obj, zsdr_stacks);
#endif

#if defined(ZSDR_SHELL_RUN)
/* shell(cmd) -> str: a command of the host's Zephyr shell, run by the host (ZSDR_SHELL_RUN: apps/multiapp, ESP32-S31, on a
 * worker, since MicroPython's own thread must not touch the flash); what it printed. */
#define ZSDR_SHELL_OUT 2048
static mp_obj_t zsdr_shell(mp_obj_t cmd_in)
{
	const char *cmd = mp_obj_str_get_str(cmd_in);
	char *buf = m_new(char, ZSDR_SHELL_OUT);
	size_t len = 0;
	int ret;
	mp_obj_t out;

	ret = ZSDR_SHELL_RUN(cmd, buf, ZSDR_SHELL_OUT, &len);
	if (ret < 0 && len == 0) {
		m_del(char, buf, ZSDR_SHELL_OUT);
		mp_raise_OSError(-ret);
	}
	out = mp_obj_new_str(buf, len);
	m_del(char, buf, ZSDR_SHELL_OUT);
	return out;
}
#elif defined(CONFIG_SHELL_BACKEND_DUMMY)
/* shell(cmd) -> str: run a shell command on the dummy backend, return what it printed. The
 * port's zephyr.shell_exec() needs the serial backend, which the REPL's console cannot share. */
static mp_obj_t zsdr_shell(mp_obj_t cmd_in)
{
	const char *cmd = mp_obj_str_get_str(cmd_in);
	const struct shell *sh = shell_backend_dummy_get_ptr();
	size_t len = 0;
	const char *out;
	int ret;

	if (sh == NULL) {
		mp_raise_OSError(ENODEV);
	}
	shell_backend_dummy_clear_output(sh);
	ret = shell_execute_cmd(sh, cmd);
	out = shell_backend_dummy_get_output(sh, &len);
	if (ret < 0 && len == 0) {
		mp_raise_OSError(-ret);
	}
	return mp_obj_new_str(out, len);
}
#endif
#if defined(ZSDR_SHELL_RUN) || defined(CONFIG_SHELL_BACKEND_DUMMY)
MP_DEFINE_CONST_FUN_OBJ_1(zsdr_shell_obj, zsdr_shell);
#endif
