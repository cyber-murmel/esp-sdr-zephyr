/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The radio behind a link (esdr_remote.h): the WHY2025 badge's ESP32-C6 running
 * apps/osmosdr (serial variant), over SDIO where the board names the host slot as chosen esdr,link-sdio
 * (function 1, the C6's SLC protocol: up to 2 MS/s), else over the UART it names as chosen
 * esdr,link-uart (the P4's UART1 at 5 Mbaud, CTS on GPIO14: the C6 holds the P4 off while its
 * transmit ring is full; up to 250 kS/s).
 *
 * Receive: the UART's interrupt or the SDIO reader thread fills a byte ring, a parser thread
 * splits it into reply frames (struct esdr_ser_hdr) and sample blocks (struct
 * esdr_block_hdr) by the transport's host side, shared with the bridge app
 * (lib/esdr/src/esdr_link_host.c). Samples go to the capture buffer and the monitor
 * (esdr_rx_latest()), the gapless stream's segments to the monitor and a hook (esdr_gl.c).
 * Transmit: requests and transmit frames go out one frame at a time; a feeder thread streams a
 * buffer.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <esp_assert.h>
#include <hal/uart_ll.h>
#include <esp_sdr/esp_sdr_place.h>

#include "esdr_defs.h"
#include "esdr_hb.h"
#include <esp_sdr/esdr_link_host.h>
#include "esdr_mon.h"
#include "esdr_remote.h"
#include "esdr_rx.h"
#include <esp_sdr/esdr_seg.h>

#define LINK_SDIO DT_CHOSEN(esdr_link_sdio)
#define LINK_UART DT_CHOSEN(esdr_link_uart)

#if DT_NODE_EXISTS(LINK_SDIO)
#include <esp_sdr/esdr_sdio_host.h>
#endif

/* At 500 kB/s: 130 ms of bytes while the parser is held up (over SDIO at 4 MB/s, 16 ms). */
#define RING_BYTES 65536U
#define TX_FRAME_PAIRS (ESDR_BLOCK_BYTES / 2U)

#define PARSER_STACK 2048
/* Cooperative, above MicroPython (the main thread, 0): a GUI that draws holds the link up
 * otherwise, the ring overflows and a block loses bytes. */
#define PARSER_PRIO  K_PRIO_COOP(2)
#define FEEDER_STACK 2048
/* Cooperative too: 250 kS/s takes all the link has, and MicroPython running does not hold the
 * feeder up (it sleeps on the transmit FIFO, not in a spin). */
#define FEEDER_PRIO  K_PRIO_COOP(3)
/* The transmit FIFO wakes the writer this long at most (CTS held: the radio's ring is full). */
#define TX_ROOM_WAIT K_MSEC(2)
/* The burst requester waits on replies; it may wait behind MicroPython too. */
#define BURST_STACK 1024
#define BURST_PRIO  7

static struct esdr_info info;
static bool opened;

/* ---- receive: the byte ring ---- */

/* In PSRAM, as the monitor: internal RAM is the kernel's and the drivers'. */
static uint8_t ring[RING_BYTES] ESP_SDR_DATA(BULK, ring);
static volatile uint32_t ring_head, ring_tail;
static K_SEM_DEFINE(ring_sem, 0, 1);

#if DT_NODE_EXISTS(LINK_SDIO)
/* ---- the link: SDIO ---- */

/* The radio's SLC protocol: lib/esdr/src/esdr_sdio_host.c, shared with the bridge app. */
#define SDIO_CHUNK      16384U
#define SDIO_READY_MS   3000
/* The reader: cooperative, above MicroPython, as the parser; it sleeps a tick when idle. */
#define READER_STACK    2048
#define READER_PRIO     K_PRIO_COOP(3)

static const struct device *const sdhc = DEVICE_DT_GET(LINK_SDIO);
/* A DMA buffer in internal RAM. */
static uint8_t chunk[SDIO_CHUNK] __aligned(64);

/* What the radio offers, into the ring as it has room (else the radio's blocks wait). */
static void reader_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		uint32_t room = RING_BYTES - (ring_head - ring_tail);
		int read_bytes = esdr_sdio_read(chunk, MIN((uint32_t)SDIO_CHUNK, room));

		if (read_bytes <= 0) {
			k_sleep(K_TICKS(1));
			continue;
		}
		for (uint32_t k = 0; k < (uint32_t)read_bytes;) {
			uint32_t ring_at = ring_head % RING_BYTES;
			uint32_t chunk_bytes = MIN((uint32_t)read_bytes - k, RING_BYTES - ring_at);

			memcpy(&ring[ring_at], chunk + k, chunk_bytes);
			ring_head += chunk_bytes;
			k += chunk_bytes;
		}
		k_sem_give(&ring_sem);
	}
}
K_THREAD_STACK_DEFINE(reader_stack, READER_STACK);
static struct k_thread reader_thread;

static int link_send(const void *first, size_t first_bytes, const void *second, size_t second_bytes)
{
	return esdr_sdio_send(first, first_bytes, second, second_bytes, ESDR_LINK_TIMEOUT_MS);
}

static int link_open(void)
{
	int ret = esdr_sdio_open(sdhc, SDIO_READY_MS);

	if (ret != 0) {
		return ret;
	}
	k_thread_create(&reader_thread, reader_stack, K_THREAD_STACK_SIZEOF(reader_stack),
			reader_fn, NULL, NULL, NULL, READER_PRIO, 0, K_NO_WAIT);
	k_thread_name_set(&reader_thread, "esdr_sdio");
	return 0;
}
#else
/* ---- the link: a UART ---- */

static const struct device *const link_uart = DEVICE_DT_GET(LINK_UART);
static uart_dev_t *const link_hw = (uart_dev_t *)DT_REG_ADDR(LINK_UART);
/* The transmit FIFO is down to CONFIG_UART_ESP32_TX_FIFO_THRESH bytes. */
static K_SEM_DEFINE(tx_room, 0, 1);
/* One writer at a time (a frame goes out whole). */
static K_MUTEX_DEFINE(write_lock);

static void link_isr(const struct device *dev, void *user_data)
{
	uint8_t tmp[128];

	ARG_UNUSED(user_data);
	uart_irq_update(dev);
	if (uart_irq_tx_ready(dev) != 0) {
		uart_irq_tx_disable(dev);
		k_sem_give(&tx_room);
	}
	while (uart_irq_rx_ready(dev) != 0) {
		int read_count = uart_fifo_read(dev, tmp, sizeof(tmp));

		if (read_count <= 0) {
			break;
		}
		for (int i = 0; i < read_count; i++) {
			uint32_t head = ring_head;

			if (head - ring_tail >= RING_BYTES) {
				/* Counted as lost by the parser through the resync. */
				break;
			}
			ring[head % RING_BYTES] = tmp[i];
			ring_head = head + 1U;
		}
	}
	k_sem_give(&ring_sem);
}

static void link_write(const void *data, size_t remaining)
{
	const uint8_t *cursor = data;

	while (remaining > 0U) {
		uint32_t room = uart_ll_get_txfifo_len(link_hw);

		if (room == 0U) {
			/* 128 bytes leave in 256 us, unless the radio holds CTS. (A tick's sleep here
			 * took 2 ms: 64 kB/s.) */
			k_sem_reset(&tx_room);
			uart_irq_tx_enable(link_uart);
			(void)k_sem_take(&tx_room, TX_ROOM_WAIT);
			continue;
		}
		room = MIN(room, (uint32_t)remaining);
		uart_ll_write_txfifo(link_hw, cursor, room);
		cursor += room;
		remaining -= room;
	}
}

static int link_send(const void *first, size_t first_len, const void *second, size_t second_len)
{
	k_mutex_lock(&write_lock, K_FOREVER);
	link_write(first, first_len);
	if (second_len > 0U) {
		link_write(second, second_len);
	}
	k_mutex_unlock(&write_lock);
	return 0;
}

static int link_open(void)
{
	const struct uart_config cfg = {
		.baudrate = DT_PROP(LINK_UART, current_speed),
		.parity = UART_CFG_PARITY_NONE,
		.stop_bits = UART_CFG_STOP_BITS_1,
		.data_bits = UART_CFG_DATA_BITS_8,
		.flow_ctrl = UART_CFG_FLOW_CTRL_NONE,
	};
	int ret;

	if (!device_is_ready(link_uart)) {
		return -ENODEV;
	}
	/* The rate set at boot from current-speed does not hold on the P4: set it again. */
	ret = uart_configure(link_uart, &cfg);
	if (ret < 0) {
		return ret;
	}
	/* CTS (the radio's RTS) holds the transmitter while the radio's ring is full. */
	uart_ll_set_hw_flow_ctrl(link_hw, UART_HW_FLOWCTRL_CTS, 0);
	uart_irq_callback_user_data_set(link_uart, link_isr, NULL);
	uart_irq_rx_enable(link_uart);
	return 0;
}
#endif

/* ---- requests ---- */

static uint8_t *get_frame(void *user);
static void frame_done(uint8_t *blk, void *user);

static struct esdr_link link = {
	.send = link_send,
	.get_block = get_frame,
	.on_block = frame_done,
};

int esdr_remote_request(uint8_t req, uint16_t value, const void *data, uint16_t len,
			void *reply, uint16_t reply_max)
{
	return esdr_link_request(&link, req, value, data, len, reply, reply_max);
}

static int link_init(void)
{
	esdr_link_init(&link);
	return 0;
}
SYS_INIT(link_init, APPLICATION, 0);

/* ---- receive: samples ---- */

static struct {
	volatile bool active;
	int16_t *buf;
	size_t cap;
	uint64_t count;
	bool wrap;
	bool have_index;
	uint64_t next_index;
	struct esdr_remote_rx_stats st;
	/* Bursts (esdr_remote_rx_start_burst()): the radio's native rate in MHz (0: a stream),
	 * kept at 1 / decim through the half-band filter. */
	uint16_t burst_mhz;
	uint8_t decim;
	struct esdr_hb hb;
	/* The link's resyncs when the run started. */
	uint32_t resyncs0;
} rx;

static void rx_done_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	(void)esdr_remote_request(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0, NULL, 0);
}
static K_WORK_DEFINE(rx_done_work, rx_done_work_fn);

/* The parser fills buffers under it; stop and start change them under it. */
static K_MUTEX_DEFINE(rx_lock);

/*
 * The ring's reader (esdr_remote_rx_reader_*, the Pcap engine's detector thread), as
 * esp_sdr_ring_stage.c's: the parser stores a block's samples, then publishes the stored count
 * (written, the low half of rx.st.samples) with a release store; a hole goes into the log
 * before its block (where it starts in that count and its first sample's stream index). The
 * run's generation moves on at every start and stop, so a reader never takes another run's
 * counts for its ring. The reader may run on the other CPU (the WHY2025 badge's engine on
 * CPU 1): its checks leave a block's room for the one the parser may be storing, whose stores
 * the parser orders after the count it published last (rd_publish()); the reader orders its
 * reads of the samples before its look at the count (esdr_remote_rx_advance()).
 */
#define RD_HOLES 32U
/* Samples a block stores at most. */
#define RD_BLOCK (ESDR_BLOCK_PAYLOAD / 2U)
/* Lapped: within this many samples of a ring behind. */
#define RD_SLACK (4U * RD_BLOCK)

static struct {
	uint32_t written, holes, gen;
	/* The stream index of the next sample stored. */
	uint64_t next;
	struct {
		uint32_t at, rsvd;
		uint64_t index;
	} hole[RD_HOLES];
} rd;

/* A run starts (under rx_lock): sample 0 is stream index 0. */
static void rd_start(void)
{
	rd.next = 0U;
	rd.hole[0].at = 0U;
	rd.hole[0].index = 0U;
	__atomic_store_n(&rd.written, 0U, __ATOMIC_RELAXED);
	__atomic_store_n(&rd.holes, 1U, __ATOMIC_RELAXED);
	__atomic_store_n(&rd.gen, rd.gen + 1U, __ATOMIC_RELEASE);
}

/* The parser: @p lost samples missing before the block it stores next. */
static void rd_hole(uint64_t lost)
{
	uint32_t k = rd.holes;

	rd.next += lost;
	rd.hole[k % RD_HOLES].at = (uint32_t)rx.st.samples;
	rd.hole[k % RD_HOLES].index = rd.next;
	__atomic_store_n(&rd.holes, k + 1U, __ATOMIC_RELEASE);
}

/* The parser: @p sample_count samples stored, readable now. */
static void rd_publish(uint32_t sample_count)
{
	rd.next += sample_count;
	__atomic_store_n(&rd.written, (uint32_t)rx.st.samples, __ATOMIC_RELEASE);
	/*
	 * The next block's stores after this count, for a reader on the other CPU: one that saw
	 * them then sees the count, and its block of slack covers them (rx_lock's unlock and lock
	 * between blocks order them as well; this does not rely on it).
	 */
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

/*
 * @p sample_count pairs (int16 with @p wide, else int8) in runs: into the buffer (up to its wrap or
 * its end, and up to the run's count), and the newest into the monitor (esdr_mon.c). 2 MS/s over
 * SDIO did not fit one sample at a time.
 */
static void rx_store_block(const void *iq_samples, uint32_t sample_count, bool wide)
{
	uint32_t take = sample_count;

	if (wide) {
		esdr_mon_put_s16(iq_samples, sample_count);
	} else {
		esdr_mon_put_s8(iq_samples, sample_count);
	}

	if (rx.count != 0U) {
		take = (uint32_t)MIN((uint64_t)take, rx.count > rx.st.samples ?
						     rx.count - rx.st.samples : 0U);
	}
	if (rx.buf == NULL) {
		rx.st.samples += take;
		return;
	}
	for (uint32_t k = 0; k < take;) {
		uint64_t store_at = rx.wrap ? rx.st.samples % rx.cap : rx.st.samples;
		uint32_t chunk_samples;

		if (store_at >= rx.cap) {
			return;
		}
		chunk_samples = (uint32_t)MIN((uint64_t)(take - k), rx.cap - store_at);
		if (wide) {
			memcpy(&rx.buf[2U * store_at], (const int16_t *)iq_samples + 2U * k,
			       chunk_samples * 2U * sizeof(int16_t));
		} else {
			esdr_widen(&rx.buf[2U * store_at], (const int8_t *)iq_samples + 2U * k,
				   chunk_samples);
		}
		rx.st.samples += chunk_samples;
		k += chunk_samples;
	}
}

/*
 * A burst's block: as it is, or halved by the half-band filter (-1 0 9 16 9 0 -1) / 32, the
 * burst's own (a new burst starts it again). Bursts follow each other with gaps.
 */
static void on_burst_block(const struct esdr_block_hdr *header, const uint8_t *payload,
			   uint32_t sample_count)
{
	bool wide = (sys_le16_to_cpu(header->flags) & ESDR_BLK_16BIT) != 0U;

	if (header->index == 0U) {
		if (rx.have_index) {
			rx.st.gaps++;
		}
		rx.have_index = true;
		memset(&rx.hb, 0, sizeof(rx.hb));
	}
	if (rx.decim == 1U) {
		rx_store_block(payload, sample_count, wide);
	} else {
		/* A pair per two inputs at most, of 2 bytes each at the narrowest. */
		static int16_t out[ESDR_BLOCK_PAYLOAD / 2U + 2U];

		rx_store_block(out, esdr_hb_block(&rx.hb, payload, sample_count, wide, out), true);
	}
}

/* ---- triggered snapshots (ESDR_MODE_TRIGGER) ---- */

/* Two snapshot buffers: one being filled, the newest complete one for esdr_remote_trig_get(). */
static int8_t trg_buf[2][2U * ESDR_TRIG_SAMPLES] ESP_SDR_DATA(BULK, trg_buf);
static K_MUTEX_DEFINE(trg_lock);
static struct {
	volatile bool active;
	/* The buffer being filled, its samples so far and the first one's index (trigger 0). */
	uint8_t fill;
	uint32_t got;
	int64_t first;
	/* The newest complete snapshot: buffer, sequence (from 1), samples before the trigger. */
	int8_t done;
	uint32_t seq, trig;
	struct esdr_remote_trig_stats st;
} trg = {.done = -1};

/* The gapless stream (ESDR_MODE_GAPLESS, below). */
static struct {
	volatile bool active;
	bool monitor;
	void (*volatile hook)(const uint8_t *blk);
	struct esdr_seg_track track;
	struct esdr_remote_gl_stats st;
} gl;

static void on_trig_block(const struct esdr_block_hdr *header, const uint8_t *payload,
			  uint32_t sample_count)
{
	int64_t index = (int64_t)header->index;

	if (!trg.active || sample_count > ESDR_BLOCK_PAYLOAD / 2U) {
		return;
	}
	k_mutex_lock(&trg_lock, K_FOREVER);
	if ((sys_le16_to_cpu(header->flags) & ESDR_BLK_GAP) != 0U) {
		if (trg.got != 0U) {
			trg.st.broken++;
		}
		trg.fill = trg.done == 0 ? 1U : 0U;
		trg.got = 0;
		trg.first = index;
	}
	if (index != trg.first + (int64_t)trg.got || trg.got + sample_count > ESDR_TRIG_SAMPLES) {
		/* A block missing: this snapshot is lost, the next starts with ESDR_BLK_GAP. */
		if (trg.got != 0U) {
			trg.st.broken++;
		}
		trg.got = 0;
		trg.first = INT64_MIN / 2;
		k_mutex_unlock(&trg_lock);
		return;
	}
	memcpy(&trg_buf[trg.fill][2U * trg.got], payload, 2U * sample_count);
	trg.got += sample_count;
	if (trg.got == ESDR_TRIG_SAMPLES) {
		trg.done = (int8_t)trg.fill;
		trg.seq++;
		trg.trig = (uint32_t)(-trg.first);
		trg.st.snapshots++;
		trg.got = 0;
		trg.fill ^= 1U;
	}
	k_mutex_unlock(&trg_lock);
}

int esdr_remote_trig_start(uint16_t ratio_x16, uint32_t post)
{
	uint8_t post_le[4];
	int ret;

	esdr_remote_rx_stop();
	sys_put_le32(post, post_le);
	ret = esdr_remote_request(ESDR_REQ_SET_TRIGGER, ratio_x16, post_le, sizeof(post_le), NULL,
				  0);
	if (ret < 0) {
		return ret;
	}
	k_mutex_lock(&trg_lock, K_FOREVER);
	trg.got = 0;
	trg.done = -1;
	trg.seq = 0;
	memset(&trg.st, 0, sizeof(trg.st));
	trg.active = true;
	k_mutex_unlock(&trg_lock);
	ret = esdr_remote_request(ESDR_REQ_SET_MODE, ESDR_MODE_TRIGGER, NULL, 0, NULL, 0);
	if (ret < 0) {
		trg.active = false;
	}
	return ret < 0 ? ret : 0;
}

void esdr_remote_reset(void)
{
	esdr_remote_rx_stop();
	esdr_remote_tx_stop();
	trg.active = false;
	gl.active = false;
	k_mutex_lock(&trg_lock, K_FOREVER);
	trg.got = 0;
	trg.done = -1;
	trg.seq = 0;
	memset(&trg.st, 0, sizeof(trg.st));
	k_mutex_unlock(&trg_lock);
	/* A radio without the request keeps its settings; the streams are off all the same. */
	(void)esdr_remote_request(ESDR_REQ_RESET, 0, NULL, 0, NULL, 0);
}

void esdr_remote_trig_stop(void)
{
	trg.active = false;
	(void)esdr_remote_request(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0, NULL, 0);
}

bool esdr_remote_trig_get(int8_t *dst, uint32_t after, uint32_t *seq, uint32_t *trig)
{
	bool fresh;

	k_mutex_lock(&trg_lock, K_FOREVER);
	fresh = trg.done >= 0 && trg.seq != after;
	if (fresh) {
		memcpy(dst, trg_buf[trg.done], sizeof(trg_buf[0]));
		*seq = trg.seq;
		*trig = trg.trig;
	}
	k_mutex_unlock(&trg_lock);
	return fresh;
}

void esdr_remote_trig_stats(struct esdr_remote_trig_stats *stats)
{
	k_mutex_lock(&trg_lock, K_FOREVER);
	*stats = trg.st;
	k_mutex_unlock(&trg_lock);
}

/* ---- gapless receive (ESDR_MODE_GAPLESS) ---- */

/*
 * A segment's pairs into the monitor (its newest ESDR_MON_SAMPLES), as 32 times the raw units:
 * (item << shift) + (2^shift - 1) / 2 - dc (esdr_seg_hdr), full scale 16384 as bursts.
 */
static int gl_seg_cb(const struct esdr_seg *seg, void *user)
{
	const unsigned int sh = MIN(seg->shift, 9U) + 5U;
	const int32_t half = 16 * (int32_t)((1U << seg->shift) - 1U);
	const int32_t offset_i = half - 32 * (int32_t)seg->dc_i,
		      offset_q = half - 32 * (int32_t)seg->dc_q;
	const uint32_t pairs = seg->pairs,
		       skip = pairs > ESDR_MON_SAMPLES ? pairs - ESDR_MON_SAMPLES : 0U;
	uint64_t gap = esdr_seg_track_gap(&gl.track, seg);

	ARG_UNUSED(user);
	gl.st.segments++;
	gl.st.pairs += pairs;
	if (gap != 0U && gap != ESDR_SEG_GAP_START) {
		gl.st.gaps++;
	}
	if (!gl.monitor) {
		return 0;
	}
	for (uint32_t k = skip; k < pairs; k++) {
		int32_t i =
			CLAMP(((int32_t)seg->iq[2U * k] << sh) + offset_i, INT16_MIN, INT16_MAX);
		int32_t q = CLAMP(((int32_t)seg->iq[2U * k + 1U] << sh) + offset_q, INT16_MIN,
				  INT16_MAX);

		*esdr_mon_slot(k) = (uint16_t)i | ((uint32_t)(uint16_t)q << 16);
	}
	esdr_mon_advance(pairs);
	return 0;
}

static void on_seg_block(const uint8_t *blk)
{
	void (*hook)(const uint8_t *blk) = gl.hook;

	if (!gl.active) {
		return;
	}
	gl.st.blocks++;
	if (esdr_seg_parse(blk, ESDR_BLOCK_BYTES, gl_seg_cb, NULL) < 0) {
		gl.st.bad++;
		return;
	}
	if (hook != NULL) {
		hook(blk);
	}
}

int esdr_remote_gl_start(const struct esdr_gapless_cfg *cfg, bool monitor)
{
	int ret;

	esdr_remote_rx_stop();
	trg.active = false;
	/* A radio without the mode refuses its settings. */
	ret = esdr_remote_request(ESDR_REQ_SET_GAPLESS, 0, cfg, sizeof(*cfg), NULL, 0);
	if (ret < 0) {
		return ret;
	}
	k_mutex_lock(&rx_lock, K_FOREVER);
	memset(&gl.st, 0, sizeof(gl.st));
	esdr_seg_track_reset(&gl.track);
	gl.monitor = monitor;
	gl.active = true;
	k_mutex_unlock(&rx_lock);
	ret = esdr_remote_request(ESDR_REQ_SET_MODE, ESDR_MODE_GAPLESS, NULL, 0, NULL, 0);
	if (ret < 0) {
		gl.active = false;
	}
	return ret < 0 ? ret : 0;
}

void esdr_remote_gl_stop(void)
{
	if (!gl.active) {
		return;
	}
	gl.active = false;
	(void)esdr_remote_request(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0, NULL, 0);
}

bool esdr_remote_gl_busy(void)
{
	return gl.active;
}

void esdr_remote_gl_stats(struct esdr_remote_gl_stats *stats)
{
	k_mutex_lock(&rx_lock, K_FOREVER);
	*stats = gl.st;
	k_mutex_unlock(&rx_lock);
}

int esdr_remote_gl_radio_stats(struct esdr_gapless_stats *stats)
{
	int ret;

	/* An older radio sends fewer fields: the rest read 0. */
	memset(stats, 0, sizeof(*stats));
	ret = esdr_remote_request(ESDR_REQ_GET_GAPLESS_STATS, 0, NULL, 0, stats, sizeof(*stats));
	if (ret < 0) {
		return ret;
	}
	return ret > 0 ? 0 : -EPROTO;
}

void esdr_remote_gl_hook(void (*hook)(const uint8_t *blk))
{
	gl.hook = hook;
}

static void on_block(const uint8_t *blk)
{
	struct esdr_block_hdr header;
	const int8_t *iq_bytes = (const int8_t *)(blk + sizeof(header));
	uint32_t sample_count;

	memcpy(&header, blk, sizeof(header));
	sample_count = sys_le16_to_cpu(header.samples);
	header.index = sys_le64_to_cpu(header.index);
	if ((sys_le16_to_cpu(header.flags) & ESDR_BLK_SEG) != 0U) {
		on_seg_block(blk);
		return;
	}
	if ((sys_le16_to_cpu(header.flags) & ESDR_BLK_TRIGGER) != 0U) {
		on_trig_block(&header, blk + sizeof(header), sample_count);
		return;
	}
	if ((sys_le16_to_cpu(header.flags) & ESDR_BLK_BURST) != 0U) {
		uint32_t item = (sys_le16_to_cpu(header.flags) & ESDR_BLK_16BIT) != 0U ? 4U : 2U;

		if (rx.active && rx.burst_mhz != 0U && sample_count <= ESDR_BLOCK_PAYLOAD / item) {
			on_burst_block(&header, blk + sizeof(header), sample_count);
			if ((rx.count != 0U && rx.st.samples >= rx.count) ||
			    (rx.buf != NULL && !rx.wrap && rx.st.samples >= rx.cap)) {
				rx.active = false;
			}
		}
		return;
	}
	if (!rx.active || rx.burst_mhz != 0U ||
	    (sys_le16_to_cpu(header.flags) & ESDR_BLK_16BIT) != 0U ||
	    sample_count > ESDR_BLOCK_PAYLOAD / 2U) {
		return;
	}
	bool flagged = (sys_le16_to_cpu(header.flags) & (ESDR_BLK_GAP | ESDR_BLK_OVERFLOW)) != 0U;
	uint64_t stored = rx.st.samples;

	if (rx.have_index && header.index != rx.next_index) {
		rx.st.gaps++;
		if (header.index > rx.next_index) {
			rx.st.gap_samples += header.index - rx.next_index;
		}
	}
	if (rx.have_index && (header.index != rx.next_index || flagged)) {
		/* The radio's index jumps over what it dropped; a request's restart (rx_end() on
		 * the radio) keeps it and only flags the block: one sample then. */
		rd_hole(header.index > rx.next_index ? header.index - rx.next_index : 1U);
	}
	rx.have_index = true;
	rx.next_index = header.index + sample_count;
	if (flagged) {
		rx.st.overflows++;
	}
	rx_store_block(iq_bytes, sample_count, false);
	rd_publish((uint32_t)(rx.st.samples - stored));
	if ((rx.count != 0U && rx.st.samples >= rx.count) ||
	    (rx.buf != NULL && !rx.wrap && rx.st.samples >= rx.cap)) {
		rx.active = false;
		k_work_submit(&rx_done_work);
	}
}

/* ---- the parser ---- */

/* Word aligned: a block's hook copies it by words (esdr_gl.c). */
static uint8_t frame[ESDR_BLOCK_BYTES] __aligned(4);

static uint8_t *get_frame(void *user)
{
	ARG_UNUSED(user);
	return frame;
}

static void frame_done(uint8_t *blk, void *user)
{
	ARG_UNUSED(user);
	k_mutex_lock(&rx_lock, K_FOREVER);
	on_block(blk);
	k_mutex_unlock(&rx_lock);
}

static void parser_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		if (k_sem_take(&ring_sem, K_MSEC(20)) != 0 && esdr_link_busy(&link)) {
			/* 20 ms without a byte inside a frame: it lost bytes (the radio sends a
			 * frame or block in one go). Drop it, or it swallows the next replies. */
			(void)esdr_link_abort(&link);
		}
		/* What the ring holds, a block's worth at a time (up to its wrap): the room goes
		 * back to the reader as it is parsed. */
		while (ring_tail != ring_head) {
			uint32_t ring_at = ring_tail % RING_BYTES;
			uint32_t k = MIN(MIN(ring_head - ring_tail, RING_BYTES - ring_at),
					 (uint32_t)ESDR_BLOCK_BYTES);

			esdr_link_feed(&link, &ring[ring_at], k);
			ring_tail += k;
		}
	}
}
K_THREAD_STACK_DEFINE(parser_stack, PARSER_STACK);
static struct k_thread parser_thread;

/* ---- transmit: the feeder ---- */

static struct {
	const int16_t *buf;
	size_t n;
	bool repeat;
	/* The generator when there is no buffer; it and the scale may change while it plays. */
	struct esdr_gen gen;
	volatile float scale;
	uint64_t count;
	uint32_t rate;
	volatile bool active, stop, use_gen;
	volatile uint64_t played;
} tx;
static K_SEM_DEFINE(tx_go, 0, 1);
static struct k_spinlock gen_lock;

static int8_t to_s8(float value)
{
	float scaled = value / 256.0f;

	return (int8_t)(scaled > 127.0f ? 127 : (scaled < -127.0f ? -127 : (int)scaled));
}

/* The waveform at phase @p phase (turns, 0 to 1), full scale +-32767, as esdr_tx.c on the S3. */
static void wave_at(enum esdr_wave wave, float phase, float *i, float *q)
{
	const float tau = 6.2831853f;

	*q = 0.0f;
	switch (wave) {
	case ESDR_WAVE_SIN:
		*i = 32767.0f * sinf(tau * phase);
		*q = -32767.0f * cosf(tau * phase);
		break;
	case ESDR_WAVE_COS:
		*i = 32767.0f * cosf(tau * phase);
		*q = 32767.0f * sinf(tau * phase);
		break;
	case ESDR_WAVE_SQR:
		*i = phase < 0.5f ? 32767.0f : -32767.0f;
		break;
	case ESDR_WAVE_TRI:
		*i = (phase < 0.5f ? phase : 1.0f - phase) * 4.0f * 32767.0f - 32767.0f;
		break;
	case ESDR_WAVE_SAW:
		*i = (phase * 2.0f - 1.0f) * 32767.0f;
		break;
	default:
		*i = 32767.0f;
		break;
	}
}

/* The next @p k pairs into @p out (8 bit), from the buffer at *@p pos or the generator. */
static void tx_fill(int8_t *out, size_t k, size_t *pos, float *phase)
{
	float scale = tx.scale;

	if (!tx.use_gen) {
		for (size_t j = 0; j < k; j++) {
			out[2U * j] = to_s8((float)tx.buf[2U * *pos] * scale);
			out[2U * j + 1U] = to_s8((float)tx.buf[2U * *pos + 1U] * scale);
			if (++*pos == tx.n && tx.repeat) {
				*pos = 0;
			}
		}
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&gen_lock);
	struct esdr_gen settings = tx.gen;

	k_spin_unlock(&gen_lock, key);
	for (size_t j = 0; j < k; j++) {
		float i, q;

		wave_at(settings.wave, *phase, &i, &q);
		out[2U * j] = to_s8((i * settings.amp + settings.dc_i * 32767.0f) * scale);
		out[2U * j + 1U] = to_s8((q * settings.amp + settings.dc_q * 32767.0f) * scale);
		*phase += settings.cycles;
		*phase -= floorf(*phase);
	}
}

static void feeder_fn(void *p1, void *p2, void *p3)
{
	static int8_t out[ESDR_BLOCK_BYTES];

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		size_t pos = 0;
		float phase = 0.0f;

		(void)k_sem_take(&tx_go, K_FOREVER);
		while (!tx.stop && (tx.count == 0U || tx.played < tx.count) &&
		       (tx.use_gen || tx.repeat || pos < tx.n)) {
			size_t k = TX_FRAME_PAIRS;

			if (!tx.use_gen && !tx.repeat) {
				k = MIN(k, tx.n - pos);
			}
			if (tx.count != 0U) {
				k = (size_t)MIN((uint64_t)k, tx.count - tx.played);
			}
			tx_fill(out, k, &pos, &phase);
			(void)esdr_link_send_tx(&link, out, 2U * k);
			tx.played += k;
		}
		/* A buffer that ended plays out first (the radio replies once it has): the data
		 * link's peer answers a burst soon after it (its 40 ms guard), and the radio is
		 * deaf until this returns. A stop cuts it short. */
		if (tx.stop || esdr_remote_request(ESDR_REQ_SET_MODE,
						   ESDR_MODE_OFF | ESDR_MODE_F_DRAIN, NULL, 0,
						   NULL, 0) < 0) {
			(void)esdr_remote_request(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0, NULL,
						  0);
		}
		tx.active = false;
	}
}

K_THREAD_STACK_DEFINE(feeder_stack, FEEDER_STACK);
static struct k_thread feeder_thread;

/* ---- receive: bursts, one request each, back to back while the run lasts ---- */

static K_SEM_DEFINE(burst_go, 0, 1);
static volatile bool burst_running;

static void burst_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		(void)k_sem_take(&burst_go, K_FOREVER);
		while (rx.active && rx.burst_mhz != 0U) {
			uint8_t count_le[4];

			/* A display-only run: a burst per monitor read, no more. */
			if (rx.buf == NULL && rx.count == 0U && !esdr_mon_read) {
				k_msleep(2);
				continue;
			}
			esdr_mon_read = false;
			sys_put_le32(ESDR_BURST_MAX, count_le);
			if (esdr_remote_request(ESDR_REQ_CAPTURE_BURST, rx.burst_mhz, count_le,
						sizeof(count_le), NULL, 0) < 0) {
				rx.st.overflows++;
				k_msleep(10);
			}
		}
		burst_running = false;
	}
}

K_THREAD_STACK_DEFINE(burst_stack, BURST_STACK);
static struct k_thread burst_thread;

/* ---- setup ---- */

bool esdr_remote_is_open(void)
{
	return opened;
}

int esdr_remote_init(const struct esdr_info **out)
{
	int ret;

	if (!opened) {
		ret = link_open();
		if (ret < 0) {
			return ret;
		}
		k_thread_create(&parser_thread, parser_stack, K_THREAD_STACK_SIZEOF(parser_stack),
				parser_fn, NULL, NULL, NULL, PARSER_PRIO, 0, K_NO_WAIT);
		k_thread_name_set(&parser_thread, "esdr_link");
		k_thread_create(&feeder_thread, feeder_stack, K_THREAD_STACK_SIZEOF(feeder_stack),
				feeder_fn, NULL, NULL, NULL, FEEDER_PRIO, 0, K_NO_WAIT);
		k_thread_name_set(&feeder_thread, "esdr_tx");
		k_thread_create(&burst_thread, burst_stack, K_THREAD_STACK_SIZEOF(burst_stack),
				burst_fn, NULL, NULL, NULL, BURST_PRIO, 0, K_NO_WAIT);
		k_thread_name_set(&burst_thread, "esdr_burst");
		opened = true;
	}
	if (info.magic != ESDR_INFO_MAGIC) {
		ret = esdr_remote_request(ESDR_REQ_GET_INFO, 0, NULL, 0, &info, sizeof(info));
		if (ret < 0) {
			return ret;
		}
		if (sys_le32_to_cpu(info.magic) != ESDR_INFO_MAGIC) {
			memset(&info, 0, sizeof(info));
			return -EPROTO;
		}
	}
	if (out != NULL) {
		*out = &info;
	}
	return 0;
}

int esdr_remote_rx_start(uint32_t rate, int16_t *buf, size_t cap, uint64_t count, bool wrap)
{
	uint8_t rate_le[4];
	int ret;

	esdr_remote_rx_stop();
	ret = esdr_remote_request(ESDR_REQ_SET_FORMAT, 8, NULL, 0, NULL, 0);
	if (ret < 0) {
		return ret;
	}
	sys_put_le32(rate, rate_le);
	ret = esdr_remote_request(ESDR_REQ_SET_SAMPLE_RATE, 0, rate_le, sizeof(rate_le), NULL, 0);
	if (ret < 0) {
		return ret;
	}
	k_mutex_lock(&rx_lock, K_FOREVER);
	rx.buf = buf;
	rx.cap = cap;
	rx.count = count;
	rx.wrap = wrap;
	rx.have_index = false;
	rx.burst_mhz = 0;
	memset(&rx.st, 0, sizeof(rx.st));
	rx.resyncs0 = link.resyncs;
	rd_start();
	rx.active = true;
	k_mutex_unlock(&rx_lock);
	ret = esdr_remote_request(ESDR_REQ_SET_MODE, ESDR_MODE_RX, NULL, 0, NULL, 0);
	if (ret < 0) {
		esdr_remote_rx_stop();
	}
	return ret < 0 ? ret : 0;
}

int esdr_remote_rx_start_burst(uint16_t mhz, unsigned int decim, int16_t *buf, size_t cap,
			       uint64_t count)
{
	esdr_remote_rx_stop();
	k_mutex_lock(&rx_lock, K_FOREVER);
	rx.buf = buf;
	rx.cap = cap;
	rx.count = count;
	rx.wrap = false;
	rx.have_index = false;
	rx.burst_mhz = mhz;
	rx.decim = (uint8_t)decim;
	memset(&rx.st, 0, sizeof(rx.st));
	rx.resyncs0 = link.resyncs;
	rx.active = true;
	burst_running = true;
	k_mutex_unlock(&rx_lock);
	k_sem_give(&burst_go);
	return 0;
}

void esdr_remote_rx_stop(void)
{
	/* Once the parser is out of the block it was filling in, nothing writes into the buffer
	 * (the caller may free it); blocks still in the ring belong to the stopped run. */
	k_mutex_lock(&rx_lock, K_FOREVER);
	rx.active = false;
	rx.buf = NULL;
	/* A reader of the run stops reading. */
	__atomic_store_n(&rd.gen, rd.gen + 1U, __ATOMIC_RELEASE);
	k_mutex_unlock(&rx_lock);
	/* A burst on its way finishes first (its blocks find no run). */
	while (burst_running) {
		k_msleep(2);
	}
	(void)esdr_remote_request(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0, NULL, 0);
}

bool esdr_remote_rx_busy(void)
{
	return rx.active;
}

uint64_t esdr_remote_rx_count(void)
{
	return rx.st.samples;
}

void esdr_remote_rx_stats(struct esdr_remote_rx_stats *stats)
{
	*stats = rx.st;
	stats->resyncs = link.resyncs - rx.resyncs0;
}

/* The index and the applied hole count of a reader moved on to pos, with no hole lost: the newest
 * hole at or before pos that it has not applied gives them, else it moves on by the distance. */
static void rd_follow(const struct esdr_remote_rx_reader *reader, uint32_t holes, uint32_t pos,
		      uint64_t *index, uint32_t *applied)
{
	uint32_t hole_index;

	for (hole_index = holes; hole_index > reader->holes; hole_index--) {
		if (rd.hole[(hole_index - 1U) % RD_HOLES].at - reader->pos <= pos - reader->pos) {
			break;
		}
	}
	if (hole_index > reader->holes) {
		*index = rd.hole[(hole_index - 1U) % RD_HOLES].index +
			 (pos - rd.hole[(hole_index - 1U) % RD_HOLES].at);
		*applied = hole_index;
	} else {
		*index = reader->index + (pos - reader->pos);
		*applied = reader->holes;
	}
}

/*
 * A lapped reader on from @p back samples behind the newest. Its index follows from its own
 * position (distances from it stay below 2^32 however long the run): the newest hole it has not
 * applied at or before the new place gives it, else it moves on by the distance; its place in
 * the ring too (the ring's size need not divide 2^32). When the log lost holes it did not apply,
 * it goes to the oldest one kept. Slot k of the log holds hole k until the parser logs hole
 * k + RD_HOLES: what was read is good while the count stays below that afterwards.
 */
static void rd_place(struct esdr_remote_rx_reader *reader, uint32_t back)
{
	for (;;) {
		uint32_t written = __atomic_load_n(&rd.written, __ATOMIC_ACQUIRE);
		uint32_t holes = __atomic_load_n(&rd.holes, __ATOMIC_ACQUIRE);
		uint32_t first = holes >= RD_HOLES ? holes - RD_HOLES + 1U : 0U;
		uint32_t pos = written - back, hole_floor, applied;
		uint64_t index;

		if (reader->holes < first) {
			hole_floor = first;
			pos = rd.hole[first % RD_HOLES].at;
			index = rd.hole[first % RD_HOLES].index;
			applied = first + 1U;
		} else {
			hole_floor = reader->holes;
			rd_follow(reader, holes, pos, &index, &applied);
		}
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		if (__atomic_load_n(&rd.holes, __ATOMIC_RELAXED) - hole_floor >= RD_HOLES) {
			continue;
		}
		reader->rpos =
			(uint32_t)(((uint64_t)reader->rpos + (pos - reader->pos) % reader->cap) %
				   reader->cap);
		reader->pos = pos;
		reader->index = index;
		reader->holes = applied;
		return;
	}
}

int esdr_remote_rx_reader_init(struct esdr_remote_rx_reader *reader)
{
	int ret = 0;

	/* The parser stores and publishes a block under the lock (frame_done()): written, next
	 * and holes agree here. */
	k_mutex_lock(&rx_lock, K_FOREVER);
	if (!rx.active || rx.buf == NULL || !rx.wrap || rx.burst_mhz != 0U ||
	    rx.cap <= 2U * RD_SLACK || rx.cap > INT32_MAX) {
		ret = -ENODEV;
	} else {
		*reader = (struct esdr_remote_rx_reader){
			.w = (const uint32_t *)(const void *)rx.buf,
			.cap = (uint32_t)rx.cap,
			.pos = rd.written,
			.rpos = (uint32_t)(rx.st.samples % rx.cap),
			.holes = rd.holes,
			.gen = rd.gen,
			.index = rd.next,
		};
	}
	k_mutex_unlock(&rx_lock);
	return ret;
}

uint32_t esdr_remote_rx_peek(struct esdr_remote_rx_reader *reader, const uint32_t **words,
			     uint64_t *index, uint32_t max)
{
	/* A second try after a lap or a log slot reused under it; a third gives up for now. */
	for (uint32_t tries = 0; tries < 3U; tries++) {
		uint32_t written = __atomic_load_n(&rd.written, __ATOMIC_ACQUIRE);
		uint32_t holes = __atomic_load_n(&rd.holes, __ATOMIC_ACQUIRE);
		uint32_t avail;
		bool reused = false;

		if (__atomic_load_n(&rd.gen, __ATOMIC_ACQUIRE) != reader->gen) {
			return 0U;
		}
		avail = written - reader->pos;
		if (avail > reader->cap - RD_SLACK || holes - reader->holes >= RD_HOLES) {
			/* Lapped (or too many holes to follow): on from half a ring back. */
			reader->lapped++;
			rd_place(reader, reader->cap / 2U);
			continue;
		}
		/* Holes at this position: the index jumps; the next one ends the run. */
		while (reader->holes < holes) {
			uint32_t hole_at = rd.hole[reader->holes % RD_HOLES].at;
			uint64_t to_index = rd.hole[reader->holes % RD_HOLES].index;

			__atomic_thread_fence(__ATOMIC_ACQUIRE);
			if (__atomic_load_n(&rd.holes, __ATOMIC_RELAXED) - reader->holes >=
			    RD_HOLES) {
				reused = true;
				break;
			}
			if (hole_at != reader->pos) {
				avail = MIN(avail, hole_at - reader->pos);
				break;
			}
			reader->index = to_index;
			reader->holes++;
		}
		if (reused) {
			continue;
		}
		avail = MIN(avail, MIN(max, reader->cap - reader->rpos));
		*words = &reader->w[reader->rpos];
		*index = reader->index;
		return avail;
	}
	return 0U;
}

bool esdr_remote_rx_advance(struct esdr_remote_rx_reader *reader, uint32_t count)
{
	uint32_t written;

	/* The samples read before the count (an acquire load would not hold earlier loads back). */
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	written = __atomic_load_n(&rd.written, __ATOMIC_ACQUIRE);
	/* Good while the parser has not come round to them, a block it may be storing included. */
	const bool still_valid = written - reader->pos + RD_BLOCK <= reader->cap &&
				 __atomic_load_n(&rd.gen, __ATOMIC_ACQUIRE) == reader->gen;

	reader->pos += count;
	reader->index += count;
	reader->rpos += count;
	if (reader->rpos >= reader->cap) {
		reader->rpos -= reader->cap;
	}
	return still_valid;
}

int esdr_remote_tx_start(uint32_t rate, const int16_t *buf, size_t sample_count, bool repeat,
			 const struct esdr_gen *gen, uint64_t count, float scale)
{
	uint8_t rate_le[4];
	int ret;

	esdr_remote_tx_stop();
	esdr_remote_rx_stop();
	ret = esdr_remote_request(ESDR_REQ_SET_FORMAT, 8, NULL, 0, NULL, 0);
	if (ret < 0) {
		return ret;
	}
	sys_put_le32(rate, rate_le);
	ret = esdr_remote_request(ESDR_REQ_SET_SAMPLE_RATE, 0, rate_le, sizeof(rate_le), NULL, 0);
	if (ret < 0) {
		return ret;
	}
	ret = esdr_remote_request(ESDR_REQ_SET_MODE, ESDR_MODE_TX, NULL, 0, NULL, 0);
	if (ret < 0) {
		return ret;
	}
	tx.buf = buf;
	tx.n = sample_count;
	tx.repeat = repeat;
	tx.use_gen = buf == NULL;
	if (gen != NULL) {
		tx.gen = *gen;
	}
	tx.count = count;
	tx.scale = scale;
	tx.rate = rate;
	tx.played = 0;
	tx.stop = false;
	tx.active = true;
	k_sem_give(&tx_go);
	return 0;
}

void esdr_remote_tx_stop(void)
{
	if (!tx.active) {
		return;
	}
	tx.stop = true;
	while (tx.active) {
		k_msleep(5);
	}
}

bool esdr_remote_tx_busy(void)
{
	return tx.active;
}

/*
 * What the radio has played, not what went to it: over SDIO a burst goes to the radio in a
 * millisecond and plays for many, and the data link stops the transmitter once its samples
 * have played (over the UART, feeding took as long as playing). One short of what went to the
 * radio while the feeder runs, which it does until the radio has played it all
 * (ESDR_MODE_F_DRAIN); all of it once the radio is off.
 */
uint64_t esdr_remote_tx_played(void)
{
	uint64_t fed = tx.played;

	return tx.active && fed > 0U ? fed - 1U : fed;
}

void esdr_remote_tx_set_gen(const struct esdr_gen *gen)
{
	k_spinlock_key_t key = k_spin_lock(&gen_lock);

	tx.gen = *gen;
	k_spin_unlock(&gen_lock, key);
}

void esdr_remote_tx_set_scale(float scale)
{
	tx.scale = scale;
}
