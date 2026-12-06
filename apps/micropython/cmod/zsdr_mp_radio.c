/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The zsdr module, as modzsdr.c is on the S3, for a radio behind zsdr_remote.h: on the
 * ESP32-P4 of the WHY2025 badge the badge's ESP32-C6, running apps/osmosdr (serial variant) behind a link
 * (zsdr_remote.c), CPU-paced: no offset tuning, 8-bit samples; on the classic ESP32 of the
 * MCH2022 badge the chip's own radio (zsdr_local.c), which captures bursts only: its stream
 * rates are decimated bursts with gaps between them, its snapshots come from bursts, and it
 * transmits a carrier only (a generated tone or constant; no TX_STREAM_MAX: the launcher hides
 * the apps that send samples). The ESP32-S31's radio is on the chip as well; it also plays a
 * buffer once, inside tx_start (tx_busy() is False on return, as on the C5), with TX_BUFFERS,
 * or with repeat=True loops it through its DAC engine until tx_stop() or count samples: at most
 * 32768 words at a DAC rate a whole multiple of rate (409 pairs at 250 kS/s). Its streams into a
 * buffer at 250 and 125 kS/s have no gaps (the dump ring on CPU 1, captured at 10 MS/s).
 *
 *   init()                     opens the link, reads the radio's description
 *   tune(hz, offset=True)      the centre at hz (the S31's streams keep the LO 5 MHz below it;
 *                              offset is ignored); returns the centre tuned. An int is exact,
 *                              a float rounded to the kHz. OSError(ERANGE) where the radio
 *                              refuses the LO or its PLL's VCO ends outside its window (the
 *                              radio is then back where it was)
 *   freq_range() -> (lo, hi)   the limits in the radio's description, in Hz: on the S31 what
 *                              every kind of run reaches; on the P4 and the classic ESP32 only
 *                              the library's software limits (100 MHz to 6 GHz), much wider
 *                              than the PLL locks (zsdr.h)
 *   rx_gain([index]), rx_gain_max(), rx_bandwidth(hz), channel_bw(mode) (ignored)
 *   radio_state() -> dict      the radio's settings as it reports them (mode, freq, centre,
 *                              rx_gain, tx_gain, rate, bits, bandwidth, locked: whether the
 *                              PLL's VCO is in its window, None where the radio does not
 *                              tell: its chip or firmware does not check); after an app ends
 *                              they are the radio's start settings again
 *   temp() -> float            the radio chip's die temperature in degC (OSError without a
 *                              sensor); over the link it briefly stops a running stream, read
 *                              it between runs
 *   RATES (the S31 and the ESP32: every rate the chip's chain reaches exactly, zsdr_rates.h;
 *                              P4: the C6's), BURST_RATES (P4: 80, 40 MS/s, bursts of up to
 *                              16380 samples at 80 MS/s; ESP32: 80, 40, 16 MS/s; S31: 80, 40,
 *                              20; contiguous within a burst only, full scale 16384 as on the
 *                              S3), FULL_SCALE (P4 streams: 128, ESP32: 16384),
 *                              MON_SAMPLES, TX_PREBUF_S
 *   rx_start(rate, buf=None, count=0, offset=True, monitor=False, wrap=False)
 *                              capture into buf (int16 I, Q; wrap: a ring), count samples
 *                              (0: endless); the monitor (rx_latest()) sees every sample
 *   rx_stop(), rx_busy(), rx_wait([ms]), rx_count(), rx_stats()
 *   tx_start(rate, hz, gain, buf=None, count=0, scale=1.0, gen=None, repeat=False) -> centre
 *                              play buf (int16 I, Q) once or repeat, or the generator gen
 *                              (wave, cycles, amp, dc_i, dc_q); count samples then stop
 *   tx_gen(*gen), tx_scale(scale)  change what plays
 *   tx_stop(), tx_busy(), tx_wait([ms]), tx_stats(), tx_gain_max(), TX_RATE_MAX (bursts),
 *                              TX_STREAM_MAX (gapless streams); on the S31 tx_stats() also
 *                              has the last burst's late (writes a whole period late),
 *                              late_max (CPU cycles) and missing
 *   trig_start(ratio=8, post=TRIG_SAMPLES // 2), trig_stop()
 *                              triggered snapshots: TRIG_SAMPLES at TRIG_RATE (80 MS/s) around
 *                              each burst ratio times the quiet power, post of them after it
 *   trig_get(buf, after=0) -> (seq, trig) or None
 *                              the newest snapshot (int8 I, Q, 2 * TRIG_SAMPLES bytes) unless
 *                              its seq is after; trig: samples before the trigger
 *   trig_stats()               snapshots, broken (a block lost)
 *   gapless_start(ratio=8, level=0, pre=1, post=1, budget=2000000, gain_servo=False,
 *                 monitor=True, channels=0, open_db=6, half=False)
 *                              P4: the whole 80 MHz without a gap (the C6's gapless
 *                              stream, its default build), or with half 40 MHz at 40 MS/s
 *                              (every other sample, an analog filter before it: +-25 MHz
 *                              folds in 15 to 25 dB down), the 10 us windows ratio times the
 *                              quiet power (or past a fixed level) and pre / post of them
 *                              around, at most budget bytes a second; monitor: their samples to
 *                              rx_latest() (full scale 16384); channels (16, 20, 32, 40, 64,
 *                              80): the channelizer and burst detector (zsdr_gl.c), opening open_db
 *                              over a channel's floor. OSError EOPNOTSUPP from a C6 without the
 *                              mode
 *   gapless_stop(), gapless_stats() -> dict
 *   chan_power(power, floor=None, peak=None, open=None) -> blocks
 *                              per channel (float32 arrays, the lowest frequency first) since
 *                              the last call: mean, floor, peak power (dB of a full-scale
 *                              carrier), share of blocks open; the blocks that took
 *   chan_bursts() -> [(offset_hz, start_s, length_s, peak_db)]   bursts ended since the last
 *                              call
 *   chan_spectrum(out) -> bins a row of the band's spectrum made of the bursts found since the
 *                              last call, each at its channel, over the channels' floors
 *                              (zsdr_gl_spectrum(): dB of a full-scale carrier, the lowest
 *                              frequency first, 8 bins a channel) into out (float32, up to
 *                              CHAN_SPEC_MAX entries); 0 without a channelizer
 *   GAPLESS_RATE               80 MS/s; half of it with gapless_start(half=True)
 *   channelize(snap, nfft, mean=None, peak=None, image=None, lo=-100, hi=-20) -> frames
 *                              (zsdr_chan.c)
 *   fb_image(fb, stride, x, y, w, h, image, cols, palette)   draws channelize()'s image
 *   stretch(src, dst)          src's floats over dst's entries (screen columns)
 *   scan_hop(src, segs, recent, maxh, avg, floor, alpha, rise=1.0, corr=None, frames=0,
 *            clip_max=-1) -> (clipped, peak_max, floor_mean)
 *                              the Scan app's hop: a burst's spectrum (frames of 256,
 *                              Blackman-Harris, fixed point, zsdr_scan.c) folded into the
 *                              panorama's arrays along segs (zsdr_gui.c); not on the
 *                              classic ESP32 (no lock flag, its fixed gain unverified)
 *   scan_start(src, frames=0) -> bool, scan_wait(src=None)
 *                              src's spectrum on the second CPU while the first tunes on
 *                              (scan_hop() of the same src folds it; False: no second CPU,
 *                              scan_hop() makes it); wait until the worker is done with src
 *                              (any, without one) before capturing into it again. A
 *                              continuous capture on the second CPU holds it until it stops
 *   scan_q8(src, dst)          dB floats to bytes in 0.5 dB steps (a history row)
 *   RADIO                      the radio chip: "esp32c6" (the P4's), "esp32s31", "esp32"
 *   fsk_rx_init(), fsk_rx(), fsk_rx_reset(), fsk_rx_state(), fsk_mod()   (zsdr_link.c)
 *   pcap_new(), pcap_tune(), pcap_feed(), pcap_flush(), pcap_stats(), pcap_take(),
 *   pcap_pending(), pcap_dissect(), pcapng_head(), pcapng_epb()
 *                              the Pcap app's packet capture and pcapng (zsdr_pcap.c); with
 *                              its engine (the S31's ring stage, the P4's link) also
 *                              pcap_start(state), pcap_take_pkts() and pcap_stop() (on the P4
 *                              pcap_start(state, ring) and PCAP_RING_MIN)
 *   psd(), iq_cols(), fb_trace(), fb_wf_row(), fb_scroll(), fb_wf_compose(), fb_points(),
 *   rx_latest()
 *                              (zsdr_gui.c)
 *   fc32_to_sc16(), sc16_to_fc32(), display_size(), has_touch(), reset_reason(),
 *   next_app([path]), home(), shift()   (zsdr_board.c)
 *   panel_quiet([on]) -> bool  S31 with a panel: whether a burst with a multiple of the PSRAM
 *                              clock in or near its band, or its image, waits for the panel's
 *                              vertical blanking, out of its PSRAM reads (one burst a frame
 *                              then); on sets it, until the next app
 *   crash() -> dict or None    P4: what ended the previous boot (zsdr_crash.c, as on the S3)
 *   claim(mnt), release(mnt)   no-ops: the volumes are not USB drives here
 *   shell(cmd) -> str          a Zephyr shell command (mcuboot confirm, ...)
 *   c6_update(force=False)     WHY2025 P4: the C6 on the image this one carries (zsdr_c6_flash.h)
 *   usb_to_c6(seconds=60)      WHY2025 P4: USB-C port J8 to the ESP32-C6's USB-Serial-JTAG
 *                              (esptool) for that long, then back to this chip's REPL and DFU
 *                              (zsdr_usb.c)
 *   request(req, value=0, data=None, n_in=0) -> bytes or None
 *                              one protocol request to the radio (zsdr_proto.h; on the ESP32
 *                              the subset zsdr_local.c takes); n_in > 0 asks for that many
 *                              bytes back; a negative status raises OSError
 *   lte_detect(buf, fs, lo_hz, ...) -> dict or None, iq_power(buf, count=0)
 *                              the LTE crystal calibration's estimator on a capture
 *                              (zsdr_mp_lte.c); modules/ltecal.py measures the radio's crystal
 *                              with it and keeps the result
 *
 * Memory: the Python heap is CONFIG_APP_MP_PSRAM_HEAP_KB of PSRAM, added at every start; LVGL
 * allocates from it too (CONFIG_LV_Z_MEM_POOL_MICROPYTHON).
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zsdr/zsdr_place.h>

#ifdef CONFIG_LVGL
#include <lvgl.h>
#endif

#include "py/gc.h"
#include "py/mperrno.h"
#include "py/mphal.h"
#include "py/obj.h"
#include "py/runtime.h"

#include "zsdr_board.h"
#include "zsdr_defs.h"
#include "zsdr_gui.h"
#include "zsdr_mp_lte.h"
#include "zsdr_mon.h"
#include "zsdr_pcap.h"
#include "zsdr_mp_prof.h"
#include "zsdr_remote.h"
#include "zsdr_mp_rx.h"

#if defined(CONFIG_ZSDR)
/* The radio on the chip (zsdr_local.c): bursts, and streams decimated from them. */
#define RADIO_LINKED 0
#define FULL_SCALE 16384
/* Transmit is a carrier, which any rate holds, or on the S31 a burst from a buffer. */
#define RATE_MAX_HZ 250000
#include "zsdr_rates.h"
#define RX_RATE_ITEM(hz) MP_ROM_INT(hz),
#define RX_RATE_MAX_ITEM(hz) (hz) > 0 ? (hz) :
/* The fastest of zsdr_rates.h: its first. */
#define RX_RATE_MAX_HZ (ZSDR_LOCAL_RATES(RX_RATE_MAX_ITEM) 0)
#else
/* The radio behind a link: transmit and triggered snapshots too. */
#define RADIO_LINKED 1
#include "zsdr_usb.h"
#if defined(CONFIG_SOC_SERIES_ESP32P4)
/* The gapless stream and its channelizer (the badge's C6 over SDIO, zsdr_gl.c). */
#define HAVE_GAPLESS 1
#include "zsdr_gl.h"
#endif

/* 8-bit samples from the C6, carried as int16. */
#define FULL_SCALE 128
#define RATE_MAX_HZ 250000
/* Receive: over SDIO the C6 offers up to 2 MS/s (8-bit items above 250 kS/s). */
#if DT_NODE_EXISTS(DT_CHOSEN(zsdr_link_sdio))
#define RX_RATE_MAX_HZ 2000000
#define RX_RATE_COUNT 8
#else
#define RX_RATE_MAX_HZ RATE_MAX_HZ
#define RX_RATE_COUNT 5
#endif
/* Gapless streams: the 5 Mbaud link carried some 194 kS/s of the 250 kS/s asked (bursts fit
 * the radio's ring and play from its prebuffer). */
#define STREAM_MAX_HZ 125000
/* The radio's native burst rate (ZSDR_REQ_CAPTURE_BURST). */
#define BURST_HZ 80000000
#endif

/* The buffers the link reads or writes, kept alive meanwhile. */
MP_REGISTER_ROOT_POINTER(mp_obj_t zsdr_rx_buf);
MP_REGISTER_ROOT_POINTER(mp_obj_t zsdr_tx_buf);

static uint8_t psram_heap[CONFIG_APP_MP_PSRAM_HEAP_KB * 1024] ZSDR_DATA(BULK, psram_heap)
	__aligned(16);

static const struct zsdr_info *radio;

static void need_radio(void)
{
	if (radio == NULL) {
		zsdr_check(zsdr_remote_init(&radio));
	}
}

/* ---- radio settings ---- */

static mp_obj_t zsdr_mp_init(void)
{
	need_radio();
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_init_obj, zsdr_mp_init);

/*
 * Exact Hz from an int. A float (single precision: 256 Hz apart at 2.4 GHz, 2405e6 is
 * 2404999936) to the nearest kHz, the LO's step: truncated, the C6 tuned 2404 MHz plus a 1000 kHz
 * offset, a second retune.
 */
static uint64_t hz_of(mp_obj_t freq_obj)
{
	int64_t want = mp_obj_is_int(freq_obj)
			       ? mp_obj_get_ll(freq_obj)
			       : (int64_t)llroundf((float)mp_obj_get_float(freq_obj) / 1e3f) * 1000;

	if (want < 0) {
		mp_raise_ValueError(MP_ERROR_TEXT("frequency out of range"));
	}
	return (uint64_t)want;
}

/*
 * The frequency the radio last took (tune(), tx_start()); 0 when unknown: before any, after an
 * app ends (the radio goes back to its start settings), and after something else moved it.
 */
static uint64_t took_hz;

static int set_freq(uint64_t freq_hz)
{
	uint8_t freq_le[8];

	sys_put_le64(freq_hz, freq_le);
	return zsdr_remote_request(ZSDR_REQ_SET_FREQ, 0, freq_le, sizeof(freq_le), NULL, 0);
}

/*
 * The radio's state, status 0 from a device that sends none (ZSDR_STATE_MIN_SIZE): nothing known
 * of the lock.
 */
static void get_state(struct zsdr_state *state)
{
	int ret;

	memset(state, 0, sizeof(*state));
	ret = zsdr_remote_request(ZSDR_REQ_GET_STATE, 0, NULL, 0, state, sizeof(*state));
	zsdr_check(ret < 0 ? ret : ret >= (int)ZSDR_STATE_MIN_SIZE ? 0 : -EPROTO);
	if (ret < (int)sizeof(*state)) {
		state->status = 0;
	}
}

static mp_obj_t zsdr_mp_tune(size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args)
{
	static const mp_arg_t allowed[] = {
		{MP_QSTR_hz, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_offset, MP_ARG_KW_ONLY | MP_ARG_BOOL, {.u_bool = true}},
	};
	mp_arg_val_t args[MP_ARRAY_SIZE(allowed)];
	struct zsdr_state state;
	uint64_t freq_hz;

	mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed), allowed, args);
	need_radio();
	freq_hz = hz_of(args[0].u_obj);
	if (took_hz == 0U) {
		/* Where the radio is: one request an app, not one a tune. */
		get_state(&state);
		if ((state.status & ZSDR_STATUS_LO_UNLOCKED) == 0U) {
			took_hz = sys_le64_to_cpu(state.freq_hz);
		}
	}
	zsdr_check(set_freq(freq_hz));
	get_state(&state);
	/*
	 * A radio behind a link tunes as asked and tells: back to where it was, as a radio on the
	 * chip goes back after a refusal (zsdr_local.c).
	 */
	if ((state.status & ZSDR_STATUS_LO_UNLOCKED) != 0U) {
		if (took_hz != 0U) {
			(void)set_freq(took_hz);
		}
		zsdr_check(-ERANGE);
	}
	took_hz = freq_hz;
	return mp_obj_new_float((mp_float_t)sys_le64_to_cpu(state.center_hz));
}
static MP_DEFINE_CONST_FUN_OBJ_KW(zsdr_tune_obj, 1, zsdr_mp_tune);

static mp_obj_t zsdr_freq_range(void)
{
	mp_obj_t range[2];

	need_radio();
	range[0] = mp_obj_new_int_from_ull(radio->freq_min_hz);
	range[1] = mp_obj_new_int_from_ull(radio->freq_max_hz);
	return mp_obj_new_tuple(2, range);
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_freq_range_obj, zsdr_freq_range);

/* radio_state() -> dict: the radio's settings (struct zsdr_state), as it reports them. */
static mp_obj_t zsdr_radio_state_fn(void)
{
	struct zsdr_state state;
	mp_obj_t state_dict = mp_obj_new_dict(8);

	need_radio();
	get_state(&state);
#define PUT(name, val) mp_obj_dict_store(state_dict, MP_OBJ_NEW_QSTR(MP_QSTR_##name), (val))
	PUT(mode, MP_OBJ_NEW_SMALL_INT(state.mode));
	PUT(bits, MP_OBJ_NEW_SMALL_INT(state.bits));
	PUT(rx_gain, MP_OBJ_NEW_SMALL_INT(state.rx_gain == ZSDR_GAIN_AUTO ? -1 : state.rx_gain));
	PUT(tx_gain, MP_OBJ_NEW_SMALL_INT(state.tx_gain));
	PUT(freq, mp_obj_new_int_from_ull(state.freq_hz));
	PUT(centre, mp_obj_new_int_from_ull(state.center_hz));
	PUT(rate, mp_obj_new_int_from_uint(state.sample_rate_hz));
	PUT(bandwidth, mp_obj_new_int_from_uint(state.bandwidth_hz));
	PUT(locked, (state.status & ZSDR_STATUS_LO_CHECKED) == 0U
			    ? mp_const_none
			    : mp_obj_new_bool((state.status & ZSDR_STATUS_LO_UNLOCKED) == 0U));
#undef PUT
	return state_dict;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_radio_state_obj, zsdr_radio_state_fn);

/* temp() -> float: the radio chip's die temperature in degC. */
static mp_obj_t zsdr_temp_fn(void)
{
	uint8_t temp_le[2];
	int ret;

	need_radio();
	ret = zsdr_remote_request(ZSDR_REQ_GET_TEMP, 0, NULL, 0, temp_le, sizeof(temp_le));
	zsdr_check(ret < 0 ? ret : ret == (int)sizeof(temp_le) ? 0 : -EPROTO);
	return mp_obj_new_float((mp_float_t)(int16_t)sys_get_le16(temp_le) / 10);
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_temp_obj, zsdr_temp_fn);

static mp_obj_t zsdr_rx_gain(size_t n_args, const mp_obj_t *args)
{
	need_radio();
	if (n_args == 0) {
		struct zsdr_state state;

		zsdr_check(
			zsdr_remote_request(ZSDR_REQ_GET_STATE, 0, NULL, 0, &state, sizeof(state)));
		return MP_OBJ_NEW_SMALL_INT(state.rx_gain == ZSDR_GAIN_AUTO ? -1 : state.rx_gain);
	}
	mp_int_t gain = mp_obj_get_int(args[0]);

	zsdr_check(zsdr_remote_request(ZSDR_REQ_SET_RX_GAIN,
				       gain < 0 ? ZSDR_GAIN_AUTO : (uint16_t)gain, NULL, 0, NULL,
				       0));
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_rx_gain_obj, 0, 1, zsdr_rx_gain);

static mp_obj_t zsdr_mp_rx_gain_max(void)
{
	need_radio();
	return MP_OBJ_NEW_SMALL_INT(radio->rx_gain_max);
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_rx_gain_max_obj, zsdr_mp_rx_gain_max);

static mp_obj_t zsdr_mp_tx_gain_max(void)
{
	need_radio();
	return MP_OBJ_NEW_SMALL_INT(radio->tx_gain_max);
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_tx_gain_max_obj, zsdr_mp_tx_gain_max);

static mp_obj_t zsdr_rx_bandwidth(mp_obj_t hz_in)
{
	uint8_t bandwidth_le[4];

	need_radio();
	sys_put_le32((uint32_t)mp_obj_get_int(hz_in), bandwidth_le);
	zsdr_check(zsdr_remote_request(ZSDR_REQ_SET_BANDWIDTH, 0, bandwidth_le,
				       sizeof(bandwidth_le), NULL, 0));
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(zsdr_rx_bandwidth_obj, zsdr_rx_bandwidth);

/* The analog filters follow the radio's own settings: nothing to switch. */
static mp_obj_t zsdr_channel_bw(mp_obj_t mode_in)
{
	ARG_UNUSED(mode_in);
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(zsdr_channel_bw_obj, zsdr_channel_bw);

/* ---- receive ---- */

static mp_obj_t zsdr_rx_start_fn(size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args)
{
	enum { ARG_rate, ARG_buf, ARG_count, ARG_offset, ARG_monitor, ARG_wrap, ARG_fsk };
	static const mp_arg_t allowed[] = {
		{MP_QSTR_rate, MP_ARG_REQUIRED | MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_buf, MP_ARG_OBJ, {.u_obj = mp_const_none}},
		{MP_QSTR_count, MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_offset, MP_ARG_KW_ONLY | MP_ARG_BOOL, {.u_bool = true}},
		{MP_QSTR_monitor, MP_ARG_KW_ONLY | MP_ARG_BOOL, {.u_bool = false}},
		{MP_QSTR_wrap, MP_ARG_KW_ONLY | MP_ARG_BOOL, {.u_bool = false}},
		{MP_QSTR_fsk, MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = mp_const_none}},
	};
	mp_arg_val_t args[MP_ARRAY_SIZE(allowed)];
	mp_buffer_info_t buffer_info = {0};
	int16_t *buf = NULL;
	size_t cap = 0;

	mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed), allowed, args);
	if (args[ARG_fsk].u_obj != mp_const_none) {
		mp_raise_ValueError(MP_ERROR_TEXT("no FSK receiver in the radio"));
	}
	mp_int_t rate = args[ARG_rate].u_int;
#if RADIO_LINKED
	bool burst = rate == BURST_HZ || rate == BURST_HZ / 2;
#else
	bool burst = rate == 80000000 || rate == 40000000 ||
		     rate == (IS_ENABLED(CONFIG_SOC_SERIES_ESP32S31) ? 20000000 : 16000000);
#endif

	if (!burst && (rate <= 0 || rate > RX_RATE_MAX_HZ)) {
		mp_raise_ValueError(MP_ERROR_TEXT("rate: one of RATES or BURST_RATES"));
	}
	if (burst && args[ARG_wrap].u_bool) {
		mp_raise_ValueError(MP_ERROR_TEXT("bursts into a ring: no"));
	}
	need_radio();
	if (args[ARG_buf].u_obj != mp_const_none) {
		mp_get_buffer_raise(args[ARG_buf].u_obj, &buffer_info, MP_BUFFER_WRITE);
		if ((((uintptr_t)buffer_info.buf) & 3U) != 0U || buffer_info.len < 4U) {
			mp_raise_ValueError(MP_ERROR_TEXT("buf: aligned, at least one sample"));
		}
		buf = buffer_info.buf;
		cap = buffer_info.len / 4U;
	}
	MP_STATE_PORT(zsdr_rx_buf) = args[ARG_buf].u_obj;
	if (burst) {
#if RADIO_LINKED
		zsdr_check(zsdr_remote_rx_start_burst(BURST_HZ / 1000000, BURST_HZ / rate, buf, cap,
						      (uint64_t)args[ARG_count].u_int));
#else
		zsdr_check(zsdr_remote_rx_start_burst(rate / 1000000, 1, buf, cap,
						      (uint64_t)args[ARG_count].u_int));
#endif
		return mp_const_none;
	}
	zsdr_check(zsdr_remote_rx_start((uint32_t)rate, buf, cap, (uint64_t)args[ARG_count].u_int,
					args[ARG_wrap].u_bool));
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(zsdr_rx_start_obj, 1, zsdr_rx_start_fn);

static mp_obj_t zsdr_rx_stop_fn(void)
{
	zsdr_remote_rx_stop();
	MP_STATE_PORT(zsdr_rx_buf) = MP_OBJ_NULL;
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_rx_stop_obj, zsdr_rx_stop_fn);

static mp_obj_t zsdr_rx_busy_fn(void)
{
	return mp_obj_new_bool(zsdr_remote_rx_busy());
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_rx_busy_obj, zsdr_rx_busy_fn);

static mp_obj_t zsdr_rx_count_fn(void)
{
	return mp_obj_new_int_from_ull(zsdr_remote_rx_count());
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_rx_count_obj, zsdr_rx_count_fn);

/* Waits for a counted capture to end, up to ms (default: as long as it takes); Ctrl-C stops
 * it. True once it has ended. */
static mp_obj_t zsdr_rx_wait_fn(size_t n_args, const mp_obj_t *args)
{
	mp_int_t timeout = n_args > 0 ? mp_obj_get_int(args[0]) : -1;
	mp_uint_t start_ms = mp_hal_ticks_ms();
	nlr_buf_t nlr;

	if (nlr_push(&nlr) == 0) {
		/* 1 ms a look: nothing wakes the wait when a capture ends (the Scan app waits on
		 * each hop's). */
		while (zsdr_remote_rx_busy() &&
		       (timeout < 0 || mp_hal_ticks_ms() - start_ms < (mp_uint_t)timeout)) {
			mp_event_wait_ms(1);
		}
		nlr_pop();
	} else {
		zsdr_remote_rx_stop();
		MP_STATE_PORT(zsdr_rx_buf) = MP_OBJ_NULL;
		nlr_jump(nlr.ret_val);
	}
	if (!zsdr_remote_rx_busy()) {
		MP_STATE_PORT(zsdr_rx_buf) = MP_OBJ_NULL;
		return mp_const_true;
	}
	return mp_const_false;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_rx_wait_obj, 0, 1, zsdr_rx_wait_fn);

static mp_obj_t zsdr_rx_stats_fn(void)
{
	struct zsdr_remote_rx_stats stats;
	mp_obj_t stats_dict = mp_obj_new_dict(5);

	zsdr_remote_rx_stats(&stats);
#define PUT(name, val) mp_obj_dict_store(stats_dict, MP_OBJ_NEW_QSTR(MP_QSTR_##name), (val))
	PUT(samples, mp_obj_new_int_from_ull(stats.samples));
	PUT(gaps, mp_obj_new_int_from_uint(stats.gaps));
	PUT(gap_samples, mp_obj_new_int_from_ull(stats.gap_samples));
	PUT(overflows, mp_obj_new_int_from_uint(stats.overflows));
	PUT(resyncs, mp_obj_new_int_from_uint(stats.resyncs));
#undef PUT
	return stats_dict;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_rx_stats_obj, zsdr_rx_stats_fn);

/* ---- triggered snapshots ---- */

static mp_obj_t zsdr_trig_start_fn(size_t n_args, const mp_obj_t *pos, mp_map_t *kwargs)
{
	enum { ARG_ratio, ARG_post };
	static const mp_arg_t allowed[] = {
		{MP_QSTR_ratio, MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_post, MP_ARG_INT, {.u_int = ZSDR_TRIG_SAMPLES / 2}},
	};
	mp_arg_val_t args[MP_ARRAY_SIZE(allowed)];
	float ratio = 8.0f;

	mp_arg_parse_all(n_args, pos, kwargs, MP_ARRAY_SIZE(allowed), allowed, args);
	if (args[ARG_ratio].u_obj != MP_OBJ_NULL) {
		ratio = (float)mp_obj_get_float(args[ARG_ratio].u_obj);
	}
	if (!(ratio > 1.0625f) || ratio > 4000.0f || args[ARG_post].u_int <= 0 ||
	    args[ARG_post].u_int >= (mp_int_t)ZSDR_TRIG_SAMPLES) {
		mp_raise_ValueError(MP_ERROR_TEXT("trig_start: ratio above 1, 0 < post < TRIG_SAMPLES"));
	}
	need_radio();
	zsdr_check(zsdr_remote_trig_start((uint16_t)(ratio * 16.0f + 0.5f),
					  (uint32_t)args[ARG_post].u_int));
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(zsdr_trig_start_obj, 0, zsdr_trig_start_fn);

static mp_obj_t zsdr_trig_stop_fn(void)
{
	zsdr_remote_trig_stop();
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_trig_stop_obj, zsdr_trig_stop_fn);

static mp_obj_t zsdr_trig_get_fn(size_t n_args, const mp_obj_t *args)
{
	mp_buffer_info_t buffer_info;
	uint32_t after = n_args > 1 ? (uint32_t)mp_obj_get_int(args[1]) : 0U, seq, trig;

	mp_get_buffer_raise(args[0], &buffer_info, MP_BUFFER_WRITE);
	if (buffer_info.len < 2U * ZSDR_TRIG_SAMPLES) {
		mp_raise_ValueError(MP_ERROR_TEXT("trig_get: buf of 2 * TRIG_SAMPLES bytes"));
	}
	if (!zsdr_remote_trig_get(buffer_info.buf, after, &seq, &trig)) {
		return mp_const_none;
	}
	mp_obj_t items[2] = {mp_obj_new_int_from_uint(seq), mp_obj_new_int_from_uint(trig)};

	return mp_obj_new_tuple(2, items);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_trig_get_obj, 1, 2, zsdr_trig_get_fn);

static mp_obj_t zsdr_trig_stats_fn(void)
{
	struct zsdr_remote_trig_stats stats;
	mp_obj_t stats_dict = mp_obj_new_dict(2);

	zsdr_remote_trig_stats(&stats);
	mp_obj_dict_store(stats_dict, MP_OBJ_NEW_QSTR(MP_QSTR_snapshots),
			  mp_obj_new_int_from_uint(stats.snapshots));
	mp_obj_dict_store(stats_dict, MP_OBJ_NEW_QSTR(MP_QSTR_broken),
			  mp_obj_new_int_from_uint(stats.broken));
	return stats_dict;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_trig_stats_obj, zsdr_trig_stats_fn);

#if defined(HAVE_GAPLESS)
/* ---- gapless receive and its channelizer ---- */

/*
 * gapless_start(ratio=8, level=0, pre=1, post=1, budget=2000000, gain_servo=False,
 *               monitor=True, channels=0, open_db=6)
 */
static mp_obj_t zsdr_gapless_start_fn(size_t n_args, const mp_obj_t *pos, mp_map_t *kwargs)
{
	enum {
		ARG_ratio, ARG_level, ARG_pre, ARG_post, ARG_budget, ARG_gain_servo, ARG_monitor,
		ARG_channels, ARG_open_db, ARG_half
	};
	static const mp_arg_t allowed[] = {
		{MP_QSTR_ratio, MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_level, MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_pre, MP_ARG_INT, {.u_int = 1}},
		{MP_QSTR_post, MP_ARG_INT, {.u_int = 1}},
		{MP_QSTR_budget, MP_ARG_INT, {.u_int = 2000000}},
		{MP_QSTR_gain_servo, MP_ARG_BOOL, {.u_bool = false}},
		{MP_QSTR_monitor, MP_ARG_BOOL, {.u_bool = true}},
		{MP_QSTR_channels, MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_open_db, MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_half, MP_ARG_BOOL, {.u_bool = false}},
	};
	mp_arg_val_t args[MP_ARRAY_SIZE(allowed)];
	struct zsdr_proto_gapless_cfg cfg;
	float ratio = 8.0f, open_db = 6.0f;
	mp_int_t level, pre, post, budget, channels;
	bool half;
	int ret;

	mp_arg_parse_all(n_args, pos, kwargs, MP_ARRAY_SIZE(allowed), allowed, args);
	if (args[ARG_ratio].u_obj != MP_OBJ_NULL) {
		ratio = (float)mp_obj_get_float(args[ARG_ratio].u_obj);
	}
	if (args[ARG_open_db].u_obj != MP_OBJ_NULL) {
		open_db = (float)mp_obj_get_float(args[ARG_open_db].u_obj);
	}
	level = args[ARG_level].u_int;
	pre = args[ARG_pre].u_int;
	post = args[ARG_post].u_int;
	budget = args[ARG_budget].u_int;
	channels = args[ARG_channels].u_int;
	half = args[ARG_half].u_bool;
	if (!(ratio > 1.0625f) || ratio > 4000.0f || level < 0 || pre < 0 || pre > 4 || post < 0 ||
	    post > 4 || budget < 0 || !(open_db > 0.0f)) {
		mp_raise_ValueError(MP_ERROR_TEXT(
			"gapless_start: ratio above 1, level >= 0, pre and post 0 to 4, budget >= 0"));
	}
	need_radio();
	memset(&cfg, 0, sizeof(cfg));
	cfg.ratio_x16 = sys_cpu_to_le16((uint16_t)(ratio * 16.0f + 0.5f));
	cfg.pre = (uint8_t)pre;
	cfg.post = (uint8_t)post;
	cfg.level = sys_cpu_to_le32((uint32_t)level);
	cfg.budget_bps = sys_cpu_to_le32((uint32_t)budget);
	cfg.flags = sys_cpu_to_le16((args[ARG_gain_servo].u_bool ? ZSDR_GAPLESS_F_GAIN_SERVO : 0U) |
				    (level != 0 ? ZSDR_GAPLESS_F_FIXED_THR : 0U) |
				    (half ? ZSDR_GAPLESS_F_HALF : 0U));
	if (channels != 0) {
		zsdr_check(zsdr_gl_start((unsigned int)channels,
					 ZSDR_PROTO_GAPLESS_RATE_HZ / (half ? 2U : 1U), open_db));
	} else {
		zsdr_gl_stop();
	}
	ret = zsdr_remote_gl_start(&cfg, args[ARG_monitor].u_bool);
	if (ret < 0) {
		zsdr_gl_stop();
		/* A radio without the mode: as errno.EOPNOTSUPP, which MicroPython names (it has no
		 * ENOTSUP), apart from a transient error. */
		zsdr_check(ret == -ENOTSUP ? -MP_EOPNOTSUPP : ret);
	}
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(zsdr_gapless_start_obj, 0, zsdr_gapless_start_fn);

static mp_obj_t zsdr_gapless_stop_fn(void)
{
	zsdr_remote_gl_stop();
	zsdr_gl_stop();
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_gapless_stop_obj, zsdr_gapless_stop_fn);

static mp_obj_t zsdr_gapless_stats_fn(void)
{
	struct zsdr_remote_gl_stats remote_stats;
	struct zsdr_proto_gapless_stats radio_stats;
	struct zsdr_gl_stats chan_stats;
	mp_obj_t stats_dict = mp_obj_new_dict(20);

	zsdr_remote_gl_stats(&remote_stats);
	zsdr_gl_stats(&chan_stats);
#define PUT(name, val) mp_obj_dict_store(stats_dict, MP_OBJ_NEW_QSTR(MP_QSTR_##name), (val))
	PUT(blocks, mp_obj_new_int_from_uint(remote_stats.blocks));
	PUT(segments, mp_obj_new_int_from_uint(remote_stats.segments));
	PUT(bad, mp_obj_new_int_from_uint(remote_stats.bad));
	PUT(gaps, mp_obj_new_int_from_uint(remote_stats.gaps));
	PUT(pairs, mp_obj_new_int_from_ull(remote_stats.pairs));
	PUT(chan_blocks, mp_obj_new_int_from_uint(chan_stats.blocks));
	PUT(chan_dropped, mp_obj_new_int_from_uint(chan_stats.dropped));
	PUT(chan_pairs, mp_obj_new_int_from_ull(chan_stats.pairs));
	PUT(chan_cycles, mp_obj_new_int_from_ull(chan_stats.cycles));
	PUT(bursts, mp_obj_new_int_from_uint(chan_stats.bursts));
	PUT(bursts_lost, mp_obj_new_int_from_uint(chan_stats.bursts_lost));
	PUT(chan_stack_free, mp_obj_new_int_from_uint(chan_stats.stack_free));
	/* The radio's own counters, the run it is in included (it answers without a restart). */
	int ret = zsdr_remote_gl_busy() ? zsdr_remote_gl_radio_stats(&radio_stats) : -ENODEV;

	if (ret != 0) {
		PUT(radio_error, MP_OBJ_NEW_SMALL_INT(-ret));
	} else {
		PUT(radio_pairs, mp_obj_new_int_from_ull(sys_le64_to_cpu(radio_stats.pairs)));
		PUT(kept_pairs, mp_obj_new_int_from_ull(sys_le64_to_cpu(radio_stats.kept_pairs)));
		PUT(dropped_pairs,
		    mp_obj_new_int_from_ull(sys_le64_to_cpu(radio_stats.dropped_pairs)));
		PUT(ring_errors,
		    mp_obj_new_int_from_uint(sys_le32_to_cpu(radio_stats.ring_errors)));
		PUT(ratio, mp_obj_new_float(sys_le32_to_cpu(radio_stats.ratio_x16) / 16.0f));
		PUT(gain, mp_obj_new_int_from_uint(sys_le32_to_cpu(radio_stats.gain)));
		PUT(blocks_sent,
		    mp_obj_new_int_from_uint(sys_le32_to_cpu(radio_stats.blocks_sent)));
	}
#undef PUT
	return stats_dict;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_gapless_stats_obj, zsdr_gapless_stats_fn);

/* A float32 buffer for the channels, or NULL for None. */
static float *chan_buf(mp_obj_t obj)
{
	mp_buffer_info_t buffer_info;

	if (obj == mp_const_none) {
		return NULL;
	}
	mp_get_buffer_raise(obj, &buffer_info, MP_BUFFER_WRITE);
	if (buffer_info.len < 4U * zsdr_gl_channels() || ((uintptr_t)buffer_info.buf & 3U) != 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("chan_power: float32 arrays of the channels"));
	}
	return buffer_info.buf;
}

/* chan_power(power, floor=None, peak=None, open=None) -> blocks */
static mp_obj_t zsdr_chan_power_fn(size_t n_args, const mp_obj_t *args)
{
	float *floats[4] = {NULL, NULL, NULL, NULL};

	if (zsdr_gl_channels() == 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("chan_power: no channelizer (gapless_start)"));
	}
	for (size_t i = 0; i < n_args; i++) {
		floats[i] = chan_buf(args[i]);
	}
	return mp_obj_new_int_from_uint(zsdr_gl_power(floats[0], floats[1], floats[2], floats[3]));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_chan_power_obj, 1, 4, zsdr_chan_power_fn);

/* chan_bursts() -> [(offset_hz, start_s, length_s, peak_db), ...] */
static mp_obj_t zsdr_chan_bursts_fn(void)
{
	struct zsdr_gl_burst bursts[16];
	mp_obj_t list = mp_obj_new_list(0, NULL);
	unsigned int count;

	while ((count = zsdr_gl_bursts(bursts, ARRAY_SIZE(bursts))) > 0U) {
		for (unsigned int i = 0; i < count; i++) {
			mp_obj_t items[4] = {
				mp_obj_new_float(bursts[i].offset_hz),
				mp_obj_new_float(bursts[i].start_s),
				mp_obj_new_float(bursts[i].length_s),
				mp_obj_new_float(bursts[i].peak_db),
			};

			mp_obj_list_append(list, mp_obj_new_tuple(4, items));
		}
	}
	return list;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_chan_bursts_obj, zsdr_chan_bursts_fn);

/* chan_spectrum(out) -> bins */
static mp_obj_t zsdr_chan_spectrum_fn(mp_obj_t out_in)
{
	mp_buffer_info_t buffer_info;
	int channel_count;

	mp_get_buffer_raise(out_in, &buffer_info, MP_BUFFER_WRITE);
	if (((uintptr_t)buffer_info.buf & 3U) != 0U) {
		mp_raise_ValueError(MP_ERROR_TEXT("chan_spectrum: an aligned float32 array"));
	}
	channel_count = zsdr_gl_spectrum(buffer_info.buf, buffer_info.len / 4U);
	if (channel_count == -ENODEV) {
		return MP_OBJ_NEW_SMALL_INT(0);
	}
	if (channel_count < 0) {
		mp_raise_ValueError(MP_ERROR_TEXT("chan_spectrum: 8 float32 entries a channel"));
	}
	return MP_OBJ_NEW_SMALL_INT(channel_count);
}
static MP_DEFINE_CONST_FUN_OBJ_1(zsdr_chan_spectrum_obj, zsdr_chan_spectrum_fn);
#endif

/* ---- transmit ---- */

static mp_obj_t zsdr_tx_start_fn(size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args)
{
	enum { ARG_rate, ARG_hz, ARG_gain, ARG_buf, ARG_count, ARG_scale, ARG_gen, ARG_repeat };
	static const mp_arg_t allowed[] = {
		{MP_QSTR_rate, MP_ARG_REQUIRED | MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_hz, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_gain, MP_ARG_REQUIRED | MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_buf, MP_ARG_OBJ, {.u_obj = mp_const_none}},
		{MP_QSTR_count, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_scale, MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_gen, MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = mp_const_none}},
		{MP_QSTR_repeat, MP_ARG_KW_ONLY | MP_ARG_BOOL, {.u_bool = false}},
	};
	mp_arg_val_t args[MP_ARRAY_SIZE(allowed)];
	struct zsdr_gen gen;
	mp_buffer_info_t buffer_info = {0};
	struct zsdr_state state;
	uint64_t freq_hz;
	size_t sample_count = 0;
	float scale = 1.0f;

	mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed), allowed, args);
	if ((args[ARG_gen].u_obj == mp_const_none) == (args[ARG_buf].u_obj == mp_const_none)) {
		mp_raise_ValueError(MP_ERROR_TEXT("buf or gen"));
	}
	if (args[ARG_rate].u_int <= 0 || args[ARG_rate].u_int > RATE_MAX_HZ) {
		mp_raise_ValueError(MP_ERROR_TEXT("rate: up to TX_RATE_MAX"));
	}
	if (args[ARG_scale].u_obj != MP_OBJ_NULL) {
		scale = (float)mp_obj_get_float(args[ARG_scale].u_obj);
	}
	if (args[ARG_gen].u_obj != mp_const_none) {
		zsdr_gen_from(&gen, args[ARG_gen].u_obj);
	} else {
		mp_get_buffer_raise(args[ARG_buf].u_obj, &buffer_info, MP_BUFFER_READ);
		if ((((uintptr_t)buffer_info.buf) & 1U) != 0U || buffer_info.len < 4U) {
			mp_raise_ValueError(MP_ERROR_TEXT("buf: aligned, at least one sample"));
		}
		sample_count = buffer_info.len / 4U;
	}
	need_radio();
	zsdr_remote_tx_stop();
	freq_hz = hz_of(args[ARG_hz].u_obj);
	zsdr_check(set_freq(freq_hz));
	zsdr_check(zsdr_remote_request(ZSDR_REQ_SET_TX_GAIN, (uint16_t)args[ARG_gain].u_int, NULL,
				       0, NULL, 0));
	get_state(&state);
	took_hz = (state.status & ZSDR_STATUS_LO_UNLOCKED) != 0U ? 0U : freq_hz;
	MP_STATE_PORT(zsdr_tx_buf) = args[ARG_buf].u_obj;
	zsdr_check(zsdr_remote_tx_start((uint32_t)args[ARG_rate].u_int, buffer_info.buf,
					sample_count, args[ARG_repeat].u_bool,
					args[ARG_gen].u_obj != mp_const_none ? &gen : NULL,
					(uint64_t)MAX(args[ARG_count].u_int, 0), scale));
	return mp_obj_new_float((mp_float_t)sys_le64_to_cpu(state.center_hz));
}
static MP_DEFINE_CONST_FUN_OBJ_KW(zsdr_tx_start_obj, 3, zsdr_tx_start_fn);

/* tx_gen(wave, cycles, amp, dc_i, dc_q): the generator changes while it plays. */
static mp_obj_t zsdr_tx_gen_fn(size_t n_args, const mp_obj_t *args)
{
	struct zsdr_gen gen;

	zsdr_gen_from(&gen, mp_obj_new_tuple(n_args, args));
	zsdr_remote_tx_set_gen(&gen);
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_tx_gen_obj, 5, 5, zsdr_tx_gen_fn);

/* tx_scale(scale): the buffer's or generator's scale changes while it plays. */
static mp_obj_t zsdr_tx_scale_fn(mp_obj_t scale_in)
{
	zsdr_remote_tx_set_scale((float)mp_obj_get_float(scale_in));
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(zsdr_tx_scale_obj, zsdr_tx_scale_fn);

static mp_obj_t zsdr_tx_stop_fn(void)
{
	zsdr_remote_tx_stop();
	MP_STATE_PORT(zsdr_tx_buf) = MP_OBJ_NULL;
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_tx_stop_obj, zsdr_tx_stop_fn);

static mp_obj_t zsdr_tx_busy_fn(void)
{
	return mp_obj_new_bool(zsdr_remote_tx_busy());
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_tx_busy_obj, zsdr_tx_busy_fn);

static mp_obj_t zsdr_tx_wait_fn(size_t n_args, const mp_obj_t *args)
{
	mp_int_t timeout = n_args > 0 ? mp_obj_get_int(args[0]) : -1;
	mp_uint_t start_ms = mp_hal_ticks_ms();

	while (zsdr_remote_tx_busy() &&
	       (timeout < 0 || mp_hal_ticks_ms() - start_ms < (mp_uint_t)timeout)) {
		mp_event_wait_ms(10);
	}
	if (!zsdr_remote_tx_busy()) {
		MP_STATE_PORT(zsdr_tx_buf) = MP_OBJ_NULL;
		return mp_const_true;
	}
	return mp_const_false;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_tx_wait_obj, 0, 1, zsdr_tx_wait_fn);

static mp_obj_t zsdr_tx_stats_fn(void)
{
	mp_obj_t stats_dict = mp_obj_new_dict(5);

	mp_obj_dict_store(stats_dict, MP_OBJ_NEW_QSTR(MP_QSTR_played),
			  mp_obj_new_int_from_ull(zsdr_remote_tx_played()));
#if defined(ZSDR_LOCAL_TX_BURSTS)
	uint32_t late, late_max, missing, starved;

	zsdr_local_tx_pacing(&late, &late_max, &missing, &starved);
	mp_obj_dict_store(stats_dict, MP_OBJ_NEW_QSTR(MP_QSTR_late),
			  mp_obj_new_int_from_uint(late));
	mp_obj_dict_store(stats_dict, MP_OBJ_NEW_QSTR(MP_QSTR_late_max),
			  mp_obj_new_int_from_uint(late_max));
	mp_obj_dict_store(stats_dict, MP_OBJ_NEW_QSTR(MP_QSTR_missing),
			  mp_obj_new_int_from_uint(missing));
	mp_obj_dict_store(stats_dict, MP_OBJ_NEW_QSTR(MP_QSTR_starved),
			  mp_obj_new_int_from_uint(starved));
#endif
	return stats_dict;
}
static MP_DEFINE_CONST_FUN_OBJ_0(zsdr_tx_stats_obj, zsdr_tx_stats_fn);

/* ---- board ---- */

static mp_obj_t zsdr_claim(mp_obj_t mnt_in)
{
	ARG_UNUSED(mnt_in);
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(zsdr_claim_obj, zsdr_claim);

void zsdr_port_init(void)
{
	gc_add(psram_heap, psram_heap + sizeof(psram_heap));
	MP_STATE_PORT(zsdr_rx_buf) = MP_OBJ_NULL;
	MP_STATE_PORT(zsdr_tx_buf) = MP_OBJ_NULL;
	zsdr_board_init();
}

void zsdr_port_deinit(void)
{
	/* The heap goes next: the link may not write into it any more. An app that ends leaves
	 * the radio as zsdr.init() found it, so the next starts afresh.
	 */
#if defined(ZSDR_PCAP_ENGINE)
	/* The Pcap engine's threads read the state in the heap, on the P4 its ring too (before
	 * zsdr_remote_reset(): the parser stops writing into it there at the latest). */
	zsdr_pcap_deinit();
#endif
	if (radio != NULL) {
#if defined(HAVE_GAPLESS)
		zsdr_gl_stop();
#endif
		zsdr_remote_reset();
	}
	/* After the capture: the S31's on CPU 1 holds the Scan app's worker until it stops. */
	zsdr_scan_deinit();
	took_hz = 0U;
	MP_STATE_PORT(zsdr_rx_buf) = MP_OBJ_NULL;
	MP_STATE_PORT(zsdr_tx_buf) = MP_OBJ_NULL;
#ifdef CONFIG_LVGL
	/* LVGL's state was in the heap the port swept already: forget it (as in modzsdr.c). */
	mp_lv_deinit_gc();
#endif
}

/* zsdr_link.c */
extern const mp_obj_fun_builtin_fixed_t zsdr_fsk_rx_reset_obj, zsdr_fsk_rx_state_obj;
extern const mp_obj_fun_builtin_var_t zsdr_fsk_rx_init_obj, zsdr_fsk_rx_obj, zsdr_fsk_mod_obj;

/* zsdr_gui.c */
extern const mp_obj_fun_builtin_fixed_t zsdr_rx_latest_obj, zsdr_iq_cols_obj, zsdr_stretch_obj,
	zsdr_scan_q8_obj;
extern const mp_obj_fun_builtin_var_t zsdr_psd_obj, zsdr_fb_trace_obj, zsdr_fb_wf_row_obj,
	zsdr_fb_scroll_obj, zsdr_fb_wf_compose_obj, zsdr_fb_points_obj, zsdr_scan_hop_obj,
	zsdr_scan_start_obj, zsdr_scan_wait_obj;
/* zsdr_chan.c */
extern const mp_obj_fun_builtin_var_t zsdr_channelize_obj, zsdr_fb_image_obj;

/* The radio's chip, for apps that hold numbers of their own per chip (eggs/scan). */
#if defined(CONFIG_SOC_SERIES_ESP32P4)
#define ZSDR_RADIO MP_QSTR_esp32c6
#elif defined(CONFIG_SOC_SERIES_ESP32S31)
#define ZSDR_RADIO MP_QSTR_esp32s31
#else
#define ZSDR_RADIO MP_QSTR_esp32
#endif

#if !RADIO_LINKED
/* The radio on the chip: every rate its chain reaches exactly (zsdr_rates.h). */
#define RX_RATE_ONE(hz) +1
static const mp_rom_obj_tuple_t zsdr_rates_obj = {
	{&mp_type_tuple},
	0 ZSDR_LOCAL_RATES(RX_RATE_ONE),
	{ZSDR_LOCAL_RATES(RX_RATE_ITEM)},
};
#else
/* The C6's paced rates (apps/osmosdr (serial variant)): its top rate over the link and halvings. */
static const mp_rom_obj_tuple_t zsdr_rates_obj = {
	{&mp_type_tuple},
	RX_RATE_COUNT,
	{
		MP_ROM_INT(RX_RATE_MAX_HZ),
		MP_ROM_INT(RX_RATE_MAX_HZ / 2),
		MP_ROM_INT(RX_RATE_MAX_HZ / 4),
		MP_ROM_INT(RX_RATE_MAX_HZ / 8),
		MP_ROM_INT(RX_RATE_MAX_HZ / 16),
#if RX_RATE_COUNT > 5
		MP_ROM_INT(RX_RATE_MAX_HZ / 32),
		MP_ROM_INT(RX_RATE_MAX_HZ / 64),
		MP_ROM_INT(RX_RATE_MAX_HZ / 128),
#endif
	},
};
#endif
#if RADIO_LINKED
/* The C6 captures bursts at 80 MS/s; 40 MS/s is them halved on the P4. */
static const mp_rom_obj_tuple_t zsdr_burst_rates_obj = {
	{&mp_type_tuple},
	2,
	{
		MP_ROM_INT(BURST_HZ),
		MP_ROM_INT(BURST_HZ / 2),
	},
};
#else
/* The chip's native rates. */
static const mp_rom_obj_tuple_t zsdr_burst_rates_obj = {
	{&mp_type_tuple},
	3,
	{
		MP_ROM_INT(80000000),
		MP_ROM_INT(40000000),
#if defined(CONFIG_SOC_SERIES_ESP32S31)
		MP_ROM_INT(20000000),
#else
		MP_ROM_INT(16000000),
#endif
	},
};
#endif

#if RADIO_LINKED && ZSDR_USB_TO_C6
/* usb_to_c6(seconds=60): J8 to the C6 for a while (zsdr_usb.c). */
static mp_obj_t zsdr_usb_to_c6_fn(size_t n_args, const mp_obj_t *args)
{
	mp_int_t seconds = n_args > 0 ? mp_obj_get_int(args[0]) : 60;
	int ret;

	if (seconds < 1 || seconds > 3600) {
		mp_raise_ValueError(MP_ERROR_TEXT("seconds: 1 to 3600"));
	}
	ret = zsdr_usb_to_c6((uint32_t)seconds);
	/* The host may have tuned it. */
	took_hz = 0U;
	if (ret != 0) {
		mp_raise_OSError(-ret);
	}
	return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(zsdr_usb_to_c6_obj, 0, 1, zsdr_usb_to_c6_fn);
#endif

#if RADIO_LINKED && ZSDR_USB_TO_C6
/*
 * c6_update(force=False) -> "none", "matched" or "written": the C6 on the image this one carries,
 * as at boot (zsdr_usb.c): its flash checked by MD5, written on a mismatch (or always with force),
 * the C6 restarted. Takes seconds when it writes. It uses the radio link's UART, so it raises
 * OSError(EBUSY) once the radio was used in this boot (the link is open); call it first, or
 * reset. The C6's enable also resets the badge's keyboard controller, and the input drivers are
 * up by now: the keyboard needs a reboot afterwards (at boot it runs before them).
 */
static mp_obj_t zsdr_c6_update_fn(size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args)
{
	static const mp_arg_t allowed[] = {
		{MP_QSTR_force, MP_ARG_BOOL, {.u_bool = false}},
	};
	mp_arg_val_t args[MP_ARRAY_SIZE(allowed)];
	int ret;

	mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed), allowed, args);
	if (zsdr_remote_is_open()) {
		mp_raise_OSError(EBUSY);
	}
	ret = zsdr_usb_c6_update(args[0].u_bool);
	took_hz = 0U;
	if (ret < 0) {
		mp_raise_OSError(-ret);
	}
	return MP_OBJ_NEW_QSTR(ret == 2 ? MP_QSTR_written : ret == 1 ? MP_QSTR_matched
								     : MP_QSTR_none);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(zsdr_c6_update_obj, 0, zsdr_c6_update_fn);
#endif

static mp_obj_t zsdr_request_fn(size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args)
{
	enum { ARG_req, ARG_value, ARG_data, ARG_n_in };
	static const mp_arg_t allowed[] = {
		{MP_QSTR_req, MP_ARG_REQUIRED | MP_ARG_INT},
		{MP_QSTR_value, MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_data, MP_ARG_OBJ, {.u_obj = mp_const_none}},
		{MP_QSTR_n_in, MP_ARG_INT, {.u_int = 0}},
	};
	mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
	mp_buffer_info_t buffer_info = {.buf = NULL, .len = 0};
	uint8_t reply[ZSDR_SER_MAX_DATA];
	int ret;

	mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed), allowed, a);
	need_radio();
	if (a[ARG_data].u_obj != mp_const_none) {
		mp_get_buffer_raise(a[ARG_data].u_obj, &buffer_info, MP_BUFFER_READ);
	}
	if (buffer_info.len > ZSDR_SER_MAX_DATA || a[ARG_n_in].u_int < 0 ||
	    a[ARG_n_in].u_int > (mp_int_t)sizeof(reply) ||
	    (a[ARG_n_in].u_int > 0 && buffer_info.len > 0)) {
		mp_raise_ValueError(MP_ERROR_TEXT("data or n_in, up to 512 bytes"));
	}
	ret = zsdr_remote_request((uint8_t)a[ARG_req].u_int, (uint16_t)a[ARG_value].u_int,
				  buffer_info.buf, (uint16_t)buffer_info.len,
				  a[ARG_n_in].u_int > 0 ? reply : NULL,
				  (uint16_t)a[ARG_n_in].u_int);
	if (a[ARG_req].u_int == ZSDR_REQ_SET_FREQ || a[ARG_req].u_int == ZSDR_REQ_RESET) {
		took_hz = 0U;
	}
	if (ret < 0) {
		mp_raise_OSError(-ret);
	}
	return a[ARG_n_in].u_int > 0 ? mp_obj_new_bytes(reply, ret) : mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(zsdr_request_obj, 1, zsdr_request_fn);

static const mp_rom_map_elem_t zsdr_globals_table[] = {
	{MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_zsdr)},
	{MP_ROM_QSTR(MP_QSTR_init), MP_ROM_PTR(&zsdr_init_obj)},
	{MP_ROM_QSTR(MP_QSTR_tune), MP_ROM_PTR(&zsdr_tune_obj)},
	{MP_ROM_QSTR(MP_QSTR_rx_gain), MP_ROM_PTR(&zsdr_rx_gain_obj)},
	{MP_ROM_QSTR(MP_QSTR_rx_gain_max), MP_ROM_PTR(&zsdr_rx_gain_max_obj)},
	{MP_ROM_QSTR(MP_QSTR_freq_range), MP_ROM_PTR(&zsdr_freq_range_obj)},
	{MP_ROM_QSTR(MP_QSTR_rx_bandwidth), MP_ROM_PTR(&zsdr_rx_bandwidth_obj)},
	{MP_ROM_QSTR(MP_QSTR_channel_bw), MP_ROM_PTR(&zsdr_channel_bw_obj)},
	{MP_ROM_QSTR(MP_QSTR_rx_start), MP_ROM_PTR(&zsdr_rx_start_obj)},
	{MP_ROM_QSTR(MP_QSTR_rx_stop), MP_ROM_PTR(&zsdr_rx_stop_obj)},
	{MP_ROM_QSTR(MP_QSTR_rx_busy), MP_ROM_PTR(&zsdr_rx_busy_obj)},
	{MP_ROM_QSTR(MP_QSTR_rx_wait), MP_ROM_PTR(&zsdr_rx_wait_obj)},
	{MP_ROM_QSTR(MP_QSTR_rx_count), MP_ROM_PTR(&zsdr_rx_count_obj)},
	{MP_ROM_QSTR(MP_QSTR_rx_stats), MP_ROM_PTR(&zsdr_rx_stats_obj)},
	{MP_ROM_QSTR(MP_QSTR_radio_state), MP_ROM_PTR(&zsdr_radio_state_obj)},
	{MP_ROM_QSTR(MP_QSTR_temp), MP_ROM_PTR(&zsdr_temp_obj)},
	{MP_ROM_QSTR(MP_QSTR_tx_start), MP_ROM_PTR(&zsdr_tx_start_obj)},
	{MP_ROM_QSTR(MP_QSTR_tx_gen), MP_ROM_PTR(&zsdr_tx_gen_obj)},
	{MP_ROM_QSTR(MP_QSTR_tx_scale), MP_ROM_PTR(&zsdr_tx_scale_obj)},
	{MP_ROM_QSTR(MP_QSTR_tx_stop), MP_ROM_PTR(&zsdr_tx_stop_obj)},
	{MP_ROM_QSTR(MP_QSTR_tx_busy), MP_ROM_PTR(&zsdr_tx_busy_obj)},
	{MP_ROM_QSTR(MP_QSTR_tx_wait), MP_ROM_PTR(&zsdr_tx_wait_obj)},
	{MP_ROM_QSTR(MP_QSTR_tx_stats), MP_ROM_PTR(&zsdr_tx_stats_obj)},
	{MP_ROM_QSTR(MP_QSTR_tx_gain_max), MP_ROM_PTR(&zsdr_tx_gain_max_obj)},
	{MP_ROM_QSTR(MP_QSTR_fsk_rx_init), MP_ROM_PTR(&zsdr_fsk_rx_init_obj)},
	{MP_ROM_QSTR(MP_QSTR_fsk_rx), MP_ROM_PTR(&zsdr_fsk_rx_obj)},
	{MP_ROM_QSTR(MP_QSTR_fsk_rx_reset), MP_ROM_PTR(&zsdr_fsk_rx_reset_obj)},
	{MP_ROM_QSTR(MP_QSTR_fsk_rx_state), MP_ROM_PTR(&zsdr_fsk_rx_state_obj)},
	{MP_ROM_QSTR(MP_QSTR_fsk_mod), MP_ROM_PTR(&zsdr_fsk_mod_obj)},
	ZSDR_PCAP_GLOBALS
	{MP_ROM_QSTR(MP_QSTR_fc32_to_sc16), MP_ROM_PTR(&zsdr_fc32_to_sc16_obj)},
	{MP_ROM_QSTR(MP_QSTR_sc16_to_fc32), MP_ROM_PTR(&zsdr_sc16_to_fc32_obj)},
	{MP_ROM_QSTR(MP_QSTR_reset_reason), MP_ROM_PTR(&zsdr_reset_reason_obj)},
#if defined(CONFIG_SOC_SERIES_ESP32P4)
	{MP_ROM_QSTR(MP_QSTR_crash), MP_ROM_PTR(&zsdr_crash_obj)},
#endif
#if defined(CONFIG_SHELL_BACKEND_DUMMY)
	{MP_ROM_QSTR(MP_QSTR_shell), MP_ROM_PTR(&zsdr_shell_obj)},
#if defined(ZSDR_STACKS)
	{MP_ROM_QSTR(MP_QSTR_stacks), MP_ROM_PTR(&zsdr_stacks_obj)},
#endif
#endif
#if RADIO_LINKED && ZSDR_USB_TO_C6
	{MP_ROM_QSTR(MP_QSTR_c6_update), MP_ROM_PTR(&zsdr_c6_update_obj)},
	{MP_ROM_QSTR(MP_QSTR_usb_to_c6), MP_ROM_PTR(&zsdr_usb_to_c6_obj)},
#endif
	{MP_ROM_QSTR(MP_QSTR_request), MP_ROM_PTR(&zsdr_request_obj)},
	{MP_ROM_QSTR(MP_QSTR_lte_detect), MP_ROM_PTR(&zsdr_lte_detect_obj)},
	{MP_ROM_QSTR(MP_QSTR_iq_power), MP_ROM_PTR(&zsdr_iq_power_obj)},
	{MP_ROM_QSTR(MP_QSTR_next_app), MP_ROM_PTR(&zsdr_next_app_obj)},
	{MP_ROM_QSTR(MP_QSTR_home), MP_ROM_PTR(&zsdr_home_obj)},
	{MP_ROM_QSTR(MP_QSTR_shift), MP_ROM_PTR(&zsdr_shift_obj)},
	{MP_ROM_QSTR(MP_QSTR_display_size), MP_ROM_PTR(&zsdr_display_size_obj)},
	{MP_ROM_QSTR(MP_QSTR_has_touch), MP_ROM_PTR(&zsdr_has_touch_obj)},
#if ZSDR_PANEL_BLANK
	{MP_ROM_QSTR(MP_QSTR_panel_quiet), MP_ROM_PTR(&zsdr_panel_quiet_obj)},
#endif
#if defined(CONFIG_APP_PROF)
	{MP_ROM_QSTR(MP_QSTR_prof_start), MP_ROM_PTR(&zsdr_prof_start_obj)},
	{MP_ROM_QSTR(MP_QSTR_prof_stop), MP_ROM_PTR(&zsdr_prof_stop_obj)},
	{MP_ROM_QSTR(MP_QSTR_prof_read), MP_ROM_PTR(&zsdr_prof_read_obj)},
#if defined(CONFIG_SMP)
	{MP_ROM_QSTR(MP_QSTR_prof_locks), MP_ROM_PTR(&zsdr_prof_locks_obj)},
#endif
#endif
	{MP_ROM_QSTR(MP_QSTR_claim), MP_ROM_PTR(&zsdr_claim_obj)},
	{MP_ROM_QSTR(MP_QSTR_release), MP_ROM_PTR(&zsdr_claim_obj)},
	{MP_ROM_QSTR(MP_QSTR_rx_latest), MP_ROM_PTR(&zsdr_rx_latest_obj)},
	{MP_ROM_QSTR(MP_QSTR_psd), MP_ROM_PTR(&zsdr_psd_obj)},
	{MP_ROM_QSTR(MP_QSTR_channelize), MP_ROM_PTR(&zsdr_channelize_obj)},
	{MP_ROM_QSTR(MP_QSTR_fb_image), MP_ROM_PTR(&zsdr_fb_image_obj)},
	{MP_ROM_QSTR(MP_QSTR_stretch), MP_ROM_PTR(&zsdr_stretch_obj)},
#if !defined(CONFIG_SOC_SERIES_ESP32)
	/* Not on the classic ESP32: it never refuses an LO out of lock, its fixed gain unverified. */
	{MP_ROM_QSTR(MP_QSTR_scan_hop), MP_ROM_PTR(&zsdr_scan_hop_obj)},
	{MP_ROM_QSTR(MP_QSTR_scan_q8), MP_ROM_PTR(&zsdr_scan_q8_obj)},
	{MP_ROM_QSTR(MP_QSTR_scan_start), MP_ROM_PTR(&zsdr_scan_start_obj)},
	{MP_ROM_QSTR(MP_QSTR_scan_wait), MP_ROM_PTR(&zsdr_scan_wait_obj)},
#endif
	{MP_ROM_QSTR(MP_QSTR_RADIO), MP_ROM_QSTR(ZSDR_RADIO)},
	{MP_ROM_QSTR(MP_QSTR_trig_start), MP_ROM_PTR(&zsdr_trig_start_obj)},
	{MP_ROM_QSTR(MP_QSTR_trig_stop), MP_ROM_PTR(&zsdr_trig_stop_obj)},
	{MP_ROM_QSTR(MP_QSTR_trig_get), MP_ROM_PTR(&zsdr_trig_get_obj)},
	{MP_ROM_QSTR(MP_QSTR_trig_stats), MP_ROM_PTR(&zsdr_trig_stats_obj)},
	{MP_ROM_QSTR(MP_QSTR_TRIG_SAMPLES), MP_ROM_INT(ZSDR_TRIG_SAMPLES)},
	{MP_ROM_QSTR(MP_QSTR_TRIG_RATE), MP_ROM_INT(ZSDR_PROTO_TRIG_RATE_HZ)},
#if defined(HAVE_GAPLESS)
	{MP_ROM_QSTR(MP_QSTR_gapless_start), MP_ROM_PTR(&zsdr_gapless_start_obj)},
	{MP_ROM_QSTR(MP_QSTR_gapless_stop), MP_ROM_PTR(&zsdr_gapless_stop_obj)},
	{MP_ROM_QSTR(MP_QSTR_gapless_stats), MP_ROM_PTR(&zsdr_gapless_stats_obj)},
	{MP_ROM_QSTR(MP_QSTR_chan_power), MP_ROM_PTR(&zsdr_chan_power_obj)},
	{MP_ROM_QSTR(MP_QSTR_chan_bursts), MP_ROM_PTR(&zsdr_chan_bursts_obj)},
	{MP_ROM_QSTR(MP_QSTR_chan_spectrum), MP_ROM_PTR(&zsdr_chan_spectrum_obj)},
	{MP_ROM_QSTR(MP_QSTR_CHAN_SPEC_MAX), MP_ROM_INT(ZSDR_GL_SPEC_BINS_MAX)},
	{MP_ROM_QSTR(MP_QSTR_GAPLESS_RATE), MP_ROM_INT(ZSDR_PROTO_GAPLESS_RATE_HZ)},
#endif
	{MP_ROM_QSTR(MP_QSTR_iq_cols), MP_ROM_PTR(&zsdr_iq_cols_obj)},
	{MP_ROM_QSTR(MP_QSTR_fb_trace), MP_ROM_PTR(&zsdr_fb_trace_obj)},
	{MP_ROM_QSTR(MP_QSTR_fb_wf_row), MP_ROM_PTR(&zsdr_fb_wf_row_obj)},
	{MP_ROM_QSTR(MP_QSTR_fb_scroll), MP_ROM_PTR(&zsdr_fb_scroll_obj)},
	{MP_ROM_QSTR(MP_QSTR_fb_wf_compose), MP_ROM_PTR(&zsdr_fb_wf_compose_obj)},
	{MP_ROM_QSTR(MP_QSTR_fb_points), MP_ROM_PTR(&zsdr_fb_points_obj)},
	{MP_ROM_QSTR(MP_QSTR_RATES), MP_ROM_PTR(&zsdr_rates_obj)},
	{MP_ROM_QSTR(MP_QSTR_BURST_RATES), MP_ROM_PTR(&zsdr_burst_rates_obj)},
	{MP_ROM_QSTR(MP_QSTR_FULL_SCALE), MP_ROM_INT(FULL_SCALE)},
	{MP_ROM_QSTR(MP_QSTR_MON_SAMPLES), MP_ROM_INT(ZSDR_MON_SAMPLES)},
	{MP_ROM_QSTR(MP_QSTR_TX_RATE_MAX), MP_ROM_INT(RATE_MAX_HZ)},
#if RADIO_LINKED || defined(ZSDR_LOCAL_TX_BURSTS)
	/* Samples from buffers (the ESP32 transmits carriers only; an app's "needs"). */
	{MP_ROM_QSTR(MP_QSTR_TX_BUFFERS), MP_ROM_INT(1)},
	{MP_ROM_QSTR(MP_QSTR_TX_PREBUF_S), MP_ROM_INT(0)},
#endif
#if RADIO_LINKED
	{MP_ROM_QSTR(MP_QSTR_TX_STREAM_MAX), MP_ROM_INT(STREAM_MAX_HZ)},
#endif
};
static MP_DEFINE_CONST_DICT(zsdr_globals, zsdr_globals_table);

const mp_obj_module_t zsdr_module = {
	.base = {&mp_type_module},
	.globals = (mp_obj_dict_t *)&zsdr_globals,
};

MP_REGISTER_MODULE(MP_QSTR_zsdr, zsdr_module);
