/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The packet capture of the Pcap app (esdr_pcap_core.h: apps/pcap's channel mode and decoders)
 * and apps/pcap's pcapng writer, in the esdr module:
 *
 *   pcap_new(freq, rate=2000000, decoders=PCAP_DEC_DEFAULT, ratio=4.0, gain=255, shift=0)
 *                              -> state (a bytearray): one channel at freq (Hz) and rate (2 or
 *                              4 MS/s); shift scales the samples to a full scale of 16384
 *   pcap_tune(state, freq, gain=255)
 *                              another channel: an open burst ends, the floor is learnt again
 *   pcap_feed(state, buf, start, n, at, analyse=1) -> [packet]
 *                              n samples of buf (int16 I, Q) from sample start, the first of
 *                              them sample at of the stream (another index than the last
 *                              call's end is a gap); at most analyse bursts no decoder claimed
 *                              get the generic analysis
 *   pcap_flush(state, analyse=1) -> [packet]
 *                              the open burst ends (the capture stops), queued bursts decoded
 *   pcap_stats(state) -> dict  esdr_pcap_stats (the decoders' times as ble_us, wpan_us,
 *                              generic_us), and calls and busy_us of pcap_feed() and
 *                              pcap_take(); with the engine det_us (its detector's time),
 *                              lapped (it fell a stage behind the radio), bad (samples
 *                              overwritten while it read them), pending
 *
 * With the engine (esdr_pcap.h's ESDR_PCAP_ENGINE) a thread above MicroPython runs the detector
 * where the radio's samples land, and a second one, at MicroPython's priority, the decoders,
 * their packets into a ring in the state for pcap_take(). With the ring stage (the S3 in
 * multiapp, the S31) the radio receives into internal RAM (the S3's SRAM bank 2:
 * esdr_rx_start_stage(); the S31's capture bank: esdr_remote_rx_start_stage()) from CPU 1, the
 * threads run on CPU 0. On the P4 the link's parser fills a ring in the heap
 * (esdr_remote_rx_start() with wrap) and the detector reads it in place
 * (esdr_remote_rx_peek()), below the link's threads and USB; with two CPUs (the WHY2025 badge)
 * both threads run on CPU 1, MicroPython, the link and USB on CPU 0:
 *
 *   pcap_new(..., pool=32)     the bursts the detector can hand over (2 to 128), and the ring
 *   pcap_start(state[, ring])  the radio and both threads at the state's rate (2 or 4 MS/s);
 *                              on the P4 into ring (int16 I, Q, PCAP_RING_MIN samples at least),
 *                              kept from the garbage collector until pcap_stop()
 *   pcap_take(state, n=64) -> [packet]
 *                              up to n packets the decoders made (without the engine: up to n
 *                              closed bursts decoded here, pcap_take(state, n, analyse))
 *   pcap_take_pkts(state, n, cls, no, t0, at0, rate, freq) -> [cls]
 *                              as pcap_take(), each packet made an object of the egg's
 *                              pcap_view.Pkt with the dissector's fields too (in one
 *                              allocation of its attribute map), numbered from no + 1, at
 *                              t0 + (at - at0) / rate seconds
 *   pcap_pending(state) -> int closed bursts waiting
 *   pcap_stop(state)           threads and radio stop, the open burst is closed (pcap_flush()
 *                              then returns the ring's rest and decodes what is left)
 *   pcap_stats(state)          also dec_us (the decoders' thread), ring_lost (packets without
 *                              room), ring_waits (the decoders waited for pcap_take()), shed
 *                              (burst records left out while the ring was half full), det_cpu
 *                              and dec_cpu (the CPU each thread ran on, -1 before it ran)
 *     packet: (iface, at, ok, power_x10, floor_x10, offset_hz, duration_us, record, comment)
 *                              iface PCAP_IF_*, record the pcapng packet's payload, comment a
 *                              str or None
 *   pcap_dissect(iface, record) -> (channel, phy, kind, src, dst, random, info, length, ok)
 *                              the table's fields of a packet (eggs/pcap/pcap_view.py's
 *                              dissector, in C); ok None unless the record carries its CRC's
 *                              verdict
 *   pcapng_head(hardware, os, appl) -> bytes
 *                              a section header and apps/pcap's three interfaces
 *   pcapng_epb(iface, t_ns, record, comment=None) -> bytes
 *                              an enhanced packet block, inbound, nanoseconds
 *   PCAP_DEC_DEFAULT, PCAP_DEC_BAD_CRC
 */

#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <esp_sdr/esp_sdr_place.h>

#include "py/mphal.h"
#include "py/obj.h"
#include "py/objstr.h"
#include "py/objtype.h"
#include "py/runtime.h"

#include "esdr_pcap.h"
#include "esdr_pcap_core.h"
#include "esdr_pcap_dissect.h"
#include "pcap_proto.h"

#if defined(ESDR_PCAP_ENGINE_STAGE)
#include <esp_sdr/esp_sdr_ring_stage.h>

#if defined(CONFIG_ESP_SDR_RING)
/* The S3: the ring's run into bank 2 (esdr_rx.c). */
#include "esdr_rx.h"
#else
/* The S31: the dump ring's gapless stream into the capture bank (esdr_local.c). */
#include "esdr_defs.h"
#include "esdr_remote.h"
#endif
#elif defined(ESDR_PCAP_ENGINE_LINK)
/* The P4: the link's receive ring (esdr_remote.c). */
#include "esdr_defs.h"
#include "esdr_remote.h"
#endif

#define PCAP_MAGIC 0x50434150U

/* The bytearray: this header, then the core's memory (esdr_pcap_size() bytes, 16-aligned). */
struct pcap_obj {
	uint32_t magic, calls;
	/* pcap_feed()'s and pcap_take()'s time, the engine's detector's, in cycles (each call's
	 * delta is wrap-safe). */
	uint64_t busy_cycles, det_cycles;
	/* The engine's reader fell a stage behind; samples overwritten while it read them. */
	uint32_t lapped, bad;
	size_t size;
	struct esdr_pcap *core;
	/* The pool's buffers (pcap_new()'s pool). */
	uint32_t pool;
	/*
	 * The engine's decoder thread: its time, packets it found no room for in the ring, and
	 * times it waited for room. The packet ring (ring_size bytes after the core's memory, a
	 * power of 2; none without a pool): wr is the thread's, rd pcap_take()'s, both byte counts
	 * modulo 2^32.
	 */
	uint64_t dec_cycles;
	uint32_t ring_lost, ring_waits, shed;
	/* The CPUs the engine's detector and decoders ran on (-1: not yet). */
	int8_t det_cpu, dec_cpu;
	uint8_t *ring;
	uint32_t ring_size;
	uint32_t wr, rd;
};

/* The state the engine runs on, kept from the garbage collector while it does. */
MP_REGISTER_ROOT_POINTER(mp_obj_t esdr_pcap_running);
#ifdef ESDR_PCAP_ENGINE_LINK
/* The receive ring it reads (the P4), likewise: its own root, not esdr_rx_buf, which
 * esdr.rx_stop() and rx_wait() let go. */
MP_REGISTER_ROOT_POINTER(mp_obj_t esdr_pcap_ring);
#endif

static struct pcap_obj *pcap_of(mp_obj_t state_obj)
{
	mp_buffer_info_t buffer_info;
	struct pcap_obj *state;

	mp_get_buffer_raise(state_obj, &buffer_info, MP_BUFFER_RW);
	state = buffer_info.buf;
	if (buffer_info.len < sizeof(*state) || ((uintptr_t)buffer_info.buf & 3U) != 0U ||
	    state->magic != PCAP_MAGIC || state->size != buffer_info.len) {
		mp_raise_ValueError(MP_ERROR_TEXT("not a pcap state"));
	}
	return state;
}

/*
 * The packet ring between the engine's decoder thread and pcap_take(): records of a header and
 * the packet's record and comment, 4-byte aligned, none across the end (RING_PAD there: the rest
 * is skipped). 128 KiB holds some 800 packets: the table's slowest redraws (half a second and
 * more on the S3 with packets coming) leave the decoders room (32 KiB made them wait 855 times
 * in 20 s, the pool filling meanwhile).
 */
#define PKT_RING 131072U
#define RING_PAD 0xFFFFFFFFU

struct ring_hdr {
	uint32_t size;
	uint16_t len, comment_len;
	int64_t at;
	int32_t offset_hz;
	uint32_t duration_us;
	int16_t power_x10, floor_x10;
	uint8_t iface, ok;
};

#ifdef ESDR_PCAP_ENGINE
/* The engine's decoder thread is the ring's only producer. */
static uint32_t ring_free(const struct pcap_obj *state)
{
	return state->ring_size - (state->wr - __atomic_load_n(&state->rd, __ATOMIC_ACQUIRE));
}

/* The producer's side (one thread). */
static bool ring_put(struct pcap_obj *state, const struct esdr_pcap_pkt *pkt)
{
	const uint32_t clen = pkt->comment != NULL ? (uint32_t)strlen(pkt->comment) : 0U;
	const uint32_t need = (uint32_t)(sizeof(struct ring_hdr) + pkt->len + clen + 3U) & ~3U;
	const uint32_t pos = state->wr & (state->ring_size - 1U);
	const uint32_t skip = state->ring_size - pos < need ? state->ring_size - pos : 0U;
	const struct ring_hdr hdr = {
		.size = need,
		.len = pkt->len,
		.comment_len = (uint16_t)clen,
		.at = pkt->at,
		.offset_hz = pkt->offset_hz,
		.duration_us = pkt->duration_us,
		.power_x10 = pkt->power_x10,
		.floor_x10 = pkt->floor_x10,
		.iface = pkt->iface,
		.ok = pkt->ok ? 1U : 0U,
	};
	uint8_t *dst = &state->ring[skip != 0U ? 0U : pos];

	if (ring_free(state) < need + skip) {
		return false;
	}
	if (skip != 0U) {
		const uint32_t pad = RING_PAD;

		memcpy(&state->ring[pos], &pad, sizeof(pad));
	}
	memcpy(dst, &hdr, sizeof(hdr));
	memcpy(dst + sizeof(hdr), pkt->rec, pkt->len);
	if (clen != 0U) {
		memcpy(dst + sizeof(hdr) + pkt->len, pkt->comment, clen);
	}
	__atomic_store_n(&state->wr, state->wr + skip + need, __ATOMIC_RELEASE);
	return true;
}
#endif

static mp_obj_t pkt_tuple(const struct ring_hdr *hdr, const uint8_t *rec, const char *comment)
{
	mp_obj_t items[9] = {
		MP_OBJ_NEW_SMALL_INT(hdr->iface),
		mp_obj_new_int_from_ll(hdr->at),
		mp_obj_new_bool(hdr->ok),
		MP_OBJ_NEW_SMALL_INT(hdr->power_x10),
		MP_OBJ_NEW_SMALL_INT(hdr->floor_x10),
		mp_obj_new_int(hdr->offset_hz),
		mp_obj_new_int_from_uint(hdr->duration_us),
		mp_obj_new_bytes(rec, hdr->len),
		comment != NULL ? mp_obj_new_str(comment, hdr->comment_len) : mp_const_none,
	};

	return mp_obj_new_tuple(9, items);
}

/* The consumer's side (MicroPython): up to @p most packets onto the list @p out. */
static uint32_t ring_take(struct pcap_obj *state, mp_obj_t out, uint32_t most)
{
	uint32_t read_at = state->rd, got = 0;

	while (got < most && state->ring != NULL) {
		const uint32_t write_at = __atomic_load_n(&state->wr, __ATOMIC_ACQUIRE);
		const uint32_t pos = read_at & (state->ring_size - 1U);
		const uint8_t *src = &state->ring[pos];
		struct ring_hdr hdr;

		if (read_at == write_at) {
			break;
		}
		/* A pad may sit closer to the end than a header is long. */
		memcpy(&hdr.size, src, sizeof(hdr.size));
		if (hdr.size == RING_PAD) {
			read_at += state->ring_size - pos;
			continue;
		}
		memcpy(&hdr, src, sizeof(hdr));
		mp_obj_list_append(out,
				   pkt_tuple(&hdr, src + sizeof(hdr),
					     hdr.comment_len != 0U
						     ? (const char *)src + sizeof(hdr) + hdr.len
						     : NULL));
		read_at += hdr.size;
		__atomic_store_n(&state->rd, read_at, __ATOMIC_RELEASE);
		got++;
	}
	__atomic_store_n(&state->rd, read_at, __ATOMIC_RELEASE);
	return got;
}

static mp_obj_t esdr_pcap_new_fn(size_t n_args, const mp_obj_t *pos, mp_map_t *kwargs)
{
	enum { ARG_freq, ARG_rate, ARG_decoders, ARG_ratio, ARG_gain, ARG_shift, ARG_pool };
	static const mp_arg_t allowed[] = {
		{MP_QSTR_freq, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_rate, MP_ARG_INT, {.u_int = 2000000}},
		{MP_QSTR_decoders, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = PCAP_DEC_DEFAULT}},
		{MP_QSTR_ratio, MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL}},
		{MP_QSTR_gain, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 255}},
		{MP_QSTR_shift, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0}},
		{MP_QSTR_pool, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0}},
	};
	mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
	struct esdr_pcap_cfg cfg = {0};
	struct pcap_obj *state;
	size_t core, size, ring;
	uint8_t *mem;

	mp_arg_parse_all(n_args, pos, kwargs, MP_ARRAY_SIZE(allowed), allowed, a);
	cfg.freq_hz = (uint64_t)mp_obj_get_float(a[ARG_freq].u_obj);
	cfg.rate_hz = (uint32_t)a[ARG_rate].u_int;
	cfg.decoders = (uint32_t)a[ARG_decoders].u_int;
	cfg.ratio = a[ARG_ratio].u_obj != MP_OBJ_NULL ? (float)mp_obj_get_float(a[ARG_ratio].u_obj)
						       : 4.0f;
	cfg.gain = (uint8_t)a[ARG_gain].u_int;
	cfg.shift = (uint8_t)a[ARG_shift].u_int;
	cfg.clock = k_cycle_get_32;
	cfg.pool = (uint32_t)a[ARG_pool].u_int;
	core = esdr_pcap_size(&cfg);
	if (core == 0U || a[ARG_shift].u_int < 0 || a[ARG_shift].u_int > 8 ||
	    a[ARG_pool].u_int < 0) {
		mp_raise_ValueError(MP_ERROR_TEXT("pcap: rate 2 or 4 MS/s, shift 0..8, pool 2..128"));
	}
	ring = cfg.pool != 0U ? PKT_RING : 0U;
	size = (sizeof(*state) + 15U) / 16U * 16U + core + ring;
	mem = m_new0(uint8_t, size);
	state = (struct pcap_obj *)mem;
	state->magic = PCAP_MAGIC;
	state->size = size;
	state->pool = cfg.pool;
	state->det_cpu = -1;
	state->dec_cpu = -1;
	state->core = esdr_pcap_init(mem + (sizeof(*state) + 15U) / 16U * 16U, core, &cfg);
	if (state->core == NULL) {
		mp_raise_ValueError(MP_ERROR_TEXT("pcap settings"));
	}
	state->ring = ring != 0U ? mem + (sizeof(*state) + 15U) / 16U * 16U + core : NULL;
	state->ring_size = ring;
	return mp_obj_new_bytearray_by_ref(size, mem);
}
MP_DEFINE_CONST_FUN_OBJ_KW(esdr_pcap_new_obj, 1, esdr_pcap_new_fn);

#ifdef ESDR_PCAP_ENGINE
static bool engine_runs(const struct pcap_obj *state);
#endif

/* The detector's state is the engine's thread's while it runs (on the P4 on the other CPU). */
static void not_running(const struct pcap_obj *state)
{
#ifdef ESDR_PCAP_ENGINE
	if (engine_runs(state)) {
		mp_raise_OSError(EBUSY);
	}
#else
	ARG_UNUSED(state);
#endif
}

static mp_obj_t esdr_pcap_tune_fn(size_t n_args, const mp_obj_t *args)
{
	struct pcap_obj *state = pcap_of(args[0]);

	not_running(state);
	esdr_pcap_tune(state->core, (uint64_t)mp_obj_get_float(args[1]),
		       n_args > 2 ? (uint8_t)mp_obj_get_int(args[2]) : 255U);
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_pcap_tune_obj, 2, 3, esdr_pcap_tune_fn);

/* The packets of the last call, as tuples (the core keeps them until the next call), onto
 * @p out (a new list if MP_OBJ_NULL). */
static mp_obj_t packets(const struct esdr_pcap *pcap, uint32_t count, mp_obj_t out)
{
	struct esdr_pcap_pkt pkt;

	if (out == MP_OBJ_NULL) {
		out = mp_obj_new_list(0, NULL);
	}
	for (uint32_t k = 0; k < count && esdr_pcap_next(pcap, k, &pkt); k++) {
		const struct ring_hdr hdr = {
			.len = pkt.len,
			.comment_len = pkt.comment != NULL ? strlen(pkt.comment) : 0U,
			.at = pkt.at,
			.offset_hz = pkt.offset_hz,
			.duration_us = pkt.duration_us,
			.power_x10 = pkt.power_x10,
			.floor_x10 = pkt.floor_x10,
			.iface = pkt.iface,
			.ok = pkt.ok ? 1U : 0U,
		};

		mp_obj_list_append(out, pkt_tuple(&hdr, pkt.rec, pkt.comment));
	}
	return out;
}

static mp_obj_t esdr_pcap_feed_fn(size_t n_args, const mp_obj_t *args)
{
	struct pcap_obj *state = pcap_of(args[0]);
	mp_buffer_info_t buffer_info;
	mp_int_t start = mp_obj_get_int(args[2]), count_samples = mp_obj_get_int(args[3]);
	long long start_at = mp_obj_get_ll(args[4]);
	uint32_t analyse = n_args > 5 ? (uint32_t)mp_obj_get_int(args[5]) : 1U;
	uint32_t start_cycles, got;

	not_running(state);
	mp_get_buffer_raise(args[1], &buffer_info, MP_BUFFER_READ);
	if (((uintptr_t)buffer_info.buf & 3U) != 0U || start < 0 || count_samples < 0 ||
	    start_at < 0 || (size_t)(start + count_samples) > buffer_info.len / 4U) {
		mp_raise_ValueError(MP_ERROR_TEXT("pcap_feed: samples outside the buffer"));
	}
	start_cycles = k_cycle_get_32();
	got = esdr_pcap_feed(state->core, (const int16_t *)buffer_info.buf + 2 * start,
			     (uint32_t)count_samples, (int64_t)start_at, analyse);
	state->busy_cycles += k_cycle_get_32() - start_cycles;
	state->calls++;
	return packets(state->core, got, MP_OBJ_NULL);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_pcap_feed_obj, 5, 6, esdr_pcap_feed_fn);

/* ---- the engine (esdr_pcap.h's ESDR_PCAP_ENGINE) ---- */

#ifdef ESDR_PCAP_ENGINE

/* Samples a detector call takes at most; its CPU time before it lets MicroPython run (5 ms). */
#define DET_CHUNK 2048U
#define DET_SLICE (sys_clock_hw_cycles_per_sec() / 200U)
#if defined(ESDR_PCAP_ENGINE_STAGE)
/* Above MicroPython (preemptive 0), below USB (cooperative 8): it runs until it sleeps. */
#define DET_PRIO K_PRIO_COOP(10)
/* The stage holds 8 ms. */
#define DET_IDLE K_USEC(300)
#else
/*
 * The P4: preemptible, so that on one CPU the link's cooperative SDIO reader (3) and parser (2),
 * USB (8) and the system work queue take the CPU at once (a cooperative detector would hold the
 * parser off for up to DET_SLICE); above MicroPython (CONFIG_MAIN_THREAD_PRIORITY 10). With two
 * CPUs it shares CPU 1 with the decoders (below it) and the channelizer (esdr_gl.c, the same
 * priority, never in the same app).
 */
#define DET_PRIO K_PRIO_PREEMPT(9)
#if CONFIG_MAIN_THREAD_PRIORITY <= 9
#error "the Pcap engine's detector must be above MicroPython (the main thread)"
#endif
/* A link block (2040 samples) a millisecond at 2 MS/s; the ring holds far more. */
#define DET_IDLE K_MSEC(1)
#endif
/*
 * The decoders at MicroPython's own priority (pcap_start() reads it: 0 on the S3 and the S31, 10
 * on the P4), yielding after every burst: whenever MicroPython waits (its GUI loop sleeps
 * between passes) they have the CPU, and while it has work they take turns a burst at a time.
 * The time slices (CONFIG_TIMESLICE_SIZE) did not do that (on the S31, with the pool full, the
 * decoders kept the CPU for 13 s and the app's loop stopped meanwhile), probably because Zephyr
 * starts a thread's slice afresh at every switch to it (kswap.h): a thread above (the
 * detector, the link's reader every 100 us tick on the P4) that wakes more often than a slice
 * keeps whichever of the two runs on the CPU. apps/pcap gives its decoder thread 6 KiB.
 */
#define DEC_STACK 6144
/* Free ring bytes a decoder call needs: its metadata records alone may take 64 of some 90. */
#define RING_ROOM 8192U
/*
 * Generic analyses a second at most, one at a time as earned (some 15 ms each on the S3, of
 * bursts no decoder claimed, whose records the table's default filter hides): unlimited, the
 * thread made 12 a second, 18 % of CPU 0.
 */
#define ANALYSE_PER_S 4U
#if defined(ESDR_PCAP_ENGINE_LINK) && defined(CONFIG_SMP)
/*
 * The P4 with both CPUs: the engine on CPU 1, away from MicroPython, the link's threads and
 * USB, which stay on CPU 0 (pin-only: a thread nobody pins runs there). In a busy band the
 * detector and the decoders took some 74 % of a single CPU.
 */
#define ENG_CPU 1
BUILD_ASSERT(IS_ENABLED(CONFIG_SCHED_CPU_MASK_PIN_ONLY),
	     "threads nobody pins must stay on CPU 0, away from the engine's");
#else
/* The S3 and the S31: CPU 1 is the radio's. */
#define ENG_CPU 0
#endif

static struct {
	struct k_thread thread, dec_thread;
	struct k_sem go, done, dec_go, dec_done, kick, room;
	atomic_t run;
	bool started, active;
	struct pcap_obj *o;
#if defined(ESDR_PCAP_ENGINE_STAGE)
	struct esp_sdr_stage_reader r;
#else
	struct esdr_remote_rx_reader r;
#endif
} eng;

#if defined(ESDR_PCAP_ENGINE_STAGE)
/* Where the detector reads: the stage. */
#define src_peek    esp_sdr_stage_peek
#define src_advance esp_sdr_stage_advance
#else
/* Where the detector reads: the link's ring. */
#define src_peek    esdr_remote_rx_peek
#define src_advance esdr_remote_rx_advance
#endif

#if defined(ESDR_PCAP_ENGINE_STAGE) && defined(CONFIG_ESP_SDR_RING)
/* In the module's bss: the high region is MicroPython's stack and the radio threads'. */
static K_KERNEL_STACK_DEFINE(det_stack, 3072);
static K_KERNEL_STACK_DEFINE(dec_stack, DEC_STACK);

static int engine_rx_start(uint32_t rate, const mp_buffer_info_t *ring)
{
	int ret = esdr_rx_start_stage(rate == 2000000U);

	ARG_UNUSED(ring);
	if (ret == 0) {
		esp_sdr_stage_reader_init(&eng.r);
	}
	return ret;
}

static void engine_rx_stop(void)
{
	esdr_rx_stop();
	(void)esdr_rx_wait(-1);
}
#else
/*
 * In PSRAM: the S31's internal RAM is full, the P4's 94 % (mp-pcap: 370000 of 384 KiB). Neither
 * thread runs while the cache is off: a flash write holds interrupts off meanwhile
 * (spi_flash_disable_interrupts_caches_and_other_cpu()).
 */
static Z_KERNEL_STACK_DEFINE_IN(det_stack, 3072, ESP_SDR_DATA_F(STACK, det_stack, NOINIT));
static Z_KERNEL_STACK_DEFINE_IN(dec_stack, DEC_STACK, ESP_SDR_DATA_F(STACK, dec_stack, NOINIT));

#if defined(ESDR_PCAP_ENGINE_STAGE)
static int engine_rx_start(uint32_t rate, const mp_buffer_info_t *ring)
{
	int ret = esdr_remote_rx_start_stage(rate);

	ARG_UNUSED(ring);
	if (ret == 0) {
		esp_sdr_stage_reader_init(&eng.r);
	}
	return ret;
}
#else
/* The link's stream into the ring (as esdr.rx_start(rate, ring, wrap=True)), its reader at the
 * run's start. */
static int engine_rx_start(uint32_t rate, const mp_buffer_info_t *ring)
{
	int ret = esdr_remote_init(NULL);

	if (ret == 0) {
		ret = esdr_remote_rx_start(rate, ring->buf, ring->len / 4U, 0, true);
	}
	if (ret == 0) {
		ret = esdr_remote_rx_reader_init(&eng.r);
		if (ret != 0) {
			esdr_remote_rx_stop();
		}
	}
	return ret;
}
#endif

static void engine_rx_stop(void)
{
	esdr_remote_rx_stop();
}
#endif

static bool engine_runs(const struct pcap_obj *state)
{
	return eng.active && eng.o == state;
}

static void det_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		struct pcap_obj *state;
		uint32_t spent = 0;

		(void)k_sem_take(&eng.go, K_FOREVER);
		state = eng.o;
		state->det_cpu = (int8_t)arch_curr_cpu()->id;
		while (atomic_get(&eng.run)) {
			const uint32_t *words;
			uint64_t index;
			uint32_t lapped = eng.r.lapped;
			uint32_t count = src_peek(&eng.r, &words, &index, DET_CHUNK);
			uint32_t start_cycles, elapsed;

			state->lapped += eng.r.lapped - lapped;
			if (count == 0U) {
				spent = 0;
				k_sleep(DET_IDLE);
				continue;
			}
			start_cycles = k_cycle_get_32();
			/* A word is an int16 I, Q pair in memory. */
			esdr_pcap_detect(state->core, (const int16_t *)words, count,
					 (int64_t)index);
			if (!src_advance(&eng.r, count)) {
				state->bad += count;
			}
			if (esdr_pcap_pending(state->core) != 0U) {
				k_sem_give(&eng.kick);
			}
			elapsed = k_cycle_get_32() - start_cycles;
			state->det_cycles += elapsed;
			spent += elapsed;
			if (spent >= DET_SLICE) {
				/* Behind: the stage holds 8 ms (the P4's ring 65 ms at least, pcap.py's
				 * 130); the display and the knob (on CPU 1 the decoders) get a turn. */
				spent = 0;
				k_sleep(K_TICKS(1));
			}
		}
		k_sem_give(&eng.done);
	}
}

/* The decoded packets into the ring; a full ring sheds or loses them. */
static void ring_put_decoded(struct pcap_obj *state, uint32_t count, bool analysed)
{
	struct esdr_pcap_pkt pkt;

	for (uint32_t k = 0; k < count && esdr_pcap_next(state->core, k, &pkt); k++) {
		/*
		 * With the ring half full (MicroPython takes them slower than they
		 * come), the records of bursts' numbers alone stay out (not the
		 * generic analysis's, paid for already): in a busy band most records
		 * are these (the Wi-Fi's wideband bursts), and a full ring stops the
		 * decoders, the pool fills and packets go.
		 */
		if (pkt.iface == PCAP_IF_BURST && !analysed &&
		    ring_free(state) < state->ring_size / 2U) {
			state->shed++;
		} else if (!ring_put(state, &pkt)) {
			state->ring_lost++;
		}
	}
}

/*
 * The closed bursts decoded a burst a call, the packets into the ring. The generic analysis
 * only while the queue is under a quarter of the pool, ANALYSE_PER_S at most (apps/pcap's
 * decoder.c gives it to separate workers).
 */
static void dec_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		struct pcap_obj *state;
		/* The analyses earned (milliseconds' worth) and when last counted. */
		int64_t earned = 0, last = k_uptime_get();

		(void)k_sem_take(&eng.dec_go, K_FOREVER);
		state = eng.o;
		state->dec_cpu = (int8_t)arch_curr_cpu()->id;
		while (atomic_get(&eng.run)) {
			const uint32_t pending = esdr_pcap_pending(state->core);
			uint32_t start_cycles, count, analyse;
			bool analysed;
			const int64_t now = k_uptime_get();

			if (pending == 0U) {
				(void)k_sem_take(&eng.kick, K_MSEC(10));
				continue;
			}
			if (ring_free(state) < RING_ROOM) {
				/* MicroPython takes them (pcap_take()): until then the pool fills. */
				state->ring_waits++;
				(void)k_sem_take(&eng.room, K_MSEC(10));
				continue;
			}
			earned = MIN(earned + (now - last) * ANALYSE_PER_S, 1000);
			last = now;
			analyse = 4U * pending < state->pool && earned >= 1000 ? 1U : 0U;
			start_cycles = k_cycle_get_32();
			count = esdr_pcap_decode(state->core, 1U, analyse);
			analysed = analyse != 0U && esdr_pcap_analyses_left(state->core) == 0U;
			if (analysed) {
				earned -= 1000;
			}
			ring_put_decoded(state, count, analysed);
			state->dec_cycles += k_cycle_get_32() - start_cycles;
			k_yield();
		}
		k_sem_give(&eng.dec_done);
	}
}

static void engine_halt(void)
{
	if (!eng.active) {
		return;
	}
	atomic_set(&eng.run, 0);
	k_sem_give(&eng.kick);
	k_sem_give(&eng.room);
	(void)k_sem_take(&eng.done, K_FOREVER);
	(void)k_sem_take(&eng.dec_done, K_FOREVER);
	eng.active = false;
	/* No thread reads the ring now; once the parser is out of it, it may go. */
	engine_rx_stop();
	MP_STATE_PORT(esdr_pcap_running) = MP_OBJ_NULL;
#ifdef ESDR_PCAP_ENGINE_LINK
	MP_STATE_PORT(esdr_pcap_ring) = MP_OBJ_NULL;
#endif
}

void esdr_pcap_deinit(void)
{
	/* Before the heap goes: both threads use the state in it. */
	engine_halt();
}

static void thread_up(struct k_thread *thread, k_thread_stack_t *stack, size_t size,
		      k_thread_entry_t entry, int prio, const char *name)
{
	k_thread_create(thread, stack, size, entry, NULL, NULL, NULL, prio, K_FP_REGS, K_FOREVER);
	k_thread_name_set(thread, name);
#if defined(CONFIG_SCHED_CPU_MASK)
	if (arch_num_cpus() > 1) {
		/* Not runnable yet (K_FOREVER): the pin takes. */
		int ret = k_thread_cpu_pin(thread, ENG_CPU);

		__ASSERT(ret == 0, "pin to CPU %d: %d", ENG_CPU, ret);
		ARG_UNUSED(ret);
	}
#endif
	k_thread_start(thread);
}

static mp_obj_t esdr_pcap_start_fn(size_t n_args, const mp_obj_t *args)
{
	mp_obj_t state_obj = args[0];
	struct pcap_obj *state = pcap_of(state_obj);
	uint32_t rate = esdr_pcap_rate(state->core);
	mp_obj_t ring_obj = n_args > 1 ? args[1] : mp_const_none;
	mp_buffer_info_t ring = {0};
	int ret;

	if (eng.active) {
		mp_raise_OSError(EBUSY);
	}
	if (rate != 2000000U && rate != 4000000U) {
		mp_raise_ValueError(MP_ERROR_TEXT("pcap_start: 2 or 4 MS/s"));
	}
	if (state->ring == NULL) {
		mp_raise_ValueError(MP_ERROR_TEXT("pcap_start: a state with a pool"));
	}
#ifdef ESDR_PCAP_ENGINE_LINK
	if (ring_obj == mp_const_none) {
		mp_raise_ValueError(MP_ERROR_TEXT("pcap_start: a ring of PCAP_RING_MIN samples"));
	}
	mp_get_buffer_raise(ring_obj, &ring, MP_BUFFER_WRITE);
	if (((uintptr_t)ring.buf & 3U) != 0U || ring.len / 4U < ESDR_PCAP_RING_MIN ||
	    ring.len / 4U > INT32_MAX) {
		mp_raise_ValueError(MP_ERROR_TEXT("pcap_start: a ring of PCAP_RING_MIN samples"));
	}
#else
	ARG_UNUSED(ring_obj);
#endif
	if (!eng.started) {
		k_sem_init(&eng.go, 0, 1);
		k_sem_init(&eng.done, 0, 1);
		k_sem_init(&eng.dec_go, 0, 1);
		k_sem_init(&eng.dec_done, 0, 1);
		k_sem_init(&eng.kick, 0, 1);
		k_sem_init(&eng.room, 0, 1);
		thread_up(&eng.thread, det_stack, K_KERNEL_STACK_SIZEOF(det_stack), det_fn, DET_PRIO,
			  "esdr_pcap");
		/* MicroPython's own priority (this is its thread). */
		thread_up(&eng.dec_thread, dec_stack, K_KERNEL_STACK_SIZEOF(dec_stack), dec_fn,
			  k_thread_priority_get(k_current_get()), "esdr_pcap_dec");
		eng.started = true;
	}
#ifdef ESDR_PCAP_ENGINE_LINK
	/* Rooted before the parser writes into it. */
	MP_STATE_PORT(esdr_pcap_ring) = ring_obj;
#endif
	ret = engine_rx_start(rate, &ring);
	if (ret != 0) {
#ifdef ESDR_PCAP_ENGINE_LINK
		MP_STATE_PORT(esdr_pcap_ring) = MP_OBJ_NULL;
#endif
		mp_raise_OSError(-ret);
	}
	MP_STATE_PORT(esdr_pcap_running) = state_obj;
	eng.o = state;
	eng.active = true;
	k_sem_reset(&eng.kick);
	k_sem_reset(&eng.room);
	atomic_set(&eng.run, 1);
	k_sem_give(&eng.go);
	k_sem_give(&eng.dec_go);
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_pcap_start_obj, 1, 2, esdr_pcap_start_fn);

static mp_obj_t esdr_pcap_stop_fn(mp_obj_t state_obj)
{
	struct pcap_obj *state = pcap_of(state_obj);

	if (engine_runs(state)) {
		engine_halt();
		esdr_pcap_end(state->core);
	}
	return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_1(esdr_pcap_stop_obj, esdr_pcap_stop_fn);

#else
static bool engine_runs(const struct pcap_obj *state)
{
	ARG_UNUSED(state);
	return false;
}
#endif /* ESDR_PCAP_ENGINE */

static mp_obj_t esdr_pcap_flush_fn(size_t n_args, const mp_obj_t *args)
{
	struct pcap_obj *state = pcap_of(args[0]);
	mp_obj_t out = mp_obj_new_list(0, NULL);
	uint32_t got;

	if (engine_runs(state)) {
		mp_raise_OSError(EBUSY);
	}
	/* What the engine's decoders left in the ring first: they decoded it earlier. */
	(void)ring_take(state, out, UINT32_MAX);
	got = esdr_pcap_flush(state->core, n_args > 1 ? (uint32_t)mp_obj_get_int(args[1]) : 1U);
	return packets(state->core, got, out);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_pcap_flush_obj, 1, 2, esdr_pcap_flush_fn);

static mp_obj_t esdr_pcap_take_fn(size_t n_args, const mp_obj_t *args)
{
	struct pcap_obj *state = pcap_of(args[0]);
	uint32_t most = n_args > 1 ? (uint32_t)mp_obj_get_int(args[1]) : 64U;
	uint32_t analyse = n_args > 2 ? (uint32_t)mp_obj_get_int(args[2]) : 2U;
	uint32_t start_cycles = k_cycle_get_32(), got;
	mp_obj_t out;

	if (engine_runs(state)) {
		/* The decoder thread's packets. */
		out = mp_obj_new_list(0, NULL);
		(void)ring_take(state, out, most);
#ifdef ESDR_PCAP_ENGINE
		k_sem_give(&eng.room);
#endif
		state->busy_cycles += k_cycle_get_32() - start_cycles;
		state->calls++;
		return out;
	}
	got = esdr_pcap_decode(state->core, most, analyse);
	state->busy_cycles += k_cycle_get_32() - start_cycles;
	state->calls++;
	return packets(state->core, got, MP_OBJ_NULL);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_pcap_take_obj, 1, 3, esdr_pcap_take_fn);

static mp_obj_t esdr_pcap_pending_fn(mp_obj_t state_obj)
{
	return mp_obj_new_int_from_uint(esdr_pcap_pending(pcap_of(state_obj)->core));
}
MP_DEFINE_CONST_FUN_OBJ_1(esdr_pcap_pending_obj, esdr_pcap_pending_fn);

static uint64_t cycles_us(uint64_t cycles)
{
	return cycles * 1000000U / sys_clock_hw_cycles_per_sec();
}

static void stat(mp_obj_t dict, qstr key, mp_obj_t value)
{
	mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(key), value);
}

static mp_obj_t esdr_pcap_stats_fn(mp_obj_t state_obj)
{
	struct pcap_obj *state = pcap_of(state_obj);
	struct esdr_pcap_stats stats;
	mp_obj_t stats_dict = mp_obj_new_dict(31);

	esdr_pcap_get_stats(state->core, &stats);
	stat(stats_dict, MP_QSTR_samples, mp_obj_new_int_from_ull(stats.samples));
	stat(stats_dict, MP_QSTR_gaps, mp_obj_new_int_from_uint(stats.gaps));
	stat(stats_dict, MP_QSTR_bursts, mp_obj_new_int_from_uint(stats.bursts));
	stat(stats_dict, MP_QSTR_blips, mp_obj_new_int_from_uint(stats.blips));
	stat(stats_dict, MP_QSTR_truncated, mp_obj_new_int_from_uint(stats.truncated));
	stat(stats_dict, MP_QSTR_ble, mp_obj_new_int_from_uint(stats.ble));
	stat(stats_dict, MP_QSTR_ble_bad, mp_obj_new_int_from_uint(stats.ble_bad));
	stat(stats_dict, MP_QSTR_wpan, mp_obj_new_int_from_uint(stats.wpan));
	stat(stats_dict, MP_QSTR_wpan_bad, mp_obj_new_int_from_uint(stats.wpan_bad));
	stat(stats_dict, MP_QSTR_generic, mp_obj_new_int_from_uint(stats.generic));
	stat(stats_dict, MP_QSTR_wide, mp_obj_new_int_from_uint(stats.wide));
	stat(stats_dict, MP_QSTR_skipped, mp_obj_new_int_from_uint(stats.skipped));
	stat(stats_dict, MP_QSTR_lost, mp_obj_new_int_from_uint(stats.lost));
	stat(stats_dict, MP_QSTR_calls, mp_obj_new_int_from_uint(state->calls));
	stat(stats_dict, MP_QSTR_busy_us, mp_obj_new_int_from_ull(cycles_us(state->busy_cycles)));
	stat(stats_dict, MP_QSTR_ble_us, mp_obj_new_int_from_ull(cycles_us(stats.cyc_ble)));
	stat(stats_dict, MP_QSTR_wpan_us, mp_obj_new_int_from_ull(cycles_us(stats.cyc_wpan)));
	stat(stats_dict, MP_QSTR_generic_us, mp_obj_new_int_from_ull(cycles_us(stats.cyc_generic)));
	stat(stats_dict, MP_QSTR_det_us, mp_obj_new_int_from_ull(cycles_us(state->det_cycles)));
	stat(stats_dict, MP_QSTR_pool_full, mp_obj_new_int_from_uint(stats.pool_full));
	stat(stats_dict, MP_QSTR_lapped, mp_obj_new_int_from_uint(state->lapped));
	stat(stats_dict, MP_QSTR_bad, mp_obj_new_int_from_uint(state->bad));
	stat(stats_dict, MP_QSTR_pending, mp_obj_new_int_from_uint(esdr_pcap_pending(state->core)));
	stat(stats_dict, MP_QSTR_dec_us, mp_obj_new_int_from_ull(cycles_us(state->dec_cycles)));
	stat(stats_dict, MP_QSTR_ring_lost, mp_obj_new_int_from_uint(state->ring_lost));
	stat(stats_dict, MP_QSTR_ring_waits, mp_obj_new_int_from_uint(state->ring_waits));
	stat(stats_dict, MP_QSTR_shed, mp_obj_new_int_from_uint(state->shed));
	stat(stats_dict, MP_QSTR_det_cpu, MP_OBJ_NEW_SMALL_INT(state->det_cpu));
	stat(stats_dict, MP_QSTR_dec_cpu, MP_OBJ_NEW_SMALL_INT(state->dec_cpu));
	return stats_dict;
}
MP_DEFINE_CONST_FUN_OBJ_1(esdr_pcap_stats_obj, esdr_pcap_stats_fn);

/* ---- the table's fields (esdr_pcap_dissect.c: pcap_view.py's dissector in C) ---- */

/* A str of the text, without mp_obj_new_str()'s look for an equal qstr (it walks every pool). */
static mp_obj_t text(const struct esdr_pcap_text *field)
{
	if (field->len == 0U) {
		return MP_OBJ_NEW_QSTR(MP_QSTR_);
	}
	return mp_obj_new_str_copy(&mp_type_str, (const byte *)field->s, field->len);
}

/*
 * The dissector's fixed words (types, PHYs, channels) as str objects in flash: no allocation for
 * them, and the packets kept share them. Hash 0: computed when asked.
 */
#define ROM_STR(s) {{&mp_type_str}, 0, sizeof(s) - 1U, (const byte *)(s)}
static const mp_obj_str_t words[] = {
	ROM_STR("ADV_IND"),     ROM_STR("ADV_DIRECT"),    ROM_STR("ADV_NONCONN"),
	ROM_STR("SCAN_REQ"),    ROM_STR("SCAN_RSP"),      ROM_STR("CONNECT_IND"),
	ROM_STR("ADV_SCAN"),    ROM_STR("ADV_EXT"),       ROM_STR("AUX_CONN_RSP"),
	ROM_STR("LL_CONN_UPDATE"), ROM_STR("LL_CHAN_MAP"), ROM_STR("LL_TERMINATE"),
	ROM_STR("LL_ENC_REQ"),  ROM_STR("LL_ENC_RSP"),    ROM_STR("LL_VERSION"),
	ROM_STR("LL_LENGTH_REQ"), ROM_STR("LL_LENGTH_RSP"), ROM_STR("Empty"),
	ROM_STR("L2CAP"),       ROM_STR("L2CAP+"),        ROM_STR("Beacon"),
	ROM_STR("Data"),        ROM_STR("Ack"),           ROM_STR("Cmd"),
	ROM_STR("Rsvd"),        ROM_STR("Multi"),         ROM_STR("Frag"),
	ROM_STR("Ext"),         ROM_STR("AssocReq"),      ROM_STR("AssocRsp"),
	ROM_STR("Disassoc"),    ROM_STR("DataReq"),       ROM_STR("PanConflict"),
	ROM_STR("Orphan"),      ROM_STR("BeaconReq"),     ROM_STR("Realign"),
	ROM_STR("GtsReq"),      ROM_STR("?"),             ROM_STR("CW"),
	ROM_STR("OOK"),         ROM_STR("2FSK"),          ROM_STR("4FSK"),
	ROM_STR("MSK"),         ROM_STR("BPSK"),          ROM_STR("QPSK"),
	ROM_STR("Wide"),        ROM_STR("LE 1M"),         ROM_STR("LE 2M"),
	ROM_STR("LE Coded"),    ROM_STR("O-QPSK"),        ROM_STR("malformed"),
};
/* "0" to "39": the Bluetooth LE channels, 802.15.4's 11 to 26 among them. */
static const mp_obj_str_t channels[] = {
	ROM_STR("0"),  ROM_STR("1"),  ROM_STR("2"),  ROM_STR("3"),  ROM_STR("4"),  ROM_STR("5"),
	ROM_STR("6"),  ROM_STR("7"),  ROM_STR("8"),  ROM_STR("9"),  ROM_STR("10"), ROM_STR("11"),
	ROM_STR("12"), ROM_STR("13"), ROM_STR("14"), ROM_STR("15"), ROM_STR("16"), ROM_STR("17"),
	ROM_STR("18"), ROM_STR("19"), ROM_STR("20"), ROM_STR("21"), ROM_STR("22"), ROM_STR("23"),
	ROM_STR("24"), ROM_STR("25"), ROM_STR("26"), ROM_STR("27"), ROM_STR("28"), ROM_STR("29"),
	ROM_STR("30"), ROM_STR("31"), ROM_STR("32"), ROM_STR("33"), ROM_STR("34"), ROM_STR("35"),
	ROM_STR("36"), ROM_STR("37"), ROM_STR("38"), ROM_STR("39"),
};

static mp_obj_t word(const struct esdr_pcap_text *field)
{
	for (size_t k = 0; k < MP_ARRAY_SIZE(words); k++) {
		if (words[k].len == field->len &&
		    memcmp(words[k].data, field->s, field->len) == 0) {
			return MP_OBJ_FROM_PTR(&words[k]);
		}
	}
	return text(field);
}

static mp_obj_t channel(const struct esdr_pcap_text *field)
{
	uint32_t number = 0;

	if (field->len == 0U || field->len > 2U || (field->len == 2U && field->s[0] == '0')) {
		return text(field);
	}
	for (size_t k = 0; k < field->len; k++) {
		if (field->s[k] < '0' || field->s[k] > '9') {
			return text(field);
		}
		number = number * 10U + (uint32_t)(field->s[k] - '0');
	}
	return number < MP_ARRAY_SIZE(channels) ? MP_OBJ_FROM_PTR(&channels[number]) : text(field);
}

static mp_obj_t esdr_pcap_dissect_fn(mp_obj_t iface, mp_obj_t rec)
{
	mp_buffer_info_t buffer_info;
	struct esdr_pcap_fields fields;

	mp_get_buffer_raise(rec, &buffer_info, MP_BUFFER_READ);
	esdr_pcap_dissect((uint32_t)mp_obj_get_int(iface), buffer_info.buf, buffer_info.len,
			  &fields);
	mp_obj_t items[9] = {
		channel(&fields.channel),
		word(&fields.phy),
		word(&fields.kind),
		text(&fields.src),
		text(&fields.dst),
		mp_obj_new_bool(fields.random),
		text(&fields.info),
		mp_obj_new_int_from_uint(fields.length),
		fields.ok < 0 ? mp_const_none : mp_obj_new_bool(fields.ok),
	};

	return mp_obj_new_tuple(9, items);
}
MP_DEFINE_CONST_FUN_OBJ_2(esdr_pcap_dissect_obj, esdr_pcap_dissect_fn);

#ifdef ESDR_PCAP_ENGINE
/*
 * pcap_take()'s packets as the egg's Pkt objects (eggs/pcap/pcap_view.py: what its __init__()
 * and _dissect() set, neither called), dissected here, their attribute map sized once for all
 * PKT_FIELDS: Python's stores grew it eight times, each a new table in a fragmented heap that
 * the allocator searched from the last freed block (on the XIAO 135 us a packet for the first
 * twelve, 600 more for the dissector's eight).
 */
#define PKT_FIELDS 20U
#define PKT_SLOTS  23U

static void pkt_put(mp_obj_instance_t *instance, qstr q, mp_obj_t value)
{
	mp_map_lookup(&instance->members, MP_OBJ_NEW_QSTR(q), MP_MAP_LOOKUP_ADD_IF_NOT_FOUND)
		->value = value;
}

/*
 * pcap_take_pkts(state, n, cls, no, t0, at0, rate, freq) -> [Pkt]: up to n packets the
 * decoders made, numbered from no + 1, at t0 + (at - at0) / rate seconds, freq their channel's.
 */
static mp_obj_t esdr_pcap_take_pkts_fn(size_t n_args, const mp_obj_t *args)
{
	struct pcap_obj *state = pcap_of(args[0]);
	const uint32_t most = (uint32_t)mp_obj_get_int(args[1]);
	mp_int_t packet_no = mp_obj_get_int(args[3]);
	const mp_float_t base_time = mp_obj_get_float(args[4]);
	const long long at0 = mp_obj_get_ll(args[5]);
	const mp_float_t rate = mp_obj_get_float(args[6]);
	const uint32_t start_cycles = k_cycle_get_32();
	uint32_t read_at = state->rd, got = 0;
	mp_obj_t out;

	ARG_UNUSED(n_args);
	/* A class of the egg's (not a native type, whose instances look otherwise). */
	if (!mp_obj_is_type(args[2], &mp_type_type) ||
	    ((mp_obj_type_t *)MP_OBJ_TO_PTR(args[2]))->name != MP_QSTR_Pkt) {
		mp_raise_TypeError(MP_ERROR_TEXT("pcap_take_pkts: pcap_view.Pkt"));
	}
	if (!engine_runs(state)) {
		mp_raise_OSError(EINVAL);
	}
	out = mp_obj_new_list(0, NULL);
	while (got < most && state->ring != NULL) {
		const uint32_t write_at = __atomic_load_n(&state->wr, __ATOMIC_ACQUIRE);
		const uint32_t pos = read_at & (state->ring_size - 1U);
		const uint8_t *src = &state->ring[pos];
		const mp_obj_type_t *native_base = NULL;
		struct esdr_pcap_fields fields;
		mp_obj_instance_t *pkt_obj;
		struct ring_hdr hdr;

		if (read_at == write_at) {
			break;
		}
		memcpy(&hdr.size, src, sizeof(hdr.size));
		if (hdr.size == RING_PAD) {
			read_at += state->ring_size - pos;
			continue;
		}
		memcpy(&hdr, src, sizeof(hdr));
		esdr_pcap_dissect(hdr.iface, src + sizeof(hdr), hdr.len, &fields);
		pkt_obj = mp_obj_new_instance(MP_OBJ_TO_PTR(args[2]), &native_base);
		mp_map_init(&pkt_obj->members, PKT_SLOTS);
		pkt_put(pkt_obj, MP_QSTR_iface, MP_OBJ_NEW_SMALL_INT(hdr.iface));
		pkt_put(pkt_obj, MP_QSTR_at, mp_obj_new_int_from_ll(hdr.at));
		pkt_put(pkt_obj, MP_QSTR_ok,
			mp_obj_new_bool(fields.ok >= 0 ? fields.ok != 0 : hdr.ok != 0U));
		pkt_put(pkt_obj, MP_QSTR_offset, mp_obj_new_int(hdr.offset_hz));
		pkt_put(pkt_obj, MP_QSTR_us, mp_obj_new_int_from_uint(hdr.duration_us));
		pkt_put(pkt_obj, MP_QSTR_rec, mp_obj_new_bytes(src + sizeof(hdr), hdr.len));
		pkt_put(pkt_obj, MP_QSTR_comment,
			hdr.comment_len != 0U
				? mp_obj_new_str_copy(&mp_type_str, src + sizeof(hdr) + hdr.len,
						      hdr.comment_len)
				: mp_const_none);
		pkt_put(pkt_obj, MP_QSTR_no, mp_obj_new_int(++packet_no));
		pkt_put(pkt_obj, MP_QSTR_t,
			mp_obj_new_float(base_time + (mp_float_t)(hdr.at - at0) / rate));
		pkt_put(pkt_obj, MP_QSTR_freq, args[7]);
		pkt_put(pkt_obj, MP_QSTR_power, mp_obj_new_float((mp_float_t)hdr.power_x10 / 10));
		pkt_put(pkt_obj, MP_QSTR_floor, mp_obj_new_float((mp_float_t)hdr.floor_x10 / 10));
		pkt_put(pkt_obj, MP_QSTR_channel, channel(&fields.channel));
		pkt_put(pkt_obj, MP_QSTR_phy, word(&fields.phy));
		pkt_put(pkt_obj, MP_QSTR_kind, word(&fields.kind));
		pkt_put(pkt_obj, MP_QSTR_src, text(&fields.src));
		pkt_put(pkt_obj, MP_QSTR_dst, text(&fields.dst));
		pkt_put(pkt_obj, MP_QSTR_random, mp_obj_new_bool(fields.random));
		pkt_put(pkt_obj, MP_QSTR_info, text(&fields.info));
		pkt_put(pkt_obj, MP_QSTR_length, mp_obj_new_int_from_uint(fields.length));
		mp_obj_list_append(out, MP_OBJ_FROM_PTR(pkt_obj));
		read_at += hdr.size;
		__atomic_store_n(&state->rd, read_at, __ATOMIC_RELEASE);
		got++;
	}
	k_sem_give(&eng.room);
	state->busy_cycles += k_cycle_get_32() - start_cycles;
	state->calls++;
	return out;
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_pcap_take_pkts_obj, 8, 8, esdr_pcap_take_pkts_fn);
#endif

/* ---- pcapng (esdr_pcap_core.c: apps/pcap's writer and interfaces) ---- */

static mp_obj_t esdr_pcapng_head_fn(mp_obj_t hardware, mp_obj_t os_name, mp_obj_t appl)
{
	vstr_t text;
	int written;

	vstr_init(&text, 1024);
	written = esdr_pcap_head((uint8_t *)text.buf, text.alloc, mp_obj_str_get_str(hardware),
				 mp_obj_str_get_str(os_name), mp_obj_str_get_str(appl));
	if (written < 0) {
		mp_raise_ValueError(MP_ERROR_TEXT("pcapng: names too long"));
	}
	text.len = (size_t)written;
	return mp_obj_new_bytes_from_vstr(&text);
}
MP_DEFINE_CONST_FUN_OBJ_3(esdr_pcapng_head_obj, esdr_pcapng_head_fn);

static mp_obj_t esdr_pcapng_epb_fn(size_t n_args, const mp_obj_t *args)
{
	mp_buffer_info_t buffer_info;
	const char *comment = NULL;
	uint32_t iface = (uint32_t)mp_obj_get_int(args[0]);
	uint64_t t_ns = (uint64_t)mp_obj_get_ll(args[1]);
	vstr_t text;
	int written;

	mp_get_buffer_raise(args[2], &buffer_info, MP_BUFFER_READ);
	if (n_args > 3 && args[3] != mp_const_none) {
		comment = mp_obj_str_get_str(args[3]);
	}
	if (iface >= PCAP_IF_COUNT || buffer_info.len > UINT16_MAX) {
		mp_raise_ValueError(MP_ERROR_TEXT("pcapng_epb: interface or length"));
	}
	vstr_init(&text, esdr_pcap_epb_size((uint32_t)buffer_info.len, comment));
	written = esdr_pcap_epb((uint8_t *)text.buf, text.alloc, iface, t_ns, buffer_info.buf,
				(uint32_t)buffer_info.len, comment);
	if (written < 0) {
		mp_raise_ValueError(MP_ERROR_TEXT("pcapng_epb"));
	}
	text.len = (size_t)written;
	return mp_obj_new_bytes_from_vstr(&text);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(esdr_pcapng_epb_obj, 3, 4, esdr_pcapng_epb_fn);
