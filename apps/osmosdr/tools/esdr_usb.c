/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tool for the osmosdr app: device info, USB throughput tests and a
 * receive stream to a file. libusb with asynchronous bulk transfers, the
 * way libhackrf streams.
 *
 *   cc -O2 -Wall -I../../../include -I../src -I<libusb include> esdr_usb.c -lusb-1.0 -lm \
 *      -o esdr_usb
 *
 *   esdr_usb [-s serial] info
 *   esdr_usb [-s serial] test-in  [-t seconds]
 *   esdr_usb [-s serial] test-out [-t seconds]
 *   esdr_usb [-s serial] rx [-f Hz] [-r rate] [-g gain|auto] [-d dB] [-b 4|8|16] [-B bw Hz]
 *                          [-p ppb] [-n] [-t seconds] [-o file]
 *
 *   esdr_usb [-s serial] tx [-f Hz] [-r rate] [-G step] [-b 8|16] [-p ppb] [-t seconds]
 *                          (-i file | -T tone Hz [-a amplitude 0..1])
 *
 *   esdr_usb [-s serial] trig [-f Hz] [-g gain|auto] [-R ratio] [-P samples] [-t seconds]
 *                            [-o file]
 *
 *   esdr_usb [-s serial] gapless [-f Hz] [-g gain|auto] [-R ratio | -L level] [-t seconds]
 *                               [-o file]
 *
 *   esdr_usb [-s serial] chan [-f Hz] [-g gain|auto] [-C channels] [-O open dB] [-R ratio | -L level]
 *                            [-t seconds] [-o file]
 *
 *   esdr_usb [-s serial] c6 [-t seconds]
 *
 *   esdr_usb [-s serial] fw -i image
 *
 * rx writes interleaved I/Q (cs8 or cs16, little endian; 4-bit items as cs8) with the samples a
 * gap lost replaced by zeros, so the file keeps the real time axis.
 *
 * trig (a radio with ESDR_MODE_TRIGGER: the WHY2025 badge's C6, through apps/osmosdr on the P4)
 * takes triggered snapshots, bursts past ratio times the quiet power with P samples after
 * the trigger: each ESDR_TRIG_SAMPLES of cs8 at 80 MS/s, written one after another, and a
 * line per snapshot in file.txt with its number and the samples before its trigger.
 *
 * gapless (a radio with ESDR_MODE_GAPLESS: the WHY2025 badge's C6, osmosdr (serial variant)) receives
 * the whole 80 MS/s pruned to the windows past ratio times the quiet power (the threshold's
 * floor: the device raises it to fit the link) and writes the ESDR_BLK_SEG blocks as they
 * come, ESDR_BLOCK_BYTES each (esdr_seg.h parses them; tools/gapless.py
 * analyses a file of them).
 *
 * chan (apps/osmosdr on the P4 over a gapless C6) runs the bridge's channelizer on the gapless
 * stream: C channels over the 80 MHz (16, 32, 40, 64 or 80; 40 is the BLE grid), a channel
 * opening O dB over its floor; writes the ESDR_BLK_CHAN blocks as they come and counts the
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

#include <esp_sdr/esp_sdr_dsp.h>

#include <esp_sdr/esdr_proto.h>
#include <esp_sdr/esdr_seg.h>

#define VID 0x2fe3
#define PID 0x0005

/* 2 MiB queued: 50 ms of a host's stall at 40 MB/s, on top of what the device holds. */
#define XFERS      32
#define XFER_BYTES (16 * ESDR_BLOCK_BYTES)
#define CTRL_MS    1000

static libusb_device_handle *dev;
static uint8_t ep_in, ep_out;
static volatile sig_atomic_t stop;
/* rx: retune by this much once, half way through (restart test). */
static double retune_step;
static uint64_t retune_base;

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void on_sigint(int sig)
{
	(void)sig;
	stop = 1;
}

static int open_device(const char *serial)
{
	libusb_device **list;
	ssize_t n = libusb_get_device_list(NULL, &list);
	int ret = -ENODEV;

	for (ssize_t i = 0; i < n && dev == NULL; i++) {
		struct libusb_device_descriptor dd;
		struct libusb_config_descriptor *cfg;
		libusb_device_handle *h;
		char sn[64] = "";

		if (libusb_get_device_descriptor(list[i], &dd) != 0 || dd.idVendor != VID ||
		    dd.idProduct != PID || libusb_open(list[i], &h) != 0) {
			continue;
		}
		if (dd.iSerialNumber != 0) {
			libusb_get_string_descriptor_ascii(h, dd.iSerialNumber, (uint8_t *)sn,
							   sizeof(sn));
		}
		if (serial != NULL && strcmp(serial, sn) != 0) {
			libusb_close(h);
			continue;
		}
		if (libusb_get_active_config_descriptor(list[i], &cfg) != 0) {
			libusb_close(h);
			continue;
		}
		/* The vendor interface with a bulk endpoint each way. */
		for (int k = 0; k < cfg->bNumInterfaces && dev == NULL; k++) {
			const struct libusb_interface_descriptor *id = &cfg->interface[k].altsetting[0];

			if (id->bInterfaceClass != LIBUSB_CLASS_VENDOR_SPEC || id->bNumEndpoints != 2) {
				continue;
			}
			for (int e = 0; e < 2; e++) {
				uint8_t a = id->endpoint[e].bEndpointAddress;

				if (a & LIBUSB_ENDPOINT_IN) {
					ep_in = a;
				} else {
					ep_out = a;
				}
			}
			if (libusb_claim_interface(h, id->bInterfaceNumber) == 0) {
				dev = h;
				fprintf(stderr, "device %s, interface %d, in 0x%02x, out 0x%02x\n", sn,
					id->bInterfaceNumber, ep_in, ep_out);
				ret = 0;
			}
		}
		libusb_free_config_descriptor(cfg);
		if (dev == NULL) {
			libusb_close(h);
		}
	}
	libusb_free_device_list(list, 1);
	return ret;
}

static int ctrl_out(uint8_t req, uint16_t value, const void *data, uint16_t len)
{
	int r = libusb_control_transfer(dev,
					LIBUSB_ENDPOINT_OUT | LIBUSB_REQUEST_TYPE_VENDOR |
						LIBUSB_RECIPIENT_DEVICE,
					req, value, 0, (unsigned char *)data, len, CTRL_MS);

	if (r < 0) {
		fprintf(stderr, "request 0x%02x: %s\n", req, libusb_error_name(r));
		return r;
	}
	return 0;
}

static int ctrl_in(uint8_t req, void *data, uint16_t len)
{
	int r = libusb_control_transfer(dev,
					LIBUSB_ENDPOINT_IN | LIBUSB_REQUEST_TYPE_VENDOR |
						LIBUSB_RECIPIENT_DEVICE,
					req, 0, 0, data, len, CTRL_MS);

	if (r < 0) {
		fprintf(stderr, "request 0x%02x: %s\n", req, libusb_error_name(r));
	}
	return r;
}

static int set_u32(uint8_t req, uint32_t v)
{
	uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};

	return ctrl_out(req, 0, b, 4);
}

int set_freq(uint64_t hz);
int set_freq(uint64_t hz)
{
	uint8_t b[8];

	for (int i = 0; i < 8; i++) {
		b[i] = (uint8_t)(hz >> (8 * i));
	}
	return ctrl_out(ESDR_REQ_SET_FREQ, 0, b, 8);
}

static void print_state(void)
{
	struct esdr_state st = {0};
	struct esdr_stats s;

	if (ctrl_in(ESDR_REQ_GET_STATE, &st, sizeof(st)) >= (int)ESDR_STATE_MIN_SIZE) {
		printf("state: mode %u, %u bit, %u S/s, centre %" PRIu64 " Hz (actual %" PRIu64
		       "), gain %u, digital %u dB, bw %u Hz, corr %d ppb, LO %u MHz %+d kHz, opt 0x%x\n",
		       st.mode, st.bits, st.sample_rate_hz, st.freq_hz, st.center_hz, st.rx_gain,
		       st.digital_gain_db, st.bandwidth_hz, st.freq_corr_ppb, st.lo_mhz,
		       st.lo_offset_khz, st.options);
		if ((st.status & ESDR_STATUS_LO_UNLOCKED) != 0U) {
			printf("LO: outside the PLL's lock window, or refused\n");
		} else if ((st.status & ESDR_STATUS_LO_CHECKED) != 0U) {
			printf("LO: in the PLL's lock window\n");
		}
	}
	if (ctrl_in(ESDR_REQ_GET_STATS, &s, sizeof(s)) == sizeof(s)) {
		printf("stats: rx %" PRIu64 " samples, %u blocks, overflow %" PRIu64
		       " samples (%u times), ring lost %" PRIu64 " pairs, restart gaps %" PRIu64 "\n",
		       s.rx_samples, s.rx_blocks, s.rx_overflow_samples, s.rx_overflows,
		       s.rx_ring_lost_pairs, s.rx_restart_samples);
		printf("ring: %u runs, %u errors (last %u, 0x%08x), %u abandoned, late max %u, "
		       "%.2f cycles/pair, gain re-forced %u\n",
		       s.ring_runs, s.ring_errors, s.ring_last_status, s.ring_last_detail,
		       s.ring_abandoned, s.ring_late_max, s.ring_cycles_x100 / 100.0,
		       s.ring_gain_refreshed);
		printf("usb: %" PRIu64 " bytes in, %" PRIu64 " bytes out\n", s.usb_in_bytes,
		       s.usb_out_bytes);
		printf("tx: %u sessions, %" PRIu64 " played, %" PRIu64 " dropped, %u underruns, "
		       "%u DAC restarts, backlog max %u\n",
		       s.tx_sessions, s.tx_samples, s.tx_dropped, s.tx_underruns, s.tx_restarts,
		       s.tx_queued_max);
	}
}

/* CRC-32/IEEE, as zlib's crc32(). */
static uint32_t crc32_ieee(uint32_t crc, const uint8_t *p, size_t n)
{
	crc = ~crc;
	while (n-- > 0) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++) {
			crc = (crc >> 1) ^ (0xedb88320U & -(crc & 1U));
		}
	}
	return ~crc;
}

static int cmd_fw(const char *path)
{
	uint8_t chunk[4 + ESDR_FW_CHUNK];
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

	ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
	if (set_u32(ESDR_REQ_FW_BEGIN, (uint32_t)size) < 0) {
		free(img);
		return 1;
	}
	for (long off = 0; off < size; off += ESDR_FW_CHUNK) {
		uint16_t n = (uint16_t)(size - off < ESDR_FW_CHUNK ? size - off : ESDR_FW_CHUNK);

		for (int i = 0; i < 4; i++) {
			chunk[i] = (uint8_t)((uint32_t)off >> (8 * i));
		}
		memcpy(&chunk[4], &img[off], n);
		if (ctrl_out(ESDR_REQ_FW_WRITE, 0, chunk, (uint16_t)(4 + n)) < 0) {
			free(img);
			return 1;
		}
		if ((off / ESDR_FW_CHUNK) % 128 == 0) {
			fprintf(stderr, "\r%ld/%ld", off + n, size);
		}
	}
	free(img);
	fprintf(stderr, "\r%ld/%ld\n", size, size);
	if (set_u32(ESDR_REQ_FW_END, crc) < 0) {
		return 1;
	}
	printf("installed, the radio restarts\n");
	return 0;
}

static int cmd_info(void)
{
	struct esdr_info in;

	if (ctrl_in(ESDR_REQ_GET_INFO, &in, sizeof(in)) != sizeof(in) || in.magic != ESDR_INFO_MAGIC) {
		fprintf(stderr, "bad info\n");
		return 1;
	}
	printf("%.32s, protocol %u, %" PRIu64 "..%" PRIu64 " Hz, rx %u S/s / 2^0..%u, "
	       "rx gain 0..%u, tx gain 0..%u, block %u bytes\n",
	       in.firmware, in.proto_version, in.freq_min_hz, in.freq_max_hz, in.rx_rate_max_hz,
	       in.rx_rate_count - 1, in.rx_gain_max, in.tx_gain_max, in.block_bytes);
	if ((in.caps & ESDR_CAP_RATE_LIST) != 0U) {
		uint32_t rates[ESDR_RATES_MAX];
		int got = ctrl_in(ESDR_REQ_GET_RATES, rates, sizeof(rates));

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
	uint8_t carry[ESDR_BLOCK_BYTES];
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
	int8_t snap[2 * ESDR_TRIG_SAMPLES];
	/* chan: blocks, samples and bursts (opens) per channel. */
	bool chan;
	uint64_t chan_blocks[96], chan_samples[96], chan_opens[96], chan_transient;
	/* gapless: segments, their pairs, gaps between them, and what their flags say. */
	bool gapless;
	uint64_t segs, seg_pairs, seg_gaps, restarts, dropped, backwards, shifts[3];
	uint64_t first_index, last_index;
	struct esdr_seg_track track;
};

/* Fill a transmit buffer from the source. */
static void tx_fill(struct stream *s, uint8_t *buf, int len)
{
	int item = s->bits == 16 ? 4 : 2;

	if (s->in != NULL) {
		int got = 0;

		while (got < len) {
			size_t r = fread(buf + got, 1, (size_t)(len - got), s->in);

			if (r == 0) {
				rewind(s->in);
				if (fread(buf + got, 1, 1, s->in) == 0) {
					memset(buf + got, 0, (size_t)(len - got));
					return;
				}
				got++;
				continue;
			}
			got += (int)r;
		}
		return;
	}
	for (int k = 0; k + item <= len; k += item) {
		double fi = s->amp * cos(s->phase), fq = s->amp * sin(s->phase);

		s->phase += ESP_SDR_TAU * s->tone_hz / s->rate;
		if (s->phase > ESP_SDR_TAU / 2.0) {
			s->phase -= ESP_SDR_TAU;
		} else if (s->phase < -ESP_SDR_TAU / 2.0) {
			s->phase += ESP_SDR_TAU;
		}
		if (item == 4) {
			int16_t vi = (int16_t)lrint(fi * 32767.0), vq = (int16_t)lrint(fq * 32767.0);

			buf[k] = (uint8_t)vi;
			buf[k + 1] = (uint8_t)(vi >> 8);
			buf[k + 2] = (uint8_t)vq;
			buf[k + 3] = (uint8_t)(vq >> 8);
		} else {
			buf[k] = (uint8_t)(int8_t)lrint(fi * 127.0);
			buf[k + 1] = (uint8_t)(int8_t)lrint(fq * 127.0);
		}
	}
}

/* A triggered snapshot's block (ESDR_BLK_TRIGGER): assembled, then written whole. */
static void trig_block(struct stream *s, const struct esdr_block_hdr *h, const uint8_t *p)
{
	int64_t index = (int64_t)h->index;

	if ((h->flags & ESDR_BLK_GAP) != 0U) {
		if (s->snap_got != 0U) {
			s->broken++;
		}
		s->snap_got = 0;
		s->snap_first = index;
	}
	if (index != s->snap_first + (int64_t)s->snap_got ||
	    s->snap_got + h->samples > ESDR_TRIG_SAMPLES) {
		if (s->snap_got != 0U) {
			s->broken++;
		}
		s->snap_got = 0;
		s->snap_first = INT64_MIN / 2;
		return;
	}
	memcpy(&s->snap[2U * s->snap_got], p, 2U * h->samples);
	s->snap_got += h->samples;
	s->samples += h->samples;
	if (s->snap_got < ESDR_TRIG_SAMPLES) {
		return;
	}
	s->snap_got = 0;
	if (s->out != NULL) {
		fwrite(s->snap, 2, ESDR_TRIG_SAMPLES, s->out);
	}
	if (s->idx != NULL) {
		fprintf(s->idx, "%" PRIu64 " %" PRId64 "\n", s->snaps, -s->snap_first);
	}
	if (s->snaps < 3) {
		fprintf(stderr, "snapshot %" PRIu64 ": trigger %" PRId64 " samples in\n", s->snaps,
			-s->snap_first);
	}
	s->snaps++;
}

static int seg_cb(const struct esdr_seg *seg, void *user)
{
	struct stream *s = user;
	uint64_t gap = esdr_seg_track_gap(&s->track, seg);

	if (s->segs == 0) {
		s->first_index = seg->index;
	}
	s->segs++;
	s->seg_pairs += seg->pairs;
	s->last_index = seg->index + seg->pairs;
	s->shifts[seg->shift < 3 ? seg->shift : 2]++;
	if ((seg->flags & ESDR_SEG_RESTART) != 0U) {
		s->restarts++;
	}
	if ((seg->flags & ESDR_SEG_DROPPED) != 0U) {
		s->dropped++;
	}
	if (gap == ESDR_SEG_GAP_BACK) {
		s->backwards++;
	} else if (gap != 0U && gap != ESDR_SEG_GAP_START) {
		s->seg_gaps++;
	}
	return 0;
}

/* A gapless block (ESDR_BLK_SEG): written as it is, its segments counted. */
static void seg_block(struct stream *s, const uint8_t *b)
{
	if (esdr_seg_parse(b, ESDR_BLOCK_BYTES, seg_cb, s) < 0) {
		s->bad++;
		return;
	}
	if (s->out != NULL) {
		fwrite(b, 1, ESDR_BLOCK_BYTES, s->out);
	}
}

/* A channel block (ESDR_BLK_CHAN): written as it is, its runs counted per channel. */
static void chan_block(struct stream *s, const struct esdr_block_hdr *h, const uint8_t *b)
{
	size_t pos = sizeof(*h);

	(void)h;
	while (pos + sizeof(struct esdr_chan_hdr) <= ESDR_BLOCK_BYTES) {
		struct esdr_chan_hdr c;

		memcpy(&c, b + pos, sizeof(c));
		if (c.samples == 0U) {
			break;
		}
		pos += sizeof(c) + 4U * c.samples;
		if (c.channel >= 96U || pos > ESDR_BLOCK_BYTES) {
			s->bad++;
			return;
		}
		s->chan_blocks[c.channel]++;
		s->chan_samples[c.channel] += c.samples;
		s->samples += c.samples;
		if ((c.flags & ESDR_CHAN_OPEN) != 0U) {
			s->chan_opens[c.channel]++;
		}
		if ((c.flags & ESDR_CHAN_TRANSIENT) != 0U) {
			s->chan_transient++;
		}
	}
	if (s->out != NULL) {
		fwrite(b, 1, ESDR_BLOCK_BYTES, s->out);
	}
}

static void parse_block(struct stream *s, const uint8_t *b)
{
	struct esdr_block_hdr h;
	size_t item;

	memcpy(&h, b, sizeof(h));
	item = (h.flags & ESDR_BLK_16BIT) != 0U ? 4 : 2;
	s->blocks++;
	if ((h.flags & ESDR_BLK_TRIGGER) != 0U) {
		trig_block(s, &h, b + sizeof(h));
		return;
	}
	if ((h.flags & ESDR_BLK_SEG) != 0U) {
		seg_block(s, b);
		return;
	}
	if ((h.flags & ESDR_BLK_CHAN) != 0U) {
		chan_block(s, &h, b);
		return;
	}
	if (s->test) {
		if (s->have_index && h.index != s->next_index) {
			s->gaps++;
		}
		s->next_index = h.index + 1;
		s->have_index = true;
		return;
	}
	if (h.flags & ESDR_BLK_OVERFLOW) {
		s->overflows++;
	}
	if (s->have_index && h.index != s->next_index) {
		uint64_t missing = h.index - s->next_index;

		s->gaps++;
		if (h.index > s->next_index && missing < 100000000ULL) {
			s->gap_samples += missing;
			if (s->out != NULL) {
				static const uint8_t zeros[4096];

				for (uint64_t z = missing * item; z > 0;) {
					size_t k = z > sizeof(zeros) ? sizeof(zeros) : (size_t)z;

					fwrite(zeros, 1, k, s->out);
					z -= k;
				}
			}
		}
	}
	s->next_index = h.index + h.samples;
	s->have_index = true;
	s->samples += h.samples;
	if (s->out != NULL && (h.flags & ESDR_BLK_4BIT) != 0U) {
		/* 4-bit items to cs8: each nibble sign extended, times 16. */
		int8_t o[2 * ESDR_BLOCK_PAYLOAD];

		for (unsigned int k = 0; k < h.samples; k++) {
			uint8_t v = b[sizeof(h) + k];

			o[2 * k] = (int8_t)(v << 4);
			o[2 * k + 1] = (int8_t)(v & 0xf0);
		}
		fwrite(o, 2, h.samples, s->out);
	} else if (s->out != NULL) {
		fwrite(b + sizeof(h), item, h.samples, s->out);
	}
}

/* A plausible block header: any kind but a burst's (this tool never asks for bursts). */
static bool header_ok(const uint8_t *b)
{
	return esdr_block_hdr_ok(b, ESDR_BLK_KNOWN & ~ESDR_BLK_BURST);
}

/* Bulk data in any chunking: whole blocks out, the device's 64-byte packets as the search grid. */
static void parse_bytes(struct stream *s, const uint8_t *p, size_t n)
{
	while (n > 0) {
		if (!s->synced) {
			if (n < 64) {
				return;
			}
			if (n >= sizeof(struct esdr_block_hdr) && header_ok(p)) {
				s->synced = true;
				s->carry_len = 0;
				continue;
			}
			s->resyncs++;
			p += 64;
			n -= 64;
			continue;
		}
		if (s->carry_len > 0 || n < ESDR_BLOCK_BYTES) {
			size_t k = ESDR_BLOCK_BYTES - s->carry_len;

			k = k < n ? k : n;
			memcpy(s->carry + s->carry_len, p, k);
			s->carry_len += k;
			p += k;
			n -= k;
			if (s->carry_len < ESDR_BLOCK_BYTES) {
				return;
			}
			s->carry_len = 0;
			if (!header_ok(s->carry)) {
				s->bad++;
				s->synced = false;
				continue;
			}
			parse_block(s, s->carry);
			continue;
		}
		if (!header_ok(p)) {
			s->bad++;
			s->synced = false;
			continue;
		}
		parse_block(s, p);
		p += ESDR_BLOCK_BYTES;
		n -= ESDR_BLOCK_BYTES;
	}
}

static void LIBUSB_CALL in_cb(struct libusb_transfer *t)
{
	struct stream *s = t->user_data;

	/* A cancelled transfer may still hold data: never drop what arrived. */
	if (t->status == LIBUSB_TRANSFER_COMPLETED || t->status == LIBUSB_TRANSFER_CANCELLED ||
	    t->status == LIBUSB_TRANSFER_TIMED_OUT) {
		s->bytes += (uint64_t)t->actual_length;
		parse_bytes(s, t->buffer, (size_t)t->actual_length);
	}
	if (t->status != LIBUSB_TRANSFER_COMPLETED && t->status != LIBUSB_TRANSFER_CANCELLED &&
	    t->status != LIBUSB_TRANSFER_TIMED_OUT) {
		fprintf(stderr, "in transfer: status %d\n", t->status);
		stop = 1;
	}
	if (!stop && libusb_submit_transfer(t) == 0) {
		return;
	}
	s->pending--;
}

static void LIBUSB_CALL out_cb(struct libusb_transfer *t)
{
	struct stream *s = t->user_data;

	if (t->status == LIBUSB_TRANSFER_COMPLETED) {
		s->bytes += (uint64_t)t->actual_length;
	} else if (t->status != LIBUSB_TRANSFER_CANCELLED) {
		fprintf(stderr, "out transfer: status %d\n", t->status);
		stop = 1;
	}
	if (!s->test) {
		tx_fill(s, t->buffer, t->length);
	}
	if (!stop && libusb_submit_transfer(t) == 0) {
		return;
	}
	s->pending--;
}

static int run_stream(struct stream *s, bool in, double seconds, double rate)
{
	struct libusb_transfer *x[XFERS];
	double t0, last, tl;
	uint64_t last_bytes = 0, last_samples = 0;

	for (int k = 0; k < XFERS; k++) {
		uint8_t *buf = calloc(1, XFER_BYTES);

		x[k] = libusb_alloc_transfer(0);
		/*
		 * No timeout: queued transfers move one after another, so one counted
		 * from submission expires on the later ones at low rates. The clock
		 * below ends the stream and cancels them.
		 */
		libusb_fill_bulk_transfer(x[k], dev, in ? ep_in : ep_out, buf, XFER_BYTES,
					  in ? in_cb : out_cb, s, 0);
		if (!in && !s->test) {
			tx_fill(s, buf, XFER_BYTES);
		}
		if (libusb_submit_transfer(x[k]) == 0) {
			s->pending++;
		}
	}
	t0 = last = now();
	while (!stop && now() - t0 < seconds) {
		struct timeval tv = {0, 100000};

		libusb_handle_events_timeout(NULL, &tv);
		tl = now();
		if (retune_step != 0 && tl - t0 >= seconds / 2) {
			int set_freq(uint64_t hz);

			set_freq(retune_base + (uint64_t)retune_step);
			fprintf(stderr, "retuned by %.0f Hz\n", retune_step);
			retune_step = 0;
		}
		if (tl - last >= 1.0) {
			fprintf(stderr, "%6.1f s: %7.1f kB/s", tl - t0,
				(double)(s->bytes - last_bytes) / (tl - last) / 1e3);
			if (s->trig) {
				fprintf(stderr, ", %" PRIu64 " snapshots, %" PRIu64 " broken", s->snaps,
					s->broken);
			} else if (s->chan) {
				uint64_t opens = 0;

				for (int k = 0; k < 96; k++) {
					opens += s->chan_opens[k];
				}
				fprintf(stderr, ", %" PRIu64 " channel samples, %" PRIu64 " bursts",
					s->samples, opens);
			} else if (s->gapless) {
				fprintf(stderr, ", %" PRIu64 " segments, %.2f M pairs kept, %" PRIu64
					" dropped flags, %" PRIu64 " restarts", s->segs,
					(double)s->seg_pairs / 1e6, s->dropped, s->restarts);
			} else if (in && !s->test) {
				double r = (double)(s->samples - last_samples) / (tl - last);

				fprintf(stderr, ", %8.0f S/s (%.1f %%), gaps %" PRIu64 ", overflows %" PRIu64,
					r, rate > 0 ? 100.0 * r / rate : 0.0, s->gaps, s->overflows);
			} else if (in) {
				fprintf(stderr, ", %" PRIu64 " blocks, %" PRIu64 " gaps", s->blocks, s->gaps);
			} else if (!s->test) {
				double r = (double)(s->bytes - last_bytes) / (tl - last) /
					   (s->bits == 16 ? 4 : 2);

				fprintf(stderr, ", %8.0f S/s (%.1f %%)", r, 100.0 * r / rate);
			}
			fprintf(stderr, "\n");
			last = tl;
			last_bytes = s->bytes;
			last_samples = s->samples;
		}
	}
	stop = 1;
	if (in) {
		/*
		 * The device off first, while the transfers still queued take what it sends until
		 * then: cancelled first, they left it streaming into nothing, its last batches
		 * counted as overflows.
		 */
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
	}
	for (int k = 0; k < XFERS; k++) {
		libusb_cancel_transfer(x[k]);
	}
	while (s->pending > 0) {
		struct timeval tv = {0, 100000};

		libusb_handle_events_timeout(NULL, &tv);
	}
	tl = now() - t0;
	fprintf(stderr, "total %.1f s: %.1f kB/s", tl, (double)s->bytes / tl / 1e3);
	if (s->trig) {
		fprintf(stderr, ", %" PRIu64 " snapshots (%.1f/s), %" PRIu64 " broken, %" PRIu64
			" bad blocks", s->snaps, (double)s->snaps / tl, s->broken, s->bad);
	} else if (s->chan) {
		fprintf(stderr, ", %" PRIu64 " channel samples, %" PRIu64 " transient runs, %" PRIu64
			" bad blocks\n  channel: runs samples bursts", s->samples, s->chan_transient,
			s->bad);
		for (int k = 0; k < 96; k++) {
			if (s->chan_blocks[k] != 0U) {
				fprintf(stderr, "\n  %3d: %" PRIu64 " %" PRIu64 " %" PRIu64, k,
					s->chan_blocks[k], s->chan_samples[k], s->chan_opens[k]);
			}
		}
	} else if (s->gapless) {
		double span = (double)(s->last_index - s->first_index) / ESDR_GAPLESS_RATE_HZ;

		fprintf(stderr, ", %" PRIu64 " segments, %" PRIu64 " pairs (%.0f pairs/s, %.2f %% of "
			"%.3f s at 80 MS/s), %" PRIu64 " gaps between segments, %" PRIu64
			" backwards, %" PRIu64 " restarts, %" PRIu64 " dropped flags, shifts %" PRIu64
			"/%" PRIu64 "/%" PRIu64 ", %" PRIu64 " bad blocks",
			s->segs, s->seg_pairs, (double)s->seg_pairs / tl,
			span > 0 ? 100.0 * (double)s->seg_pairs / (span * ESDR_GAPLESS_RATE_HZ) : 0.0,
			span, s->seg_gaps, s->backwards, s->restarts, s->dropped, s->shifts[0],
			s->shifts[1], s->shifts[2], s->bad);
	} else if (in && !s->test) {
		fprintf(stderr, ", %" PRIu64 " samples (%.0f S/s, %.2f %% of %.0f), %" PRIu64
			" gaps (%" PRIu64 " samples), %" PRIu64 " overflow flags, %" PRIu64
			" bad blocks, %" PRIu64 " resync steps",
			s->samples, (double)s->samples / tl, 100.0 * (double)s->samples / tl / rate,
			rate, s->gaps, s->gap_samples, s->overflows, s->bad, s->resyncs);
	} else if (in) {
		fprintf(stderr, ", %" PRIu64 " blocks, %" PRIu64 " sequence gaps, %" PRIu64
			" bad, %" PRIu64 " resync steps", s->blocks, s->gaps, s->bad, s->resyncs);
	}
	fprintf(stderr, "\n");
	for (int k = 0; k < XFERS; k++) {
		free(x[k]->buffer);
		libusb_free_transfer(x[k]);
	}
	return 0;
}

/* A temperature in 0.1 degC as text, "?" when unknown. */
static const char *temp_str(char *buf, size_t len, int dc)
{
	if (dc == ESDR_TEMP_UNKNOWN) {
		return "?";
	}
	snprintf(buf, len, "%d.%d", dc / 10, abs(dc % 10));
	return buf;
}

/* cal: the crystal calibration in force; cal-set -p ppb: a constant; cal-clear: none. */
static int cmd_cal(const char *cmd, int ppb)
{
	struct esdr_cal c;
	char t[16];
	int n = 0;

	if (strcmp(cmd, "cal-set") == 0) {
		uint8_t b[4] = {(uint8_t)ppb, (uint8_t)(ppb >> 8), (uint8_t)(ppb >> 16),
				(uint8_t)(ppb >> 24)};

		n = ctrl_out(ESDR_REQ_SET_CAL, ESDR_CAL_SET, b, sizeof(b));
	} else if (strcmp(cmd, "cal-clear") == 0) {
		n = ctrl_out(ESDR_REQ_SET_CAL, ESDR_CAL_CLEAR, NULL, 0);
	}
	if (n < 0) {
		fprintf(stderr, "%s: %d\n", cmd, n);
		return 1;
	}
	n = ctrl_in(ESDR_REQ_GET_CAL, &c, sizeof(c));
	if (n != (int)sizeof(c)) {
		fprintf(stderr, "cal: %d\n", n);
		return 1;
	}
	printf("correction %d ppb, LO %+d Hz off the frequency asked, die %s C\n", c.corr_ppb,
	       c.lo_residual_hz, temp_str(t, sizeof(t), c.temp_dc));
	printf("calibration %d ppb: cell %d at %u kHz, %u estimates, spread %d ppb, %s C; "
	       "stored %d, last store %d\n",
	       c.rec.ppb, c.rec.cell_id, c.rec.carrier_khz, c.rec.estimates, c.rec.spread_ppb,
	       temp_str(t, sizeof(t), c.rec.temp_dc), c.stored, c.last_store);
	for (unsigned int i = 0; i < c.rec.points && i < ESDR_CAL_POINTS; i++) {
		printf("  point %s C: %d ppb\n", temp_str(t, sizeof(t), c.rec.point[i].temp_dc),
		       c.rec.point[i].ppb);
	}
	return 0;
}

static void usage(void)
{
	fprintf(stderr, "usage: esdr_usb [-s serial] info | test-in | test-out | rx | tx | trig |"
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

int main(int argc, char **argv)
{
	const char *serial = NULL, *outfile = NULL, *cmd;
	double seconds = 10, freq = 2450e6;
	uint32_t rate = 250000, bw = 0;
	bool bw_given = false;
	int gain = -1, bits = 8, ppb = 0, dgain = -1, txgain = 4, opt;
	const char *infile = NULL;
	double tone = 0, amp = 0.5, ratio = 8;
	uint32_t level = 0, channels = 40;
	double open_db = 6;
	uint32_t post = ESDR_TRIG_SAMPLES / 2;
	bool offset = true;
	struct stream s = {0};
	int ret = 0;

	while ((opt = getopt(argc, argv, "s:t:f:r:g:b:B:p:no:x:d:G:i:T:a:R:P:L:C:O:h")) != -1) {
		switch (opt) {
		case 's':
			serial = optarg;
			break;
		case 't':
			seconds = atof(optarg);
			break;
		case 'f':
			freq = atof(optarg);
			break;
		case 'r':
			rate = (uint32_t)atof(optarg);
			break;
		case 'g':
			gain = strcmp(optarg, "auto") == 0 ? -1 : atoi(optarg);
			break;
		case 'b':
			bits = atoi(optarg);
			break;
		case 'B':
			bw = (uint32_t)atof(optarg);
			bw_given = true;
			break;
		case 'p':
			ppb = atoi(optarg);
			break;
		case 'n':
			offset = false;
			break;
		case 'o':
			outfile = optarg;
			break;
		case 'x':
			retune_step = atof(optarg);
			break;
		case 'd':
			dgain = atoi(optarg);
			break;
		case 'G':
			txgain = atoi(optarg);
			break;
		case 'i':
			infile = optarg;
			break;
		case 'T':
			tone = atof(optarg);
			break;
		case 'a':
			amp = atof(optarg);
			break;
		case 'R':
			ratio = atof(optarg);
			break;
		case 'P':
			post = (uint32_t)atof(optarg);
			break;
		case 'L':
			level = (uint32_t)atof(optarg);
			break;
		case 'C':
			channels = (uint32_t)atoi(optarg);
			break;
		case 'O':
			open_db = atof(optarg);
			break;
		default:
			usage();
			return 2;
		}
	}
	if (optind >= argc) {
		usage();
		return 2;
	}
	cmd = argv[optind];
	signal(SIGINT, on_sigint);
	if (libusb_init(NULL) != 0 || open_device(serial) != 0) {
		fprintf(stderr, "no device %04x:%04x%s%s\n", VID, PID, serial ? " serial " : "",
			serial ? serial : "");
		return 1;
	}

	if (strcmp(cmd, "info") == 0) {
		ret = cmd_info();
	} else if (strcmp(cmd, "fw") == 0) {
		if (infile == NULL) {
			usage();
			ret = 2;
		} else {
			ret = cmd_fw(infile);
		}
	} else if (strcmp(cmd, "test-in") == 0 || strcmp(cmd, "test-out") == 0) {
		bool in = cmd[5] == 'i';

		s.test = true;
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		ctrl_out(ESDR_REQ_SET_MODE, in ? ESDR_MODE_TEST_IN : ESDR_MODE_TEST_OUT, NULL, 0);
		run_stream(&s, in, seconds, 0);
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		print_state();
	} else if (strcmp(cmd, "rx") == 0) {
		struct esdr_state st = {0};

		s.bits = bits;
		if (outfile != NULL) {
			s.out = strcmp(outfile, "-") == 0 ? stdout : fopen(outfile, "wb");
			if (s.out == NULL) {
				perror(outfile);
				return 1;
			}
		}
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		set_freq((uint64_t)freq);
		retune_base = (uint64_t)freq;
		set_u32(ESDR_REQ_SET_SAMPLE_RATE, rate);
		/* Without -B the device keeps its filter: 0 would ask for the widest there is. */
		if (bw_given) {
			set_u32(ESDR_REQ_SET_BANDWIDTH, bw);
		}
		set_u32(ESDR_REQ_SET_FREQ_CORR, (uint32_t)ppb);
		ctrl_out(ESDR_REQ_SET_RX_GAIN, gain < 0 ? ESDR_GAIN_AUTO : (uint16_t)gain, NULL, 0);
		if (ctrl_out(ESDR_REQ_SET_FORMAT, (uint16_t)bits, NULL, 0) < 0) {
			fprintf(stderr, "this device does not stream %d-bit items\n", bits);
			return 1;
		}
		ctrl_out(ESDR_REQ_SET_DIGITAL_GAIN, dgain < 0 ? ESDR_DGAIN_DEFAULT : (uint16_t)dgain,
			 NULL, 0);
		ctrl_out(ESDR_REQ_SET_OPTIONS, offset ? ESDR_OPT_OFFSET_TUNING : 0, NULL, 0);
		if (ctrl_in(ESDR_REQ_GET_STATE, &st, sizeof(st)) >= (int)ESDR_STATE_MIN_SIZE) {
			rate = st.sample_rate_hz;
		}
		if (ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_RX, NULL, 0) < 0) {
			fprintf(stderr, "the device refuses to receive\n");
			return 1;
		}
		run_stream(&s, true, seconds, rate);
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		print_state();
		if (s.out != NULL && s.out != stdout) {
			fclose(s.out);
		}
	} else if (strcmp(cmd, "trig") == 0) {
		uint8_t le[4] = {(uint8_t)post, (uint8_t)(post >> 8), (uint8_t)(post >> 16),
				 (uint8_t)(post >> 24)};

		s.trig = true;
		if (outfile != NULL) {
			char name[1024];

			s.out = fopen(outfile, "wb");
			snprintf(name, sizeof(name), "%s.txt", outfile);
			s.idx = fopen(name, "w");
			if (s.out == NULL || s.idx == NULL) {
				perror(outfile);
				return 1;
			}
		}
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		set_freq((uint64_t)freq);
		ctrl_out(ESDR_REQ_SET_RX_GAIN, gain < 0 ? ESDR_GAIN_AUTO : (uint16_t)gain, NULL, 0);
		if (ctrl_out(ESDR_REQ_SET_TRIGGER, (uint16_t)lrint(ratio * 16.0), le, 4) < 0 ||
		    ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_TRIGGER, NULL, 0) < 0) {
			fprintf(stderr, "the radio has no trigger mode\n");
			ret = 1;
		} else {
			run_stream(&s, true, seconds, 0);
		}
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		print_state();
		if (s.out != NULL) {
			fclose(s.out);
			fclose(s.idx);
		}
	} else if (strcmp(cmd, "chan") == 0) {
		struct esdr_gapless_cfg g = {
			.ratio_x16 = (uint16_t)lrint(ratio * 16.0),
			.pre = 0xff,
			.post = 0xff,
			.level = level,
			.flags = level != 0U ? ESDR_GAPLESS_F_FIXED_THR : 0U,
		};
		struct esdr_chan_cfg c = {
			.channels = (uint16_t)channels,
			.open_db_x10 = (uint16_t)lrint(open_db * 10.0),
			.mask = {0xffffffffU, 0xffffffffU, 0xffffffffU},
		};
		struct esdr_chan_cfg off = {0};

		s.chan = true;
		if (outfile != NULL && (s.out = fopen(outfile, "wb")) == NULL) {
			perror(outfile);
			return 1;
		}
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		set_freq((uint64_t)freq);
		ctrl_out(ESDR_REQ_SET_RX_GAIN, gain < 0 ? ESDR_GAIN_AUTO : (uint16_t)gain, NULL, 0);
		if (ctrl_out(ESDR_REQ_SET_CHANNELIZER, 0, &c, sizeof(c)) < 0) {
			fprintf(stderr, "the device has no channelizer (apps/osmosdr on the P4)\n");
			ret = 1;
		} else if (ctrl_out(ESDR_REQ_SET_GAPLESS, 0, &g, sizeof(g)) < 0 ||
			   ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_GAPLESS, NULL, 0) < 0) {
			fprintf(stderr, "the radio has no gapless mode\n");
			ret = 1;
		} else {
			run_stream(&s, true, seconds, 0);
		}
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		{
			struct esdr_chan_stats cs;

			if (ctrl_in(ESDR_REQ_SET_CHANNELIZER, &cs, sizeof(cs)) == sizeof(cs)) {
				fprintf(stderr,
					"bridge: %u segment blocks (%u dropped), %u channel blocks (%u "
					"dropped); %" PRIu64 " pairs in %.3f s of CPU at %u MHz: %.1f "
					"cycles a pair, %.2f M pairs/s at most\n",
					cs.seg_blocks, cs.seg_dropped, cs.chan_blocks, cs.chan_dropped,
					cs.pairs, cs.cpu_mhz ? (double)cs.cycles / (cs.cpu_mhz * 1e6) : 0.0,
					cs.cpu_mhz, cs.pairs ? (double)cs.cycles / (double)cs.pairs : 0.0,
					cs.cycles ? cs.cpu_mhz * (double)cs.pairs / (double)cs.cycles : 0.0);
				fprintf(stderr, "  of it detector %.1f, channel blocks %.1f, branch sums "
					"%.1f, FFTs %.1f cycles a pair\n",
					cs.pairs ? (double)(cs.det_cycles - cs.send_cycles) / cs.pairs : 0.0,
					cs.pairs ? (double)cs.send_cycles / cs.pairs : 0.0,
					cs.pairs ? (double)cs.branch_cycles / cs.pairs : 0.0,
					cs.pairs ? (double)cs.fft_cycles / cs.pairs : 0.0);
			}
		}
		ctrl_out(ESDR_REQ_SET_CHANNELIZER, 0, &off, sizeof(off));
		print_state();
		if (s.out != NULL) {
			fclose(s.out);
		}
	} else if (strcmp(cmd, "gapless") == 0) {
		struct esdr_gapless_cfg g = {
			.ratio_x16 = (uint16_t)lrint(ratio * 16.0),
			.pre = 0xff,
			.post = 0xff,
			.level = level,
			.flags = level != 0U ? ESDR_GAPLESS_F_FIXED_THR : 0U,
		};
		struct esdr_gapless_stats gs;

		s.gapless = true;
		esdr_seg_track_reset(&s.track);
		if (outfile != NULL && (s.out = fopen(outfile, "wb")) == NULL) {
			perror(outfile);
			return 1;
		}
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		set_freq((uint64_t)freq);
		ctrl_out(ESDR_REQ_SET_RX_GAIN, gain < 0 ? ESDR_GAIN_AUTO : (uint16_t)gain, NULL, 0);
		if (ctrl_out(ESDR_REQ_SET_GAPLESS, 0, &g, sizeof(g)) < 0 ||
		    ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_GAPLESS, NULL, 0) < 0) {
			fprintf(stderr, "the radio has no gapless mode\n");
			ret = 1;
		} else {
			run_stream(&s, true, seconds, 0);
		}
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		if (ctrl_in(ESDR_REQ_GET_GAPLESS_STATS, &gs, sizeof(gs)) == sizeof(gs)) {
			fprintf(stderr,
				"device: %u runs, %u units, %" PRIu64 " pairs, kept %" PRIu64
				", dropped %" PRIu64 ", lost %" PRIu64 "; windows %u, loud %u, kept %u; "
				"ring errors %u (last %u, 0x%08x); late max %u, idle min %u cycles; "
				"stage %u of %u B; baseline %u, ratio %.1f, gain %u (%u steps); "
				"blocks %u, link full %u; overrun %u (%u cycles in %u)\n",
				gs.runs, gs.units, gs.pairs, gs.kept_pairs, gs.dropped_pairs,
				gs.abandoned_pairs, gs.windows, gs.loud_windows, gs.kept_windows,
				gs.ring_errors, gs.ring_last_error, gs.ring_last_detail, gs.late_max,
				gs.idle_cycles_min, gs.stage_peak_bytes, gs.stage_bytes, gs.baseline,
				gs.ratio_x16 / 16.0, gs.gain, gs.gain_steps, gs.blocks_sent,
				gs.link_full, gs.overrun_activity, gs.overrun_cycles, gs.overrun_room);
		}
		print_state();
		if (s.out != NULL) {
			fclose(s.out);
		}
	} else if (strcmp(cmd, "cal") == 0 || strcmp(cmd, "cal-set") == 0 ||
		   strcmp(cmd, "cal-clear") == 0) {
		ret = cmd_cal(cmd, ppb);
	} else if (strcmp(cmd, "temp") == 0) {
		uint8_t b[2];
		int n = ctrl_in(ESDR_REQ_GET_TEMP, b, sizeof(b));

		ret = n != (int)sizeof(b);
		if (ret == 0) {
			printf("temp %.1f C\n", (int16_t)(b[0] | b[1] << 8) / 10.0);
		} else {
			fprintf(stderr, "temp: %d\n", n);
		}
	} else if (strcmp(cmd, "c6") == 0) {
		uint16_t secs = argc > 0 && seconds != 10 ? (uint16_t)seconds : 30;

		ret = ctrl_out(ESDR_REQ_USB_TO_C6, secs, NULL, 0) < 0;
		if (ret == 0) {
			fprintf(stderr, "J8 goes to the C6 for %u s\n", secs);
		}
	} else if (strcmp(cmd, "tx") == 0) {
		struct esdr_state st = {0};

		s.bits = bits;
		s.tone_hz = tone;
		s.amp = amp;
		if (infile != NULL && (s.in = fopen(infile, "rb")) == NULL) {
			perror(infile);
			return 1;
		}
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		set_freq((uint64_t)freq);
		set_u32(ESDR_REQ_SET_SAMPLE_RATE, rate);
		set_u32(ESDR_REQ_SET_FREQ_CORR, (uint32_t)ppb);
		ctrl_out(ESDR_REQ_SET_TX_GAIN, (uint16_t)txgain, NULL, 0);
		ctrl_out(ESDR_REQ_SET_FORMAT, (uint16_t)bits, NULL, 0);
		if (ctrl_in(ESDR_REQ_GET_STATE, &st, sizeof(st)) >= (int)ESDR_STATE_MIN_SIZE) {
			rate = st.sample_rate_hz;
		}
		s.rate = rate;
		if (ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_TX, NULL, 0) < 0) {
			fprintf(stderr, "the device refuses to transmit\n");
			return 1;
		}
		run_stream(&s, false, seconds, rate);
		ctrl_out(ESDR_REQ_SET_MODE, ESDR_MODE_OFF, NULL, 0);
		usleep(200000);
		print_state();
	} else {
		usage();
		ret = 2;
	}
	libusb_release_interface(dev, 0);
	libusb_close(dev);
	libusb_exit(NULL);
	return ret;
}
