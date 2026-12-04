/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief Soft LoRa receiver (SX1280 2.4 GHz style), portable C.
 *
 * SF5 to SF12, BW 203, 406, 812 and 1625 kHz (any BW with fs >= BW), explicit header, CR 4/5 to
 * 4/8, payload CRC. No Zephyr dependency, the PHY core builds for the host.
 *
 * The coding chain (whitening, Hamming, interleaver, Gray map, header and payload CRC, the SF5/6
 * and low data rate rules) is bit exact with apps/lora/tools/lora_ref.py: the unit test checks
 * generated vectors in both directions. The front end is NOT bit exact with it: it is the int16
 * design "B hw=3" (Q15 taps, int16 FFT scaled by 1/2 per stage), and the unit test compares the
 * demodulated chirp values of recordings with those of lora_ref.py's ideal receiver (Kaiser beta 8,
 * half width 3 chips) and bounds the differences.
 *
 * Front end, per input sample (fs, any rate from 1 BW up; 4 MS/s, and 2 MS/s for BW up to 812 kHz,
 * are the design points): optional DC remover, digital gain (Q8, saturating), the fs rate NCO that
 * removes the carrier offset (prior, and after the sync the estimate of the frame), the IQ
 * inversion, then one polyphase windowed sinc resampler (Kaiser beta 8, cutoff BW / 2, 6 chip
 * span, 128 phases, Q15 taps) to exactly the chip rate. Each input sample is resampled once; the
 * chip rate samples (one per chip, N = 2^SF per symbol) go into a ring that holds
 * LORA_PHY_HIST_SYMS symbols, enough to revisit the preamble after the sync is found. A symbol
 * window at a fractional chip position P is read from that ring through a second, short (14 tap,
 * 128 phase, Kaiser beta 8, cutoff BW / 2, half width 6 chips) interpolator, dechirped with a Q15 phasor (chirp plus the carrier offset ramp) and
 * transformed by a radix 2 int16 FFT; the argmax is the symbol. float and double are used only at
 * init and once per window (positions, peak interpolation).
 *
 * Residual window misalignment: the window must sample the chirp at P + k, with the fold of the
 * chirp on the sample grid: a bare phase ramp for the fractional part of P would leave a phase
 * step of 2 pi frac(P) at the fold and lose the peak near frac(P) = 1/2, hence the interpolator. Its
 * passband droop at the band edge comes on top of the resampler's, a little more bias of the peak
 * position than lora_ref.py's single resampler has; the payload tracker is fed with the timing error
 * of lora_ref.timing_err (peak and neighbour sum, unbiased for every symbol), with which long frames
 * keep lock at any offset. The
 * carrier offset removed in the NCO after the sync reaches the ring a few chips late (the filter
 * span): the samples between the retune and the first payload window (at least a quarter symbol
 * at SF7 and up, two symbols at SF5 and SF6) are not used by payload windows, but the first chips
 * after the retune see a mixed offset. Before the sync, preamble windows are dechirped with the
 * carrier offset ramp only, so a prior is needed when the carrier is farther than about BW / 4
 * from the center, and a large offset loses some SNR at the band edges (the BW / 2 filter).
 *
 * Frame detection and tracking follow lora_ref.Demod: a run of preamble windows with one peak
 * bin, the walk to the two downchirps, coarse carrier and timing offset from the up and down
 * bins, a refinement over aligned preamble cells, the sync word check, then symbol demodulation
 * with a first order timing tracker and a sample clock drift term. The header checksum rejects
 * false preambles.
 *
 * Memory (lora_phy_mem_size(), caller allocated, plus sizeof(struct lora_phy) of about 10 kB):
 *   resampler taps  129 * nt * 2 bytes, nt = ceil(6 fs / BW) + 2 (BW 812 kHz at 4 MS/s 8.3 kB,
 *                   BW 406 16 kB, BW 203 31 kB; half of that at 2 MS/s)
 *   interpolator    129 * 14 * 2 = 3.6 kB, input history 2 kB
 *   FFT             buffer 4 N (16 byte aligned inside the memory, 16 bytes of slack are
 *                   counted), twiddles 2 N, chirp phases 2 N bytes (N = 2^SF: 32 kB at SF12)
 *   chip ring       4 bytes * (hist_syms * N + 64), hist_syms 16 by default: 262 kB at SF12, 33 kB
 *                   at SF8, independent of fs and BW
 * The symbols of the longest frame (832) are inside struct lora_phy and struct lora_phy_frame.
 *
 * Streaming: lora_phy_feed() takes blocks of any length, a frame comes out through the callback
 * as soon as its last symbol is in. lora_phy_flush() marks the end of the stream (zero samples
 * behind it, like the array end of the reference).
 */

#ifndef ESP_SDR_LORA_PHY_H_
#define ESP_SDR_LORA_PHY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @addtogroup lora_phy
 * @{
 */

/** Longest payload. */
#define LORA_PHY_MAX_PAYLOAD 255
/** Most chirp symbols of a frame after the SFD (SF5, CR 4/8, 255 bytes). */
#define LORA_PHY_MAX_SYMBOLS 832
/** Symbols of chip rate history the ring holds (default of lora_phy_cfg.hist_syms, at least 14). */
#define LORA_PHY_HIST_SYMS 16
/** Most taps of one resampler phase (fs / BW up to 41). */
#define LORA_PHY_MAX_TAPS 256
/** Fractional sample phases of the resampler. */
#define LORA_PHY_PHASES 128

/** Low data rate optimisation. */
enum lora_phy_ldro {
	/** SX1280 rule: on from SF11. */
	LORA_LDRO_AUTO = 0,
	LORA_LDRO_OFF = 1,
	/** Not for SF5 and SF6. */
	LORA_LDRO_ON = 2,
};

/** Receiver configuration. */
struct lora_phy_cfg {
	/** Spreading factor, 5 to 12. */
	uint8_t sf;
	/** Bandwidth in Hz (203125, 406250, 812500, 1625000). */
	double bw_hz;
	/** Input sample rate in Hz, at least bw_hz, at most about 40 bw_hz. */
	double fs_hz;
	/** Sync word byte (0x12 private network). */
	uint8_t sync_word;
	/** The recordings of the SX1280 through this receiver have the spectrum mirrored: true. */
	bool iq_inverted;
	/** Carrier offset known beforehand (the stream is mixed down by it), Hz. */
	double cfo_prior_hz;
	/** Input gain, Q8 (256 is 1.0), up to 32767. 0 means 256. Aim at 1500 to 6000 LSB rms. */
	uint16_t gain_q8;
	/** DC remover time constant 2^shift samples, 0 off. */
	uint8_t dc_shift;
	/** enum lora_phy_ldro. */
	uint8_t ldro;
	/** Drop frames whose two sync symbols do not match sync_word. */
	bool require_sync;
	/** History of the ring in symbols, 0 for LORA_PHY_HIST_SYMS (at least 14). */
	uint8_t hist_syms;
};

/** A received frame. */
struct lora_phy_frame {
	uint8_t payload[LORA_PHY_MAX_PAYLOAD];
	uint8_t len;
	uint8_t sf;
	/** Coding rate 1..4 for 4/5..4/8, from the header. */
	uint8_t cr;
	/** The header says the payload has a CRC. */
	bool crc_present;
	/** The CRC matched (true if there is no CRC). */
	bool crc_ok;
	/** The two sync symbols matched the configured sync word. */
	bool sync_ok;
	/** Hamming code errors seen (corrected at 4/7 and 4/8). */
	uint16_t nibble_errors;
	/** Carrier offset, Hz, sign as the reference reports it (input domain). */
	float cfo_hz;
	/** Sample clock offset tracked over the frame, ppm. */
	float sfo_ppm;
	/** Median of the per symbol SNR estimates, dB in the bandwidth. */
	float snr_db;
	/** Raw chirp values of the header and payload symbols (before Gray, deinterleaver, Hamming). */
	uint16_t nsyms;
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	/** Stream sample index of the first SFD downchirp and just after the last symbol. */
	uint64_t start_sample;
	uint64_t end_sample;
};

/** Called for each frame with a valid header. */
typedef void (*lora_phy_frame_cb_t)(const struct lora_phy_frame *f, void *user);

/** Coding chain result of lora_phy_decode_symbols(). */
struct lora_phy_decoded {
	bool header_ok;
	uint8_t len;
	uint8_t cr;
	bool crc_present;
	bool crc_ok;
	uint16_t nibble_errors;
	uint8_t payload[LORA_PHY_MAX_PAYLOAD];
};

/* ------------------------------------------------------------------ coding chain */

/** Words per interleaver block of the header: SF for SF5 and SF6, else SF - 2. */
static inline uint8_t lora_phy_sf_first(uint8_t sf)
{
	return sf < 7 ? sf : (uint8_t)(sf - 2);
}

/** true if the low data rate optimisation is on for @p ldro at @p sf. */
static inline bool lora_phy_ldro_on(uint8_t sf, enum lora_phy_ldro ldro)
{
	return ldro == LORA_LDRO_AUTO ? sf >= 11 : ldro == LORA_LDRO_ON;
}

/** false for the combinations the coding chain does not define (LDRO on at SF5 and SF6). */
static inline bool lora_phy_ldro_valid(uint8_t sf, enum lora_phy_ldro ldro)
{
	return ldro <= LORA_LDRO_ON && !(sf < 7 && ldro == LORA_LDRO_ON);
}

/** Symbols after the SFD of a frame (header block included), as payload_symbol_count(). */
size_t lora_phy_symbol_count(size_t len, uint8_t sf, uint8_t cr, bool crc, enum lora_phy_ldro ldro);

/**
 * Payload bytes to chirp values (0..2^SF-1) of the header and payload symbols, explicit header.
 * @return the number of symbols, or a negative errno (len over 255, bad SF, CR or LDRO, @p max too
 * small).
 */
int lora_phy_encode(const uint8_t *payload, size_t len, uint8_t sf, uint8_t cr, bool crc,
		    enum lora_phy_ldro ldro, uint16_t *syms, size_t max);

/**
 * Chirp values back to a payload (explicit header: it decides length, CR and CRC).
 * @return 0 decoded, 1 the header is invalid (checksum, CR), -ENODATA too few symbols, -EINVAL bad
 * SF or LDRO.
 */
int lora_phy_decode_symbols(const uint16_t *syms, size_t n, uint8_t sf, enum lora_phy_ldro ldro,
			    struct lora_phy_decoded *out);

/** The header checksum of the first three nibbles. */
uint8_t lora_phy_header_checksum(uint8_t n0, uint8_t n1, uint8_t n2);

/** The CRC16 field of a payload (sent low byte first). */
uint16_t lora_phy_payload_crc(const uint8_t *payload, size_t len);

/* ------------------------------------------------------------------ receiver */

/** Counters since lora_phy_reset(). */
struct lora_phy_stats {
	/** Frames delivered. */
	uint32_t frames;
	/** Preambles whose header checksum failed (false alarms). */
	uint32_t bad_header;
	/** Frames dropped for a sync word mismatch (require_sync). */
	uint32_t bad_sync;
	/** Frames dropped because the header announces more symbols than LORA_PHY_MAX_SYMBOLS. */
	uint32_t too_long;
	/** Frames dropped because the ring no longer held the samples a window needed. */
	uint32_t overrun;
};

/** Receiver state. Fields below `private` are for lora_phy.c only. */
struct lora_phy {
	struct lora_phy_cfg cfg;
	lora_phy_frame_cb_t cb;
	void *user;
	struct lora_phy_stats stats;

	/* private */
	uint32_t N, nt1, cap, hist;
	double r, ns, tol, thr;
	const int16_t *taps1, *taps2;
	int16_t *tw;
	uint16_t *chirp;
	int16_t *fft;
	int16_t *ring;
	int16_t *hbuf;
	int16_t cos_tab[1024];
	uint16_t gain;
	uint32_t wpos;
	/* resampler: input position of the next output = u_int + u_frac / 2^32 */
	int64_t u_int, step_int, hwr_int;
	uint32_t u_frac, step_frac, hwr_frac;
	uint64_t n_real, n_pushed, n_out, need_out;
	double end_chips;
	uint32_t nco_ph, nco_dph, nco_dph_prior;
	int32_t dc_r, dc_i;
	bool flush;
	int state;

	/* all positions below in chips of the chip rate stream */
	double p0, Pu, ubin, resume, w;
	int nrun;
	double run_p[4], run_b[4];
	int ntail;
	uint32_t iter;
	struct {
		double diff, pd, nd, pu, nu, w, bd;
	} tail[7];
	double q, cfo_c, S, rho0, Ps, e, rho, end_pos;
	int cell_m, ref_it;
	bool sync_ok;
	uint32_t k, total;
	uint16_t syms[LORA_PHY_MAX_SYMBOLS];
	float snr[LORA_PHY_MAX_SYMBOLS];
	double cfo_hz_out;
};

/** Bytes of memory lora_phy_init() needs for @p cfg, 0 if the configuration is invalid. */
size_t lora_phy_mem_size(const struct lora_phy_cfg *cfg);

/**
 * Initialise a receiver.
 * @param mem At least lora_phy_mem_size() bytes, 4 byte aligned, kept by the receiver.
 * @return 0, or a negative errno.
 */
int lora_phy_init(struct lora_phy *rx, const struct lora_phy_cfg *cfg, void *mem, size_t mem_size,
		  lora_phy_frame_cb_t cb, void *user);

/** Forget the stream (keeps the tables), start again at sample 0. */
void lora_phy_reset(struct lora_phy *rx);

/** Feed @p n complex samples, interleaved int16 I, Q. */
void lora_phy_feed(struct lora_phy *rx, const int16_t *iq, size_t n);

/** End of the stream: decide what is left (a frame that is complete up to zeros). */
void lora_phy_flush(struct lora_phy *rx);

/** The counters. */
static inline const struct lora_phy_stats *lora_phy_stats(const struct lora_phy *rx)
{
	return &rx->stats;
}

/**
 * Batch wrapper: the frames of an array of @p n samples. Resets the receiver, feeds the samples
 * in blocks of @p block samples (0 for all at once), flushes.
 * @return the frames stored in @p out (at most @p max).
 */
size_t lora_phy_decode_buffer(struct lora_phy *rx, const int16_t *iq, size_t n, size_t block,
			      struct lora_phy_frame *out, size_t max);

/** The input gain (Q8) that brings @p rms_in (LSB per component) to @p target. */
uint16_t lora_phy_gain_for(double rms_in, double target);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* ESP_SDR_LORA_PHY_H_ */
