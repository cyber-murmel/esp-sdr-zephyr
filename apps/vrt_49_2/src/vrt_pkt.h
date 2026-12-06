/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * VITA 49 signal data packets for the Ethernet stream: the header and trailer words, the packet
 * count and the time of a packet from the sample index. No Zephyr in here, so it runs on the host.
 *
 * Items are 8 bit link-efficient complex signed: I then Q per sample, MSB first across 32-bit
 * words, so the bytes on the wire are I0 Q0 I1 Q1 ..., the order of the diag16 ring's bytes.
 * At 80 MS/s (VRT_RATE_4BIT_HZ) they are 4 bit: one byte a sample, I in the high nibble and Q in the
 * low one (the first item in the MSBs, as link-efficient packing has it), again the ring's bytes.
 */

#ifndef VRT_VRT_PKT_H_
#define VRT_VRT_PKT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Header, stream ID, integer seconds, fractional seconds (two words). */
#define VRT_DATA_HDR_BYTES 20U
#define VRT_TRAILER_BYTES  4U

/** The one sample rate whose items are 4 bit (the 80 MS/s mode); every other rate has 8 bit items. */
#define VRT_RATE_4BIT_HZ 80000000U

/** Wire size of the payload format's item and item packing field sizes (the size less one): 8 bit, 4 bit. */
#define VRT_FMT_SIZE_8BIT 7U
#define VRT_FMT_SIZE_4BIT 3U

/** Bytes of a sample in the data packets at this rate: 1 (4 bit I and Q) at 80 MS/s, else 2. */
static inline unsigned int vrt_bytes_per_sample(uint32_t rate)
{
	return rate == VRT_RATE_4BIT_HZ ? 1U : 2U;
}

/** The payload format's wire item size (VRT_FMT_SIZE_*) of this rate's data. */
static inline unsigned int vrt_format_size(uint32_t rate)
{
	return rate == VRT_RATE_4BIT_HZ ? VRT_FMT_SIZE_4BIT : VRT_FMT_SIZE_8BIT;
}

/** The windows of the 4 bit items: bits [lsb+3:lsb] of the receiver's 10 bit values (the library's ESP_SDR_DIAG16_LSB_MIN, _MAX), and "choose". */
#define VRT_LSB_MIN  2
#define VRT_LSB_MAX  6
#define VRT_LSB_AUTO (-1)

/** Where the window of a start came from (`vrt status`). */
enum vrt_lsb_src {
	/** fixed by the policy for the automatic gain (CONFIG_APP_VRT_RX80_LSB_AGC) */
	VRT_LSB_FROM_AGC,
	/** the library's estimate from a burst at the start, plus VRT_LSB_MARGIN steps (a fixed gain) */
	VRT_LSB_FROM_LEVEL,
	/** pinned by `vrt lsb N` */
	VRT_LSB_FROM_PIN,
};

/** The steps of margin over the level's estimate with a fixed gain: the signal is bursty (2.4 GHz band), the estimate is of a moment. */
#define VRT_LSB_MARGIN 1

/**
 * The window of an 80 MS/s start (user decision 2026-12-01, policy B): with the automatic gain a fixed one, @p agc_lsb (the
 * AGC keeps the level at one place, the measured spread is 35 to 40 counts of the 10 bits: the window of lsb 5 is 16 steps of
 * 32 counts, -256 to 224, a value beyond wraps, it does not saturate, so too small a window costs more than too large a one); with a
 * fixed gain the library's own choice from a burst at the start plus VRT_LSB_MARGIN, capped at VRT_LSB_MAX; a window pinned by
 * the shell (@p pin, VRT_LSB_MIN to VRT_LSB_MAX, else none) wins over both. Returns where it comes from.
 *
 * @param[out] lsb The window for esp_sdr_diag16_cfg::lsb: a value, or VRT_LSB_AUTO (choose from the level).
 * @param[out] margin esp_sdr_diag16_cfg::lsb_margin: steps to add to the level's choice (0 when lsb is a value).
 */
static inline enum vrt_lsb_src vrt_lsb_policy(bool agc, int pin, int agc_lsb, int *lsb, unsigned int *margin)
{
	if (pin >= VRT_LSB_MIN && pin <= VRT_LSB_MAX) {
		*lsb = pin;
		*margin = 0U;
		return VRT_LSB_FROM_PIN;
	}
	if (agc) {
		*lsb = agc_lsb < VRT_LSB_MIN ? VRT_LSB_MIN : agc_lsb > VRT_LSB_MAX ? VRT_LSB_MAX : agc_lsb;
		*margin = 0U;
		return VRT_LSB_FROM_AGC;
	}
	*lsb = VRT_LSB_AUTO;
	*margin = VRT_LSB_MARGIN;
	return VRT_LSB_FROM_LEVEL;
}

/** Time of the next sample, from the sample index and the exact sample rate. */
struct vrt_clock {
	uint32_t rate;
	/** Picoseconds a sample lasts when that is a whole number (rates dividing 10^12), else 0. */
	uint32_t ps_unit;
	/** Index of the next sample. */
	uint64_t index;
	/** index / rate and index % rate, kept up to date without dividing. */
	uint32_t sec;
	uint32_t sub;
};

/** Start the clock at a sample index (one 64 bit division). */
void vrt_clock_seek(struct vrt_clock *clock, uint32_t rate, uint64_t index);

/** Move on n samples, n below the rate. */
void vrt_clock_advance(struct vrt_clock *clock, uint32_t count);

/** Picoseconds past the last whole second, exact: floor(sub * 10^12 / rate). */
uint64_t vrt_clock_ps(const struct vrt_clock *clock);

/**
 * Bytes of sample data in a packet for a link MTU: whole 32-bit words, so whole pairs of samples,
 * all that fits next to the IP and UDP headers, the VRT header and the trailer.
 */
size_t vrt_payload_bytes(unsigned int mtu, bool ipv6);

/** Packet size in 32-bit words for a payload of this many bytes, trailer included. */
static inline uint16_t vrt_packet_words(size_t payload_bytes)
{
	return (uint16_t)((VRT_DATA_HDR_BYTES + payload_bytes + VRT_TRAILER_BYTES) / 4U);
}

/** Write the 20 header bytes of a signal data packet with stream ID and trailer. */
void vrt_data_header(uint8_t *out, uint32_t stream_id, uint8_t count, uint16_t words,
		     uint32_t sec, uint64_t picoseconds);

/** The trailer word (big endian bytes with vrt_put_trailer) for these indicators. */
uint32_t vrt_trailer_word(bool agc, bool over_range, bool sample_loss);

void vrt_put_trailer(uint8_t *out, uint32_t word);

/**
 * Does any byte of the payload sit at full scale (0x7f or 0x80)? Looks at one 32-bit word in
 * every `stride` (1 for all of them).
 */
bool vrt_clipped(const uint8_t *payload, size_t bytes, unsigned int stride);

/**
 * The over-range indicator of a packet's trailer: vrt_clipped() for 8 bit items, never set for 4 bit ones. A 4 bit
 * item is a window of 4 of the 10 bits of the receiver's value (bits [lsb+3:lsb]), which wraps: a value above the
 * window comes out as a small one of the other sign, and what the nibbles show of the top (0x7, 0x8) is only
 * the top of the window, which noise reaches in most packets. Nothing in the nibbles tells that the receiver's value
 * was beyond the window, so the indicator stays clear (the trailer's over-range enable bit stays set, the indicator
 * says "not over range"). Which window the items are (lsb) is the shell's `vrt status`, not a VITA field.
 */
bool vrt_over_range(const uint8_t *payload, size_t bytes, unsigned int stride, uint32_t rate);

/**
 * The settings epoch: 8 bits that go up by one at every change of a setting's value (one change at
 * a time, A to B to A is two) and stay where they are when a command sets what is already set. A
 * client reads it from the context packet of a run (CIF0 bit 16, user bits 7..0) and from the
 * query-state acknowledge, to know which settings the data belongs to. Each returns whether the
 * value changed.
 */
static inline bool vrt_set_u64(uint64_t *field, uint64_t value, uint8_t *epoch)
{
	if (*field == value) {
		return false;
	}
	*field = value;
	(*epoch)++;
	return true;
}

static inline bool vrt_set_u32(uint32_t *field, uint32_t value, uint8_t *epoch)
{
	if (*field == value) {
		return false;
	}
	*field = value;
	(*epoch)++;
	return true;
}

static inline bool vrt_set_int(int *field, int value, uint8_t *epoch)
{
	if (*field == value) {
		return false;
	}
	*field = value;
	(*epoch)++;
	return true;
}

#endif /* VRT_VRT_PKT_H_ */
