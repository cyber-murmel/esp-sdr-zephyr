/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * VITA 49.2 from the host over UDP: signal data placed by timestamp into the
 * esp_sdr_tx stream, and command packets that set the transmitter
 * or (by stream ID) the receiver, answered with acknowledges. Without
 * CONFIG_APP_TX only the receiver's commands are served.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_tx.h>
#include <esp_sdr/esp_sdr_place.h>

#include <vrt/vrt_init.h>
#include <vrt/vrt_read.h>
#include <vrt/vrt_types.h>
#include <vrt/vrt_util.h>
#include <vrt/vrt_words.h>
#include <vrt/vrt_write.h>

#include "iq_pack.h"
#include "../vrt_cmd.h"
#include "vrt_rx.h"
#include "vrt_tx.h"

LOG_MODULE_DECLARE(stream, LOG_LEVEL_INF);

/* A 1500 byte datagram. */
#define RX_WORDS       375
#define IDLE_STOP_MS   500
#define TX_DAC_HZ      40000000.0
#define TX_RATE_MAX_HZ (TX_DAC_HZ / 2)
#define STACK_SIZE     2304

static ESP_SDR_DATA_F(SCRATCH, rx_buf, NOINIT) uint32_t rx_buf[RX_WORDS];
/* Room for a full datagram of 8-bit items, two samples per word. */
static ESP_SDR_DATA_F(SCRATCH, samples, NOINIT) struct esp_sdr_iq16 samples[2 * RX_WORDS];
/* Item size the host sends, 8, 12 or 16 bits; set by a VITA command. */
static unsigned int tx_bits = 16;
static struct vrt_packet pkt;

static int sock = -1;
static uint64_t tx_freq_hz = (uint64_t)CONFIG_APP_FREQ_MHZ * 1000000U;
#if defined(CONFIG_APP_TX)
static uint32_t tx_rate_hz = CONFIG_APP_TX_RATE;
#else
static uint32_t tx_rate_hz;
#endif
static uint8_t next_count;
static bool counted;
/* Next expected sample index from the packet timestamps, once one arrived. */
static uint64_t next_index;
static bool indexed;
static int64_t last_data_ms;
static struct vrt_tx_stats stats;

static K_THREAD_STACK_DEFINE(vrt_tx_stack, STACK_SIZE);
static struct k_thread tx_thread;

static void restart(void)
{
	(void)esp_sdr_tx_stop();
	counted = false;
	indexed = false;
}

/* Write zeros for count samples that never arrived. */
static void fill_hole(uint64_t count)
{
	stats.holes += (uint32_t)count;
	memset(samples, 0, sizeof(samples));
	while (count > 0U) {
		size_t chunk = (size_t)MIN(count, (uint64_t)ARRAY_SIZE(samples));

		if (esp_sdr_tx_write(samples, chunk) < 0) {
			stats.errors++;
		}
		count -= chunk;
	}
}

/*
 * Place the packet by its timestamp (sample time since the stream start):
 * missing packets become zero-filled holes, late or repeated samples are
 * dropped. Returns how many leading samples of the packet to skip.
 */
static size_t align_to_timestamp(size_t count)
{
	uint64_t index, time_ns;

	if (pkt.header.tsi == VRT_TSI_UNDEFINED || pkt.header.tsf != VRT_TSF_REAL_TIME) {
		return 0;
	}
	/* Seconds and fraction apart (ns is far finer than a sample) to stay in 64 bits. */
	time_ns = pkt.fields.fractional_seconds_timestamp / 1000U;
	index = (uint64_t)pkt.fields.integer_seconds_timestamp * tx_rate_hz +
		(time_ns * tx_rate_hz + NSEC_PER_SEC / 2U) / NSEC_PER_SEC;
	if (!indexed) {
		indexed = true;
		next_index = index;
	}
	if (index > next_index) {
		uint64_t gap = index - next_index;

		if (gap <= tx_rate_hz / 10U) {
			fill_hole(gap);
		}
		/* A longer jump restarts the schedule rather than sending silence. */
		next_index = index;
	} else if (index < next_index) {
		size_t skip = (size_t)MIN(next_index - index, (uint64_t)count);

		stats.late += (uint32_t)skip;
		next_index += count - skip;
		return skip;
	}
	next_index += count;
	return 0;
}

/* Link efficient complex, tx_bits per item, I first (see iq_unpack()). */
static void handle_data(void)
{
	size_t count;
	size_t skip;

	if (counted && pkt.header.packet_count != next_count) {
		stats.gaps++;
	}
	next_count = (pkt.header.packet_count + 1U) & 0xfU;
	counted = true;
	stats.data++;
	last_data_ms = k_uptime_get();
	if (!IS_ENABLED(CONFIG_APP_TX)) {
		/* No transmitter: the samples have nowhere to go. */
		stats.errors++;
		return;
	}

	if (!esp_sdr_tx_active()) {
		if (esp_sdr_tx_start(tx_freq_hz, tx_rate_hz) != 0) {
			stats.errors++;
			return;
		}
	}

	BUILD_ASSERT(sizeof(struct esp_sdr_iq16) == 2 * sizeof(int16_t));
	count = iq_unpack(pkt.body, (size_t)pkt.words_body, tx_bits, (int16_t *)samples,
		      ARRAY_SIZE(samples));
	skip = align_to_timestamp(count);
	if (count > skip && esp_sdr_tx_write(samples + skip, count - skip) < 0) {
		stats.errors++;
	}
}

/* Item size from a payload format field: link efficient complex signed fixed point only. */
static int payload_bits(const struct vrt_data_packet_payload_format *format)
{
	unsigned int bits = (unsigned int)format->data_item_size + 1U;

	if (format->packing_method != VRT_PM_LINK_EFFICIENT ||
	    format->real_or_complex != VRT_ROC_COMPLEX_CARTESIAN ||
	    format->data_item_format != VRT_DIF_SIGNED_FIXED_POINT ||
	    format->item_packing_field_size != format->data_item_size || !iq_bits_valid(bits)) {
		return -EINVAL;
	}
	return (int)bits;
}

/*
 * Commands go through vrt_cmd.c; what is the S3's is here. One datagram at a time on one thread,
 * so the instance, the host to answer and the transmit settings' pending change are shared.
 * The set calls count their failures themselves and return 0: the acknowledge does not tell.
 */
static struct vrt_cmd cmdst ESP_SDR_DATA(BULK, cmdst);
static struct sockaddr_storage reply_to;
static socklen_t reply_len;
/* A transmit command's changes: the gain asked for (-1: none), and whether anything differs. */
static int tx_gain_new = -1;
static bool tx_changed;

static int o_send(void *ctx, const struct peer *destination, const void *payload, size_t len)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(destination);
	if (zsock_sendto(sock, payload, len, 0, (const struct sockaddr *)&reply_to, reply_len) < 0) {
		return -EIO;
	}
	stats.acks++;
	return 0;
}

static bool o_format_ok(void *ctx, const struct vrt_data_packet_payload_format *format, uint32_t rate)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(rate);
	return payload_bits(format) > 0;
}

/* Whole MHz: the transmit LO is the receiver's and tunes in MHz. */
static bool o_freq_ok(void *ctx, uint64_t freq_hz)
{
	ARG_UNUSED(ctx);
	return freq_hz % 1000000U == 0U && freq_hz / 1000000U >= ESP_SDR_FREQ_MIN_MHZ &&
	       freq_hz / 1000000U <= ESP_SDR_FREQ_MAX_MHZ;
}

/*
 * Commands to the receive stream (CONFIG_APP_RX_STREAM_ID) steer the receiver: gain stage 1 is the
 * PHY gain table index (uncalibrated, not dB). A sample rate is the capture rate (raw bursts) or
 * the capture rate / m, decimated on the board.
 */
static void rx_get(void *ctx, struct vrt_cmd_radio *radio)
{
	ARG_UNUSED(ctx);
	*radio = (struct vrt_cmd_radio){.freq_hz = (uint64_t)esp_sdr_get_freq() * 1000000U,
				    .gain = esp_sdr_rx_get_gain(),
				    .rate_hz = vrt_rx_get_rate(),
				    .format_size = (uint8_t)(vrt_rx_get_bits() - 1U)};
}

static bool rx_rate_valid(void *ctx, double rate_hz)
{
	uint32_t sample_rate_hz = esp_sdr_rx_rate_hz(CONFIG_APP_RX_RATE);

	ARG_UNUSED(ctx);
	return !(rate_hz < 1.0 || rate_hz > sample_rate_hz || rate_hz != floor(rate_hz) || sample_rate_hz % (uint32_t)rate_hz != 0U ||
		 (sample_rate_hz / (uint32_t)rate_hz != 1U && (sample_rate_hz / (uint32_t)rate_hz < VRT_RX_DECIM_MIN ||
					     sample_rate_hz / (uint32_t)rate_hz > ESP_SDR_RX_DECIM_MAX)));
}

static int rx_gain_max(void *ctx)
{
	ARG_UNUSED(ctx);
	return esp_sdr_rx_gain_max();
}

static int rx_set_freq(void *ctx, uint64_t freq_hz)
{
	uint32_t mhz = (uint32_t)(freq_hz / 1000000U);

	ARG_UNUSED(ctx);
	if (mhz != esp_sdr_get_freq() && esp_sdr_set_freq(mhz) != 0) {
		stats.errors++;
	}
	return 0;
}

static int rx_set_gain(void *ctx, int gain)
{
	ARG_UNUSED(ctx);
	if (esp_sdr_rx_set_gain(gain) != 0) {
		stats.errors++;
	}
	return 0;
}

static int rx_set_rate(void *ctx, uint32_t rate_hz)
{
	ARG_UNUSED(ctx);
	if (rate_hz != vrt_rx_get_rate() && vrt_rx_set_rate(rate_hz) != 0) {
		stats.errors++;
	}
	return 0;
}

static int rx_set_format(void *ctx, const struct vrt_data_packet_payload_format *format)
{
	ARG_UNUSED(ctx);
	if (vrt_rx_set_bits((unsigned int)payload_bits(format)) != 0) {
		stats.errors++;
	}
	return 0;
}

/* Commands to any other stream ID set the transmitter. */
static void tx_get(void *ctx, struct vrt_cmd_radio *radio)
{
	ARG_UNUSED(ctx);
	/* Gain stage 1 carries the transmit power step, see esp_sdr_tx_set_gain(). */
	*radio = (struct vrt_cmd_radio){.freq_hz = tx_freq_hz,
				    .gain = esp_sdr_tx_get_gain(),
				    .rate_hz = tx_rate_hz,
				    .format_size = (uint8_t)(tx_bits - 1U)};
}

/* The DAC stream interpolates by an integer factor of at least 2. */
static bool tx_rate_valid(void *ctx, double rate_hz)
{
	ARG_UNUSED(ctx);
	return !(rate_hz < 1.0 || rate_hz > TX_RATE_MAX_HZ || fmod(TX_DAC_HZ, rate_hz) != 0.0);
}

static int tx_gain_max(void *ctx)
{
	ARG_UNUSED(ctx);
	return esp_sdr_tx_gain_max();
}

static int tx_set_freq(void *ctx, uint64_t freq_hz)
{
	ARG_UNUSED(ctx);
	tx_changed |= freq_hz != tx_freq_hz;
	tx_freq_hz = freq_hz;
	return 0;
}

static int tx_set_gain(void *ctx, int gain)
{
	ARG_UNUSED(ctx);
	tx_changed |= gain != esp_sdr_tx_get_gain();
	tx_gain_new = gain;
	return 0;
}

static int tx_set_rate(void *ctx, uint32_t rate_hz)
{
	ARG_UNUSED(ctx);
	tx_changed |= rate_hz != tx_rate_hz;
	tx_rate_hz = rate_hz;
	return 0;
}

static int tx_set_format(void *ctx, const struct vrt_data_packet_payload_format *format)
{
	ARG_UNUSED(ctx);
	tx_bits = (unsigned int)payload_bits(format);
	return 0;
}

/* Every executed command: the gain is applied when the next transmission switches the front end. */
static void tx_applied(void *ctx)
{
	ARG_UNUSED(ctx);
	if (esp_sdr_tx_set_gain(tx_gain_new >= 0 ? tx_gain_new : esp_sdr_tx_get_gain()) != 0) {
		stats.errors++;
	}
	if (tx_changed && esp_sdr_tx_active()) {
		restart();
	}
	tx_gain_new = -1;
	tx_changed = false;
}

#define S3_OPTS {.no_validation = true, .no_auto_gain = true, .gain_if_set = true, \
		 .no_epoch = true, .trailing_ok = true}

static const struct vrt_cmd_ops rx_ops = {
	.get = rx_get, .freq_ok = o_freq_ok, .gain_max = rx_gain_max, .rate_valid = rx_rate_valid,
	.format_ok = o_format_ok, .set_freq = rx_set_freq, .set_gain = rx_set_gain,
	.set_rate = rx_set_rate, .set_format = rx_set_format, .send = o_send, .opts = S3_OPTS,
};

static const struct vrt_cmd_ops tx_ops = {
	.get = tx_get, .freq_ok = o_freq_ok, .gain_max = tx_gain_max, .rate_valid = tx_rate_valid,
	.format_ok = o_format_ok, .set_freq = tx_set_freq, .set_gain = tx_set_gain,
	.set_rate = tx_set_rate, .set_format = tx_set_format, .applied = tx_applied, .send = o_send,
	.opts = S3_OPTS,
};

/* A command packet (network order, len bytes): the receive stream's, or else the transmitter's. */
static void handle_command(uint32_t *buf, size_t len, const struct sockaddr *from,
			   socklen_t from_len)
{
	uint32_t sid = len >= 8U ? sys_get_be32((const uint8_t *)buf + 4) : CONFIG_APP_RX_STREAM_ID;

	if (!IS_ENABLED(CONFIG_APP_TX) && sid != CONFIG_APP_RX_STREAM_ID) {
		/* No transmitter: its commands go unanswered, counted as before: bad when the packet
		 * does not parse, a command otherwise, an error unless it is an acknowledge or a
		 * cancellation.
		 */
		int32_t words = (int32_t)(len / sizeof(uint32_t));

		vrt_from_big_endian(buf, words);
		vrt_init_packet(&pkt);
		pkt.command = &cmdst.cmd;
		if (vrt_read_packet(buf, words, &pkt, true) < 0) {
			stats.bad++;
			return;
		}
		stats.commands++;
		if (!pkt.header.acknowledge && !pkt.header.cancellation) {
			stats.errors++;
		}
		return;
	}
	reply_len = MIN(from_len, (socklen_t)sizeof(reply_to));
	memcpy(&reply_to, from, reply_len);
	cmdst.stream_id = sid;
	vrt_cmd_handle(&cmdst,
		       IS_ENABLED(CONFIG_APP_TX) && sid != CONFIG_APP_RX_STREAM_ID ? &tx_ops : &rx_ops,
		       NULL, NULL,
		       (const uint8_t *)buf, len, true);
}

/* One received datagram of len bytes in buf, from the host that sent it (acknowledges go back). */
ESP_SDR_CODE(CHUNK, vrt_tx_datagram)
void vrt_tx_datagram(uint32_t *buf, size_t len, const struct sockaddr *from, socklen_t from_len)
{
	int32_t words, result;

	if (len % sizeof(uint32_t) != 0) {
		stats.bad++;
		return;
	}
	/* Packet types 6 and 7 are commands: vrt_cmd.c takes them in network order, as they are. */
	if (len >= 4U && (((const uint8_t *)buf)[0] >> 4 & 0xeU) == 0x6U) {
		handle_command(buf, len, from, from_len);
		return;
	}
	words = (int32_t)(len / sizeof(uint32_t));
	vrt_from_big_endian(buf, words);
	vrt_init_packet(&pkt);
	result = vrt_read_packet(buf, words, &pkt, true);
	if (result < 0) {
		stats.bad++;
		return;
	}
	if (vrt_is_data(&pkt.header)) {
		handle_data();
	} else {
		stats.bad++;
	}
}

ESP_SDR_CODE(CHUNK, tx_loop)
static void tx_loop(void *p1, void *p2, void *p3)
{
	struct sockaddr_in6 from;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		socklen_t from_len = sizeof(from);
		ssize_t len = zsock_recvfrom(sock, rx_buf, sizeof(rx_buf), 0,
					     (struct sockaddr *)&from, &from_len);

		if (len < 0) {
			/* Receive timeout: stop after a pause in the sample stream. */
			if (IS_ENABLED(CONFIG_APP_TX) && esp_sdr_tx_active() &&
			    k_uptime_get() - last_data_ms > IDLE_STOP_MS) {
				restart();
			}
			continue;
		}
		vrt_tx_datagram(rx_buf, (size_t)len, (struct sockaddr *)&from, from_len);
	}
}

int vrt_tx_init(void)
{
	struct sockaddr_in6 addr = {
		.sin6_family = AF_INET6,
		.sin6_port = htons(CONFIG_APP_TX_UDP_PORT),
		.sin6_addr = IN6ADDR_ANY_INIT,
	};
	struct zsock_timeval timeout = {.tv_usec = 100000};

	sock = zsock_socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
	if (sock < 0) {
		return -errno;
	}
	if (zsock_bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
	    zsock_setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0) {
		return -errno;
	}
	vrt_cmd_init(&cmdst, CONFIG_APP_RX_STREAM_ID);
	k_thread_create(&tx_thread, vrt_tx_stack, K_THREAD_STACK_SIZEOF(vrt_tx_stack), tx_loop,
			NULL, NULL, NULL, K_PRIO_PREEMPT(7), 0, K_NO_WAIT);
	k_thread_name_set(&tx_thread, "vrt_tx");
	LOG_INF("tx: VITA 49.2 on UDP port %d", CONFIG_APP_TX_UDP_PORT);
	return 0;
}

void vrt_tx_get_stats(struct vrt_tx_stats *out)
{
	*out = stats;
	out->commands += cmdst.st.commands;
	out->bad += cmdst.st.bad;
	out->errors += cmdst.st.errors;
}

void vrt_tx_get_settings(uint64_t *freq_hz, uint32_t *rate_hz)
{
	*freq_hz = tx_freq_hz;
	*rate_hz = tx_rate_hz;
}
