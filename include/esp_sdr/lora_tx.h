/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Soft LoRa transmitter: the baseband waveform of one frame as int16 I/Q, portable C, no Zephyr
 * dependency beyond struct esp_sdr_iq16. The frame layout and the chirp convention are those of
 * modulate() in apps/lora/tools/lora_ref.py: preamble upchirps, two sync chirps (the sync word
 * nibbles shifted left by 3), 2.25 downchirps, two extra upchirps at SF5 and SF6, then the header
 * and payload symbols of lora_phy_encode().
 *
 * Synthesis: the phase is an integer accumulator (a fraction of a turn, 32 bits in the per sample
 * loop) driven by a frequency word that is stepped by a constant per chirp (the chirp rate), so
 * the loop has no division and no floating point. Every 256 samples the accumulator and the
 * frequency word are recomputed in closed form from 64 bit per chirp constants, which keeps the
 * rounding of the 32 bit loop from accumulating. The chirp phase is evaluated at the exact time
 * of each sample (bandwidth over sample rate need not be an integer: SX1280 bandwidths at 8 MS/s),
 * and the phase is continuous across chirps because the phase of a chirp ends on a whole turn.
 * The caller owns the state (about 4 kB plus the symbols of the frame); lora_tx_render() can be
 * called with any chunk size, the samples do not depend on it.
 */

#ifndef ESP_SDR_LORA_TX_H_
#define ESP_SDR_LORA_TX_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/lora_phy.h>

/** Default sync word (private network). */
#define LORA_TX_SYNC_DEFAULT 0x12
/** Default number of programmed preamble upchirps. */
#define LORA_TX_PREAMBLE_DEFAULT 8
/** Entries of the sine and cosine table in the state (one turn of 1024 plus three quarters). */
#define LORA_TX_TABLE_SIZE 1793

/** Configuration of a frame. Fill it with lora_tx_cfg_defaults() and change what differs. */
struct lora_tx_cfg {
	/** Spreading factor, 5 to 12. */
	uint8_t sf;
	/** Coding rate 1..4 for 4/5..4/8. */
	uint8_t cr;
	/** Append the payload CRC. */
	bool crc;
	/** enum lora_phy_ldro. */
	uint8_t ldro;
	/** Mirror the spectrum (IQ inversion of the chirps, as lora_phy_cfg.iq_inverted expects). */
	bool iq_invert;
	/** Sync word byte. */
	uint8_t sync;
	/** Programmed preamble upchirps, at least 1. */
	uint16_t preamble;
	/** Bandwidth in Hz (203125, 406250, 812500, 1625000). */
	uint32_t bw_hz;
	/** Output sample rate in Hz. */
	uint32_t fs_hz;
	/** Intermediate frequency of the carrier, Hz, added to the chirps. */
	int32_t if_hz;
	/** Carrier offset, Hz, added to if_hz (not mirrored by iq_invert, as in lora_ref.py). */
	int32_t cfo_hz;
	/** Peak amplitude of each component, 1 to 32767. */
	int16_t amp;
};

/** State of a frame in progress, set up by lora_tx_init(); the fields are private. */
struct lora_tx_state {
	/** Chirp values of the header and payload. */
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	/** Cosine at i and sine at i + 768 over one turn of 1024, scaled by the amplitude. */
	int16_t table[LORA_TX_TABLE_SIZE];
	/** 2^64 over the sample rate and over the bandwidth (reciprocals for the per chirp setup). */
	uint64_t inv_fs_q64, inv_bw_q64;
	/** Chirp advance per sample in chips and its square, and IF + CFO per sample (turns, Q64). */
	uint64_t rate_q64, rate_sq_q64, carrier_q64;
	/** The next chirp: its first sample is at sample start_sample and chip time start_rem / fs. */
	uint64_t start_rem, start_sample;
	/** Closed form of the running segment of the chirp: phase and frequency word at seg_pos. */
	uint64_t seg_phase_q64, seg_freq_q64, seg_step_q64, fold_eps_q64;
	/** Samples of the frame. */
	uint64_t total_samples;
	uint32_t bw_hz, fs_hz;
	/** Running accumulators of the sample loop (turns, Q32) and the frequency step per sample. */
	uint32_t phase, freq, step;
	/** The chirp in progress: samples, rendered, segment start, fold position, samples to resync. */
	uint32_t chirp_samples, chirp_pos, seg_pos, fold_pos, block_left;
	uint16_t preamble, nsyms, chirp_next, chirp_count;
	uint16_t sync_a, sync_b, chirp_value;
	uint8_t sf, gap;
	bool invert, chirp_down, chirp_open, chirp_negated;
};

/** Set @p cfg to SF7, BW 812500 Hz, 4 MS/s, CR 4/5, CRC on, sync 0x12, 8 preamble chirps, no
 * offsets, amplitude 16384. */
void lora_tx_cfg_defaults(struct lora_tx_cfg *cfg);

/**
 * Encode @p payload and prepare the rendering of its frame.
 * The payload is copied (as chirp values), so the buffer may go away.
 * @return the number of samples of the frame, or -EINVAL (bad SF, CR, LDRO, amplitude, preamble,
 * rates, or |if + cfo| + bw / 2 not below 0.45 fs), -EMSGSIZE (payload over LORA_PHY_MAX_PAYLOAD) or
 * the error of lora_phy_encode().
 */
int lora_tx_init(struct lora_tx_state *st, const struct lora_tx_cfg *cfg, const uint8_t *payload,
		 size_t len);

/**
 * Render the next samples of the frame.
 * @param st state of lora_tx_init()
 * @param out samples out
 * @param count room in @p out, in samples
 * @return the samples written: @p count until the frame ends, then fewer, then 0
 */
size_t lora_tx_render(struct lora_tx_state *st, struct esp_sdr_iq16 *out, size_t count);

#endif /* ESP_SDR_LORA_TX_H_ */
