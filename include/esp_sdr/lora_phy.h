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
 *   resampler taps  129 * nt * 2 bytes, nt = 2 floor(3 fs / BW) + 2 (BW 812 kHz at 4 MS/s 8.3 kB,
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

/** Diagnostic trace events (lora_phy_cfg.trace). pos is in chip rate samples (the decimated stream,
 * the units of the receiver's window positions), a and b per event:
 *  DET         pos = Pu (first preamble window), a = preamble bin * 16 rounded, b = windows in the run
 *  SFD_FAIL    pos = Pu, a = LORA_PHY_SFD_*, b = windows walked (NO_DOWN) or tail windows (NOT_DOWN)
 *  HDR_BAD     pos = Ps, a = header symbols 0, 1 and b = symbols 2, 3 (raw values, 16 bits each,
 *              the first in the low half); followed at once by
 *  HDR_BAD2    the same pos, a = symbols 4, 5 and b = symbols 6, 7
 *  TOO_LONG    pos = Ps, a = announced symbol count, b = announced payload length
 *  DELIVER     pos = Ps, a = first two payload bytes (big endian) or -1 if shorter,
 *              b = sync_ok | crc_ok << 1 | len << 8
 *  DECODE_FAIL pos = Ps, a = symbol count, b = lora_phy_decode_symbols() return code
 *  BAD_SYNC    pos = Ps, a and b = the two sync bins * 16, rounded (the frame is dropped there)
 *  LOST        pos = samples produced so far (n_out), a = receiver state (lora_phy.c enum), b = lost_short
 * The receiver's own gap record (apps/lora) has its own event number and positions restart at 0 after
 * every GAP (the PHY stream restarts).
 * A window the ring no longer holds ends a search with LOST (the state tells where). */
enum lora_phy_trace_ev {
	LORA_PHY_EV_DET = 1,
	LORA_PHY_EV_SFD_FAIL,
	LORA_PHY_EV_HDR_BAD,
	LORA_PHY_EV_TOO_LONG,
	LORA_PHY_EV_DELIVER,
	LORA_PHY_EV_DECODE_FAIL,
	LORA_PHY_EV_BAD_SYNC,
	LORA_PHY_EV_LOST,
	LORA_PHY_EV_HDR_BAD2,
};

/** SFD_FAIL reasons. */
enum lora_phy_sfd_fail {
	/** The SFD walk ended without a downchirp window (the preamble ran out or 70000 windows). */
	LORA_PHY_SFD_NO_DOWN = 1,
	/** The best tail window is not a downchirp. */
	LORA_PHY_SFD_NOT_DOWN = 2,
};

/** Trace hook type. */
typedef void (*lora_phy_trace_fn)(void *ctx, uint8_t ev, int64_t pos, int32_t a, int32_t b);

/** Receiver configuration. */
struct lora_phy_cfg {
	/** Optional diagnostic trace (NULL = off, one test per event). Not in IRAM, no blocking. */
	lora_phy_trace_fn trace;
	void *trace_ctx;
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
	/** Rms of the input noise per component, LSB, as measured at the input (0: 13). Only sets the
	 * level at which the receiver measures the bias of its FFT kernel (fft_bias_cal). */
	double noise_rms;
	/** DC remover time constant 2^shift samples, 0 off, else 6 to 14. */
	uint8_t dc_shift;
	/** enum lora_phy_ldro. */
	uint8_t ldro;
	/** Drop frames whose two sync symbols do not match sync_word: dropped at the sync, before the header. */
	bool require_sync;
	/** History of the ring in symbols, 0 for LORA_PHY_HIST_SYMS (at least 14). */
	uint8_t hist_syms;
	/**
	 * Decimation in front of the front end: 0 or 1 off, 2 a halfband filter on the raw samples and
	 * every second one. The NCO, DC remover and gain then run at fs_hz / 2, and so does everything
	 * behind them (the ring of the front end, the resampler, the frame positions); cfo_prior_hz is
	 * still in Hz. The mix follows the filter, so the band of the signal, +-bw_hz/2 around the
	 * carrier offset, must lie within the filter's passband +-0.2156 fs_hz: needs bw_hz / 2 + max(50 kHz, |cfo_prior_hz| + 25 kHz)
	 * <= 0.2156 fs_hz (the check leaves 25 kHz of margin around the prior, 50 kHz at least; the band folded onto the
	 * passband, above 0.2844 fs_hz, is attenuated by 33 dB). lora_phy_feed() and
	 * lora_phy_fe_produce() still count input samples, the ring and lora_phy_fe_avail() the decimated
	 * ones. The output lags the input by 11 input samples (the filter's group delay).
	 */
	uint8_t fe_decim;
};

/* The halfband decimator (lib/lora/lora_phy.c, kernel lora_pie_hb): 23 taps, Q15, 12 nonzero ones at
 * the even indices and the centre. It works on blocks of at most LORA_HB_BLK input samples. */
#define LORA_HB_BLK  128U
#define LORA_HB_SCR  96U /* samples (complex) of each of the two scratch streams: even and odd input samples */
#define LORA_HB_OUTN 64U /* decimated samples a block */
/** The state of a halfband decimator and its scratch (16 byte aligned). */
struct lora_hb {
	int16_t taps[16] __attribute__((aligned(16))); /* 12 even taps, the centre, padding */
	int16_t e[2U * LORA_HB_SCR] __attribute__((aligned(16))); /* the even input samples, I and Q */
	int16_t o[2U * LORA_HB_SCR] __attribute__((aligned(16))); /* the odd ones */
	int16_t out[2U * LORA_HB_OUTN] __attribute__((aligned(16))); /* the block's output, I and Q */
	uint64_t nin; /* input samples of the epoch */
} __attribute__((aligned(16)));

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
	/** Preambles detected (runs of consistent peaks), before sync and header. */
	uint32_t detections;
	/** Preambles whose header checksum failed (false alarms). */
	uint32_t bad_header;
	/** Preambles dropped for a sync word mismatch (require_sync), before the header. */
	uint32_t bad_sync;
	/** Frames dropped because the header announces more symbols than LORA_PHY_MAX_SYMBOLS. */
	uint32_t too_long;
	/** Frames dropped because the ring no longer held the samples a window needed. */
	uint32_t overrun;
	/** The state (lora_phy.c's enum) the last overrun happened in, and the chips the ring had
	 * moved past the oldest sample the window needed (a ring too short by that many). */
	uint32_t overrun_state, overrun_short;
};

/**
 * The front end (DC remover, digital gain, NCO, IQ inversion) as a stage of its own: its state and
 * the ring of samples it writes. Inside the receiver it writes the input history; with
 * lora_phy_fe_attach() a second one, on another CPU, writes a ring that the receiver reads.
 */
struct lora_fe {
	uint64_t n; /* samples conditioned: the position in the ring */
	uint32_t nco_ph, nco_dph;
	int32_t dc_r, dc_i;
	uint32_t gain, dc_shift, chunk_max;
	bool inv;
	const int16_t *cos_tab;
	int16_t *bi, *bq;
	uint32_t size;	 /* ring size in samples, a power of two, a multiple of 8 */
	uint32_t mirror; /* the offset (samples) of a second copy of every sample, 0: none */
	int16_t *k;	 /* the vector kernel's constants, 16 byte aligned */
	uint32_t k_dph, k_g; /* the NCO step and gain k was built for (k_g 0: not built) */
	struct lora_hb *hb;  /* the halfband decimator behind the conditioning, NULL: none */
};

/**
 * The link of a front end on another CPU: a single producer, single consumer ring of conditioned
 * samples, with an epoch so that a reset never mixes old and new samples. The consumer bumps
 * `epoch` (lora_phy_reset()); the producer answers with `ack` after it has started over, and the
 * consumer sees no samples before that. Aligned to 16 bytes (the vector constants).
 */
struct lora_fe_ring {
	struct lora_fe fe; /* the producer's */
	int16_t k[64] __attribute__((aligned(16)));
	volatile uint32_t wr;	 /* samples published in the epoch ack */
	volatile uint32_t ack;	 /* the epoch the producer works in */
	volatile uint32_t rd;	 /* samples taken, in the epoch the consumer is in */
	volatile uint32_t epoch; /* the epoch the consumer wants */
} __attribute__((aligned(16)));

/** Receiver state. Fields below `private` are for lora_phy.c only. */
struct lora_phy {
	struct lora_phy_cfg cfg;
	lora_phy_frame_cb_t cb;
	void *user;
	struct lora_phy_stats stats;

	/* private */
	uint32_t N, nt1, cap, hist;
	uint32_t dec; /* cfg.fe_decim as 1 or 2 */
	double r, ns, tol, thr;
	float thr_f, tol_f, bw_f;
	/* input samples (n_pushed) the next resampler output needs */
	uint64_t rdy_at;
	const int16_t *taps1, *taps2;
	int16_t *tw;
	uint16_t *chirp;
	int16_t *fft;
	bool fbias_on;
	uint8_t fbias_k;
	uint16_t fbias_stride;
	int8_t fbias_t[256]; /* the FFT kernel's bias on the lowest fbias_k bins (storage order, I and Q) */
	/* chip ring and input history, planar (I and Q apart: the vector kernels' layout); the history
	 * is written twice (at i and i + HBUF) so that a filter window never wraps */
	int16_t *ring_i, *ring_q;
	int16_t *hbi, *hbq;
	/* the window's scratch planes and the chirp's cos and sin planes (Q15) */
	int16_t *zi, *zq, *cc, *cs;
	/* the payload's dechirp table with the frame's residual carrier offset in it (see ramp_build) */
	int16_t *rcc, *rcs;
	float ramp_cfo;
	bool ramp_ok;
	bool delta0; /* the second interpolator's phase 0 is the identity (lora_win) */
	/* the same for the down dechirp (the windows of the cells and the refinement) */
	int16_t *dcc, *dcs;
	float dramp_cfo;
	bool dramp_ok;
	int16_t *fe_k; /* the vector front end's constants */
	struct lora_hb *hb; /* the halfband decimator's state (cfg.fe_decim 2), the ring's producer uses it too */
	uint32_t nt1p; /* taps per phase of the input resampler, a multiple of 8 */
	uint32_t chunk_max; /* input samples conditioned in one go at most */
	int16_t cos_tab[1024];
	uint16_t gain;
	uint32_t wpos;
	/* resampler: input position of the next output = u_int + u_frac / 2^32 */
	int64_t u_int, step_int, hwr_int;
	uint32_t u_frac, step_frac, hwr_frac;
	uint64_t n_real, n_pushed, n_out, need_out;
	double end_chips;
	uint32_t nco_dph_prior;
	struct lora_fe fe; /* the front end into the history (the receiver's own) */
	struct lora_fe_ring *feo; /* or the ring of a front end elsewhere (lora_phy_fe_attach()) */
	uint64_t n_filled, fe_limit; /* of it: copied into the history, and readable now (epoch counts) */
	bool flush;
	int state;

	/* all positions below in chips of the chip rate stream */
	/* the search position p0 in chips: integer and Q32 fraction (no double per window) */
	int64_t p0i;
	uint32_t p0q;
	double Pu, ubin, resume, w;
	int nrun;
	double run_p[4], run_b[4];
	/* the run as DETECT collects it, without a double per window */
	int64_t run_pi[4];
	uint32_t run_pq[4];
	float run_bf[4];
	int ntail;
	float sfd_pu;		/* largest upchirp power seen in ST_SFD */
	uint32_t iter;
	struct {
		double diff, pd, nd, pu, nu, w, bd;
	} tail[7];
	double q, cfo_c, S, rho0, Ps, end_pos;
	/* payload tracker: the window of symbol k is at pay_i + k N + pay_f + e (chips) */
	float e, rho, pay_f, pay_cfo;
	int64_t pay_i;
	int cell_m, ref_it;
	/* refine() and sync_done() in steps of one window: the peaks so far */
	int rf_t, rf_nu, rf_nd, sd_ph;
	double rf_eu[11], rf_ed[2], sd_b1;
	/* lora_phy_ingest(): windows wait for lora_phy_work() */
	bool defer, pending;
	/* lora_phy_set_yield(): called inside a window of lora_phy_work() between its chunks */
	void (*yield)(void *ctx), (*yield_now)(void *ctx);
	void *yield_ctx;
	uint32_t lost_short;
	uint32_t wcount;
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
 * @param rx The receiver state to set up.
 * @param cfg The configuration, copied.
 * @param mem At least lora_phy_mem_size() bytes, 4 byte aligned, kept by the receiver.
 * @param mem_size Bytes at @p mem.
 * @param cb Called with every delivered frame.
 * @param user Passed to @p cb.
 * @return 0, or a negative errno.
 */
int lora_phy_init(struct lora_phy *rx, const struct lora_phy_cfg *cfg, void *mem, size_t mem_size,
		  lora_phy_frame_cb_t cb, void *user);

/** Forget the stream (keeps the tables), start again at sample 0. */
void lora_phy_reset(struct lora_phy *rx);

/** Feed @p n complex samples, interleaved int16 I, Q. */
void lora_phy_feed(struct lora_phy *rx, const int16_t *iq, size_t n);

/**
 * Like lora_phy_feed(), but the windows that become ready are not evaluated: the samples go into
 * the chip ring only (the front end, a few tens of cycles per sample) and lora_phy_work()
 * evaluates the windows. A live receiver ingests whatever its sample stage holds first and works
 * in between, so that the stage never overflows while a burst of windows (the frame start has
 * about 25 in a row) is evaluated. The chip ring must then hold the backlog on top of the
 * preamble it looks back on (hist_syms 24, 32 from SF9 on, hold the bursts of a frame start). The same
 * frames come out as with lora_phy_feed(); only the time they come out is later.
 */
void lora_phy_ingest(struct lora_phy *rx, const int16_t *iq, size_t n);

/**
 * The front end on another CPU. lora_phy_fe_attach() gives the receiver a ring (@p cap samples, a
 * power of two and a multiple of 8, in the two planes @p bi and @p bq) that lora_phy_fe_produce()
 * fills, and lora_phy_pump() / lora_phy_pump_ingest() empty in place of lora_phy_feed() /
 * lora_phy_ingest(). The producer may run on any CPU, from the first call after the attach on; one
 * producer, one consumer. lora_phy_reset() starts a new epoch: samples produced before are never
 * seen, and the producer starts over (DC estimate, NCO phase) at its next call. The NCO of the
 * producer stays at the prior (nothing retunes it), the consumer's windows take out the rest.
 * Without a second CPU the producer is a plain call in the same thread, and the result the same.
 */
void lora_phy_fe_attach(struct lora_phy *rx, struct lora_fe_ring *r, int16_t *bi, int16_t *bq,
			uint32_t cap);
void lora_phy_fe_detach(struct lora_phy *rx);
/** Producer: condition up to @p n samples from @p iq into the ring; how many were taken (fewer when the ring is full).
 * Both counts are input samples; with cfg.fe_decim 2 the ring (and lora_phy_fe_avail()) counts half as many. */
uint32_t lora_phy_fe_produce(struct lora_phy *rx, const int16_t *iq, uint32_t n);
/** Consumer: the samples in the ring (0 right after a reset until the producer has started over). */
uint32_t lora_phy_fe_avail(const struct lora_phy *rx);
/** Consumer: up to @p max of them like lora_phy_feed() (windows run) or lora_phy_ingest(); how many were taken. */
size_t lora_phy_pump(struct lora_phy *rx, size_t max);
size_t lora_phy_pump_ingest(struct lora_phy *rx, size_t max);

/**
 * Evaluate the next window (or the states of the frame start that need none) of the stream
 * ingested so far.
 *
 * @return true if another window is ready: call it again when the stage is empty; false if the
 *         receiver waits for more samples
 */
bool lora_phy_work(struct lora_phy *rx);

/**
 * A function lora_phy_work() calls between the chunks of one window (a window of SF12 takes
 * longer than the input stage holds). It may call lora_phy_slack() and lora_phy_ingest() and
 * nothing else of the receiver, and must ingest only while the slack covers the block (the chips
 * it makes plus the next window): the caller works exactly when the slack is low, and a block
 * ingested then overwrites what the state looks back at. NULL: none.
 */
void lora_phy_set_yield(struct lora_phy *rx, void (*fn)(void *ctx), void *ctx);

/**
 * Chips the ring can still take before it overwrites what the receiver's state looks back at (the
 * 14 symbols of a preamble that may be a frame start, the 11 cells of the refinement, then only
 * the window of the next symbol): below the next block, evaluate windows before ingesting more.
 * Negative: already overrun.
 */
int32_t lora_phy_slack(const struct lora_phy *rx);

/** End of the stream: decide what is left (a frame that is complete up to zeros). With cfg.fe_decim 2
 * and no ring attached, the halfband's tail is pushed out first (12 input samples of the DC estimate, which
 * the conditioning maps to about zero). With a ring attached (the front end on the other CPU) the last
 * 5.5 samples still in the filter are not delivered. */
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

/**
 * The memory as two regions: @p hot holds what every window and every input sample touches
 * (resampler taps, interpolator taps, twiddles, chirp phases, FFT buffer, input history), @p ring
 * the chip ring (4 bytes * (hist_syms * N + 64)). lora_phy_mem_size() is hot + ring + 16.
 * @return 0 and the two sizes, or -EINVAL.
 */
int lora_phy_mem_split(const struct lora_phy_cfg *cfg, size_t *hot, size_t *ring);

/** The regions of the receiver's memory, in the order of what a sample or a window touches most. */
enum lora_phy_region {
	/** Input history (two planes, mirrored), front end constants, window scratch: every input sample. */
	LORA_REG_HIST,
	/** Resampler taps (129 rows): one row an output. */
	LORA_REG_TAPS,
	/** FFT buffer: log2 N passes a window. */
	LORA_REG_FFT,
	/** FFT twiddles: read once a butterfly, small steps through the table. */
	LORA_REG_TW,
	/** Interpolator taps (one row a window), chirp phases, dechirp tables (one pass a window). */
	LORA_REG_COLD,
	/** The chip ring, 4 bytes * (hist_syms * N + 64): one write a chip, one read a window. */
	LORA_REG_RING,
	LORA_REG_COUNT,
};

/**
 * The memory as separate regions, for a caller that has fast internal RAM for only some of it.
 * Each size includes 16 bytes the receiver uses to align the region. lora_phy_mem_split() is the
 * first five regions in one and the ring.
 * @return 0 and the sizes, or -EINVAL.
 */
int lora_phy_mem_regions(const struct lora_phy_cfg *cfg, size_t size[LORA_REG_COUNT]);

/** lora_phy_init() with the regions of lora_phy_mem_regions() (each 4 byte aligned, any place). */
int lora_phy_init_regions(struct lora_phy *rx, const struct lora_phy_cfg *cfg,
			  void *const base[LORA_REG_COUNT], const size_t size[LORA_REG_COUNT],
			  lora_phy_frame_cb_t cb, void *user);

/** lora_phy_init() with the two regions of lora_phy_mem_split(), each 4 byte aligned. */
int lora_phy_init_split(struct lora_phy *rx, const struct lora_phy_cfg *cfg, void *hot_mem,
			size_t hot_size, void *ring_mem, size_t ring_size, lora_phy_frame_cb_t cb,
			void *user);

/** Profile of a build with LORA_PHY_PROF: CCOUNT cycles by part (self time), windows by state. */
enum lora_phy_prof_id {
	/** Input conditioning, the polyphase resampler. */
	LORA_PROF_FRONT,
	/** Window: second interpolator and dechirp. */
	LORA_PROF_WIN,
	/** The FFT. */
	LORA_PROF_FFT,
	/** Peak search. */
	LORA_PROF_PEAK,
	/** State logic and the rest of lora_phy_feed(). */
	LORA_PROF_REST,
	LORA_PROF_N
};

struct lora_phy_prof {
	uint64_t cycles[LORA_PROF_N];
	/** Windows computed per receiver state (detect, sfd, sfd_fin, cell, ref, payload, done). */
	uint32_t windows[8];
	/** Inside the front end: the conditioning (fe_block), the resampler outputs (rs_produce, the
	 * wake-ups of the state machine excluded), and the chunks the input was cut into. */
	uint64_t fe_cycles, rs_cycles, chunks, outputs;
};

extern struct lora_phy_prof lora_phy_prof;
/** Cycles of one peak search over a spectrum of n bins (x is changed), a bench probe of a LORA_PHY_PROF build. */
uint32_t lora_phy_peak_probe(int16_t *x, uint32_t n, uint32_t reps, bool terr, float need, float *sink);

/** Clear the profile (a no-op without LORA_PHY_PROF). */
void lora_phy_prof_reset(void);

/** The input gain (Q8) that brings @p rms_in (LSB per component) to @p target. */
uint16_t lora_phy_gain_for(double rms_in, double target);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* ESP_SDR_LORA_PHY_H_ */
