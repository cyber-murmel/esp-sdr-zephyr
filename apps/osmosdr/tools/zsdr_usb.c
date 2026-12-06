/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tool for the osmosdr app: device info, USB throughput tests and a
 * receive stream to a file. libusb with asynchronous bulk transfers, the
 * way libhackrf streams.
 *
 *   cc -O2 -Wall -I../../../include -I../src -I<libusb include> zsdr_usb.c -lusb-1.0 -lm \
 *      -o zsdr_usb
 *
 *   zsdr_usb [-s serial] info
 *   zsdr_usb [-s serial] test-in  [-t seconds]
 *   zsdr_usb [-s serial] test-out [-t seconds]
 *   zsdr_usb [-s serial] rx [-f Hz] [-r rate] [-g gain|auto] [-d dB] [-b 4|8|16] [-B bw Hz]
 *                          [-p ppb] [-n] [-t seconds] [-o file]
 *
 *   zsdr_usb [-s serial] tx [-f Hz] [-r rate] [-G step] [-b 8|16] [-p ppb] [-t seconds]
 *                          (-i file | -T tone Hz [-a amplitude 0..1])
 *
 *   zsdr_usb [-s serial] trig [-f Hz] [-g gain|auto] [-R ratio] [-P samples] [-t seconds]
 *                            [-o file]
 *
 *   zsdr_usb [-s serial] gapless [-f Hz] [-g gain|auto] [-R ratio | -L level] [-t seconds]
 *                               [-o file]
 *
 *   zsdr_usb [-s serial] chan [-f Hz] [-g gain|auto] [-C channels] [-O open dB] [-R ratio | -L level]
 *                            [-t seconds] [-o file]
 *
 *   zsdr_usb [-s serial] c6 [-t seconds]
 *
 *   zsdr_usb [-s serial] fw -i image
 *
 * rx writes interleaved I/Q (cs8 or cs16, little endian; 4-bit items as cs8) with the samples a
 * gap lost replaced by zeros, so the file keeps the real time axis.
 *
 * trig (a radio with ZSDR_MODE_TRIGGER: the WHY2025 badge's C6, through apps/osmosdr on the P4)
 * takes triggered snapshots, bursts past ratio times the quiet power with P samples after
 * the trigger: each ZSDR_TRIG_SAMPLES of cs8 at 80 MS/s, written one after another, and a
 * line per snapshot in file.txt with its number and the samples before its trigger.
 *
 * gapless (a radio with ZSDR_MODE_GAPLESS: the WHY2025 badge's C6, osmosdr (serial variant)) receives
 * the whole 80 MS/s pruned to the windows past ratio times the quiet power (the threshold's
 * floor: the device raises it to fit the link) and writes the ZSDR_BLK_SEG blocks as they
 * come, ZSDR_BLOCK_BYTES each (zsdr_seg.h parses them; tools/gapless.py
 * analyses a file of them).
 *
 * chan (apps/osmosdr on the P4 over a gapless C6) runs the bridge's channelizer on the gapless
 * stream: C channels over the 80 MHz (16, 32, 40, 64 or 80; 40 is the BLE grid), a channel
 * opening O dB over its floor; writes the ZSDR_BLK_CHAN blocks as they come and counts the
 * bursts per channel.
 *
 * c6 (apps/osmosdr on the P4) hands USB-C port J8 to the badge's C6 for -t seconds (default 30),
 * for esptool.
 *
 * fw (a radio the ESP-IDF bootloader starts: the ESP32-P4-Function-EV-Board's C6, through
 * apps/osmosdr on the P4) writes image (the radio build's zephyr/zephyr.bin) to the radio's other
 * OTA partition; the radio restarts into it.
 */

#include <errno.h>
#include <inttypes.h>
#include <libusb.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <zsdr/zsdr_dsp.h>

#include <zsdr/zsdr_proto.h>
#include <zsdr/zsdr_seg.h>

#define VID 0x2fe3
#define PID 0x0005

/* 2 MiB queued: 50 ms of a host's stall at 40 MB/s, on top of what the device holds. */
#define XFERS      32
#define XFER_BYTES (16 * ZSDR_BLOCK_BYTES)
#define CTRL_MS    1000

static libusb_device_handle *dev;
static uint8_t ep_in, ep_out;
static volatile sig_atomic_t stop;
/* rx: retune by this much once, half way through (restart test). */
static double retune_step;
static uint64_t retune_base;

static double now(void)
{
	struct timespec time_spec;

	clock_gettime(CLOCK_MONOTONIC, &time_spec);
	return (double)time_spec.tv_sec + (double)time_spec.tv_nsec * 1e-9;
}

static void on_sigint(int sig)
{
	(void)sig;
	stop = 1;
}

/* The vendor interface with a bulk endpoint each way: claimed, and its endpoints noted. */
static bool claim_vendor_interface(libusb_device_handle *handle, const struct libusb_config_descriptor *cfg,
				   const char *serial_text)
{
	for (int k = 0; k < cfg->bNumInterfaces; k++) {
		const struct libusb_interface_descriptor *interface = &cfg->interface[k].altsetting[0];

		if (interface->bInterfaceClass != LIBUSB_CLASS_VENDOR_SPEC ||
		    interface->bNumEndpoints != 2) {
			continue;
		}
		for (int endpoint_index = 0; endpoint_index < 2; endpoint_index++) {
			uint8_t address = interface->endpoint[endpoint_index].bEndpointAddress;

			if (address & LIBUSB_ENDPOINT_IN) {
				ep_in = address;
			} else {
				ep_out = address;
			}
		}
		if (libusb_claim_interface(handle, interface->bInterfaceNumber) != 0) {
			continue;
		}
		dev = handle;
		fprintf(stderr, "device %s, interface %d, in 0x%02x, out 0x%02x\n", serial_text,
			interface->bInterfaceNumber, ep_in, ep_out);
		return true;
	}
	return false;
}

/* Opens @p candidate when it is ours (and has the wanted serial number), and claims its interface. */
static bool try_open_device(libusb_device *candidate, const char *serial)
{
	struct libusb_device_descriptor descriptor;
	struct libusb_config_descriptor *cfg;
	libusb_device_handle *handle;
	char serial_text[64] = "";
	bool claimed;

	if (libusb_get_device_descriptor(candidate, &descriptor) != 0 ||
	    descriptor.idVendor != VID || descriptor.idProduct != PID ||
	    libusb_open(candidate, &handle) != 0) {
		return false;
	}
	if (descriptor.iSerialNumber != 0) {
		libusb_get_string_descriptor_ascii(handle, descriptor.iSerialNumber,
						   (uint8_t *)serial_text, sizeof(serial_text));
	}
	if (serial != NULL && strcmp(serial, serial_text) != 0) {
		libusb_close(handle);
		return false;
	}
	if (libusb_get_active_config_descriptor(candidate, &cfg) != 0) {
		libusb_close(handle);
		return false;
	}
	claimed = claim_vendor_interface(handle, cfg, serial_text);
	libusb_free_config_descriptor(cfg);
	if (!claimed) {
		libusb_close(handle);
	}
	return claimed;
}

static int open_device(const char *serial)
{
	libusb_device **list;
	ssize_t count = libusb_get_device_list(NULL, &list);
	int ret = -ENODEV;

	for (ssize_t i = 0; i < count && dev == NULL; i++) {
		if (try_open_device(list[i], serial)) {
			ret = 0;
		}
	}
	libusb_free_device_list(list, 1);
	return ret;
}

static int ctrl_out(uint8_t req, uint16_t value, const void *data, uint16_t len)
{
	int result = libusb_control_transfer(dev,
					LIBUSB_ENDPOINT_OUT | LIBUSB_REQUEST_TYPE_VENDOR |
						LIBUSB_RECIPIENT_DEVICE,
					req, value, 0, (unsigned char *)data, len, CTRL_MS);

	if (result < 0) {
		fprintf(stderr, "request 0x%02x: %s\n", req, libusb_error_name(result));
		return result;
	}
	return 0;
}

static int ctrl_in(uint8_t req, void *data, uint16_t len)
{
	int result = libusb_control_transfer(dev,
					LIBUSB_ENDPOINT_IN | LIBUSB_REQUEST_TYPE_VENDOR |
						LIBUSB_RECIPIENT_DEVICE,
					req, 0, 0, data, len, CTRL_MS);

	if (result < 0) {
		fprintf(stderr, "request 0x%02x: %s\n", req, libusb_error_name(result));
	}
	return result;
}

static int set_u32(uint8_t req, uint32_t value)
{
	uint8_t bytes_le[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};

	return ctrl_out(req, 0, bytes_le, 4);
}

int set_freq(uint64_t hz);
int set_freq(uint64_t freq_hz)
{
	uint8_t bytes_le[8];

	for (int i = 0; i < 8; i++) {
		bytes_le[i] = (uint8_t)(freq_hz >> (8 * i));
	}
	return ctrl_out(ZSDR_REQ_SET_FREQ, 0, bytes_le, 8);
}

static void print_state(void)
{
	struct zsdr_state state = {0};
	struct zsdr_proto_stats stats;

	if (ctrl_in(ZSDR_REQ_GET_STATE, &state, sizeof(state)) >= (int)ZSDR_STATE_MIN_SIZE) {
		printf("state: mode %u, %u bit, %u S/s, centre %" PRIu64 " Hz (actual %" PRIu64
		       "), gain %u, digital %u dB, bw %u Hz, corr %d ppb, LO %u MHz %+d kHz, opt 0x%x\n",
		       state.mode, state.bits, state.sample_rate_hz, state.freq_hz, state.center_hz, state.rx_gain,
		       state.digital_gain_db, state.bandwidth_hz, state.freq_corr_ppb, state.lo_mhz,
		       state.lo_offset_khz, state.options);
		if ((state.status & ZSDR_STATUS_LO_UNLOCKED) != 0U) {
			printf("LO: outside the PLL's lock window, or refused\n");
		} else if ((state.status & ZSDR_STATUS_LO_CHECKED) != 0U) {
			printf("LO: in the PLL's lock window\n");
		}
	}
	if (ctrl_in(ZSDR_REQ_GET_STATS, &stats, sizeof(stats)) == sizeof(stats)) {
		printf("stats: rx %" PRIu64 " samples, %u blocks, overflow %" PRIu64
		       " samples (%u times), ring lost %" PRIu64 " pairs, restart gaps %" PRIu64 "\n",
		       stats.rx_samples, stats.rx_blocks, stats.rx_overflow_samples, stats.rx_overflows,
		       stats.rx_ring_lost_pairs, stats.rx_restart_samples);
		printf("ring: %u runs, %u errors (last %u, 0x%08x), %u abandoned, late max %u, "
		       "%.2f cycles/pair, gain re-forced %u\n",
		       stats.ring_runs, stats.ring_errors, stats.ring_last_status, stats.ring_last_detail,
		       stats.ring_abandoned, stats.ring_late_max, stats.ring_cycles_x100 / 100.0,
		       stats.ring_gain_refreshed);
		printf("usb: %" PRIu64 " bytes in, %" PRIu64 " bytes out\n", stats.usb_in_bytes,
		       stats.usb_out_bytes);
		printf("tx: %u sessions, %" PRIu64 " played, %" PRIu64 " dropped, %u underruns, "
		       "%u DAC restarts, backlog max %u\n",
		       stats.tx_sessions, stats.tx_samples, stats.tx_dropped, stats.tx_underruns, stats.tx_restarts,
		       stats.tx_queued_max);
	}
}

/* CRC-32/IEEE, as zlib's crc32(). */
static uint32_t crc32_ieee(uint32_t crc, const uint8_t *data, size_t length)
{
	crc = ~crc;
	while (length-- > 0) {
		crc ^= *data++;
		for (int k = 0; k < 8; k++) {
			crc = (crc >> 1) ^ (0xedb88320U & -(crc & 1U));
		}
	}
	return ~crc;
}

static int cmd_fw(const char *path)
{
	uint8_t chunk[4 + ZSDR_FW_CHUNK];
	uint8_t *img;
	long size;
	uint32_t crc;
	FILE *f = fopen(path, "rb");

	if (f == NULL) {
		perror(path);
		return 1;
	}
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	rewind(f);
	/* Written in multiples of 4 bytes; the image is, too. */
	img = calloc(1, (size_t)size + 4);
	if (img == NULL || size <= 0 || size % 4 != 0 ||
	    fread(img, 1, (size_t)size, f) != (size_t)size) {
		fprintf(stderr, "%s: not an image\n", path);
		fclose(f);
		free(img);
		return 1;
	}
	fclose(f);
	crc = crc32_ieee(0, img, (size_t)size);

	ctrl_out(ZSDR_REQ_SET_MODE, ZSDR_MODE_OFF, NULL, 0);
	if (set_u32(ZSDR_REQ_FW_BEGIN, (uint32_t)size) < 0) {
		free(img);
		return 1;
	}
	for (long off = 0; off < size; off += ZSDR_FW_CHUNK) {
		uint16_t chunk_bytes = (uint16_t)(size - off < ZSDR_FW_CHUNK ? size - off : ZSDR_FW_CHUNK);

		for (int i = 0; i < 4; i++) {
			chunk[i] = (uint8_t)((uint32_t)off >> (8 * i));
		}
		memcpy(&chunk[4], &img[off], chunk_bytes);
		if (ctrl_out(ZSDR_REQ_FW_WRITE, 0, chunk, (uint16_t)(4 + chunk_bytes)) < 0) {
			free(img);
			return 1;
		}
		if ((off / ZSDR_FW_CHUNK) % 128 == 0) {
			fprintf(stderr, "\r%ld/%ld", off + chunk_bytes, size);
		}
	}
	free(img);
	fprintf(stderr, "\r%ld/%ld\n", size, size);
	if (set_u32(ZSDR_REQ_FW_END, crc) < 0) {
		return 1;
	}
	printf("installed, the radio restarts\n");
	return 0;
}

static int cmd_info(void)
{
	struct zsdr_info info;

	if (ctrl_in(ZSDR_REQ_GET_INFO, &info, sizeof(info)) != sizeof(info) || info.magic != ZSDR_INFO_MAGIC) {
		fprintf(stderr, "bad info\n");
		return 1;
	}
	printf("%.32s, protocol %u, %" PRIu64 "..%" PRIu64 " Hz, rx %u S/s / 2^0..%u, "
	       "rx gain 0..%u, tx gain 0..%u, block %u bytes\n",
	       info.firmware, info.proto_version, info.freq_min_hz, info.freq_max_hz, info.rx_rate_max_hz,
	       info.rx_rate_count - 1, info.rx_gain_max, info.tx_gain_max, info.block_bytes);
	if ((info.caps & ZSDR_CAP_RATE_LIST) != 0U) {
		uint32_t rates[ZSDR_RATES_MAX];
		int got = ctrl_in(ZSDR_REQ_GET_RATES, rates, sizeof(rates));

		printf("rx rates:");
		for (int k = 0; k < got / 4; k++) {
			printf(" %u", rates[k]);
		}
		printf(" S/s\n");
	}
	print_state();
	return 0;
}

/* ---- streaming ---- */

struct stream {
	FILE *out;
	bool test;
	uint64_t bytes, blocks, samples, gap_samples, gaps, overflows, bad;
	uint64_t next_index;
	bool have_index;
	int bits;
	unsigned int pending;
	/* Block alignment: lost when a previous session stopped mid-block. */
	bool synced;
	uint64_t resyncs;
	uint8_t carry[ZSDR_BLOCK_BYTES];
	size_t carry_len;
	/* tx source: a file (looped), or a tone. */
	FILE *in;
	double tone_hz, amp, phase, rate;
	/* trig: snapshots complete and lost to a missing block; the one being assembled. */
	bool trig;
	FILE *idx;
	uint64_t snaps, broken;
	uint32_t snap_got;
	int64_t snap_first;
	int8_t snap[2 * ZSDR_TRIG_SAMPLES];
	/* chan: blocks, samples and bursts (opens) per channel. */
	bool chan;
	uint64_t chan_blocks[96], chan_samples[96], chan_opens[96], chan_transient;
	/* gapless: segments, their pairs, gaps between them, and what their flags say. */
	bool gapless;
	uint64_t segs, seg_pairs, seg_gaps, restarts, dropped, backwards, shifts[3];
	uint64_t first_index, last_index;
	struct zsdr_seg_track track;
};

/* Fill @p buf from the file, looped; zeros once the file proves empty. */
static void tx_fill_from_file(struct stream *session, uint8_t *buf, int len)
{
	int got = 0;

	while (got < len) {
		size_t read_bytes = fread(buf + got, 1, (size_t)(len - got), session->in);

		if (read_bytes != 0) {
			got += (int)read_bytes;
			continue;
		}
		rewind(session->in);
		if (fread(buf + got, 1, 1, session->in) == 0) {
			memset(buf + got, 0, (size_t)(len - got));
			return;
		}
		got++;
	}
}

/* Fill a transmit buffer from the source. */
static void tx_fill(struct stream *session, uint8_t *buf, int len)
{
	int item = session->bits == 16 ? 4 : 2;

	if (session->in != NULL) {
		tx_fill_from_file(session, buf, len);
		return;
	}
	for (int k = 0; k + item <= len; k += item) {
		double amp_i = session->amp * cos(session->phase), amp_q = session->amp * sin(session->phase);

		session->phase += ZSDR_TAU * session->tone_hz / session->rate;
		if (session->phase > ZSDR_TAU / 2.0) {
			session->phase -= ZSDR_TAU;
		} else if (session->phase < -ZSDR_TAU / 2.0) {
			session->phase += ZSDR_TAU;
		}
		if (item == 4) {
			int16_t value_i = (int16_t)lrint(amp_i * 32767.0), value_q = (int16_t)lrint(amp_q * 32767.0);

			buf[k] = (uint8_t)value_i;
			buf[k + 1] = (uint8_t)(value_i >> 8);
			buf[k + 2] = (uint8_t)value_q;
			buf[k + 3] = (uint8_t)(value_q >> 8);
		} else {
			buf[k] = (uint8_t)(int8_t)lrint(amp_i * 127.0);
			buf[k + 1] = (uint8_t)(int8_t)lrint(amp_q * 127.0);
		}
	}
}

/* A triggered snapshot's block (ZSDR_BLK_TRIGGER): assembled, then written whole. */
static void trig_block(struct stream *session, const struct zsdr_block_hdr *header, const uint8_t *payload)
{
	int64_t index = (int64_t)header->index;

	if ((header->flags & ZSDR_BLK_GAP) != 0U) {
		if (session->snap_got != 0U) {
			session->broken++;
		}
		session->snap_got = 0;
		session->snap_first = index;
	}
	if (index != session->snap_first + (int64_t)session->snap_got ||
	    session->snap_got + header->samples > ZSDR_TRIG_SAMPLES) {
		if (session->snap_got != 0U) {
			session->broken++;
		}
		session->snap_got = 0;
		session->snap_first = INT64_MIN / 2;
		return;
	}
	memcpy(&session->snap[2U * session->snap_got], payload, 2U * header->samples);
	session->snap_got += header->samples;
	session->samples += header->samples;
	if (session->snap_got < ZSDR_TRIG_SAMPLES) {
		return;
	}
	session->snap_got = 0;
	if (session->out != NULL) {
		fwrite(session->snap, 2, ZSDR_TRIG_SAMPLES, session->out);
	}
	if (session->idx != NULL) {
		fprintf(session->idx, "%" PRIu64 " %" PRId64 "\n", session->snaps, -session->snap_first);
	}
	if (session->snaps < 3) {
		fprintf(stderr, "snapshot %" PRIu64 ": trigger %" PRId64 " samples in\n", session->snaps,
			-session->snap_first);
	}
	session->snaps++;
}

static int seg_cb(const struct zsdr_seg *seg, void *user)
{
	struct stream *session = user;
	uint64_t gap = zsdr_seg_track_gap(&session->track, seg);

	if (session->segs == 0) {
		session->first_index = seg->index;
	}
	session->segs++;
	session->seg_pairs += seg->pairs;
	session->last_index = seg->index + seg->pairs;
	session->shifts[seg->shift < 3 ? seg->shift : 2]++;
	if ((seg->flags & ZSDR_SEG_RESTART) != 0U) {
		session->restarts++;
	}
	if ((seg->flags & ZSDR_SEG_DROPPED) != 0U) {
		session->dropped++;
	}
	if (gap == ZSDR_SEG_GAP_BACK) {
		session->backwards++;
	} else if (gap != 0U && gap != ZSDR_SEG_GAP_START) {
		session->seg_gaps++;
	}
	return 0;
}

/* A gapless block (ZSDR_BLK_SEG): written as it is, its segments counted. */
static void seg_block(struct stream *session, const uint8_t *block)
{
	if (zsdr_seg_parse(block, ZSDR_BLOCK_BYTES, seg_cb, session) < 0) {
		session->bad++;
		return;
	}
	if (session->out != NULL) {
		fwrite(block, 1, ZSDR_BLOCK_BYTES, session->out);
	}
}

/* A channel block (ZSDR_BLK_CHAN): written as it is, its runs counted per channel. */
static void chan_block(struct stream *session, const struct zsdr_block_hdr *header, const uint8_t *block)
{
	size_t pos = sizeof(*header);

	(void)header;
	while (pos + sizeof(struct zsdr_chan_hdr) <= ZSDR_BLOCK_BYTES) {
		struct zsdr_chan_hdr chan_header;

		memcpy(&chan_header, block + pos, sizeof(chan_header));
		if (chan_header.samples == 0U) {
			break;
		}
		pos += sizeof(chan_header) + 4U * chan_header.samples;
		if (chan_header.channel >= 96U || pos > ZSDR_BLOCK_BYTES) {
			session->bad++;
			return;
		}
		session->chan_blocks[chan_header.channel]++;
		session->chan_samples[chan_header.channel] += chan_header.samples;
		session->samples += chan_header.samples;
		if ((chan_header.flags & ZSDR_CHAN_OPEN) != 0U) {
			session->chan_opens[chan_header.channel]++;
		}
		if ((chan_header.flags & ZSDR_CHAN_TRANSIENT) != 0U) {
			session->chan_transient++;
		}
	}
	if (session->out != NULL) {
		fwrite(block, 1, ZSDR_BLOCK_BYTES, session->out);
	}
}

/* The gap in a sample file: zeros for the samples that never came. */
static void write_zeros(FILE *out, uint64_t bytes)
{
	static const uint8_t zeros[4096];

	while (bytes > 0) {
		size_t chunk_bytes = bytes > sizeof(zeros) ? sizeof(zeros) : (size_t)bytes;

		fwrite(zeros, 1, chunk_bytes, out);
		bytes -= chunk_bytes;
	}
}

static void parse_block(struct stream *session, const uint8_t *block)
{
	struct zsdr_block_hdr header;
	size_t item;

	memcpy(&header, block, sizeof(header));
	item = (header.flags & ZSDR_BLK_16BIT) != 0U ? 4 : 2;
	session->blocks++;
	if ((header.flags & ZSDR_BLK_TRIGGER) != 0U) {
		trig_block(session, &header, block + sizeof(header));
		return;
	}
	if ((header.flags & ZSDR_BLK_SEG) != 0U) {
		seg_block(session, block);
		return;
	}
	if ((header.flags & ZSDR_BLK_CHAN) != 0U) {
		chan_block(session, &header, block);
		return;
	}
	if (session->test) {
		if (session->have_index && header.index != session->next_index) {
			session->gaps++;
		}
		session->next_index = header.index + 1;
		session->have_index = true;
		return;
	}
	if (header.flags & ZSDR_BLK_OVERFLOW) {
		session->overflows++;
	}
	if (session->have_index && header.index != session->next_index) {
		uint64_t missing = header.index - session->next_index;

		session->gaps++;
		if (header.index > session->next_index && missing < 100000000ULL) {
			session->gap_samples += missing;
			if (session->out != NULL) {
				write_zeros(session->out, missing * item);
			}
		}
	}
	session->next_index = header.index + header.samples;
	session->have_index = true;
	session->samples += header.samples;
	if (session->out != NULL && (header.flags & ZSDR_BLK_4BIT) != 0U) {
		/* 4-bit items to cs8: each nibble sign extended, times 16. */
		int8_t cs8[2 * ZSDR_BLOCK_PAYLOAD];

		for (unsigned int k = 0; k < header.samples; k++) {
			uint8_t packed = block[sizeof(header) + k];

			cs8[2 * k] = (int8_t)(packed << 4);
			cs8[2 * k + 1] = (int8_t)(packed & 0xf0);
		}
		fwrite(cs8, 2, header.samples, session->out);
	} else if (session->out != NULL) {
		fwrite(block + sizeof(header), item, header.samples, session->out);
	}
}

/* A plausible block header: any kind but a burst's (this tool never asks for bursts). */
static bool header_ok(const uint8_t *block)
{
	return zsdr_block_hdr_ok(block, ZSDR_BLK_KNOWN & ~ZSDR_BLK_BURST);
}

/* Bulk data in any chunking: whole blocks out, the device's 64-byte packets as the search grid. */
static void parse_bytes(struct stream *session, const uint8_t *data, size_t length)
{
	while (length > 0) {
		if (!session->synced) {
			if (length < 64) {
				return;
			}
			if (length >= sizeof(struct zsdr_block_hdr) && header_ok(data)) {
				session->synced = true;
				session->carry_len = 0;
				continue;
			}
			session->resyncs++;
			data += 64;
			length -= 64;
			continue;
		}
		if (session->carry_len > 0 || length < ZSDR_BLOCK_BYTES) {
			size_t k = ZSDR_BLOCK_BYTES - session->carry_len;

			k = k < length ? k : length;
			memcpy(session->carry + session->carry_len, data, k);
			session->carry_len += k;
			data += k;
			length -= k;
			if (session->carry_len < ZSDR_BLOCK_BYTES) {
				return;
			}
			session->carry_len = 0;
			if (!header_ok(session->carry)) {
				session->bad++;
				session->synced = false;
				continue;
			}
			parse_block(session, session->carry);
			continue;
		}
		if (!header_ok(data)) {
			session->bad++;
			session->synced = false;
			continue;
		}
		parse_block(session, data);
		data += ZSDR_BLOCK_BYTES;
		length -= ZSDR_BLOCK_BYTES;
	}
}

static void LIBUSB_CALL in_cb(struct libusb_transfer *transfer)
{
	struct stream *session = transfer->user_data;

	/* A cancelled transfer may still hold data: never drop what arrived. */
	if (transfer->status == LIBUSB_TRANSFER_COMPLETED || transfer->status == LIBUSB_TRANSFER_CANCELLED ||
	    transfer->status == LIBUSB_TRANSFER_TIMED_OUT) {
		session->bytes += (uint64_t)transfer->actual_length;
		parse_bytes(session, transfer->buffer, (size_t)transfer->actual_length);
	}
	if (transfer->status != LIBUSB_TRANSFER_COMPLETED && transfer->status != LIBUSB_TRANSFER_CANCELLED &&
	    transfer->status != LIBUSB_TRANSFER_TIMED_OUT) {
		fprintf(stderr, "in transfer: status %d\n", transfer->status);
		stop = 1;
	}
	if (!stop && libusb_submit_transfer(transfer) == 0) {
		return;
	}
	session->pending--;
}

static void LIBUSB_CALL out_cb(struct libusb_transfer *transfer)
{
	struct stream *session = transfer->user_data;

	if (transfer->status == LIBUSB_TRANSFER_COMPLETED) {
		session->bytes += (uint64_t)transfer->actual_length;
	} else if (transfer->status != LIBUSB_TRANSFER_CANCELLED) {
		fprintf(stderr, "out transfer: status %d\n", transfer->status);
		stop = 1;
	}
	if (!session->test) {
		tx_fill(session, transfer->buffer, transfer->length);
	}
	if (!stop && libusb_submit_transfer(transfer) == 0) {
		return;
	}
	session->pending--;
}

static void transfers_start(struct libusb_transfer **transfers, struct stream *session, bool is_in)
{
	for (int k = 0; k < XFERS; k++) {
		uint8_t *buf = calloc(1, XFER_BYTES);

		transfers[k] = libusb_alloc_transfer(0);
		/*
		 * No timeout: queued transfers move one after another, so one counted
		 * from submission expires on the later ones at low rates. The clock
		 * below ends the stream and cancels them.
		 */
		libusb_fill_bulk_transfer(transfers[k], dev, is_in ? ep_in : ep_out, buf, XFER_BYTES,
					  is_in ? in_cb : out_cb, session, 0);
		if (!is_in && !session->test) {
			tx_fill(session, buf, XFER_BYTES);
		}
		if (libusb_submit_transfer(transfers[k]) == 0) {
			session->pending++;
		}
	}
}

/* The retune of -x, once, half way through the run. */
static void retune_once(void)
{
	set_freq(retune_base + (uint64_t)retune_step);
	fprintf(stderr, "retuned by %.0f Hz\n", retune_step);
	retune_step = 0;
}

/* The mode specific tail of the one second progress line. */
static void progress_detail(const struct stream *session, bool is_in, double rate, double interval_s,
			    uint64_t last_bytes, uint64_t last_samples)
{
	if (session->trig) {
		fprintf(stderr, ", %" PRIu64 " snapshots, %" PRIu64 " broken", session->snaps, session->broken);
	} else if (session->chan) {
		uint64_t opens = 0;

		for (int k = 0; k < 96; k++) {
			opens += session->chan_opens[k];
		}
		fprintf(stderr, ", %" PRIu64 " channel samples, %" PRIu64 " bursts", session->samples, opens);
	} else if (session->gapless) {
		fprintf(stderr, ", %" PRIu64 " segments, %.2f M pairs kept, %" PRIu64
			" dropped flags, %" PRIu64 " restarts", session->segs, (double)session->seg_pairs / 1e6,
			session->dropped, session->restarts);
	} else if (is_in && !session->test) {
		double samples_per_s = (double)(session->samples - last_samples) / interval_s;

		fprintf(stderr, ", %8.0f S/s (%.1f %%), gaps %" PRIu64 ", overflows %" PRIu64,
			samples_per_s, rate > 0 ? 100.0 * samples_per_s / rate : 0.0, session->gaps,
			session->overflows);
	} else if (is_in) {
		fprintf(stderr, ", %" PRIu64 " blocks, %" PRIu64 " gaps", session->blocks, session->gaps);
	} else if (!session->test) {
		double samples_per_s = (double)(session->bytes - last_bytes) / interval_s /
				       (session->bits == 16 ? 4 : 2);

		fprintf(stderr, ", %8.0f S/s (%.1f %%)", samples_per_s, 100.0 * samples_per_s / rate);
	}
}

/* The totals line at the end of a run. */
static void stream_summary(const struct stream *session, bool is_in, double rate, double total_s)
{
	fprintf(stderr, "total %.1f s: %.1f kB/s", total_s, (double)session->bytes / total_s / 1e3);
	if (session->trig) {
		fprintf(stderr, ", %" PRIu64 " snapshots (%.1f/s), %" PRIu64 " broken, %" PRIu64
			" bad blocks", session->snaps, (double)session->snaps / total_s, session->broken, session->bad);
	} else if (session->chan) {
		fprintf(stderr, ", %" PRIu64 " channel samples, %" PRIu64 " transient runs, %" PRIu64
			" bad blocks\n  channel: runs samples bursts", session->samples, session->chan_transient,
			session->bad);
		for (int k = 0; k < 96; k++) {
			if (session->chan_blocks[k] != 0U) {
				fprintf(stderr, "\n  %3d: %" PRIu64 " %" PRIu64 " %" PRIu64, k,
					session->chan_blocks[k], session->chan_samples[k], session->chan_opens[k]);
			}
		}
	} else if (session->gapless) {
		double span = (double)(session->last_index - session->first_index) / ZSDR_PROTO_GAPLESS_RATE_HZ;

		fprintf(stderr, ", %" PRIu64 " segments, %" PRIu64 " pairs (%.0f pairs/s, %.2f %% of "
			"%.3f s at 80 MS/s), %" PRIu64 " gaps between segments, %" PRIu64
			" backwards, %" PRIu64 " restarts, %" PRIu64 " dropped flags, shifts %" PRIu64
			"/%" PRIu64 "/%" PRIu64 ", %" PRIu64 " bad blocks",
			session->segs, session->seg_pairs, (double)session->seg_pairs / total_s,
			span > 0 ? 100.0 * (double)session->seg_pairs / (span * ZSDR_PROTO_GAPLESS_RATE_HZ) : 0.0,
			span, session->seg_gaps, session->backwards, session->restarts, session->dropped, session->shifts[0],
			session->shifts[1], session->shifts[2], session->bad);
	} else if (is_in && !session->test) {
		fprintf(stderr, ", %" PRIu64 " samples (%.0f S/s, %.2f %% of %.0f), %" PRIu64
			" gaps (%" PRIu64 " samples), %" PRIu64 " overflow flags, %" PRIu64
			" bad blocks, %" PRIu64 " resync steps",
			session->samples, (double)session->samples / total_s,
			100.0 * (double)session->samples / total_s / rate, rate, session->gaps, session->gap_samples,
			session->overflows, session->bad, session->resyncs);
	} else if (is_in) {
		fprintf(stderr, ", %" PRIu64 " blocks, %" PRIu64 " sequence gaps, %" PRIu64
			" bad, %" PRIu64 " resync steps", session->blocks, session->gaps, session->bad, session->resyncs);
	}
	fprintf(stderr, "\n");
}

/* Ends the run: the device off, the transfers cancelled and reaped. */
static void transfers_stop(struct libusb_transfer **transfers, struct stream *session, bool is_in)
{
	stop = 1;
	if (is_in) {
		/*
		 * The device off first, while the transfers still queued take what it sends until
		 * then: cancelled first, they left it streaming into nothing, its last batches
		 * counted as overflows.
		 */
		ctrl_out(ZSDR_REQ_SET_MODE, ZSDR_MODE_OFF, NULL, 0);
	}
	for (int k = 0; k < XFERS; k++) {
		libusb_cancel_transfer(transfers[k]);
	}
	while (session->pending > 0) {
		struct timeval timeout = {0, 100000};

		libusb_handle_events_timeout(NULL, &timeout);
	}
}

static int run_stream(struct stream *session, bool is_in, double seconds, double rate)
{
	struct libusb_transfer *transfers[XFERS];
	double start_s, last_s, now_s;
	uint64_t last_bytes = 0, last_samples = 0;

	transfers_start(transfers, session, is_in);
	start_s = last_s = now();
	while (!stop && now() - start_s < seconds) {
		struct timeval timeout = {0, 100000};

		libusb_handle_events_timeout(NULL, &timeout);
		now_s = now();
		if (retune_step != 0 && now_s - start_s >= seconds / 2) {
			retune_once();
		}
		if (now_s - last_s < 1.0) {
			continue;
		}
		fprintf(stderr, "%6.1f s: %7.1f kB/s", now_s - start_s,
			(double)(session->bytes - last_bytes) / (now_s - last_s) / 1e3);
		progress_detail(session, is_in, rate, now_s - last_s, last_bytes, last_samples);
		fprintf(stderr, "\n");
		last_s = now_s;
		last_bytes = session->bytes;
		last_samples = session->samples;
	}
	transfers_stop(transfers, session, is_in);
	stream_summary(session, is_in, rate, now() - start_s);
	for (int k = 0; k < XFERS; k++) {
		free(transfers[k]->buffer);
		libusb_free_transfer(transfers[k]);
	}
	return 0;
}

/* A temperature in 0.1 degC as text, "?" when unknown. */
static const char *temp_str(char *buf, size_t len, int deci_celsius)
{
	if (deci_celsius == ZSDR_TEMP_UNKNOWN) {
		return "?";
	}
	snprintf(buf, len, "%d.%d", deci_celsius / 10, abs(deci_celsius % 10));
	return buf;
}

/* cal: the crystal calibration in force; cal-set -p ppb: a constant; cal-clear: none. */
static int cmd_cal(const char *cmd, int ppb)
{
	struct zsdr_req_cal cal;
	char temp_text[16];
	int result = 0;

	if (strcmp(cmd, "cal-set") == 0) {
		uint8_t ppb_bytes[4] = {(uint8_t)ppb, (uint8_t)(ppb >> 8), (uint8_t)(ppb >> 16),
				(uint8_t)(ppb >> 24)};

		result = ctrl_out(ZSDR_REQ_SET_CAL, ZSDR_CAL_SET, ppb_bytes, sizeof(ppb_bytes));
	} else if (strcmp(cmd, "cal-clear") == 0) {
		result = ctrl_out(ZSDR_REQ_SET_CAL, ZSDR_CAL_CLEAR, NULL, 0);
	}
	if (result < 0) {
		fprintf(stderr, "%s: %d\n", cmd, result);
		return 1;
	}
	result = ctrl_in(ZSDR_REQ_GET_CAL, &cal, sizeof(cal));
	if (result != (int)sizeof(cal)) {
		fprintf(stderr, "cal: %d\n", result);
		return 1;
	}
	printf("correction %d ppb, LO %+d Hz off the frequency asked, die %s C\n", cal.corr_ppb,
	       cal.lo_residual_hz, temp_str(temp_text, sizeof(temp_text), cal.temp_dc));
	printf("calibration %d ppb: cell %d at %u kHz, %u estimates, spread %d ppb, %s C; "
	       "stored %d, last store %d\n",
	       cal.rec.ppb, cal.rec.cell_id, cal.rec.carrier_khz, cal.rec.estimates, cal.rec.spread_ppb,
	       temp_str(temp_text, sizeof(temp_text), cal.rec.temp_dc), cal.stored, cal.last_store);
	for (unsigned int i = 0; i < cal.rec.points && i < ZSDR_REQ_CAL_POINTS; i++) {
		printf("  point %s C: %d ppb\n", temp_str(temp_text, sizeof(temp_text), cal.rec.point[i].temp_dc),
		       cal.rec.point[i].ppb);
	}
	return 0;
}

static void usage(void)
{
	fprintf(stderr, "usage: zsdr_usb [-s serial] info | test-in | test-out | rx | tx | trig |"
			" gapless | chan | temp | cal | cal-set | cal-clear | c6 | fw\n"
			"  [-t seconds] [-f Hz] [-r S/s] [-g gain|auto] [-d digital dB] [-b 4|8|16] [-B bw Hz]\n"
			"  [-p ppb] [-n (no offset tuning)] [-o file] [-x Hz (retune half way)]\n"
			"  rx: without -B the device keeps its current filter\n"
			"  tx: [-G step] (-i file | -T tone Hz [-a amplitude])\n"
			"  trig: [-R ratio] [-P samples after the trigger]\n"
			"  gapless: [-R ratio, the threshold's floor | -L fixed level, raw units^2 a pair]"
			" [-o file of blocks]\n"
			"  chan: [-C channels] [-O open dB] [-R ratio | -L level] [-o file of blocks]\n"
			"  cal: the crystal calibration; cal-set: -p ppb, a constant; cal-clear\n"
			"  c6: [-t seconds J8 goes to the C6]\n"
			"  fw: -i image\n");
}

/* The command line, with the defaults of each option. */
struct options {
	const char *serial, *outfile, *infile;
	double seconds, freq_hz;
	uint32_t rate_hz, bandwidth_hz;
	bool bandwidth_given;
	int gain, bits, ppb, dgain, tx_gain;
	double tone_hz, amplitude, ratio;
	uint32_t level, channels;
	double open_db;
	uint32_t post_samples;
	bool offset_tuning;
};

static void options_defaults(struct options *opts)
{
	*opts = (struct options){
		.seconds = 10,
		.freq_hz = 2450e6,
		.rate_hz = 250000,
		.gain = -1,
		.bits = 8,
		.dgain = -1,
		.tx_gain = 4,
		.amplitude = 0.5,
		.ratio = 8,
		.channels = 40,
		.open_db = 6,
		.post_samples = ZSDR_TRIG_SAMPLES / 2,
		.offset_tuning = true,
	};
}

/* Applies one option; false for one the tool does not know. */
static bool option_apply(struct options *opts, int option, const char *arg)
{
	switch (option) {
	case 's':
		opts->serial = arg;
		break;
	case 't':
		opts->seconds = atof(arg);
		break;
	case 'f':
		opts->freq_hz = atof(arg);
		break;
	case 'r':
		opts->rate_hz = (uint32_t)atof(arg);
		break;
	case 'g':
		opts->gain = strcmp(arg, "auto") == 0 ? -1 : atoi(arg);
		break;
	case 'b':
		opts->bits = atoi(arg);
		break;
	case 'B':
		opts->bandwidth_hz = (uint32_t)atof(arg);
		opts->bandwidth_given = true;
		break;
	case 'p':
		opts->ppb = atoi(arg);
		break;
	case 'n':
		opts->offset_tuning = false;
		break;
	case 'o':
		opts->outfile = arg;
		break;
	case 'x':
		retune_step = atof(arg);
		break;
	case 'd':
		opts->dgain = atoi(arg);
		break;
	case 'G':
		opts->tx_gain = atoi(arg);
		break;
	case 'i':
		opts->infile = arg;
		break;
	case 'T':
		opts->tone_hz = atof(arg);
		break;
	case 'a':
		opts->amplitude = atof(arg);
		break;
	case 'R':
		opts->ratio = atof(arg);
		break;
	case 'P':
		opts->post_samples = (uint32_t)atof(arg);
		break;
	case 'L':
		opts->level = (uint32_t)atof(arg);
		break;
	case 'C':
		opts->channels = (uint32_t)atoi(arg);
		break;
	case 'O':
		opts->open_db = atof(arg);
		break;
	default:
		return false;
	}
	return true;
}

static int set_mode(uint16_t mode)
{
	return ctrl_out(ZSDR_REQ_SET_MODE, mode, NULL, 0);
}

static void set_rx_gain(int gain)
{
	ctrl_out(ZSDR_REQ_SET_RX_GAIN, gain < 0 ? ZSDR_GAIN_AUTO : (uint16_t)gain, NULL, 0);
}

/* The sample rate the device settled on, when it reports its state. */
static uint32_t rate_in_force(uint32_t rate_hz)
{
	struct zsdr_state state = {0};

	if (ctrl_in(ZSDR_REQ_GET_STATE, &state, sizeof(state)) >= (int)ZSDR_STATE_MIN_SIZE) {
		return state.sample_rate_hz;
	}
	return rate_hz;
}

static int cmd_test(struct options *opts, struct stream *session, bool is_in)
{
	session->test = true;
	set_mode(ZSDR_MODE_OFF);
	set_mode(is_in ? ZSDR_MODE_TEST_IN : ZSDR_MODE_TEST_OUT);
	run_stream(session, is_in, opts->seconds, 0);
	set_mode(ZSDR_MODE_OFF);
	print_state();
	return 0;
}

static int cmd_rx(struct options *opts, struct stream *session)
{
	uint32_t rate_hz = opts->rate_hz;

	session->bits = opts->bits;
	if (opts->outfile != NULL) {
		session->out = strcmp(opts->outfile, "-") == 0 ? stdout : fopen(opts->outfile, "wb");
		if (session->out == NULL) {
			perror(opts->outfile);
			return 1;
		}
	}
	set_mode(ZSDR_MODE_OFF);
	set_freq((uint64_t)opts->freq_hz);
	retune_base = (uint64_t)opts->freq_hz;
	set_u32(ZSDR_REQ_SET_SAMPLE_RATE, rate_hz);
	/* Without -B the device keeps its filter: 0 would ask for the widest there is. */
	if (opts->bandwidth_given) {
		set_u32(ZSDR_REQ_SET_BANDWIDTH, opts->bandwidth_hz);
	}
	set_u32(ZSDR_REQ_SET_FREQ_CORR, (uint32_t)opts->ppb);
	set_rx_gain(opts->gain);
	if (ctrl_out(ZSDR_REQ_SET_FORMAT, (uint16_t)opts->bits, NULL, 0) < 0) {
		fprintf(stderr, "this device does not stream %d-bit items\n", opts->bits);
		return 1;
	}
	ctrl_out(ZSDR_REQ_SET_DIGITAL_GAIN,
		 opts->dgain < 0 ? ZSDR_DGAIN_DEFAULT : (uint16_t)opts->dgain, NULL, 0);
	ctrl_out(ZSDR_REQ_SET_OPTIONS, opts->offset_tuning ? ZSDR_OPT_OFFSET_TUNING : 0, NULL, 0);
	rate_hz = rate_in_force(rate_hz);
	if (set_mode(ZSDR_MODE_RX) < 0) {
		fprintf(stderr, "the device refuses to receive\n");
		return 1;
	}
	run_stream(session, true, opts->seconds, rate_hz);
	set_mode(ZSDR_MODE_OFF);
	print_state();
	if (session->out != NULL && session->out != stdout) {
		fclose(session->out);
	}
	return 0;
}

static int cmd_trig(struct options *opts, struct stream *session)
{
	uint32_t post = opts->post_samples;
	uint8_t post_le[4] = {(uint8_t)post, (uint8_t)(post >> 8), (uint8_t)(post >> 16),
			      (uint8_t)(post >> 24)};
	int ret = 0;

	session->trig = true;
	if (opts->outfile != NULL) {
		char index_name[1024];

		session->out = fopen(opts->outfile, "wb");
		snprintf(index_name, sizeof(index_name), "%s.txt", opts->outfile);
		session->idx = fopen(index_name, "w");
		if (session->out == NULL || session->idx == NULL) {
			perror(opts->outfile);
			return 1;
		}
	}
	set_mode(ZSDR_MODE_OFF);
	set_freq((uint64_t)opts->freq_hz);
	set_rx_gain(opts->gain);
	if (ctrl_out(ZSDR_REQ_SET_TRIGGER, (uint16_t)lrint(opts->ratio * 16.0), post_le, 4) < 0 ||
	    set_mode(ZSDR_MODE_TRIGGER) < 0) {
		fprintf(stderr, "the radio has no trigger mode\n");
		ret = 1;
	} else {
		run_stream(session, true, opts->seconds, 0);
	}
	set_mode(ZSDR_MODE_OFF);
	print_state();
	if (session->out != NULL) {
		fclose(session->out);
		fclose(session->idx);
	}
	return ret;
}

static struct zsdr_proto_gapless_cfg gapless_cfg_from(const struct options *opts)
{
	return (struct zsdr_proto_gapless_cfg){
		.ratio_x16 = (uint16_t)lrint(opts->ratio * 16.0),
		.pre = 0xff,
		.post = 0xff,
		.level = opts->level,
		.flags = opts->level != 0U ? ZSDR_GAPLESS_F_FIXED_THR : 0U,
	};
}

/* -o for the block files of chan and gapless: false (after a message) when it cannot be opened. */
static bool open_block_file(const struct options *opts, struct stream *session)
{
	if (opts->outfile != NULL && (session->out = fopen(opts->outfile, "wb")) == NULL) {
		perror(opts->outfile);
		return false;
	}
	return true;
}

/* The bridge's counters of a chan run: the CPU the channelizer took. */
static void print_bridge_stats(void)
{
	struct zsdr_chan_stats bridge;

	if (ctrl_in(ZSDR_REQ_SET_CHANNELIZER, &bridge, sizeof(bridge)) != sizeof(bridge)) {
		return;
	}
	fprintf(stderr,
		"bridge: %u segment blocks (%u dropped), %u channel blocks (%u "
		"dropped); %" PRIu64 " pairs in %.3f s of CPU at %u MHz: %.1f "
		"cycles a pair, %.2f M pairs/s at most\n",
		bridge.seg_blocks, bridge.seg_dropped, bridge.chan_blocks, bridge.chan_dropped,
		bridge.pairs, bridge.cpu_mhz ? (double)bridge.cycles / (bridge.cpu_mhz * 1e6) : 0.0,
		bridge.cpu_mhz, bridge.pairs ? (double)bridge.cycles / (double)bridge.pairs : 0.0,
		bridge.cycles ? bridge.cpu_mhz * (double)bridge.pairs / (double)bridge.cycles : 0.0);
	fprintf(stderr, "  of it detector %.1f, channel blocks %.1f, branch sums "
		"%.1f, FFTs %.1f cycles a pair\n",
		bridge.pairs ? (double)(bridge.det_cycles - bridge.send_cycles) / bridge.pairs : 0.0,
		bridge.pairs ? (double)bridge.send_cycles / bridge.pairs : 0.0,
		bridge.pairs ? (double)bridge.branch_cycles / bridge.pairs : 0.0,
		bridge.pairs ? (double)bridge.fft_cycles / bridge.pairs : 0.0);
}

static int cmd_chan(struct options *opts, struct stream *session)
{
	struct zsdr_proto_gapless_cfg gapless = gapless_cfg_from(opts);
	struct zsdr_chan_cfg chan = {
		.channels = (uint16_t)opts->channels,
		.open_db_x10 = (uint16_t)lrint(opts->open_db * 10.0),
		.mask = {0xffffffffU, 0xffffffffU, 0xffffffffU},
	};
	struct zsdr_chan_cfg chan_off = {0};
	int ret = 0;

	session->chan = true;
	if (!open_block_file(opts, session)) {
		return 1;
	}
	set_mode(ZSDR_MODE_OFF);
	set_freq((uint64_t)opts->freq_hz);
	set_rx_gain(opts->gain);
	if (ctrl_out(ZSDR_REQ_SET_CHANNELIZER, 0, &chan, sizeof(chan)) < 0) {
		fprintf(stderr, "the device has no channelizer (apps/osmosdr on the P4)\n");
		ret = 1;
	} else if (ctrl_out(ZSDR_REQ_SET_GAPLESS, 0, &gapless, sizeof(gapless)) < 0 ||
		   set_mode(ZSDR_MODE_GAPLESS) < 0) {
		fprintf(stderr, "the radio has no gapless mode\n");
		ret = 1;
	} else {
		run_stream(session, true, opts->seconds, 0);
	}
	set_mode(ZSDR_MODE_OFF);
	print_bridge_stats();
	ctrl_out(ZSDR_REQ_SET_CHANNELIZER, 0, &chan_off, sizeof(chan_off));
	print_state();
	if (session->out != NULL) {
		fclose(session->out);
	}
	return ret;
}

static void print_gapless_stats(void)
{
	struct zsdr_proto_gapless_stats device;

	if (ctrl_in(ZSDR_REQ_GET_GAPLESS_STATS, &device, sizeof(device)) != sizeof(device)) {
		return;
	}
	fprintf(stderr,
		"device: %u runs, %u units, %" PRIu64 " pairs, kept %" PRIu64
		", dropped %" PRIu64 ", lost %" PRIu64 "; windows %u, loud %u, kept %u; "
		"ring errors %u (last %u, 0x%08x); late max %u, idle min %u cycles; "
		"stage %u of %u B; baseline %u, ratio %.1f, gain %u (%u steps); "
		"blocks %u, link full %u; overrun %u (%u cycles in %u)\n",
		device.runs, device.units, device.pairs, device.kept_pairs, device.dropped_pairs,
		device.abandoned_pairs, device.windows, device.loud_windows, device.kept_windows,
		device.ring_errors, device.ring_last_error, device.ring_last_detail,
		device.late_max, device.idle_cycles_min, device.stage_peak_bytes,
		device.stage_bytes, device.baseline, device.ratio_x16 / 16.0, device.gain,
		device.gain_steps, device.blocks_sent, device.link_full, device.overrun_activity,
		device.overrun_cycles, device.overrun_room);
}

static int cmd_gapless(struct options *opts, struct stream *session)
{
	struct zsdr_proto_gapless_cfg gapless = gapless_cfg_from(opts);
	int ret = 0;

	session->gapless = true;
	zsdr_seg_track_reset(&session->track);
	if (!open_block_file(opts, session)) {
		return 1;
	}
	set_mode(ZSDR_MODE_OFF);
	set_freq((uint64_t)opts->freq_hz);
	set_rx_gain(opts->gain);
	if (ctrl_out(ZSDR_REQ_SET_GAPLESS, 0, &gapless, sizeof(gapless)) < 0 ||
	    set_mode(ZSDR_MODE_GAPLESS) < 0) {
		fprintf(stderr, "the radio has no gapless mode\n");
		ret = 1;
	} else {
		run_stream(session, true, opts->seconds, 0);
	}
	set_mode(ZSDR_MODE_OFF);
	print_gapless_stats();
	print_state();
	if (session->out != NULL) {
		fclose(session->out);
	}
	return ret;
}

static int cmd_temp(void)
{
	uint8_t raw[2];
	int got = ctrl_in(ZSDR_REQ_GET_TEMP, raw, sizeof(raw));

	if (got != (int)sizeof(raw)) {
		fprintf(stderr, "temp: %d\n", got);
		return 1;
	}
	printf("temp %.1f C\n", (int16_t)(raw[0] | raw[1] << 8) / 10.0);
	return 0;
}

static int cmd_c6(const struct options *opts)
{
	uint16_t seconds = opts->seconds != 10 ? (uint16_t)opts->seconds : 30;

	if (ctrl_out(ZSDR_REQ_USB_TO_C6, seconds, NULL, 0) < 0) {
		return 1;
	}
	fprintf(stderr, "J8 goes to the C6 for %u s\n", seconds);
	return 0;
}

static int cmd_tx(struct options *opts, struct stream *session)
{
	uint32_t rate_hz = opts->rate_hz;

	session->bits = opts->bits;
	session->tone_hz = opts->tone_hz;
	session->amp = opts->amplitude;
	if (opts->infile != NULL && (session->in = fopen(opts->infile, "rb")) == NULL) {
		perror(opts->infile);
		return 1;
	}
	set_mode(ZSDR_MODE_OFF);
	set_freq((uint64_t)opts->freq_hz);
	set_u32(ZSDR_REQ_SET_SAMPLE_RATE, rate_hz);
	set_u32(ZSDR_REQ_SET_FREQ_CORR, (uint32_t)opts->ppb);
	ctrl_out(ZSDR_REQ_SET_TX_GAIN, (uint16_t)opts->tx_gain, NULL, 0);
	ctrl_out(ZSDR_REQ_SET_FORMAT, (uint16_t)opts->bits, NULL, 0);
	rate_hz = rate_in_force(rate_hz);
	session->rate = rate_hz;
	if (set_mode(ZSDR_MODE_TX) < 0) {
		fprintf(stderr, "the device refuses to transmit\n");
		return 1;
	}
	run_stream(session, false, opts->seconds, rate_hz);
	set_mode(ZSDR_MODE_OFF);
	usleep(200000);
	print_state();
	return 0;
}

static bool is_cal_command(const char *cmd)
{
	return strcmp(cmd, "cal") == 0 || strcmp(cmd, "cal-set") == 0 ||
	       strcmp(cmd, "cal-clear") == 0;
}

/* The command, on the open device. */
static int command_run(const char *cmd, struct options *opts)
{
	struct stream session = {0};

	if (strcmp(cmd, "info") == 0) {
		return cmd_info();
	}
	if (strcmp(cmd, "fw") == 0) {
		if (opts->infile != NULL) {
			return cmd_fw(opts->infile);
		}
		usage();
		return 2;
	}
	if (strcmp(cmd, "test-in") == 0 || strcmp(cmd, "test-out") == 0) {
		return cmd_test(opts, &session, cmd[5] == 'i');
	}
	if (strcmp(cmd, "rx") == 0) {
		return cmd_rx(opts, &session);
	}
	if (strcmp(cmd, "trig") == 0) {
		return cmd_trig(opts, &session);
	}
	if (strcmp(cmd, "chan") == 0) {
		return cmd_chan(opts, &session);
	}
	if (strcmp(cmd, "gapless") == 0) {
		return cmd_gapless(opts, &session);
	}
	if (is_cal_command(cmd)) {
		return cmd_cal(cmd, opts->ppb);
	}
	if (strcmp(cmd, "temp") == 0) {
		return cmd_temp();
	}
	if (strcmp(cmd, "c6") == 0) {
		return cmd_c6(opts);
	}
	if (strcmp(cmd, "tx") == 0) {
		return cmd_tx(opts, &session);
	}
	usage();
	return 2;
}

int main(int argc, char **argv)
{
	struct options opts;
	int option;
	int ret;

	options_defaults(&opts);
	while ((option = getopt(argc, argv, "s:t:f:r:g:b:B:p:no:x:d:G:i:T:a:R:P:L:C:O:h")) != -1) {
		if (!option_apply(&opts, option, optarg)) {
			usage();
			return 2;
		}
	}
	if (optind >= argc) {
		usage();
		return 2;
	}
	signal(SIGINT, on_sigint);
	if (libusb_init(NULL) != 0 || open_device(opts.serial) != 0) {
		fprintf(stderr, "no device %04x:%04x%s%s\n", VID, PID, opts.serial ? " serial " : "",
			opts.serial ? opts.serial : "");
		return 1;
	}
	ret = command_run(argv[optind], &opts);
	libusb_release_interface(dev, 0);
	libusb_close(dev);
	libusb_exit(NULL);
	return ret;
}
