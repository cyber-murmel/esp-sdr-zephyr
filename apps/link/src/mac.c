/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * CSMA/CA MAC, see mac.h. The MAC thread alternates sense slots (a short
 * capture and its power) with the work they call for:
 *
 *   busy slot   capture a full window, decode it; a data frame for us is
 *               ACKed at once (no carrier sense: the sender is waiting)
 *   quiet slot  count DIFS, then the backoff; at zero the pending frame
 *               goes on air for data_air_us
 *
 * After a transmission the sender listens up to ack_timeout_us for the ACK,
 * else doubles the contention window and contends again, up to `retries`.
 * Bank 1 holds the pending data frame (retries replay it unchanged); ACKs
 * are built into bank 0, the capture bank, once its capture is decoded.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_place.h>

#include <esp_attr.h>

#include "mac.h"
#include "ofdm.h"
#include "ofdm_frame.h"
#include "qam.h"
#include "hamming.h"
#include "rs.h"

LOG_MODULE_REGISTER(link_mac, LOG_LEVEL_INF);

#define RADIO_RATE      ESP_SDR_RATE_80MSPS
#define SENSE_SAMPLES   512U
#define WINDOW_SAMPLES  ESP_SDR_SAMPLES_MAX
/* An ACK copy plus the search margin, whole kilo-samples. */
#define ACK_WINDOW_SAMPLES                                                                 \
	MIN(((QAM_PRE_SYMS + QAM_HDR_SYMS) * QAM_SPS + QAM_SEARCH_MARGIN + 1023U) / 1024U * 1024U, \
	    (unsigned int)ESP_SDR_SAMPLES_MAX)
#define DATA_BANK       1
#define ACK_BANK        0
#define CAL_SLOTS       32
#define MAC_STACK_SIZE  6144
#define BUILD_STACK_SIZE 2048
#define RX2_STACK_SIZE   4096
#define WIN_MAX          2

BUILD_ASSERT(QAM_FRAME_MAX_SAMPLES + QAM_SEARCH_MARGIN <= WINDOW_SAMPLES);
BUILD_ASSERT((QAM_PRE_SYMS + QAM_HDR_SYMS) * QAM_SPS + QAM_SEARCH_MARGIN <= ACK_WINDOW_SAMPLES);
BUILD_ASSERT(ESP_SDR_BANKS >= 2, "the MAC needs CONFIG_ESP_SDR_BANK1");

static struct mac_cfg cfg = {
	.phy = MAC_PHY_QAM,
	.freq_mhz = CONFIG_APP_FREQ_MHZ,
	.tx_gain = CONFIG_APP_TX_GAIN,
	.rx_gain = CONFIG_APP_RX_GAIN,
	.bw_mhz = CONFIG_APP_RX_BW_MHZ,
	.cbw = CONFIG_APP_CBW,
	.avg = 8,
	.tx_lpf_a = -1,
	.tx_lpf_b = -1,
	.amp = CONFIG_APP_AMP,
	.data_air_us = CONFIG_APP_DATA_AIR_US,
	.ack_air_us = CONFIG_APP_ACK_AIR_US,
	.ack_timeout_us = CONFIG_APP_ACK_TIMEOUT_US,
	.turn_us = CONFIG_APP_TURN_US,
	.turn_retune = IS_ENABLED(CONFIG_APP_TURN_RETUNE),
	.cca_db = CONFIG_APP_CCA_DB,
	.difs = 2,
	.cw_min = 15,
	.cw_max = 255,
	.retries = 7,
};

/* Kconfig cannot express the gap: 1 to 12 MHz is below esp_sdr_rx_bandwidth_range(). */
BUILD_ASSERT(CONFIG_APP_RX_BW_MHZ <= 0 || CONFIG_APP_RX_BW_MHZ >= 13,
	     "CONFIG_APP_RX_BW_MHZ: -1, 0 or 13 to 69");

/* Pulse tables and frame buffers: above the capture bank, outside the libc heap. */
static ESP_SDR_DATA_F(STATE, qam_tx_ctx, NOINIT) struct qam_tx qam_tx_ctx;
/* ACKs are built while the data context may be busy; they are short, PSRAM will do. */
static ESP_SDR_DATA(BULK, ack_tx_ctx) struct qam_tx ack_tx_ctx;
/* Two decoders (a pair decodes on both CPUs): state here, codewords in PSRAM. */
static ESP_SDR_DATA(STATE, qam_rx_ctx) struct qam_rx qam_rx_ctx;
static ESP_SDR_DATA(STATE, qam_rx2_ctx) struct qam_rx qam_rx2_ctx;
static ESP_SDR_DATA(BULK, rx_cw) uint8_t rx_cw[2][QAM_RX_CW_BYTES];
/* Test data, only copied into the codewords: PSRAM is fast enough. */
/* User data of the frames being built: a QAM pair, or one OFDM frame. */
#define PAYLOAD_MAX                                                                                \
	(QAM_NCW_MAX * QAM_UNIT > OFDM_FRAME_CAP_MAX ? QAM_NCW_MAX * QAM_UNIT : OFDM_FRAME_CAP_MAX)
static ESP_SDR_DATA(BULK, payload) uint8_t payload[WIN_MAX][PAYLOAD_MAX];
/*
 * OFDM frames: transmit buffers for the builder, receive ones for the MAC
 * thread. The FFT buffer in internal RAM (in PSRAM a build took 20 ms), the
 * byte work in PSRAM.
 */
static struct ofdm_txbuf ofdm_tb __aligned(16) ESP_SDR_DATA(STATE, ofdm_tb);
static ESP_SDR_DATA(BULK, ofdm_txw) struct ofdm_fwork ofdm_txw, ofdm_rxw;
static ESP_SDR_DATA(BULK, ofdm_rx_data) uint8_t ofdm_rx_data[OFDM_FRAME_CAP_MAX];
/* OFDM ACKs, built by the MAC thread (the builder may be using ofdm_tb meanwhile). */
static struct ofdm_txbuf ofdm_ack_tb __aligned(16) ESP_SDR_DATA(STATE, ofdm_ack_tb);
/* The second half of an OFDM payload is demodulated on the other CPU with this worker. */
static struct ofdm_worker ofdm_wk2 __aligned(16) ESP_SDR_DATA(STATE, ofdm_wk2);

static struct mac_stats stats;
static struct k_spinlock stats_lock;
static float noise_floor = 1.0f;
static float cca_threshold = 10.0f;

/* Requests from the shell, picked up by the MAC thread. */
static K_MUTEX_DEFINE(cfg_lock);
static atomic_t cfg_dirty, cal_req;
static K_SEM_DEFINE(cal_done, 0, 1);

static struct {
	bool active;
	uint8_t dst;
	enum qam_mod mod;
	/* enum qam_fec, or an OFDM code id. */
	unsigned int fec;
	unsigned int ncw;
	unsigned int window;
	int64_t end_ms;
	uint32_t rate_kbps;
	/* Blind stream: us each frame stays on air (0: the normal MAC). */
	uint32_t stream_us;
} client, client_req;
static atomic_t client_dirty;
static int64_t client_end_ms;

/* Frames that go on air together: one, or a pair looped as one (qam_tx_build_pair()). */
struct txf {
	struct qam_hdr hdr;
	bool acked;
	/* Transmissions without an ACK for this frame. */
	unsigned int tries;
};

/* What is in flight. */
static struct {
	bool pending;
	bool wait_ack;
	unsigned int n;
	struct txf f[WIN_MAX];
	size_t len;
	/* The data bank still holds f[] (a background build may have replaced it). */
	bool built;
	/* An ACK covered only part of f[]. */
	bool partial;
	unsigned int cw;
	int backoff;
	unsigned int quiet;
	uint32_t ack_deadline;
	int64_t next_due_us;
} out;

/*
 * Per source: the highest sequence number seen and which of the 64 before it
 * arrived. Pairs may resend an older frame next to a new one, so order is
 * not monotonic; a frame that leaves the window unseen counts as lost.
 */
#define SEQ_WINDOW 64

static ESP_SDR_DATA(BULK, srcs) struct {
	bool seen;
	uint16_t max_seq;
	uint64_t got;
} srcs[256];
static uint16_t next_seq;

static atomic_t dump_req, paused, clear_req;
static K_SEM_DEFINE(pause_ack, 0, 1);
static bool pause_acked;
static K_SEM_DEFINE(dump_ready, 0, 1);
static K_SEM_DEFINE(dump_done, 0, 1);

/* Work for the paused MAC thread (link_mac_run_paused()). */
struct paused_job {
	void (*fn)(void *arg);
	void *arg;
};
static atomic_ptr_t paused_job;
static K_SEM_DEFINE(paused_done, 0, 1);
/* Set once the radio is up and the MAC thread loops; it never stops after that. */
static atomic_t mac_running;
static const uint32_t *dump_words;
static size_t dump_n;

K_THREAD_STACK_DEFINE(mac_stack, MAC_STACK_SIZE);
static struct k_thread mac_thread;

#define STAT(expr)                                                                         \
	do {                                                                               \
		k_spinlock_key_t key_ = k_spin_lock(&stats_lock);                          \
		expr;                                                                      \
		k_spin_unlock(&stats_lock, key_);                                          \
	} while (0)

static inline uint32_t now_cyc(void)
{
	return k_cycle_get_32();
}

static inline uint32_t cyc_us(uint32_t cyc)
{
	return k_cyc_to_us_floor32(cyc);
}

/* The OFDM modulation of a QAM one (data frames carry it in qam_hdr.mod). */
static enum ofdm_mod ofdm_mod_of(unsigned int qam_mod)
{
	return qam_mod == QAM_QPSK ? OFDM_QPSK : qam_mod == QAM_QAM16 ? OFDM_16QAM
		: qam_mod == QAM_QAM64 ? OFDM_64QAM : OFDM_MODS;
}

static unsigned int qam_mod_of(enum ofdm_mod mod)
{
	return mod == OFDM_QPSK ? QAM_QPSK : mod == OFDM_16QAM ? QAM_QAM16
		: mod == OFDM_64QAM ? QAM_QAM64 : QAM_MODS;
}

/* User bytes of data frame @p header with the PHY in use. */
static size_t frame_bytes(const struct qam_hdr *header)
{
	if (cfg.phy == MAC_PHY_OFDM) {
		enum ofdm_mod mod = ofdm_mod_of(header->mod);

		/* The OFDM code's id rides in the QAM header's fec field (0: RS for both). */
		return mod < OFDM_MODS ? ofdm_frame_user_bytes(link_ofdm(), mod, header->fec) : 0U;
	}
	return qam_hdr_payload_bytes(header);
}

size_t link_mac_frame_bytes_fec(enum qam_mod mod, unsigned int fec)
{
	struct qam_hdr header = {.mod = (uint8_t)mod, .fec = (uint8_t)fec, .full = 1};

	return frame_bytes(&header);
}

size_t link_mac_frame_bytes(enum qam_mod mod)
{
	struct qam_hdr header = {.mod = (uint8_t)mod, .fec = QAM_FEC_RS, .full = 1};

	return frame_bytes(&header);
}

static void calibrate(void);

static void apply_cfg(void)
{
	int ret;

	ret = esp_sdr_set_channel_bw((unsigned int)cfg.cbw);
	if (ret == 0) {
		ret = esp_sdr_set_freq(cfg.freq_mhz);
	}
	if (ret == 0) {
		ret = esp_sdr_rx_set_gain(cfg.rx_gain);
	}
	if (ret == 0) {
		ret = esp_sdr_tx_set_gain(cfg.tx_gain);
	}
	if (ret == 0) {
		ret = esp_sdr_set_turnaround(cfg.turn_us, cfg.turn_retune);
	}
	if (ret == 0) {
		ret = esp_sdr_tx_set_lpf(cfg.tx_lpf_a, cfg.tx_lpf_b);
	}
	if (ret == 0) {
		ret = cfg.bw_mhz < 0 ? esp_sdr_rx_set_lpf(ESP_SDR_RX_LPF_AUTO)
				     : esp_sdr_rx_set_bandwidth((uint32_t)cfg.bw_mhz);
	}
	if (ret != 0) {
		LOG_ERR("radio settings rejected (%d)", ret);
	}
	/* Gain, filter and frequency move the noise floor: measure it again. */
	calibrate();
	/* Sample clock tracking follows the carrier offset. */
	qam_rx_ctx.carrier_hz = (float)cfg.freq_mhz * 1e6f;
	qam_rx2_ctx.carrier_hz = qam_rx_ctx.carrier_hz;
	ofdm_carrier_hz = qam_rx_ctx.carrier_hz;
	qam_rx_ctx.avg = cfg.avg;
	qam_rx2_ctx.avg = cfg.avg;
}

/* One sense slot: power of a short capture, or a negative errno. */
static float sense(void)
{
	struct esp_sdr_rx_burst burst;
	uint32_t start_cyc = now_cyc();
	float power;

	if (esp_sdr_rx_capture(RADIO_RATE, SENSE_SAMPLES, &burst) != 0) {
		return -1.0f;
	}
	power = qam_rx_power(burst.words, burst.count);
	STAT(stats.sense_us_sum += cyc_us(now_cyc() - start_cyc); stats.sense_n++;
	     stats.sense_engine_us = burst.elapsed_us);
	return power;
}

static void calibrate(void)
{
	float powers[CAL_SLOTS];

	for (int i = 0; i < CAL_SLOTS; i++) {
		powers[i] = sense();
	}
	/* Median: a frame on air during calibration only moves the top. */
	for (int i = 1; i < CAL_SLOTS; i++) {
		for (int j = i; j > 0 && powers[j - 1] > powers[j]; j--) {
			float held = powers[j];

			powers[j] = powers[j - 1];
			powers[j - 1] = held;
		}
	}
	noise_floor = MAX(powers[CAL_SLOTS / 2], 1e-3f);
	cca_threshold = noise_floor * powf(10.0f, (float)cfg.cca_db / 10.0f);
	LOG_INF("noise floor %.1f, carrier sense above %.1f (raw units squared)",
		(double)noise_floor, (double)cca_threshold);
}

/* Play bank @p bank in a loop for @p air_us, at @p rate. */
static void transmit(int bank, size_t len, uint32_t air_us, enum esp_sdr_rate rate)
{
	uint32_t start_cyc = now_cyc(), on_cyc, off_cyc;

	if (esp_sdr_tx_loop_begin(rate) != 0) {
		return;
	}
	on_cyc = now_cyc();
	(void)esp_sdr_tx_loop_start(bank, len);
	k_busy_wait(air_us);
	off_cyc = now_cyc();
	esp_sdr_tx_loop_end();
	STAT(stats.tx_on_us_sum += cyc_us(on_cyc - start_cyc);
	     stats.tx_off_us_sum += cyc_us(now_cyc() - off_cyc); stats.tx_switches++);
}

/*
 * ACK frames carry no payload, so their modulation field is free: bit 0
 * says the other frame of a pair arrived as well.
 */
#define ACK_OTHER BIT(0)

static void send_ack(uint8_t dst, uint16_t seq, bool other)
{
	struct qam_hdr header = {
		.type = MAC_ACK,
		.mod = other ? ACK_OTHER : 0U,
		.ncw = 0,
		.dst = dst,
		.src = cfg.addr,
		.seq = seq,
	};
	size_t words;
	uint32_t *bank = esp_sdr_tx_loop_buf(ACK_BANK, &words);
	size_t len;

	if (cfg.phy == MAC_PHY_OFDM) {
		/* A header-only OFDM frame: decoded in a fraction of a QAM ACK's time. */
		struct ofdm_fhdr ofdm_hdr = {.type = MAC_ACK, .mod = OFDM_BPSK, .dst = dst,
				       .src = cfg.addr, .seq = seq};

		ARG_UNUSED(other);
		len = ofdm_frame_build_hdr(link_ofdm(), &ofdm_ack_tb, &ofdm_hdr, bank);
		if (len != 0) {
			transmit(ACK_BANK, len, cfg.ack_air_us, link_ofdm_tx_rate());
			STAT(stats.acks_sent++);
		}
		return;
	}
	if (ack_tx_ctx.amp != cfg.amp) {
		qam_tx_init(&ack_tx_ctx, QAM_QPSK, cfg.amp);
	}
	/* The context's modulation must match the header's for the build check. */
	ack_tx_ctx.mod = header.mod;
	len = qam_tx_build(&ack_tx_ctx, &header, NULL, bank);
	if (len == 0) {
		return;
	}
	transmit(ACK_BANK, len, cfg.ack_air_us, RADIO_RATE);
	STAT(stats.acks_sent++);
}

/* Whether the frame (@p src, @p seq) arrived already. */
static bool seq_seen(uint8_t src, uint16_t seq)
{
	typeof(srcs[0]) *st = &srcs[src];
	int16_t delta = (int16_t)(seq - st->max_seq);

	return st->seen && delta <= 0 && -delta < SEQ_WINDOW && (st->got & BIT64(-delta)) != 0U;
}

/* Count a data frame for us; false if it is a duplicate. */
static bool on_data(const struct qam_hdr *header)
{
	size_t bytes = frame_bytes(header);
	uint32_t lost = 0;
	bool dup = false;
	typeof(srcs[0]) *st = &srcs[header->src];
	int16_t delta = (int16_t)(header->seq - st->max_seq);

	if (!st->seen) {
		/* Numbers before the first frame were never expected: mark them received. */
		st->seen = true;
		st->max_seq = header->seq;
		st->got = UINT64_MAX;
	} else if (delta > 0) {
		/*
		 * Bit k of got: max_seq - k arrived. Advancing by d pushes bits
		 * SEQ_WINDOW - d .. SEQ_WINDOW - 1 out of the window: those not set
		 * are lost, as are numbers skipped past the window entirely.
		 */
		if (delta >= SEQ_WINDOW) {
			lost = SEQ_WINDOW - (uint32_t)__builtin_popcountll(st->got) +
			       (uint32_t)(delta - SEQ_WINDOW);
			st->got = 1;
		} else {
			uint64_t leaving = st->got >> (SEQ_WINDOW - delta);

			lost = (uint32_t)delta - (uint32_t)__builtin_popcountll(leaving);
			st->got = (st->got << delta) | 1;
		}
		st->max_seq = header->seq;
	} else if (-delta >= SEQ_WINDOW) {
		/* Far behind: the sender restarted with new numbers. Start over. */
		st->max_seq = header->seq;
		st->got = UINT64_MAX;
	} else if (!(st->got & BIT64(-delta))) {
		/* Late: a resent frame from inside the window. */
		st->got |= BIT64(-delta);
	} else {
		dup = true;
	}
	STAT(if (dup) { stats.rx_dup++; } else {
		stats.rx_last_ms = k_uptime_get();
		stats.rx_ok++;
		stats.rx_bytes += bytes;
		stats.rx_lost += lost;
	});
	return !dup;
}

/*
 * A pair is decoded on both CPUs: once the first frame's header is known,
 * the other CPU finishes its payload while this one decodes the second
 * frame (whose position follows from the first frame's length).
 */
static struct {
	struct qam_rx *ctx;
	struct qam_hdr hdr;
	struct qam_rx_info info;
	int ret;
	uint32_t us;
	/* Or the second half of an OFDM payload (ofdm set), or of its RS units. */
	bool ofdm, fec;
	/* Or a slice of the preamble search (ofdm_scan_async()). */
	bool scan;
	struct ofdm_ctx *sctx;
	int s_t0, s_t1, s_st, s_dci, s_dcq;
	struct ofdm_sc_best *s_best;
	const uint32_t *words;
	enum ofdm_mod mod;
	float err;
	struct ofdm_fhdr fh;
	unsigned int u0;
	int corr;
} rx2;
static K_SEM_DEFINE(rx2_req, 0, 1);
static K_SEM_DEFINE(rx2_done, 0, 1);
K_THREAD_STACK_DEFINE(rx2_stack, RX2_STACK_SIZE);
static struct k_thread rx2_thread;

static void rx2_loop(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		uint32_t start_cyc;

		(void)k_sem_take(&rx2_req, K_FOREVER);
		start_cyc = now_cyc();
		if (rx2.scan) {
			ofdm_sc_scan(rx2.sctx, rx2.words, rx2.s_t0, rx2.s_t1, rx2.s_st, rx2.s_dci,
				     rx2.s_dcq, rx2.s_best);
			k_sem_give(&rx2_done);
			continue;
		}
		if (rx2.ofdm) {
			struct ofdm_ctx *ofdm = link_ofdm();
			size_t off = (size_t)ofdm->mid * ofdm->cfg.channels * ofdm_mod_bits(rx2.mod) / 8U;

			if (rx2.fec) {
				/* The second half of the RS units. */
				rx2.ret = ofdm_frame_fec_units(ofdm, &rx2.fh, &ofdm_rxw, rx2.u0, ~0U,
							       &rx2.corr);
				k_sem_give(&rx2_done);
				continue;
			}
			rx2.err = 0.0f;
			ofdm_rx_fork(ofdm, &ofdm_wk2, rx2.words);
			ofdm_rx_part(ofdm, &ofdm_wk2, rx2.words, rx2.mod, ofdm->mid, ofdm->ndata,
				     ofdm_rxw.bytes + off, &rx2.err);
			rx2.us = cyc_us(now_cyc() - start_cyc);
			k_sem_give(&rx2_done);
			continue;
		}
		rx2.ret = qam_rx_finish(rx2.ctx, &rx2.hdr, &rx2.info);
		rx2.us = cyc_us(now_cyc() - start_cyc);
		k_sem_give(&rx2_done);
	}
}

static void scan_async(struct ofdm_ctx *ctx, const uint32_t *words, int start, int end, int stride, int dci,
		       int dcq, struct ofdm_sc_best *best)
{
	rx2.scan = true;
	rx2.sctx = ctx;
	rx2.words = words;
	rx2.s_t0 = start;
	rx2.s_t1 = end;
	rx2.s_st = stride;
	rx2.s_dci = dci;
	rx2.s_dcq = dcq;
	rx2.s_best = best;
	k_sem_give(&rx2_req);
}

static void scan_wait(void)
{
	(void)k_sem_take(&rx2_done, K_FOREVER);
	rx2.scan = false;
}

static void count_decode(int ret, const struct qam_rx_info *info, uint32_t decode_us, uint32_t engine_us)
{
	STAT({
		stats.rx_triggers++;
		stats.decode_us_sum += decode_us;
		stats.decode_n++;
		stats.decode_us_max = MAX(stats.decode_us_max, decode_us);
		stats.window_engine_us = engine_us;
		for (int i = 0; i < ARRAY_SIZE(info->prof); i++) {
			stats.prof_us[i] += cyc_us(info->prof[i]);
		}
		if (ret == 0 || ret == QAM_RX_DATA) {
			stats.mer_cdb_sum += (int64_t)(info->mer_db * 100.0f);
			stats.cfo_hz_sum += (int64_t)info->cfo_hz;
			stats.mer_n++;
			stats.corrected += (uint32_t)info->corrected;
		}
		if (ret == QAM_RX_NONE) {
			stats.rx_none++;
		} else if (ret == QAM_RX_HEADER) {
			stats.rx_hdr_err++;
		} else if (ret == QAM_RX_DATA) {
			stats.rx_data_err++;
		}
	});
}

/* An ACK for what is in flight. */
static void on_ack(const struct qam_hdr *header)
{
	unsigned int done = 0;

	if (header->dst != cfg.addr || !out.wait_ack) {
		return;
	}
	for (unsigned int i = 0; i < out.n; i++) {
		if (out.f[i].hdr.seq == header->seq && out.f[i].hdr.dst == header->src) {
			out.f[i].acked = true;
			if (out.n == 2 && (header->mod & ACK_OTHER)) {
				out.f[i ^ 1U].acked = true;
			}
		}
	}
	STAT(stats.acks_rx++);
	for (unsigned int i = 0; i < out.n; i++) {
		done += out.f[i].acked;
	}
	if (done == 0) {
		return;
	}
	out.wait_ack = false;
	STAT(for (unsigned int i = 0; i < out.n; i++) {
		if (out.f[i].acked) {
			stats.tx_acked++;
			stats.tx_bytes_acked += frame_bytes(&out.f[i].hdr);
		}
	});
	if (done == out.n) {
		out.pending = false;
	} else {
		/* The rest stays pending: retry_or_drop() pairs it anew. */
		out.partial = true;
	}
}

static void dump_hand_out(const struct esp_sdr_rx_burst *burst)
{
	dump_words = burst->words;
	dump_n = burst->count;
	k_sem_give(&dump_ready);
	(void)k_sem_take(&dump_done, K_SECONDS(30));
}

/* Count one decoded OFDM window: timings and what became of it. */
static ALWAYS_INLINE void count_ofdm_decode(const struct esp_sdr_rx_burst *burst,
					    const struct ofdm_rx_info *rx_info, uint32_t start_cyc,
					    uint32_t fec_cyc, int ret, int corrected)
{
	STAT({
		uint32_t decode_us = cyc_us(now_cyc() - start_cyc);

		stats.rx_triggers++;
		stats.decode_us_sum += decode_us;
		stats.decode_n++;
		stats.decode_us_max = MAX(stats.decode_us_max, decode_us);
		stats.window_engine_us = burst->elapsed_us;
		stats.prof_us[0] += cyc_us(rx_info->prof[0]);
		stats.prof_us[1] += cyc_us(rx_info->prof[1]);
		stats.prof_us[4] += cyc_us(rx_info->prof[2]);
		stats.prof_us[5] += cyc_us(fec_cyc);
		if (ret == 0 || ret == -3) {
			stats.mer_cdb_sum += (int64_t)(rx_info->mer_db * 100.0f);
			stats.cfo_hz_sum += (int64_t)rx_info->cfo_hz;
			stats.mer_n++;
			stats.corrected += (uint32_t)corrected;
		}
		if (ret == -1) {
			stats.rx_none++;
		} else if (ret == -2) {
			stats.rx_hdr_err++;
		} else if (ret == -3) {
			stats.rx_data_err++;
		}
	});
}

/* The payload bits of the OFDM frame, on both CPUs where there are two (from the mid pilot on). */
static ALWAYS_INLINE void ofdm_payload_bits(struct ofdm_ctx *ofdm,
					    const struct esp_sdr_rx_burst *burst,
					    const struct ofdm_fhdr *ofdm_hdr,
					    struct ofdm_rx_info *rx_info)
{
	float err = 0.0f;

	if (ofdm->mid < ofdm->ndata && arch_num_cpus() > 1) {
		rx2.ofdm = true;
		rx2.fec = false;
		rx2.words = burst->words;
		rx2.mod = ofdm_hdr->mod;
		k_sem_give(&rx2_req);
		ofdm_rx_part(ofdm, &ofdm->w0, burst->words, ofdm_hdr->mod, 0, ofdm->mid,
			     ofdm_rxw.bytes, &err);
		(void)k_sem_take(&rx2_done, K_FOREVER);
		err += rx2.err;
		rx_info->mer_db = ofdm_rx_mer(ofdm, err);
	} else {
		ofdm_rx_finish(ofdm, burst->words, ofdm_hdr->mod, ofdm_rxw.bytes, rx_info);
	}
}

/* The FEC and CRC of the OFDM frame's payload: 0, or what ofdm_frame_fec() returns. */
static ALWAYS_INLINE int ofdm_payload_fec(struct ofdm_ctx *ofdm, struct ofdm_fhdr *ofdm_hdr,
					  int *corrected)
{
	unsigned int units;
	int ret;

	if (arch_num_cpus() <= 1 || ofdm_hdr->fec != OFDM_FEC_RS) {
		return ofdm_frame_fec(ofdm, ofdm_hdr, &ofdm_rxw, ofdm_rx_data, corrected);
	}
	/* RS units split between the CPUs, then the CRC. */
	units = ofdm_frame_units(ofdm, ofdm_hdr->mod);
	rx2.ofdm = true;
	rx2.fec = true;
	rx2.fh = *ofdm_hdr;
	rx2.u0 = units / 2U;
	k_sem_give(&rx2_req);
	ret = ofdm_frame_fec_units(ofdm, ofdm_hdr, &ofdm_rxw, 0, units / 2U, corrected);
	(void)k_sem_take(&rx2_done, K_FOREVER);
	*corrected += rx2.corr;
	if (ret != 0 || rx2.ret != 0) {
		return -3;
	}
	return ofdm_frame_check(ofdm, ofdm_hdr, &ofdm_rxw, ofdm_rx_data);
}

/*
 * OFDM data frames: a window of one frame and a margin (it loops) at the OFDM receive rate, the
 * header, the payload if the frame is for us, and the ACK (a QAM frame).
 */
static void receive_ofdm(void)
{
	struct ofdm_ctx *ofdm = link_ofdm();
	struct esp_sdr_rx_burst burst;
	struct ofdm_fhdr ofdm_hdr;
	struct ofdm_rx_info rx_info;
	uint32_t start_cyc, fec_cyc = 0;
	int ret, corrected = 0;
	bool duplicate;

	if (esp_sdr_rx_capture(link_ofdm_rx_rate(),
			       MIN(WINDOW_SAMPLES, ofdm_rx_window(ofdm, ofdm->rlen)), &burst) != 0) {
		return;
	}
	if (atomic_cas(&dump_req, 1, 0)) {
		dump_hand_out(&burst);
	}
	start_cyc = now_cyc();
	ret = ofdm_frame_begin(ofdm, burst.words, burst.count, &ofdm_hdr, &rx_info);
	/* A blind stream repeats a frame until the next is ready: no second decode for it. */
	duplicate = ret == 0 && ofdm_hdr.type == MAC_DATA && ofdm_hdr.dst == MAC_ADDR_BROADCAST &&
		    seq_seen(ofdm_hdr.src, ofdm_hdr.seq);
	if (duplicate) {
		STAT(stats.rx_dup++);
		ret = 1;
	} else if (ret == 0 && ofdm_hdr.type == MAC_DATA &&
		   (ofdm_hdr.dst == cfg.addr || ofdm_hdr.dst == MAC_ADDR_BROADCAST)) {
		uint32_t bits_cyc = now_cyc(), payload_cyc;

		ofdm_payload_bits(ofdm, &burst, &ofdm_hdr, &rx_info);
		payload_cyc = now_cyc();
		rx_info.prof[2] = payload_cyc - bits_cyc;
		ret = ofdm_payload_fec(ofdm, &ofdm_hdr, &corrected);
		fec_cyc = now_cyc() - payload_cyc;
	} else if (ret == 0) {
		STAT(stats.rx_other++);
		ret = 1;
	}
	count_ofdm_decode(&burst, &rx_info, start_cyc, fec_cyc, ret, corrected);
	if (ret != 0) {
		return;
	}
	if (atomic_cas(&dump_req, 2, 0)) {
		dump_hand_out(&burst);
	}
	{
		struct qam_hdr header = {.type = ofdm_hdr.type, .mod = (uint8_t)qam_mod_of(ofdm_hdr.mod),
					 .fec = ofdm_hdr.fec, .dst = ofdm_hdr.dst,
					 .src = ofdm_hdr.src, .seq = ofdm_hdr.seq};

		(void)on_data(&header);
		if (header.dst == cfg.addr) {
			send_ack(header.src, header.seq, false);
		}
	}
}

/* An OFDM ACK: a short window, the header only. */
static void receive_ofdm_ack(void)
{
	struct ofdm_ctx *ofdm = link_ofdm();
	struct esp_sdr_rx_burst burst;
	struct ofdm_fhdr ofdm_hdr;
	struct ofdm_rx_info rx_info;
	uint32_t start_cyc;
	int ret;

	if (esp_sdr_rx_capture(link_ofdm_rx_rate(),
			       MIN(WINDOW_SAMPLES, ofdm_rx_window(ofdm, ofdm_hdr_rsamples(ofdm))), &burst) != 0) {
		return;
	}
	start_cyc = now_cyc();
	ret = ofdm_frame_begin_hdr(ofdm, burst.words, burst.count, &ofdm_hdr, &rx_info);
	STAT({
		uint32_t decode_us = cyc_us(now_cyc() - start_cyc);

		stats.rx_triggers++;
		stats.decode_us_sum += decode_us;
		stats.decode_n++;
		stats.decode_us_max = MAX(stats.decode_us_max, decode_us);
		if (ret == -1) {
			stats.rx_none++;
		} else if (ret == -2) {
			stats.rx_hdr_err++;
		}
	});
	if (ret == 0 && ofdm_hdr.type == MAC_ACK) {
		struct qam_hdr header = {.type = MAC_ACK, .dst = ofdm_hdr.dst, .src = ofdm_hdr.src,
					 .seq = ofdm_hdr.seq};

		on_ack(&header);
	}
}

/*
 * A pair window (two frames, one loop): the first frame's payload goes to the other CPU, the
 * second is decoded here. Returns the second's result, @p header and @p info are its.
 */
static ALWAYS_INLINE int receive_pair(const struct esp_sdr_rx_burst *burst, struct qam_hdr *header,
				      struct qam_rx_info *info, uint32_t start_cyc)
{
	/* The other frame starts one frame length away, within the loop. */
	int frame_samples = (int)qam_hdr_frame_samples(header);
	int other = info->start + frame_samples;
	uint32_t first_us;
	int ret;

	if (other + QAM_SEARCH_MARGIN > (int)burst->count) {
		other -= 2 * frame_samples;
	}
	if (other < 0) {
		other = info->start - frame_samples;
	}
	/* The first frame's payload on the other CPU; its context stays with it. */
	rx2.ofdm = false;
	rx2.ctx = &qam_rx_ctx;
	rx2.hdr = *header;
	rx2.info = *info;
	k_sem_give(&rx2_req);
	ret = qam_rx_begin_at(&qam_rx2_ctx, burst->words, burst->count, other, info->cfo_hz, header,
			      info);
	if (ret == 0) {
		ret = qam_rx_finish(&qam_rx2_ctx, header, info);
	}
	first_us = cyc_us(now_cyc() - start_cyc);
	(void)k_sem_take(&rx2_done, K_FOREVER);
	count_decode(ret, info, first_us, burst->elapsed_us);
	count_decode(rx2.ret, &rx2.info, rx2.us, burst->elapsed_us);
	STAT(stats.pair_a_us_sum += first_us; stats.pair_b_us_sum += rx2.us;
	     stats.pair_us_sum += cyc_us(now_cyc() - start_cyc); stats.pair_n++);
	return ret;
}

/* Data for us (or broadcast) from both decoders: counted, and one ACK covers them. */
static ALWAYS_INLINE void deliver_data(const struct qam_hdr *header, int ret, bool pair)
{
	bool ok_a = ret == 0 && header->type == MAC_DATA &&
		    (header->dst == cfg.addr || header->dst == MAC_ADDR_BROADCAST);
	bool ok_b = pair && rx2.ret == 0 && rx2.hdr.type == MAC_DATA &&
		    (ret != 0 || rx2.hdr.src == header->src) &&
		    (rx2.hdr.dst == cfg.addr || rx2.hdr.dst == MAC_ADDR_BROADCAST);

	if ((ret == 0 && !ok_a && header->type == MAC_DATA) ||
	    (pair && rx2.ret == 0 && !ok_b && rx2.hdr.type == MAC_DATA)) {
		STAT(stats.rx_other++);
	}
	if (ok_a) {
		(void)on_data(header);
	}
	if (ok_b) {
		(void)on_data(&rx2.hdr);
	}
	if (ok_a && header->dst == cfg.addr) {
		send_ack(header->src, header->seq, ok_b);
	} else if (ok_b && rx2.hdr.dst == cfg.addr) {
		send_ack(rx2.hdr.src, rx2.hdr.seq, false);
	}
}

/* Capture a full window and act on what it holds. */
static void receive(void)
{
	struct esp_sdr_rx_burst burst;
	struct qam_hdr header;
	struct qam_rx_info info;
	bool pair = false;
	uint32_t start_cyc;
	int ret;

	/* OFDM: data frames, or the ACK a sender waits for. */
	if (cfg.phy == MAC_PHY_OFDM) {
		if (out.wait_ack) {
			receive_ofdm_ack();
		} else {
			receive_ofdm();
		}
		return;
	}

	/* An ACK is short: a small window holds a whole copy and decodes faster. */
	if (esp_sdr_rx_capture(RADIO_RATE, out.wait_ack ? ACK_WINDOW_SAMPLES : WINDOW_SAMPLES,
			       &burst) != 0) {
		return;
	}
	if (atomic_cas(&dump_req, 1, 0)) {
		dump_hand_out(&burst);
	}
	start_cyc = now_cyc();
	ret = qam_rx_begin(&qam_rx_ctx, burst.words, burst.count, &header, &info);
	if (ret == 0 && header.pair && header.type == MAC_DATA) {
		pair = true;
		ret = receive_pair(&burst, &header, &info, start_cyc);
	} else {
		if (ret == 0) {
			ret = qam_rx_finish(&qam_rx_ctx, &header, &info);
		}
		count_decode(ret, &info, cyc_us(now_cyc() - start_cyc), burst.elapsed_us);
	}
	/* "dump ok": a window that decoded, before an ACK reuses the bank. */
	if (ret == 0 && header.type == MAC_DATA && atomic_cas(&dump_req, 2, 0)) {
		dump_hand_out(&burst);
	}
	if (ret == 0 && header.type == MAC_ACK) {
		on_ack(&header);
		return;
	}
	deliver_data(&header, ret, pair);
}

static uint32_t xorshift(uint32_t *state)
{
	uint32_t value = *state;

	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	*state = value;
	return value;
}

/*
 * Frames are built on the other CPU while the MAC waits for an ACK: the
 * data bank is free once its frames have gone out. Retries are rare, so
 * frames that have to go out again are rebuilt (their payload follows from
 * the sequence number).
 */
static struct {
	unsigned int n;
	struct qam_hdr hdr[WIN_MAX];
	size_t len;
	bool busy;
	bool ready;
} job;
static K_SEM_DEFINE(build_req, 0, 1);
static K_SEM_DEFINE(build_done, 0, 1);
K_THREAD_STACK_DEFINE(build_stack, BUILD_STACK_SIZE);
static struct k_thread build_thread;

/* Test data: whitened, a function of the sequence number. */
static void fill_payload(uint8_t *bytes, uint16_t seq, size_t length)
{
	uint32_t state = 0x9e3779b9U ^ seq;

	for (size_t i = 0; i < length; i += 4) {
		uint32_t word = xorshift(&state);

		memcpy(&bytes[i], &word, MIN(4U, length - i));
	}
}

/* The bank build() writes: the data bank, or the idle one of a stream. */
static int build_bank = DATA_BANK;

static size_t build(const struct qam_hdr *headers, unsigned int count)
{
	size_t words;
	uint32_t *bank = esp_sdr_tx_loop_buf(build_bank, &words);

	if (cfg.phy == MAC_PHY_OFDM) {
		struct ofdm_fhdr ofdm_hdr = {.type = headers[0].type, .mod = ofdm_mod_of(headers[0].mod),
				       .fec = headers[0].fec, .dst = headers[0].dst, .src = headers[0].src,
				       .seq = headers[0].seq};

		size_t len;

		fill_payload(payload[0], headers[0].seq, frame_bytes(&headers[0]));
		len = ofdm_frame_build(link_ofdm(), &ofdm_tb, &ofdm_txw, &ofdm_hdr, payload[0], bank);
		STAT(stats.build_prof_us[0] += cyc_us(ofdm_tb.prof[0]);
		     stats.build_prof_us[1] += cyc_us(ofdm_tb.prof[1]); stats.build_prof_n++);
		return len;
	}

	if (qam_tx_ctx.mod != (int)headers[0].mod || qam_tx_ctx.amp != cfg.amp) {
		qam_tx_init(&qam_tx_ctx, (enum qam_mod)headers[0].mod, cfg.amp);
	}
	for (unsigned int i = 0; i < count; i++) {
		fill_payload(payload[i], headers[i].seq, frame_bytes(&headers[i]));
	}
	return count == 2 ? qam_tx_build_pair(&qam_tx_ctx, &headers[0], payload[0], &headers[1], payload[1], bank)
		      : qam_tx_build(&qam_tx_ctx, &headers[0], payload[0], bank);
}

static void build_loop(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		uint32_t start_cyc;

		(void)k_sem_take(&build_req, K_FOREVER);
		start_cyc = now_cyc();
		job.len = build(job.hdr, job.n);
		STAT(stats.build_us_sum += cyc_us(now_cyc() - start_cyc); stats.build_n++);
		k_sem_give(&build_done);
	}
}

/* Header of a new test frame. */
static struct qam_hdr new_hdr(bool pair)
{
	/* A code of the PHY in use (the PHY may have changed since the client started). */
	unsigned int fecs = cfg.phy == MAC_PHY_OFDM ? OFDM_FECS : QAM_FECS;

	return (struct qam_hdr){
		.type = MAC_DATA,
		.mod = (uint8_t)client.mod,
		.fec = (uint8_t)(client.fec < fecs ? client.fec : 0U),
		.full = client.ncw == 0,
		.ncw = (uint8_t)client.ncw,
		.pair = pair,
		.dst = client.dst,
		.src = cfg.addr,
		.seq = next_seq++,
	};
}

/* Start building the next new frames in the background. */
static void build_next(void)
{
	job.n = client.window;
	for (unsigned int i = 0; i < job.n; i++) {
		job.hdr[i] = new_hdr(job.n == 2);
	}
	job.busy = true;
	job.ready = false;
	k_sem_give(&build_req);
}

/* Wait for a background build; true if one was running. */
static bool build_wait(void)
{
	if (!job.busy) {
		return false;
	}
	(void)k_sem_take(&build_done, K_FOREVER);
	job.busy = false;
	job.ready = job.len > 0;
	return true;
}

/* Poll a background build. */
static void build_poll(void)
{
	if (job.busy && k_sem_take(&build_done, K_NO_WAIT) == 0) {
		job.busy = false;
		job.ready = job.len > 0;
	}
}

/* Drop a built or running background job; its new sequence numbers are reused. */
static void build_discard(void)
{
	(void)build_wait();
	if (job.ready) {
		next_seq = job.hdr[0].seq;
		job.ready = false;
	}
}

/* The built frames become the ones in flight. */
static void take_frames(void)
{
	out.n = job.n;
	for (unsigned int i = 0; i < job.n; i++) {
		out.f[i] = (struct txf){.hdr = job.hdr[i]};
	}
	out.len = job.len;
	out.built = true;
	out.partial = false;
	out.pending = true;
	out.wait_ack = false;
	out.cw = cfg.cw_min;
	out.backoff = -1;
	out.quiet = 0;
	job.ready = false;
	STAT(stats.tx_frames += job.n);
}

/* Put what is in flight back into the data bank, now (rare: retries). */
static void rebuild(void)
{
	struct qam_hdr headers[WIN_MAX];
	uint32_t start_cyc;

	build_discard();
	for (unsigned int i = 0; i < out.n; i++) {
		headers[i] = out.f[i].hdr;
	}
	start_cyc = now_cyc();
	out.len = build(headers, out.n);
	out.built = out.len > 0;
	STAT(stats.build_us_sum += cyc_us(now_cyc() - start_cyc); stats.build_n++);
	if (!out.built) {
		out.pending = false;
	}
}

/* Charge the rate limiter for @p header's bytes. */
static void rate_charge(const struct qam_hdr *header)
{
	if (client.rate_kbps != 0) {
		out.next_due_us += (int64_t)frame_bytes(header) * 8000 / client.rate_kbps;
	}
}

/*
 * No ACK in time (@p timeout), or a pair half ACKed. The frames still
 * missing go out again, each up to `retries` times without an ACK; a pair
 * with one frame left takes a new frame along while the client runs, else
 * the frame goes alone (its pair header still decodes: the loop period is a
 * divisor of the pair's).
 */
static void retry_or_drop(bool timeout)
{
	unsigned int left = 0;
	struct txf keep[WIN_MAX];

	out.wait_ack = false;
	for (unsigned int i = 0; i < out.n; i++) {
		if (out.f[i].acked) {
			continue;
		}
		if (timeout && ++out.f[i].tries > cfg.retries) {
			STAT(stats.tx_dropped++);
			continue;
		}
		keep[left++] = out.f[i];
	}
	if (left == 0) {
		out.pending = false;
		return;
	}
	if (left < out.n) {
		build_discard();
		out.f[0] = keep[0];
		if (out.n == 2 && client.active) {
			out.f[1] = (struct txf){.hdr = new_hdr(true)};
			rate_charge(&out.f[1].hdr);
			STAT(stats.tx_frames++);
		} else {
			out.n = 1;
		}
		out.built = false;
	}
	for (unsigned int i = 0; i < out.n; i++) {
		out.f[i].acked = false;
	}
	/* Only a missing ACK means contention; a partial ACK was a success. */
	out.cw = timeout ? MIN(2U * out.cw + 1U, (unsigned int)cfg.cw_max) : cfg.cw_min;
	out.backoff = -1;
	out.quiet = 0;
}

/* The MAC thread builds symbols of the next frame while a stream frame plays (ofdm_tx_help()). */
static bool tx_help = true;

void link_mac_tx_help(bool enable)
{
	tx_help = enable;
}

bool link_mac_tx_help_get(void)
{
	return tx_help;
}

/* Help while the deadline is more than two symbols' build away. */
static bool before_deadline(void *arg)
{
	uint32_t deadline = *(const uint32_t *)arg;

	return (int32_t)(deadline - now_cyc()) > (int32_t)k_us_to_cyc_ceil32(100U);
}

/*
 * A blind stream (client.stream_us): the radio stays in TX and plays one frame after the
 * other, each from its own bank, switching by one DAC retrigger every stream_us; the next
 * frame is built on the other CPU meanwhile, with this thread's help while it waits
 * (ofdm_tx_help()). No sense, no ACK. Returns when the client stops, its time is up, or the
 * MAC is paused.
 */
static void stream_run(void)
{
	const uint32_t period = k_us_to_cyc_ceil32(client.stream_us);
	int bank = DATA_BANK;
	uint32_t deadline;
	size_t len, bytes = frame_bytes(&(struct qam_hdr){.mod = (uint8_t)client.mod,
							   .fec = (uint8_t)client.fec});

	build_discard();
	build_bank = bank;
	build_next();
	if (!build_wait() || !job.ready) {
		client.active = false;
		return;
	}
	len = job.len;
	job.ready = false;
	if (esp_sdr_tx_loop_begin(link_ofdm_tx_rate()) != 0) {
		client.active = false;
		return;
	}
	(void)esp_sdr_tx_loop_start(bank, len);
	deadline = now_cyc() + period;
	STAT(stats.tx_frames++; stats.tx_attempts++; stats.tx_acked++; stats.tx_bytes_acked += bytes);
	while (client.active && !atomic_get(&paused) && !atomic_get(&client_dirty) &&
	       (client.end_ms == 0 || k_uptime_get() < client.end_ms)) {
		/* The idle bank gets the next frame, on the other CPU. */
		build_bank = bank ^ 1;
		build_next();
		if (tx_help && cfg.phy == MAC_PHY_OFDM) {
			/* The ACK buffer is this thread's, and a stream sends no ACKs. */
			ofdm_tx_help(&ofdm_ack_tb, before_deadline, &deadline);
		}
		while ((int32_t)(deadline - now_cyc()) > 0) {
		}
		if (!build_wait() || !job.ready) {
			break;
		}
		if ((int32_t)(now_cyc() - deadline) > (int32_t)(period / 8U)) {
			/* The frame was not ready in time: the old one stayed on air longer. */
			STAT(stats.tx_dropped++);
			deadline = now_cyc();
		}
		len = job.len;
		job.ready = false;
		bank ^= 1;
		(void)esp_sdr_tx_loop_start(bank, len);
		deadline += period;
		STAT(stats.tx_frames++; stats.tx_attempts++; stats.tx_acked++;
		     stats.tx_bytes_acked += bytes);
	}
	esp_sdr_tx_loop_end();
	build_bank = DATA_BANK;
	if (atomic_get(&client_dirty) == 0 && client.end_ms != 0 && k_uptime_get() >= client.end_ms) {
		client.active = false;
	}
}

/* One-time setup of the codecs and the radio on the MAC thread; the radio's error if it fails. */
static ALWAYS_INLINE int mac_setup(void)
{
	int ret;

	rs_init();
	qam_crc_init();
	/* No BCH code set up yet (zero already: PSRAM .bss is zeroed at boot). */
	ofdm_txw.bch_key = 0;
	ofdm_rxw.bch_key = 0;
#if !defined(MULTIAPP_NAME)
	/* (An extension's statics are in PSRAM, where the hand-over's atomics do not hold.) */
	ofdm_tx_share(&ofdm_tb);
#endif
	ham_init();
	qam_clock = now_cyc;
	qam_rx_ctx.cw = rx_cw[0];
	qam_rx2_ctx.cw = rx_cw[1];
	ret = esp_sdr_init();
	if (ret != 0) {
		LOG_ERR("radio init failed (%d)", ret);
		return ret;
	}
	qam_tx_init(&qam_tx_ctx, QAM_QPSK, cfg.amp);
	apply_cfg();
	atomic_set(&mac_running, 1);
	return 0;
}

/* While paused: hand the banks over and run the job waiting for it. False if not paused. */
static ALWAYS_INLINE bool service_pause(void)
{
	struct paused_job *job;

	if (!atomic_get(&paused)) {
		pause_acked = false;
		return false;
	}
	/* Hand the data bank and the TX context over: drop builds, rebuild later. */
	if (!pause_acked) {
		build_discard();
		out.built = false;
		pause_acked = true;
		k_sem_give(&pause_ack);
	}
	/* Taken before it runs: link_mac_run_paused() can only withdraw a waiting one. */
	job = atomic_ptr_set(&paused_job, NULL);
	if (job != NULL) {
		job->fn(job->arg);
		k_sem_give(&paused_done);
	} else {
		k_sleep(K_MSEC(10));
	}
	return true;
}

/* The requests other threads leave for the MAC thread, and the client's end of run. */
static ALWAYS_INLINE void service_requests(void)
{
	if (atomic_cas(&clear_req, 1, 0)) {
		memset(srcs, 0, sizeof(srcs));
	}
	if (atomic_cas(&cfg_dirty, 1, 0)) {
		k_mutex_lock(&cfg_lock, K_FOREVER);
		apply_cfg();
		k_mutex_unlock(&cfg_lock);
	}
	if (atomic_cas(&cal_req, 1, 0)) {
		calibrate();
		k_sem_give(&cal_done);
	}
	if (atomic_cas(&client_dirty, 1, 0)) {
		client_end_ms = 0;
		/* Unsent frames: reuse their sequence numbers, the server sees no gap. */
		build_discard();
		client = client_req;
		out.pending = false;
		out.wait_ack = false;
		out.next_due_us = k_ticks_to_us_floor64(k_uptime_ticks());
	}
	if (client.active && client.end_ms != 0 && k_uptime_get() >= client.end_ms) {
		client.active = false;
	}
	if (!client.active && !out.pending && client_end_ms == 0) {
		client_end_ms = k_uptime_get();
	}
}

/* The client's next frames: built ahead, taken once the rate limiter allows. */
static ALWAYS_INLINE void feed_client(void)
{
	int64_t now;

	build_poll();
	if (out.pending || !client.active) {
		return;
	}
	now = k_ticks_to_us_floor64(k_uptime_ticks());
	if (!job.busy && !job.ready) {
		build_next();
	}
	if (job.ready && (client.rate_kbps == 0 || now >= out.next_due_us)) {
		take_frames();
		out.next_due_us = MAX(out.next_due_us, now - 100000);
		for (unsigned int i = 0; i < out.n; i++) {
			rate_charge(&out.f[i].hdr);
		}
	}
}

/* A quiet channel: wait for the ACK, or back off and, when it is our turn, send the frames. */
static ALWAYS_INLINE void quiet_turn(void)
{
	if (out.wait_ack) {
		if ((int32_t)(now_cyc() - out.ack_deadline) > 0) {
			retry_or_drop(true);
		}
		return;
	}
	if (!out.pending) {
		/*
		 * Idle: one tick (100 us) between sense slots leaves the CPU
		 * mostly free; the airtime covers the longer gap.
		 */
		k_usleep(1);
		return;
	}
	if (out.quiet < cfg.difs) {
		out.quiet++;
		return;
	}
	if (out.backoff < 0) {
		out.backoff = (int)(sys_rand32_get() % (out.cw + 1U));
	}
	if (out.backoff > 0) {
		out.backoff--;
		STAT(stats.backoff_slots++);
		return;
	}
	if (!out.built) {
		rebuild();
		if (!out.pending) {
			return;
		}
	}
	transmit(DATA_BANK, out.len, cfg.data_air_us,
		 cfg.phy == MAC_PHY_OFDM ? link_ofdm_tx_rate() : RADIO_RATE);
	STAT(stats.tx_attempts++);
	if (out.f[0].hdr.dst == MAC_ADDR_BROADCAST) {
		out.pending = false;
		return;
	}
	/* The bank is free until a retry: build the next frames meanwhile. */
	if (client.active && !job.busy && !job.ready) {
		build_next();
		out.built = false;
	}
	out.wait_ack = true;
	out.ack_deadline = now_cyc() + k_us_to_cyc_ceil32(cfg.ack_timeout_us);
}

/* A busy channel: receive what is on air. */
static ALWAYS_INLINE void busy_turn(void)
{
	STAT(stats.cca_busy++);
	out.quiet = 0;
	receive();
	/* A busy channel must not hold off the ACK timeout forever. */
	if (out.wait_ack && (int32_t)(now_cyc() - out.ack_deadline) > 0) {
		retry_or_drop(true);
		return;
	}
	if (out.partial) {
		out.partial = false;
		retry_or_drop(false);
	}
}

ESP_SDR_CODE(EVENT, mac_loop)
static void mac_loop(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	if (mac_setup() != 0) {
		return;
	}

	for (;;) {
		float power;

		if (service_pause()) {
			continue;
		}
		service_requests();
		if (client.active && client.stream_us != 0U) {
			stream_run();
			continue;
		}
		feed_client();

		power = sense();
		if (power < 0.0f) {
			k_sleep(K_MSEC(10));
			continue;
		}
		if (power > cca_threshold) {
			busy_turn();
		} else {
			quiet_turn();
		}
	}
}

int link_mac_init(void)
{
	uint8_t id[8];
	ssize_t count = 0;

#if defined(CONFIG_HWINFO)
	count = hwinfo_get_device_id(id, sizeof(id));
#endif
	/* Zero already (PSRAM .bss is zeroed at boot, an extension's by llext): kept explicit. */
	memset(srcs, 0, sizeof(srcs));
	memset(&ack_tx_ctx, 0, sizeof(ack_tx_ctx));
	cfg.addr = count > 0 ? id[count - 1] : 1U;
	if (cfg.addr == MAC_ADDR_BROADCAST) {
		cfg.addr = 0xfe;
	}
	next_seq = (uint16_t)sys_rand32_get();

	k_thread_create(&mac_thread, mac_stack, K_THREAD_STACK_SIZEOF(mac_stack), mac_loop, NULL,
			NULL, NULL, K_PRIO_PREEMPT(CONFIG_APP_MAC_PRIORITY), K_FP_REGS, K_FOREVER);
	k_thread_name_set(&mac_thread, "link_mac");
#if defined(CONFIG_SCHED_CPU_MASK)
	if (arch_num_cpus() > 1) {
		k_thread_cpu_pin(&mac_thread, CONFIG_APP_RADIO_CPU);
	}
#endif
	k_thread_create(&build_thread, build_stack, K_THREAD_STACK_SIZEOF(build_stack), build_loop,
			NULL, NULL, NULL, K_PRIO_PREEMPT(CONFIG_APP_BUILD_PRIORITY), K_FP_REGS,
			K_FOREVER);
	k_thread_name_set(&build_thread, "link_build");
#if defined(CONFIG_SCHED_CPU_MASK)
	if (arch_num_cpus() > 1 && CONFIG_APP_NET_CPU >= 0) {
		k_thread_cpu_pin(&build_thread, CONFIG_APP_NET_CPU);
	}
#endif
	k_thread_create(&rx2_thread, rx2_stack, K_THREAD_STACK_SIZEOF(rx2_stack), rx2_loop, NULL,
			NULL, NULL, K_PRIO_PREEMPT(CONFIG_APP_RX2_PRIORITY), K_FP_REGS, K_FOREVER);
	k_thread_name_set(&rx2_thread, "link_rx2");
#if defined(CONFIG_SCHED_CPU_MASK)
	if (arch_num_cpus() > 1 && CONFIG_APP_NET_CPU >= 0) {
		k_thread_cpu_pin(&rx2_thread, CONFIG_APP_NET_CPU);
	}
#endif
	k_thread_start(&mac_thread);
	k_thread_start(&build_thread);
	k_thread_start(&rx2_thread);
	link_mac_scan_split(arch_num_cpus() > 1);
	return 0;
}

void link_mac_scan_split(bool enable)
{
	ofdm_scan_async = enable ? scan_async : NULL;
	ofdm_scan_wait = enable ? scan_wait : NULL;
}

bool link_mac_scan_split_get(void)
{
	return ofdm_scan_async != NULL;
}

void link_mac_get_cfg(struct mac_cfg *config)
{
	k_mutex_lock(&cfg_lock, K_FOREVER);
	*config = cfg;
	k_mutex_unlock(&cfg_lock);
}

int link_mac_set_cfg(const struct mac_cfg *config)
{
	if (config->cw_min == 0 || config->cw_max < config->cw_min || config->amp < 1 ||
	    config->amp > 300 || config->turn_us > 3000 || config->data_air_us > 100000 ||
	    config->ack_air_us > 100000) {
		return -EINVAL;
	}
	k_mutex_lock(&cfg_lock, K_FOREVER);
	cfg = *config;
	k_mutex_unlock(&cfg_lock);
	atomic_set(&cfg_dirty, 1);
	return 0;
}

float link_mac_noise_floor(void)
{
	return noise_floor;
}

int link_mac_calibrate(void)
{
	k_sem_reset(&cal_done);
	atomic_set(&cal_req, 1);
	return k_sem_take(&cal_done, K_SECONDS(5));
}

int link_mac_client_start(uint8_t dst, enum qam_mod mod, unsigned int fec, unsigned int ncw,
			  unsigned int window, uint32_t duration_ms, uint32_t rate_kbps,
			  uint32_t stream_us)
{
	struct qam_hdr header = {.mod = mod, .fec = (uint8_t)fec, .ncw = ncw, .full = ncw == 0,
			    .pair = window == 2};

	if (stream_us != 0U && (cfg.phy != MAC_PHY_OFDM || stream_us < 500U || stream_us > 100000U)) {
		return -EINVAL;
	}
	if (cfg.phy == MAC_PHY_OFDM) {
		/*
		 * One frame per transmission, the layout from "ofdm set"; -n does not apply,
		 * fec is an OFDM code (ofdm_fec_parse()).
		 */
		struct qam_hdr sizing_header = {.mod = (uint8_t)mod, .fec = (uint8_t)fec, .full = 1};
		size_t bytes = (unsigned int)fec < OFDM_FECS ? frame_bytes(&sizing_header) : 0U;

		if (bytes == 0U || bytes > sizeof(payload[0])) {
			return -EINVAL;
		}
		window = 1;
		ncw = 0;
	} else if (window < 1 || window > WIN_MAX || qam_hdr_payload_bytes(&header) == 0) {
		return -EINVAL;
	}
	/* ncw 0: full frames (as many units as fit, the last one short). */
	if (cfg.phy != MAC_PHY_OFDM &&
	    (mod >= QAM_MODS || fec >= QAM_FECS || ncw > qam_ncw_max(mod, (enum qam_fec)fec) ||
	     (ncw == 0 && qam_full_payload_bytes(mod, (enum qam_fec)fec) == 0))) {
		return -EINVAL;
	}
	client_req = (typeof(client_req)){
		.active = true,
		.dst = dst,
		.mod = mod,
		.fec = fec,
		.ncw = ncw,
		.window = window,
		.end_ms = duration_ms ? k_uptime_get() + duration_ms : 0,
		.rate_kbps = rate_kbps,
		.stream_us = stream_us,
	};
	atomic_set(&client_dirty, 1);
	return 0;
}

void link_mac_client_stop(void)
{
	client_req.active = false;
	atomic_set(&client_dirty, 1);
}

bool link_mac_client_active(void)
{
	return atomic_get(&client_dirty) ? client_req.active : client.active || out.pending;
}

void link_mac_get_stats(struct mac_stats *snapshot)
{
	k_spinlock_key_t key = k_spin_lock(&stats_lock);

	*snapshot = stats;
	k_spin_unlock(&stats_lock, key);
}

int link_mac_dump_take(const uint32_t **words, size_t *count, bool decoded, k_timeout_t timeout)
{
	atomic_val_t req = decoded ? 2 : 1;

	k_sem_reset(&dump_ready);
	/* A release after an earlier timeout must not count for this dump. */
	k_sem_reset(&dump_done);
	atomic_set(&dump_req, req);
	if (k_sem_take(&dump_ready, timeout) != 0) {
		/* Too late to withdraw if the MAC thread just took it. */
		if (!atomic_cas(&dump_req, req, 0)) {
			(void)k_sem_take(&dump_ready, K_FOREVER);
		} else {
			return -EAGAIN;
		}
	}
	*words = dump_words;
	*count = dump_n;
	return 0;
}

void link_mac_dump_release(void)
{
	k_sem_give(&dump_done);
}

void link_mac_pause(bool pause)
{
	if (pause) {
		k_sem_reset(&pause_ack);
		atomic_set(&paused, 1);
		/* The MAC thread acknowledges between slots, after dropping its builds. */
		if (atomic_get(&mac_running) != 0) {
			(void)k_sem_take(&pause_ack, K_SECONDS(2));
		}
	} else {
		atomic_set(&paused, 0);
	}
}

int link_mac_run_paused(void (*fn)(void *arg), void *arg)
{
	struct paused_job job = {.fn = fn, .arg = arg};

	if (atomic_get(&mac_running) == 0) {
		return -ENODEV;
	}
	k_sem_reset(&paused_done);
	(void)atomic_ptr_set(&paused_job, &job);
	if (k_sem_take(&paused_done, K_SECONDS(10)) != 0) {
		if (atomic_ptr_cas(&paused_job, &job, NULL)) {
			return -ETIMEDOUT;
		}
		/* Started meanwhile. */
		(void)k_sem_take(&paused_done, K_FOREVER);
	}
	return 0;
}

void link_mac_clear_stats(void)
{
	k_spinlock_key_t key = k_spin_lock(&stats_lock);

	memset(&stats, 0, sizeof(stats));
	k_spin_unlock(&stats_lock, key);
	/* The duplicate windows too, by the MAC thread. */
	atomic_set(&clear_req, 1);
}

struct bench_decode {
	enum qam_mod mod;
	struct qam_rx_info *info;
	uint32_t build_us, decode_us;
	int ret;
};

/* On the paused MAC thread (link_mac_run_paused()), with the decoder's stack. */
static void bench_decode(void *arg)
{
	struct bench_decode *job = arg;
	size_t words;
	uint32_t *tx_buf = esp_sdr_tx_loop_buf(DATA_BANK, &words);
	uint32_t *rx_buf = esp_sdr_tx_loop_buf(ACK_BANK, &words);
	struct qam_hdr header = {.type = MAC_DATA, .mod = (uint8_t)job->mod, .fec = QAM_FEC_RS,
			    .ncw = (uint8_t)qam_ncw_max(job->mod, QAM_FEC_RS),
			    .dst = 1, .src = 2, .seq = 7};
	size_t len, sample_count = WINDOW_SAMPLES;
	uint32_t start_cyc;

	for (size_t i = 0; i < qam_payload_bytes(QAM_FEC_RS, header.ncw); i++) {
		payload[0][i] = (uint8_t)(i * 37U + 11U);
	}
	qam_tx_init(&qam_tx_ctx, job->mod, cfg.amp);
	start_cyc = now_cyc();
	len = qam_tx_build(&qam_tx_ctx, &header, payload[0], tx_buf);
	job->build_us = cyc_us(now_cyc() - start_cyc);
	if (len == 0) {
		job->ret = -EINVAL;
		return;
	}
	/* Loop it into a capture window in receive word order (Q low, I high). */
	for (size_t i = 0; i < sample_count; i++) {
		uint32_t word = tx_buf[(i + 1000) % len];

		rx_buf[i] = ((word >> 10) & 0x3ffU) | ((word & 0x3ffU) << 10);
	}
	qam_rx_ctx.carrier_hz = 0.0f;
	start_cyc = now_cyc();
	job->ret = qam_rx_decode(&qam_rx_ctx, rx_buf, sample_count, &header, job->info);
	job->decode_us = cyc_us(now_cyc() - start_cyc);
	qam_rx_ctx.carrier_hz = (float)cfg.freq_mhz * 1e6f;
	qam_tx_init(&qam_tx_ctx, QAM_QPSK, cfg.amp);
}

int link_mac_bench_decode(enum qam_mod mod, struct qam_rx_info *info, uint32_t *build_us,
			  uint32_t *decode_us)
{
	struct bench_decode job = {.mod = mod, .info = info};
	int ret = link_mac_run_paused(bench_decode, &job);

	if (ret != 0) {
		return ret;
	}
	*build_us = job.build_us;
	*decode_us = job.decode_us;
	return job.ret;
}

int64_t link_mac_client_end_ms(void)
{
	return client_end_ms != 0 ? client_end_ms : k_uptime_get();
}
