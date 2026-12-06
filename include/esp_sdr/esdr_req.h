/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The vendor requests of the osmosdr protocol (esdr_proto.h) as the three backends take them: the
 * app on the S3, on the S31 (high speed) and osmosdr (serial variant). The core decodes a request,
 * checks its length and value against the backend's caps, and either answers it itself or calls
 * the backend's op with the checked value. What the radio does stays the backend's: the settings it
 * keeps, the change tracking, the post-success actions (ring stop, wake-ups, replan) and the
 * requests only it has (esdr_req_ops.out_other / in_other).
 *
 * Decided here, per request (E = -EINVAL, N = -ENOTSUP; the USB backends stall on either, only
 * the serial link carries the errno, so a refusal has the serial backend's errno):
 *
 *   OUT request       core checks                               op (NULL: what happens)
 *   RESET             none                                      reset (N)
 *   SET_MODE          OFF|F_DRAIN is OFF with caps.mode_drain;  set_mode (N)
 *                     not in caps.modes: N
 *   SET_FREQ          len 8, esdr_freq_ok, else E               set_freq (N)
 *   SET_SAMPLE_RATE   len 4, rounded by caps.rate_list, else    set_rate (N)
 *                     the ladder rate_max_hz, rate_count
 *   SET_RX_GAIN       AUTO or <= caps.rx_gain_max, else E       set_rx_gain (N)
 *   SET_TX_GAIN       <= caps.tx_gain_max, else E               set_tx_gain (0 for value 0, else N)
 *   SET_BANDWIDTH     len 4                                     set_bandwidth (N)
 *   SET_FORMAT        BIT(value) in caps.formats, else E        set_format (0: nothing to keep)
 *   SET_FREQ_CORR     len 4; with caps.freq_corr_max_ppb        set_freq_corr (N)
 *                     the range +-max, else E
 *   SET_OPTIONS       value & caps.options_mask                 set_options (0)
 *   SET_DIGITAL_GAIN  esdr_dgain_ok, else E                     set_dgain (DEFAULT or 0: 0, else N)
 *   SET_CAL           cal_begin, then esdr_cal_set              cal_begin (N: no calibration);
 *                                                               a failing cal_begin ends it
 *   any other         none                                      out_other (N)
 *
 *   IN request        reply
 *   GET_INFO          esdr_info_init from caps, caps.info_freq_* if nonzero, caps.info_caps and
 *                     ESDR_CAP_RATE_LIST with a rate_list; MIN(max, sizeof) bytes
 *   GET_RATES         caps.rate_list: MIN(max / 4, rate_list_n) LE32 rates; without it N
 *   GET_STATE         get_state fills a zeroed struct (N without the op); MIN(max, sizeof) bytes
 *   GET_STATS         get_stats returns them (N without the op); MIN(max, sizeof) bytes
 *   GET_TEMP          esp_sdr_get_temp_dc (its error first), then max < 2: E, else 2 bytes LE
 *   GET_CAL           esdr_cal_get
 *   any other         in_other (N)
 *
 * Concurrency: the core takes no lock, never blocks and keeps no state. The backend calls it inside
 * the lock it holds for requests today (the S3's spinlock around the whole OUT switch). Its ops
 * record what changed, and the backend acts on that after the call, whatever the return: the S31
 * replans after SET_CAL even when esdr_cal_set fails, but not for a request the core accepted
 * without an op (SET_FORMAT 8). Every op runs in the caller's context, so on the S3 it must not
 * block.
 *
 * The caps may change between calls. A backend whose limits are read live (the serial one reads
 * esp_sdr_rx_gain_max() from a register on every request) either refreshes the field before each
 * esdr_req_out / esdr_req_in call, or leaves the caps const and gives the ops rx_gain_max /
 * tx_gain_max, which the core calls for the limit instead of the field (no caps copy on the stack
 * or in RAM).
 */

#ifndef ESDR_REQ_H_
#define ESDR_REQ_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <esp_sdr/esdr_proto.h>

/* What the backend's radio takes; set before the first request, may change at run time. */
struct esdr_req_caps {
	/* Receive rates: the ladder esdr_rate_round(rate_max_hz, rate_count) ... */
	uint32_t rate_max_hz;
	uint8_t rate_count;
	/* ... or, with rate_list, the list (fastest first; esdr_rate_round_list, GET_RATES). */
	const uint32_t *rate_list;
	uint8_t rate_list_n;
	uint16_t rx_gain_max, tx_gain_max;
	/* GET_INFO's tuning range; 0: what esdr_info_init gives. */
	uint64_t info_freq_min_hz, info_freq_max_hz;
	/* ESDR_CAP_* (ESDR_CAP_RATE_LIST is added with a rate_list). */
	uint32_t info_caps;
	/* GET_INFO's firmware string, with the version. */
	const char *firmware;
	/* SET_MODE takes the modes BIT(ESDR_MODE_x) (the mode numbers are below 32). */
	uint32_t modes;
	/* OFF with ESDR_MODE_F_DRAIN is OFF (S31, serial); else the request is refused (S3). */
	bool mode_drain;
	/* SET_FORMAT takes BIT(bits) for bits 4, 8, 16. */
	uint32_t formats;
	/* SET_FREQ_CORR range +-ppb; 0: none. */
	int32_t freq_corr_max_ppb;
	/* SET_OPTIONS keeps these bits. */
	uint32_t options_mask;
};

/* Every op: 0 or -errno. A NULL op is described in the table above. */
struct esdr_req_ops {
	int (*reset)(void *ctx);
	/* A mode of caps.modes (F_DRAIN already handled). */
	int (*set_mode)(void *ctx, uint16_t mode);
	/* esdr_freq_ok. */
	int (*set_freq)(void *ctx, uint64_t hz);
	/* Already rounded. */
	int (*set_rate)(void *ctx, uint32_t hz);
	/* ESDR_GAIN_AUTO or at most caps.rx_gain_max. */
	int (*set_rx_gain)(void *ctx, uint16_t gain);
	int (*set_tx_gain)(void *ctx, uint16_t gain);
	int (*set_bandwidth)(void *ctx, uint32_t hz);
	int (*set_format)(void *ctx, uint8_t bits);
	int (*set_freq_corr)(void *ctx, int32_t ppb);
	/* Masked with caps.options_mask. */
	int (*set_options)(void *ctx, uint32_t opts);
	/* esdr_dgain_ok. */
	int (*set_dgain)(void *ctx, uint16_t db);
	/* Before esdr_cal_set: the S31 replans the stream, the serial backend marks the radio dirty. */
	int (*cal_begin)(void *ctx);
	void (*get_state)(void *ctx, struct esdr_state *st);
	/* The statistics as they are now (no copy on the caller's stack); NULL: refused. */
	const struct esdr_stats *(*get_stats)(void *ctx);
	/* The limits read live: when set, used instead of caps.rx_gain_max / tx_gain_max. */
	uint16_t (*rx_gain_max)(void *ctx);
	uint16_t (*tx_gain_max)(void *ctx);
	/* A request the core does not know; return what the USB glue returns. */
	int (*out_other)(void *ctx, uint8_t req, uint16_t value, const uint8_t *data, uint16_t len);
	int (*in_other)(void *ctx, uint8_t req, uint16_t value, uint8_t *buf, uint16_t max);
};

struct esdr_req_ctx {
	const struct esdr_req_ops *ops;
	const struct esdr_req_caps *caps;
	void *ctx;
};

/* ESDR_REQ_x of the OUT direction: 0 or -errno. */
int esdr_req_out(const struct esdr_req_ctx *req_ctx, uint8_t req, uint16_t value,
		 const uint8_t *data, uint16_t len);

/* An IN request: the reply's length (at most max) or -errno. */
int esdr_req_in(const struct esdr_req_ctx *req_ctx, uint8_t req, uint16_t value, uint8_t *buf,
		uint16_t max);

/* The LO of a host frequency under a crystal correction (S31, serial). */
struct esdr_lo_split {
	/* The nearest MHz of the corrected frequency, and the rest in kHz (either sign). */
	uint32_t mhz;
	int32_t khz;
	/* The correction in Hz (truncated), to add back for the host's scale. */
	int64_t corr_hz;
};

/*
 * A fast crystal puts the LO high: freq_hz - freq_hz * ppb / 1e9 in int64, the MHz rounded to the nearest
 * and the rest in kHz, half away from zero.
 */
void esdr_lo_split(uint64_t freq_hz, int32_t ppb, struct esdr_lo_split *out);

#endif /* ESDR_REQ_H_ */
