/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * USB protocol of the osmosdr app, shared with the host tools: vendor
 * control requests to the device (recipient device) set the radio, bulk
 * endpoints carry the samples, after HackRF's model.
 *
 * - Bulk IN (0x81): receive blocks of ZSDR_BLOCK_BYTES, a header then
 *   interleaved I/Q (int8, or int16 little endian). The device sends whole
 *   blocks (multiples of 64 bytes, no short packets), so any read size that
 *   is a multiple of ZSDR_BLOCK_BYTES stays aligned to them.
 * - Bulk OUT: transmit samples, interleaved I/Q in the format set (int8, or
 *   int16 little endian), at the sample rate set. The device takes them as
 *   fast as the DAC plays them: USB flow control paces the host, about 50 ms
 *   ahead. Input that runs out plays as zeros.
 *
 * All multi-byte fields are little endian. Plain C99, no Zephyr headers.
 */

#ifndef ZSDR_PROTO_H_
#define ZSDR_PROTO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define ZSDR_PROTO_VERSION 1U

/* Vendor requests (bRequest). */
enum zsdr_req {
	/* IN: struct zsdr_info. */
	ZSDR_REQ_GET_INFO = 0x01,
	/* wValue: enum zsdr_mode, ZSDR_MODE_OFF optionally with ZSDR_MODE_F_DRAIN. */
	ZSDR_REQ_SET_MODE = 0x02,
	/* OUT 8 bytes: centre frequency in Hz (uint64_t). */
	ZSDR_REQ_SET_FREQ = 0x03,
	/* OUT 4 bytes: sample rate in Hz (uint32_t); the nearest supported one is taken. */
	ZSDR_REQ_SET_SAMPLE_RATE = 0x04,
	/* wValue: PHY gain index (0 to info.rx_gain_max), or ZSDR_GAIN_AUTO. */
	ZSDR_REQ_SET_RX_GAIN = 0x05,
	/* wValue: transmit power step (0 weakest to info.tx_gain_max). */
	ZSDR_REQ_SET_TX_GAIN = 0x06,
	/* OUT 4 bytes: analog low-pass bandwidth in Hz (uint32_t), 0 for automatic. */
	ZSDR_REQ_SET_BANDWIDTH = 0x07,
	/*
	 * wValue: bits per I and Q item, 8 or 16, or 4 where the device offers it
	 * (the S3 osmosdr app: one byte per sample, I in bits 3:0 and Q in bits
	 * 7:4, each signed, full scale 8; receive only, transmit items stay 8 bit).
	 */
	ZSDR_REQ_SET_FORMAT = 0x08,
	/* OUT 4 bytes: crystal correction in parts per billion (int32_t). */
	ZSDR_REQ_SET_FREQ_CORR = 0x09,
	/* IN: struct zsdr_state. */
	ZSDR_REQ_GET_STATE = 0x0a,
	/* IN: struct zsdr_proto_stats. */
	ZSDR_REQ_GET_STATS = 0x0b,
	/* wValue: ZSDR_OPT_* bits. */
	ZSDR_REQ_SET_OPTIONS = 0x0c,
	/*
	 * wValue: digital gain in dB before the items are rounded, a multiple of
	 * 6 up to ZSDR_DGAIN_MAX_DB, or ZSDR_DGAIN_DEFAULT (24 dB at 8 bit, 0 at
	 * 16). Decimation leaves a quiet band's noise far below an 8-bit item.
	 */
	ZSDR_REQ_SET_DIGITAL_GAIN = 0x0d,
	/*
	 * Serial transport only. wValue: native rate in MHz (80 on the ESP32-C6);
	 * OUT 4 bytes: complex samples (uint32_t, up to ZSDR_BURST_MAX). One
	 * burst at the centre frequency, contiguous, as int16 receive blocks
	 * flagged ZSDR_BLK_BURST before the reply (full scale 16384, the raw
	 * 10-bit samples times 32). A running stream stops.
	 */
	ZSDR_REQ_CAPTURE_BURST = 0x0e,
	/*
	 * Serial transport, ESP32-C6. wValue: trigger threshold over the quiet
	 * baseline in sixteenths (0: 128, 9 dB); OUT 0 or 4 bytes: samples kept
	 * after the trigger (uint32_t, below ZSDR_TRIG_SAMPLES; default half).
	 * Applies to ZSDR_MODE_TRIGGER, now or next.
	 */
	ZSDR_REQ_SET_TRIGGER = 0x0f,
	/*
	 * Back to the settings the device started with (mode off, frequency, gains,
	 * format, rate, filter, options, trigger): what a host leaves behind for
	 * the next one. A running stream stops.
	 */
	ZSDR_REQ_RESET = 0x10,
	/*
	 * Serial transport, ESP32-C6 with CONFIG_ZSDR_GAPLESS. OUT struct
	 * zsdr_proto_gapless_cfg: which windows of the gapless 80 MS/s stream are kept.
	 * Applies to ZSDR_MODE_GAPLESS, now or next.
	 */
	ZSDR_REQ_SET_GAPLESS = 0x11,
	/*
	 * Serial transport, ESP32-C6. IN: struct zsdr_proto_gapless_stats, the runs so far and the
	 * current one; answered during a run without ending it (any other request ends it).
	 */
	ZSDR_REQ_GET_GAPLESS_STATS = 0x12,
	/*
	 * P4 bridge (apps/osmosdr, P4 variant) over a gapless C6. OUT struct zsdr_chan_cfg: the
	 * channelizer the bridge runs on the segments; channels 0 forwards the segments as
	 * they come (ZSDR_BLK_SEG). IN: struct zsdr_chan_stats.
	 */
	ZSDR_REQ_SET_CHANNELIZER = 0x13,
	/*
	 * WHY2025 badge bridge (apps/osmosdr, P4 variant), answered by the P4 itself. wValue: seconds
	 * (0: 30). After the reply the P4 hands USB-C port J8 to the ESP32-C6 (its
	 * USB-Serial-JTAG, for esptool) for that long, then takes it back.
	 */
	ZSDR_REQ_USB_TO_C6 = 0x14,
	/*
	 * Serial transport, a device the ESP-IDF bootloader starts (the
	 * ESP32-P4-Function-EV-Board's ESP32-C6): firmware update. OUT 4 bytes:
	 * image size (uint32_t). The image goes to the OTA partition the device
	 * does not run from.
	 */
	ZSDR_REQ_FW_BEGIN = 0x15,
	/*
	 * OUT: offset (uint32_t), then the image bytes from there (a multiple of
	 * 4, up to ZSDR_FW_CHUNK), in order.
	 */
	ZSDR_REQ_FW_WRITE = 0x16,
	/*
	 * OUT 4 bytes: CRC-32 (IEEE, as zlib's) of the whole image. The device
	 * checks it, selects the image and restarts after the reply.
	 */
	ZSDR_REQ_FW_END = 0x17,
	/*
	 * IN 2 bytes: the radio chip's die temperature in 0.1 degC (int16_t),
	 * -ENOTSUP without a sensor. On the serial link, like any request, it
	 * stops a running stream for a moment (one GAP block): read it between
	 * runs.
	 */
	ZSDR_REQ_GET_TEMP = 0x18,
	/*
	 * IN: struct zsdr_req_cal: the library's crystal correction in force, where it leaves the
	 * LO, the die temperature, and the calibration behind the correction (its temperature
	 * points) with whether the device stores it. -ENOTSUP from a device without the
	 * library's correction (apps/osmosdr answers it, SET_CAL not).
	 */
	ZSDR_REQ_GET_CAL = 0x19,
	/*
	 * wValue: ZSDR_CAL_*. A crystal calibration a host measured (the WHY2025 badge's P4 for
	 * its C6, apps/micropython's ltecal), a whole record a host kept, a constant set by
	 * hand, or none: the device applies it from its next tuning, and stores it where it
	 * can (struct zsdr_req_cal last_store tells; a device without a store keeps it for the
	 * session, and the host sends it again at its start). Separate from SET_FREQ_CORR, the
	 * host's own correction on top of it.
	 */
	ZSDR_REQ_SET_CAL = 0x1a,
	/*
	 * OUT uint32_t: the framed serial link's line rate (zsdr/zsdr_link.h). The reply still
	 * comes at the old rate, the device changes right after it; then the host changes
	 * its side and says HELLO. -EINVAL above struct zsdr_link_hello's baud_max.
	 */
	ZSDR_REQ_SET_LINK_BAUD = 0x1b,
	/*
	 * IN: the receive rates in Hz, uint32_t each, fastest first; the reply's length gives their
	 * number, at most ZSDR_RATES_MAX. Only from a device with ZSDR_CAP_RATE_LIST in
	 * zsdr_info.caps; every rx_rate_max_hz >> k is among them, for hosts that know only those.
	 * ZSDR_REQ_SET_SAMPLE_RATE takes the nearest of them. wValue 0.
	 */
	ZSDR_REQ_GET_RATES = 0x1c,
};

#define ZSDR_BURST_MAX 16380U

/* Image bytes per ZSDR_REQ_FW_WRITE: a frame's data less the offset. */
#define ZSDR_FW_CHUNK 508U

enum zsdr_mode {
	ZSDR_MODE_OFF = 0,
	ZSDR_MODE_RX = 1,
	ZSDR_MODE_TX = 2,
	/*
	 * Serial transport, ESP32-C6: triggered snapshots. The receiver watches
	 * the power of the whole 80 MHz input; a burst past the threshold
	 * (ZSDR_REQ_SET_TRIGGER) sends ZSDR_TRIG_SAMPLES samples at 80 MS/s from
	 * before and after it as ZSDR_TRIG_BLOCKS int8 blocks flagged
	 * ZSDR_BLK_TRIGGER (the first also ZSDR_BLK_GAP), whatever the format.
	 * Some 4 ms pass before the next can trigger.
	 */
	ZSDR_MODE_TRIGGER = 3,
	/*
	 * Serial transport, ESP32-C6 with CONFIG_ZSDR_GAPLESS: the whole 80 MHz
	 * input without a gap, pruned to what the link carries. The receiver keeps the
	 * 10 us windows whose power passes the threshold (ZSDR_REQ_SET_GAPLESS), with
	 * windows before and after them, and sends them as ZSDR_BLK_SEG blocks. Every
	 * sample keeps its index on the run's axis (80 MS/s, 40 with ZSDR_GAPLESS_F_HALF),
	 * so the host sees what was left out.
	 */
	ZSDR_MODE_GAPLESS = 4,
	/* Throughput tests: IN sends counting blocks as fast as the bus takes them, OUT sinks. */
	ZSDR_MODE_TEST_IN = 0x10,
	ZSDR_MODE_TEST_OUT = 0x11,
};

/*
 * Serial transport only: with ZSDR_MODE_OFF, transmit mode ends once the samples queued for it
 * have played, and the reply comes then (a burst is over when its request returns).
 */
#define ZSDR_MODE_F_DRAIN 0x8000U

#define ZSDR_GAIN_AUTO 0xffffU
#define ZSDR_DGAIN_DEFAULT 0xffffU
#define ZSDR_DGAIN_MAX_DB  42U

/* ZSDR_REQ_SET_CAL operations (wValue). */
/* OUT struct zsdr_cal_meas: a measured crystal error, a point of the temperature model. */
#define ZSDR_CAL_ADD   0U
/* OUT 4 bytes: a constant correction in ppb (int32_t); the points go. */
#define ZSDR_CAL_SET   1U
/* No data: correction 0, the stored calibration removed. */
#define ZSDR_CAL_CLEAR 2U
/* OUT struct zsdr_cal_rec: a whole record, as GET_CAL gave it. */
#define ZSDR_CAL_LOAD  3U

/* A temperature field with no reading. */
#define ZSDR_TEMP_UNKNOWN (-32768)
/* Temperature points a calibration keeps (zsdr_cal.h). */
#define ZSDR_REQ_CAL_POINTS 8U

/*
 * Offset tuning (default on): the LO sits 4 MHz below the centre and the
 * stream is mixed down digitally, so the LO leakage and the 1/f noise at
 * the LO stay outside the output band.
 */
#define ZSDR_OPT_OFFSET_TUNING 0x0001U

#define ZSDR_INFO_MAGIC 0x52445345U /* "ESDR" */

/* zsdr_info.caps: the device answers ZSDR_REQ_GET_RATES. */
#define ZSDR_CAP_RATE_LIST 0x0001U
/* The most rates ZSDR_REQ_GET_RATES gives. */
#define ZSDR_RATES_MAX 32U

struct zsdr_info {
	uint32_t magic;
	uint16_t proto_version;
	uint16_t info_size;
	char firmware[32];
	uint64_t freq_min_hz, freq_max_hz;
	/*
	 * Receive rates: rx_rate_max_hz >> k for k = 0 .. rx_rate_count - 1, and with
	 * ZSDR_CAP_RATE_LIST also those between them that ZSDR_REQ_GET_RATES lists.
	 */
	uint32_t rx_rate_max_hz;
	uint16_t rx_rate_count;
	uint16_t rx_gain_max;
	uint16_t tx_gain_max;
	uint16_t block_bytes;
	/* Full scale of the 16-bit items (8-bit items: 128). */
	uint16_t full_scale16;
	/* ZSDR_CAP_*; 0 from devices before them (the field was reserved). */
	uint16_t caps;
} __attribute__((packed));

struct zsdr_state {
	uint16_t mode;
	uint16_t bits;
	uint16_t options;
	/* Gain index or ZSDR_GAIN_AUTO; transmit step. */
	uint16_t rx_gain, tx_gain;
	/* Digital gain in dB as applied. */
	uint16_t digital_gain_db;
	/* Requested centre, and where the stream is actually centred (Hz, rounded). */
	uint64_t freq_hz;
	uint64_t center_hz;
	uint32_t sample_rate_hz;
	uint32_t bandwidth_hz;
	int32_t freq_corr_ppb;
	/* LO as programmed (MHz plus kHz offset). */
	uint32_t lo_mhz;
	int32_t lo_offset_khz;
	/* ZSDR_STATUS_*; devices before it send the struct without it (ZSDR_STATE_MIN_SIZE). */
	uint16_t status;
} __attribute__((packed));

/* What every device sends of struct zsdr_state: all but the status, which came later. */
#define ZSDR_STATE_MIN_SIZE offsetof(struct zsdr_state, status)

/*
 * zsdr_state.status: the device checks where its PLL's VCO ends up after a tune (every chip but
 * the classic ESP32 can, the C5 by a table of measured windows: zsdr_freq_window_checked());
 * the last tune put the VCO outside its window (where checked) or the radio refused the frequency: the LO may not be where
 * lo_mhz says, and the frequency is best left (the PLL may still lock about 12 MHz past the
 * window: this errs on the safe side). Without ZSDR_STATUS_LO_CHECKED, a clear
 * ZSDR_STATUS_LO_UNLOCKED says nothing about the lock. So far apps/osmosdr (serial variant) sets them;
 * apps/osmosdr's USB_FS and USB_HS variants send 0; its P4 variant passes on the C6's.
 */
#define ZSDR_STATUS_LO_CHECKED  (1U << 0)
#define ZSDR_STATUS_LO_UNLOCKED (1U << 1)

struct zsdr_req_cal_point {
	/* Die temperature in 0.1 degC, and the crystal's error there in ppb. */
	int16_t temp_dc;
	int16_t reserved;
	int32_t ppb;
} __attribute__((packed));

/* A calibration: the crystal's error and how it was measured, with its temperature points. */
struct zsdr_cal_rec {
	/* The crystal's error (ppb, positive when the LO runs high), the spread of its estimates. */
	int32_t ppb;
	int32_t spread_ppb;
	/* Carrier it was measured on (kHz) and that cell's id, or 0 and -1 when set by hand. */
	uint32_t carrier_khz;
	int16_t cell_id;
	/* Estimates combined. */
	uint16_t estimates;
	/* Die temperature during the measurement, 0.1 degC, or ZSDR_TEMP_UNKNOWN. */
	int16_t temp_dc;
	/* Points in use, oldest first; with none the correction is the constant ppb. */
	uint8_t points;
	uint8_t reserved;
	struct zsdr_req_cal_point point[ZSDR_REQ_CAL_POINTS];
} __attribute__((packed));

struct zsdr_req_cal {
	/*
	 * Correction in force (ppb, positive when the crystal runs fast), and where it leaves the
	 * LO for the current tuning (Hz above the frequency asked for: it reaches the PLL in
	 * whole kHz).
	 */
	int32_t corr_ppb;
	int32_t lo_residual_hz;
	/* Die temperature now, 0.1 degC, or ZSDR_TEMP_UNKNOWN. */
	int16_t temp_dc;
	/* Stored calibration: 0 there is one, -ENOENT none, -ENOTSUP no store on this device. */
	int16_t stored;
	/* What storing the last ZSDR_REQ_SET_CAL gave (0 before any, or a negative errno). */
	int16_t last_store;
	uint16_t reserved;
	/* The calibration behind the correction. */
	struct zsdr_cal_rec rec;
} __attribute__((packed));

struct zsdr_cal_meas {
	/* The crystal's error (ppb, positive when the LO runs high), the spread of its estimates. */
	int32_t ppb;
	int32_t spread_ppb;
	/* Carrier it was measured on (kHz) and that cell's id, or 0 and -1. */
	uint32_t carrier_khz;
	int16_t cell_id;
	/* Estimates combined. */
	uint16_t estimates;
	/* Die temperature during the measurement, 0.1 degC, or ZSDR_TEMP_UNKNOWN: a constant. */
	int16_t temp_dc;
	uint16_t reserved;
} __attribute__((packed));

struct zsdr_proto_stats {
	/* Samples delivered to USB, and samples dropped for want of free blocks. */
	uint64_t rx_samples, rx_overflow_samples;
	/* Input lost in the ring (filter too slow), and samples lost to restarts. */
	uint64_t rx_ring_lost_pairs, rx_restart_samples;
	uint64_t usb_in_bytes, usb_out_bytes;
	uint32_t rx_blocks, rx_overflows;
	uint32_t ring_runs, ring_errors, ring_late_max, ring_cycles_x100;
	uint32_t ring_abandoned, ring_gain_refreshed;
	/* Last ring error (enum zsdr_ring_status) and its detail. */
	uint32_t ring_last_status, ring_last_detail;
	/* Transmit: samples played, and dropped (late, or lost in a DAC restart). */
	uint64_t tx_samples, tx_dropped;
	/* Blocks the DAC played short of input (zero filled), sessions, DAC restarts. */
	uint32_t tx_underruns, tx_sessions, tx_restarts;
	/* Largest backlog of samples waiting for the DAC. */
	uint32_t tx_queued_max;
} __attribute__((packed));

#define ZSDR_BLOCK_BYTES 4096U
#define ZSDR_BLOCK_MAGIC 0x4b4c4245U /* "EBLK" */

/* Block flags. */
/* The block's index does not follow the previous block's: samples are missing before it. */
#define ZSDR_BLK_GAP      0x0001U
/* Blocks were dropped before this one (the host did not read in time). */
#define ZSDR_BLK_OVERFLOW 0x0002U
/* Items are int16 (else int8). */
#define ZSDR_BLK_16BIT    0x0004U
/* Counting test pattern, not samples. */
#define ZSDR_BLK_TEST     0x0008U
/* A burst's block (ZSDR_REQ_CAPTURE_BURST): its index counts from the burst's first sample. */
#define ZSDR_BLK_BURST    0x0010U
/* Items are 4 bit, one byte per sample (ZSDR_REQ_SET_FORMAT 4). */
#define ZSDR_BLK_4BIT     0x0020U
/*
 * A triggered snapshot's block (ZSDR_MODE_TRIGGER), 80 MS/s: its index is the
 * first sample's position relative to the trigger, an int64_t (negative
 * before it).
 */
#define ZSDR_BLK_TRIGGER  0x0040U

/*
 * A gapless block (ZSDR_MODE_GAPLESS), int8: segments of the 80 MS/s stream.
 * The header's index is the first segment's, samples the pairs of all its
 * segments. The payload holds segments back to back, each a struct
 * zsdr_seg_hdr then its pairs (I then Q, int8), padded to 4 bytes; a segment
 * header with no pairs, or the payload's end, ends the block.
 */
#define ZSDR_BLK_SEG      0x0080U
/*
 * A channel block (ZSDR_REQ_SET_CHANNELIZER), int16: runs of the bridge's channelizer output,
 * each one channel's consecutive samples. The payload holds runs back to back, each a struct
 * zsdr_chan_hdr then its samples (I then Q, int16 little endian); a run header with no samples,
 * or the payload's end, ends the block. The block header's index is the first run's (counted
 * at the channel rate, 80 MS/s over zsdr_chan_hdr.decim, from the stream's start), its samples
 * those of all runs.
 */
#define ZSDR_BLK_CHAN     0x0100U

struct zsdr_block_hdr {
	uint32_t magic;
	uint16_t flags;
	/* Complex samples in this block. */
	uint16_t samples;
	/* Index of the first sample on the stream's time axis (rate since the stream started). */
	uint64_t index;
} __attribute__((packed));

#define ZSDR_BLOCK_PAYLOAD (ZSDR_BLOCK_BYTES - sizeof(struct zsdr_block_hdr))

/* All block flags above. */
#define ZSDR_BLK_KNOWN                                                                             \
	(ZSDR_BLK_GAP | ZSDR_BLK_OVERFLOW | ZSDR_BLK_16BIT | ZSDR_BLK_TEST | ZSDR_BLK_BURST |      \
	 ZSDR_BLK_4BIT | ZSDR_BLK_TRIGGER | ZSDR_BLK_SEG | ZSDR_BLK_CHAN)

/*
 * A plausible block header at p (the magic alone could occur in sample data): no flag outside
 * accept, and no more samples than the payload holds at the item width. For a host that
 * resynchronises on the receive stream.
 */
static inline bool zsdr_block_hdr_ok(const void *p, uint16_t accept)
{
	struct zsdr_block_hdr h;

	memcpy(&h, p, sizeof(h));
	return h.magic == ZSDR_BLOCK_MAGIC && (h.flags & ~(uint32_t)accept) == 0U &&
	       h.samples <= ZSDR_BLOCK_PAYLOAD / ((h.flags & ZSDR_BLK_4BIT) != 0U  ? 1U
						  : (h.flags & ZSDR_BLK_16BIT) != 0U ? 4U
										     : 2U);
}

/* Segment flags. */
/* Windows that passed the threshold were dropped before this segment: the link was full. */
#define ZSDR_SEG_DROPPED 0x01U
/* The ring restarted before this segment (an error): the indices before it are an estimate. */
#define ZSDR_SEG_RESTART 0x02U
/* The segment's first window passed the threshold (else it is a window before or after one). */
#define ZSDR_SEG_LOUD    0x04U
/*
 * A width record (ZSDR_GAPLESS_F_WIDE): the segment's ZSDR_SEG_WIDE_PAIRS pairs hold a struct
 * zsdr_seg_wide, not samples. The samples it stands for (its span, from the segment's index
 * on) carried a signal wider than some 10 MHz (Wi-Fi) and were not sent; a reader that finds
 * the flag on a segment of another length drops the segment.
 */
#define ZSDR_SEG_WIDE    0x08U
#define ZSDR_SEG_WIDE_PAIRS 4U
/* Gain index of a segment taken with the receiver's automatic gain. */
#define ZSDR_SEG_GAIN_AUTO 0xffU

struct zsdr_seg_hdr {
	/* The first pair's index less the block header's index. */
	uint32_t delta;
	uint16_t pairs;
	/* Right shift from the 10-bit raw samples to int8 (saturated), 0 to 2. */
	uint8_t shift;
	uint8_t flags;
	/* Power of the segment's first window in dB below full scale, times 10 (negative). */
	int16_t power_dbfs_x10;
	/*
	 * The receiver's DC when the segment was kept, raw units: it is left in the items, so a
	 * sample is (item << shift) - dc.
	 */
	int8_t dc_i, dc_q;
	/* Receive gain index the samples were taken at (255: automatic gain). */
	uint8_t gain;
	uint8_t reserved[3];
} __attribute__((packed));

/*
 * A width record's payload: the correlations of the samples it stands for (less their DC),
 * summed at points evenly spaced over them.
 */
struct zsdr_seg_wide {
	/* Samples the record stands for, from the segment's index on. */
	uint16_t span;
	/*
	 * The correlation one sample apart, scaled so that the larger component is +-127: its
	 * angle is the signal's mean frequency in radians a sample (80 MHz a turn).
	 */
	int8_t r1_i, r1_q;
	/* Correlations 4, 6 and 10 samples apart over the power above the noise, 255 for 1. */
	uint8_t rho4, rho6, rho10;
	/* Points the correlations summed. */
	uint8_t points;
} __attribute__((packed));

/* Pairs in a gapless block whose payload is one segment. */
#define ZSDR_SEG_PAIRS_MAX ((ZSDR_BLOCK_PAYLOAD - sizeof(struct zsdr_seg_hdr)) / 2U)
#define ZSDR_PROTO_GAPLESS_RATE_HZ 80000000U
/* One window of the IQ estimator, the unit of the keep decision: 10 us. */
#define ZSDR_GAPLESS_WINDOW_PAIRS 800U

/* Gapless options. */
/* Step the receive gain to keep the peaks in the headroom band (default with ZSDR_GAIN_AUTO). */
#define ZSDR_GAPLESS_F_GAIN_SERVO 0x0001U
/* Keep the threshold where ratio_x16 puts it: no servo against the link's budget. */
#define ZSDR_GAPLESS_F_FIXED_THR  0x0002U
/*
 * Width sorting: kept samples that carry a signal wider than some 10 MHz (their correlations
 * 50 to 125 ns apart below half their power) go as width records (ZSDR_SEG_WIDE) instead, so
 * the budget goes to the narrow ones.
 */
#define ZSDR_GAPLESS_F_WIDE       0x0004U
/*
 * The dump engine at 40 MS/s (its own rate bit): segment indices, pair counts and the stats'
 * pairs count 40 MS/s samples, a window is ZSDR_GAPLESS_WINDOW_PAIRS / 2; width sorting is off.
 */
#define ZSDR_GAPLESS_F_HALF       0x0008U

/* CPU activities of a gapless run (zsdr_proto_gapless_stats.cycles), zsdr_gapless.h's order. */
#define ZSDR_PROTO_GAPLESS_ACTIVITIES 7U

struct zsdr_proto_gapless_cfg {
	/* Threshold over the quiet baseline in sixteenths, the servo's floor (0: 64, 6 dB). */
	uint16_t ratio_x16;
	/* Windows kept before and after a window past the threshold (0xff: default 1, at most 4). */
	uint8_t pre, post;
	/* Fixed threshold, window power per pair in raw units squared (0: from the baseline). */
	uint32_t level;
	/* Payload bytes per second the device may send (0: what the link carries). */
	uint32_t budget_bps;
	/* ZSDR_GAPLESS_F_*. */
	uint16_t flags;
	/* Headroom band of both servos in percent (0, 0: 5 and 10). */
	uint8_t headroom_lo, headroom_hi;
} __attribute__((packed));

struct zsdr_proto_gapless_stats {
	/*
	 * Pairs the ring delivered; kept and sent; kept but dropped (no room in the staging ring
	 * or past the unit's cap); kept but lost (their block was needed again first).
	 */
	uint64_t pairs, kept_pairs, dropped_pairs, abandoned_pairs;
	/* Runs (a request or a ring error ends one), units, windows, past the threshold, kept. */
	uint32_t runs, units, windows, loud_windows, kept_windows;
	/* Ring errors (each restarts the run), the last one (zsdr_gapless.h) and its detail. */
	uint32_t ring_errors, ring_last_error, ring_last_detail;
	/* Latest switch past the threshold, pairs; fewest free CPU cycles a unit had. */
	uint32_t late_max, idle_cycles_min;
	/* Staging ring: size and highest fill, bytes. */
	uint32_t stage_bytes, stage_peak_bytes;
	/* Quiet baseline (window power per pair, raw units squared), threshold over it (/16). */
	uint32_t baseline, ratio_x16;
	/* Receive gain index now, its steps. */
	uint32_t gain, gain_steps;
	/* Blocks sent; segments the link had no room for at once (they waited). */
	uint32_t blocks_sent, link_full;
	/*
	 * The last run's first step that made a switch late (zsdr_gapless.h: its activity + 1,
	 * 0 for none), its CPU cycles and the cycles it had before the deadline.
	 */
	uint32_t overrun_activity, overrun_cycles, overrun_room;
	/* Width sorting: chunks sent as width records, and the samples they stood for. */
	uint32_t wide_chunks, reserved;
	uint64_t wide_pairs;
	/*
	 * CPU cycles over the runs by activity: copy, pack, service, windows, prep, switch, sort
	 * (zsdr_gapless.h). A unit has 12288 samples' time: units * 12288 * CPU MHz / 80, or
	 * / 40 for ZSDR_GAPLESS_F_HALF runs (the counters add up the runs of both rates).
	 */
	uint64_t cycles[ZSDR_PROTO_GAPLESS_ACTIVITIES];
	/*
	 * Width sorting: chunks judged, and the loud ones by their largest correlation (bin k:
	 * up to (k + 1) / 8 of their power above the noise; bins 0 to 3 went as width records).
	 */
	uint32_t sort_chunks;
	uint32_t sort_hist[8];
	/*
	 * Bursts (runs of kept windows) begun; refused at their start for want of room in
	 * staging; cut short later (their rest went, up to what a window's staging can reach; what
	 * goes on past that counts as a new burst). Canary checks of the dump blocks' upper halves
	 * (extra staging) that failed.
	 */
	uint32_t bursts, bursts_refused, bursts_cut, spare_errors;
} __attribute__((packed));

/* Channel block flags. */
/* The first samples after a gap: the filter history was zeros. */
#define ZSDR_CHAN_TRANSIENT 0x01U
/* The channel's burst detector opened at this block / closed after it. */
#define ZSDR_CHAN_OPEN      0x02U
#define ZSDR_CHAN_CLOSE     0x04U

struct zsdr_chan_hdr {
	/* Channel 0 is the centre; channel k sits k * 80 MHz / channels above it (k > channels / 2: below). */
	uint16_t channel, channels;
	/* Channel rate is ZSDR_PROTO_GAPLESS_RATE_HZ / decim. */
	uint16_t decim;
	uint8_t flags;
	uint8_t reserved;
	/* The run's first sample index less the block header's index; its samples. */
	uint32_t delta;
	uint16_t samples;
	uint16_t reserved2;
} __attribute__((packed));

struct zsdr_chan_stats {
	/* Segment blocks taken, and dropped (the channelizer fell behind). */
	uint32_t seg_blocks, seg_dropped;
	/* Channel blocks sent, and dropped (no free buffer, or USB refused). */
	uint32_t chan_blocks, chan_dropped;
	/* Input pairs channelized, and the CPU cycles that took (filterbank, detector, packing). */
	uint64_t pairs, cycles;
	uint32_t cpu_mhz;
	/* Of the cycles: the detector's, and the channel blocks' (taking, packing, sending). */
	uint64_t det_cycles, send_cycles;
	/* The filterbank's branch sums and FFTs, when built with ZSDR_PFBQ_PROFILE (else 0). */
	uint64_t branch_cycles, fft_cycles;
} __attribute__((packed));

struct zsdr_chan_cfg {
	/* Channels over the 80 MHz (16, 32, 40, 64 or 80), 0 for no channelizer. */
	uint16_t channels;
	/* Burst detector: open above the channel's noise floor by this many dB, times 10. */
	uint16_t open_db_x10;
	/* Bitmap of channels to send (bit k = channel k); all ones for every active one. */
	uint32_t mask[3];
} __attribute__((packed));

/* A triggered snapshot: whole int8 blocks. */
#define ZSDR_TRIG_BLOCKS  8U
#define ZSDR_TRIG_SAMPLES (ZSDR_TRIG_BLOCKS * (ZSDR_BLOCK_PAYLOAD / 2U))
#define ZSDR_PROTO_TRIG_RATE_HZ 80000000U

/*
 * Serial transport (apps/osmosdr (serial variant), ESP32-C6 over USB-Serial-JTAG: one
 * byte stream each way). The vendor requests travel as frames: struct
 * zsdr_ser_hdr, then len bytes.
 *
 * - Host to device: req is an enum zsdr_req. An OUT request carries its data
 *   (len bytes) and wValue; an IN request (ZSDR_SER_IN) carries none, len is
 *   the most it accepts. ZSDR_SER_TX_DATA frames carry transmit samples.
 * - Device to host: every request gets one reply frame with the same req,
 *   status 0 or a negative errno, and the IN data. Receive blocks (as on USB,
 *   starting with ZSDR_BLOCK_MAGIC) come between frames, never inside one.
 *
 * A request other than ZSDR_SER_TX_DATA stops a running stream for as long as
 * it takes to apply it; the next receive block then carries ZSDR_BLK_GAP.
 */
#define ZSDR_SER_MAGIC 0x4c525345U /* "ESRL" */
#define ZSDR_SER_IN      0x01U
#define ZSDR_SER_TX_DATA 0x80U
#define ZSDR_SER_MAX_DATA 512U

struct zsdr_ser_hdr {
	uint32_t magic;
	uint8_t req;
	uint8_t flags;
	uint16_t value;
	uint16_t len;
	int16_t status;
} __attribute__((packed));

#endif /* ZSDR_PROTO_H_ */
