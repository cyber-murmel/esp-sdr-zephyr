/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The decoder thread (doc/modem/burst-gating.md, "Decoders"): every closed burst through the decoders
 * that fit it (Bluetooth LE on a channel of its grid at 4 or 2 MS/s, IEEE 802.15.4 on a channel of
 * its grid at 4 MS/s, from one bin or two neighbouring ones), wideband bursts as burst records;
 * each packet goes out as a pcapng packet with its metadata. What no decoder claimed goes to the
 * generic analysis, threads of its own at the lowest priority with a short queue (with two cores
 * a second one on the stream's core): it takes the time left over and never holds the decoders
 * up; a burst it has no room for goes out as a record of its metadata. Below the channelizer and USB in priority; with two cores both
 * threads are pinned (CONFIG_APP_PCAP_DECODE_CPU, beside the reader and USB by default). Floats
 * (FPU sharing), no PIE.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_place.h>

#include "app.h"
#include "decode.h"
#include "dec_util.h"
#include <esp_sdr/esdr_pfbq.h>
#include "follow.h"
#include "output.h"
#include "records.h"

LOG_MODULE_REGISTER(decoder, LOG_LEVEL_INF);

#define DEC_STACK 6144
#define DEC_PRIO  8
/* Items waiting: as many as there are bursts, and the C6's wideband runs. */
#define DEC_Q     (CONFIG_APP_PCAP_BURSTS + 16)
/* The decoders' scratch, in PSRAM (place.h): the larger of dec_ble_scratch() and
 * dec_wpan_scratch() of BURST_MAX_SAMPLES (decoder_init() checks). */
#define SCRATCH   (136U * 1024U)
/* The generic analysis: time-sliced with the shell (the second worker with the stream), bursts
 * waiting for it at most (an eighth of the pool: the rest stays free for new ones), samples of a
 * burst's loud part it looks at (4 ms at 2 MS/s), a worker's scratch
 * (dec_generic_scratch(BURST_MAX_SAMPLES)). */
#define GEN_STACK   4096
#define GEN_PRIO    K_LOWEST_APPLICATION_THREAD_PRIO
#define GEN_Q       (CONFIG_APP_PCAP_BURSTS / 8)
#define GEN_SAMPLES 8192U
#define GEN_SCRATCH (176U * 1024U)
/* Access addresses learnt from CONNECT_IND PDUs at most (the advertising one is extra). */
#define AA_LEARNT 4U

enum item_kind {
	ITEM_BURST,
	ITEM_WIDE,
};

struct item {
	uint8_t kind;
	struct burst *b;
	struct wide_run w;
};

K_MSGQ_DEFINE(dec_q, sizeof(struct item), DEC_Q, 8);
static K_THREAD_STACK_DEFINE(dec_stack, DEC_STACK);
static struct k_thread dec_thread;
static uint8_t scratch[SCRATCH] __aligned(16) ESP_SDR_DATA(SCRATCH, scratch);

K_MSGQ_DEFINE(gen_q, sizeof(struct burst *), GEN_Q, 4);
static K_THREAD_STACK_ARRAY_DEFINE(gen_stacks, APP_GEN_WORKERS, GEN_STACK);
static uint8_t gen_scratch[APP_GEN_WORKERS][GEN_SCRATCH] __aligned(16)
	ESP_SDR_DATA(SCRATCH, gen_scratch);

static struct {
	/* The burst kept for a neighbour that may follow (802.15.4 between two bins). */
	struct burst *held;
	/* Access addresses: the host's (pinned) and the learnt ones (oldest replaced). */
	struct dec_ble_aa host[DEC_BLE_AA_MAX];
	uint8_t host_n;
	struct dec_ble_aa learnt[AA_LEARNT];
	uint8_t learnt_n, learnt_next;
	struct k_spinlock aa_lock;
	/* The burst being decoded, for the emit callbacks. */
	const struct burst *cur;
	bool claimed;
	uint8_t rec[REC_BURST_MAX + REC_BLE_MAX] __aligned(4);
	char comment[REC_COMMENT_MAX];
	/* A record of a burst's metadata. */
	struct dec_generic_out meta;
} dc;

/* The generic analysis's workers: both take from gen_q. */
static struct gen_worker {
	struct k_thread thread;
	uint8_t rec[REC_BURST_MAX] __aligned(4);
	struct dec_generic_out out;
} gen[APP_GEN_WORKERS];

int decoder_put(struct burst *burst)
{
	struct item item = {.kind = ITEM_BURST, .b = burst};

	return k_msgq_put(&dec_q, &item, K_NO_WAIT) == 0 ? 0 : -ENOSPC;
}

int decoder_put_wide(const struct wide_run *run)
{
	struct item item = {.kind = ITEM_WIDE, .w = *run};

	return k_msgq_put(&dec_q, &item, K_NO_WAIT) == 0 ? 0 : -ENOSPC;
}

uint32_t decoder_backlog(void)
{
	return k_msgq_num_used_get(&dec_q);
}

/* ---- access addresses (PCAP_REQ_ADD_AA, CONNECT_IND) ---- */

int decoder_aa(uint16_t operation, uint32_t access_address, uint32_t crc_init)
{
	k_spinlock_key_t key = k_spin_lock(&dc.aa_lock);
	int ret = 0;

	if (operation == 2U) {
		dc.host_n = 0;
		dc.learnt_n = 0;
	} else if (operation == 0U) {
		if (dc.host_n < DEC_BLE_AA_MAX - 1U - AA_LEARNT) {
			dc.host[dc.host_n++] =
				(struct dec_ble_aa){.aa = access_address, .crc_init = crc_init};
		} else {
			ret = -ENOSPC;
		}
	} else if (operation == 1U) {
		for (unsigned int k = 0; k < dc.host_n; k++) {
			if (dc.host[k].aa == access_address) {
				dc.host[k] = dc.host[--dc.host_n];
				break;
			}
		}
	} else {
		ret = -EINVAL;
	}
	k_spin_unlock(&dc.aa_lock, key);
	return ret;
}

static void aa_learn(uint32_t access_address, uint32_t crc_init)
{
	k_spinlock_key_t key = k_spin_lock(&dc.aa_lock);

	for (unsigned int k = 0; k < dc.learnt_n; k++) {
		if (dc.learnt[k].aa == access_address) {
			dc.learnt[k].crc_init = crc_init;
			k_spin_unlock(&dc.aa_lock, key);
			return;
		}
	}
	dc.learnt[dc.learnt_next] = (struct dec_ble_aa){.aa = access_address, .crc_init = crc_init};
	dc.learnt_next = (uint8_t)((dc.learnt_next + 1U) % AA_LEARNT);
	dc.learnt_n = (uint8_t)MIN(dc.learnt_n + 1U, AA_LEARNT);
	k_spin_unlock(&dc.aa_lock, key);
}

static void ble_config(struct dec_ble_cfg *cfg, const struct burst *burst)
{
	k_spinlock_key_t key = k_spin_lock(&dc.aa_lock);

	*cfg = (struct dec_ble_cfg){
		.max_errors = 2,
		.phy_2m = burst->rate_hz == 4000000U,
		.keep_bad = (app_cfg.dec.flags & PCAP_DEC_BAD_CRC) != 0U,
	};
	cfg->aa[cfg->aa_count++] = (struct dec_ble_aa){.aa = DEC_BLE_ADV_AA,
						   .crc_init = DEC_BLE_ADV_CRC_INIT};
	for (unsigned int k = 0; k < dc.host_n && cfg->aa_count < DEC_BLE_AA_MAX; k++) {
		cfg->aa[cfg->aa_count++] = dc.host[k];
	}
	if ((app_cfg.dec.flags & PCAP_DEC_BLE_DATA) != 0U) {
		for (unsigned int k = 0; k < dc.learnt_n && cfg->aa_count < DEC_BLE_AA_MAX; k++) {
			cfg->aa[cfg->aa_count++] = dc.learnt[k];
		}
	}
	k_spin_unlock(&dc.aa_lock, key);
}

/* ---- packets out ---- */

/* The host time of sample @p sample of @p burst (sample may be before its first). */
static uint64_t sample_ns(const struct burst *burst, int64_t sample)
{
	int64_t axis_sample = (int64_t)burst->m0 + sample;

	return timebase_ns(axis_ns(axis_sample > 0 ? (uint64_t)axis_sample : 0U, burst->rate_hz));
}

static const char *comment(const struct burst *burst, int32_t offset_hz, float power,
			   uint32_t duration_us, const char *phy)
{
	const struct rec_meta meta = {
		.freq_hz = burst->freq_hz,
		.offset_hz = offset_hz,
		.power_dbfs_x10 = dec_dbfs_x10(power),
		.floor_dbfs_x10 = dec_dbfs_x10(burst->floor),
		.gain = burst->gain,
		.channel = burst->chan,
		.channels = burst->channels,
		.rate_hz = burst->rate_hz,
		.duration_us = duration_us,
		.phy = phy,
	};

	if ((app_cfg.dec.flags & PCAP_DEC_COMMENTS) == 0U ||
	    rec_comment(dc.comment, sizeof(dc.comment), &meta) < 0) {
		return NULL;
	}
	return dc.comment;
}

static void ble_emit(const struct dec_ble_pkt *pkt, void *user)
{
	const struct burst *burst = dc.cur;
	int rf_channel = dec_ble_rf_channel(burst->freq_hz);
	/* On air: the preamble (1 byte at LE 1M, 2 at LE 2M) and the bytes from the address on. */
	uint32_t air_us = pkt->phy == DEC_BLE_PHY_2M ? (2U + pkt->len) * 4U : (1U + pkt->len) * 8U;
	int record_bytes;

	ARG_UNUSED(user);
	if (pkt->crc_ok || !pkt->crc_checked) {
		dc.claimed = true;
	}
	if (pkt->conn_aa != 0U) {
		aa_learn(pkt->conn_aa, pkt->conn_crc_init);
	}
	record_bytes = rec_ble(dc.rec, sizeof(dc.rec), pkt, rf_channel);
	if (record_bytes <= 0) {
		return;
	}
	(void)output_packet(PCAP_IF_BLE, sample_ns(burst, pkt->start), dc.rec,
			    (uint32_t)record_bytes,
			    comment(burst, pkt->offset_hz, pkt->power, air_us,
				    pkt->phy == DEC_BLE_PHY_2M ? "LE 2M" : "LE 1M"));
}

static void wpan_emit(const struct dec_wpan_pkt *pkt, void *user)
{
	const struct burst *burst = dc.cur;
	/* A combined pair carries the middle frequency. */
	uint64_t freq = pkt->combined ? burst->freq_hz + burst->rate_hz / 4U : burst->freq_hz;
	int record_bytes;

	ARG_UNUSED(user);
	if (pkt->fcs_ok) {
		dc.claimed = true;
	}
	record_bytes = rec_wpan(dc.rec, sizeof(dc.rec), pkt, freq);
	if (record_bytes <= 0) {
		return;
	}
	(void)output_packet(
		PCAP_IF_WPAN, sample_ns(burst, pkt->start), dc.rec, (uint32_t)record_bytes,
		comment(burst, pkt->offset_hz, pkt->power, (6U + pkt->len) * 32U, "O-QPSK"));
}

/* ---- bursts ---- */

/*
 * The follow mode: what preamble symbols in a row say of 802.15.4 on the air. One lets 6 of 31
 * chips differ, a chance of some 4e-4. An 80 MS/s survey keeps 30 to 50 us of a frame, two or
 * three symbols: at the desk (25 s, 40 channels, three networks in range) two came by chance on an
 * empty channel about once in that time, so they count as half a sighting (FOLLOW_SIGHT_POINTS).
 */
#define WPAN_RUN_HALF 2U
#define WPAN_RUN_FULL 3U

static void sighted(const struct burst *burst, int channel, uint8_t run)
{
	if (run >= WPAN_RUN_HALF) {
		follow_report(channel, run >= WPAN_RUN_FULL ? FOLLOW_SIGHT_POINTS : 1U,
			      burst->channels > 1U);
	}
}

/* Bins @p lower and @p upper neighbours whose middle is an 802.15.4 channel, overlapping in
 * time. */
static bool wpan_pair(const struct burst *lower, const struct burst *upper)
{
	uint32_t spacing = lower->rate_hz / 2U;

	return lower->rate_hz == 4000000U && upper->rate_hz == lower->rate_hz && lower->n != 0U &&
	       upper->n != 0U && upper->freq_hz == lower->freq_hz + spacing &&
	       dec_wpan_channel(lower->freq_hz + spacing / 2U) != 0 &&
	       lower->m0 < upper->m0 + upper->n && upper->m0 < lower->m0 + lower->n;
}

static void decode_pair(struct burst *first, struct burst *second)
{
	uint8_t run = 0;
	const struct dec_wpan_cfg wpan_cfg = {
		.keep_bad = (app_cfg.dec.flags & PCAP_DEC_BAD_CRC) != 0U, .preamble_run = &run};
	struct burst *lower = first->freq_hz < second->freq_hz ? first : second,
		     *upper = lower == first ? second : first;

	if ((app_cfg.dec.flags & PCAP_DEC_WPAN) == 0U || !wpan_pair(lower, upper)) {
		return;
	}
	dc.cur = lower;
	(void)dec_wpan_run_pair(lower, upper, &wpan_cfg, scratch, sizeof(scratch), wpan_emit, NULL);
	sighted(lower, dec_wpan_channel((lower->freq_hz + upper->freq_hz) / 2U), run);
}

static void decode_wideband(const struct burst *burst)
{
	uint32_t spacing = burst->rate_hz / 2U;
	int lowest_bin = burst->wide_lo <= burst->channels / 2U
				 ? burst->wide_lo
				 : (int)burst->wide_lo - burst->channels;
	int highest_bin = burst->wide_hi <= burst->channels / 2U
				  ? burst->wide_hi
				  : (int)burst->wide_hi - burst->channels;
	struct pcap_burst_hdr hdr = {
		.flags = PCAP_BF_WIDEBAND,
		.freq_hz = burst->freq_hz,
		.bandwidth_hz = (uint32_t)(highest_bin - lowest_bin + 1) * spacing,
		.duration_us = (uint32_t)(axis_ns(burst->loud_to, burst->rate_hz) / 1000U),
		.modulation = PCAP_MOD_WIDEBAND,
		.rx_gain = burst->gain,
		.channel = (uint8_t)burst->wide_lo,
		.channels = (uint8_t)burst->channels,
		.power_dbfs_x10 = dec_dbfs_x10(burst->power),
		.floor_dbfs_x10 = dec_dbfs_x10(burst->floor),
		.peak_dbfs_x10 = dec_dbfs_x10(burst->power),
		.sample_rate_hz = burst->rate_hz,
	};
	int record_bytes;

	if ((app_cfg.dec.flags & PCAP_DEC_WIDEBAND) == 0U) {
		return;
	}
	record_bytes = rec_burst(dc.rec, sizeof(dc.rec), &hdr, NULL);
	if (record_bytes > 0) {
		(void)output_packet(PCAP_IF_BURST, sample_ns(burst, 0), dc.rec,
				    (uint32_t)record_bytes, NULL);
	}
}

/* Width records come at 80 MS/s only: the C6 does not sort at 40 (main.c, start_mode()). */
static void decode_wide_run(const struct wide_run *run)
{
	/* The mean frequency: the angle of the records' lag-one correlations, 80 MHz a turn. */
	float turn = atan2f(run->r1_q, run->r1_i) / ESP_SDR_TAU_F;
	struct pcap_burst_hdr hdr = {
		.flags = PCAP_BF_WIDEBAND,
		.freq_hz = (uint64_t)((int64_t)run->centre_hz +
				      (int64_t)lrintf(turn * (float)ESDR_GAPLESS_RATE_HZ)),
		.duration_us =
			(uint32_t)((run->end - run->index) / (ESDR_GAPLESS_RATE_HZ / 1000000U)),
		.modulation = PCAP_MOD_WIDEBAND,
		.rx_gain = run->gain,
		.power_dbfs_x10 = run->power_dbfs_x10,
		/* The C6 judged the samples; the P4 never saw them: no floor, no peak. */
		.floor_dbfs_x10 = INT16_MIN,
		.peak_dbfs_x10 = run->power_dbfs_x10,
		.sample_rate_hz = ESDR_GAPLESS_RATE_HZ,
	};
	int record_bytes;

	if ((app_cfg.dec.flags & PCAP_DEC_WIDEBAND) == 0U) {
		return;
	}
	record_bytes = rec_burst(dc.rec, sizeof(dc.rec), &hdr, NULL);
	if (record_bytes > 0) {
		(void)output_packet(PCAP_IF_BURST, timebase_ns(run->index * 25U / 2U), dc.rec,
				    (uint32_t)record_bytes, NULL);
	}
}

/*
 * A look at the loud part, at up to GATE_POINTS points: the power above the floor over the
 * floor, and the correlation one sample apart over the power above the floor (narrow: 0 without
 * power above it). In the channel mode (2 MS/s, the C6's boxcar) Bluetooth LE keeps narrow
 * above 0.7, a band filling the channel (a Wi-Fi edge) near 0: GATE_NARROW. A bank's bin,
 * oversampled twice, correlates a band filling it to some 0.7 (simulated through the prototype:
 * 0.69 to 0.72; Wi-Fi measured 0.6 to 0.9), LE 2M at 4 MS/s and LE 1M at 2 MS/s (2 samples a
 * symbol) to 0.78 to 0.88: GATE_NARROW_BANK. LE 1M at 4 MS/s keeps 0.95 (simulated; all 437
 * packets of a 40 MS/s survey above 0.9, 58 % of the 25000 other bursts below 0.85, and they
 * held most of the BLE decoder's time): below GATE_NARROW_1M a 4 MS/s burst gets the LE 2M
 * pass only, from GATE_NARROW_2M_MAX on (LE 2M keeps 0.88 at most) the LE 1M pass only.
 */
#define GATE_POINTS        256U
#define GATE_NARROW        0.45f
#define GATE_NARROW_BANK   0.75f
#define GATE_NARROW_1M     0.85f
#define GATE_NARROW_2M_MAX 0.92f
/*
 * Less narrow than this and clearly above the noise: a band filling the channel, nothing to
 * analyse (the analysis finds such bursts unknown or wideband; Bluetooth LE keeps 0.7 and more).
 */
#define GATE_WIDE   0.5f
#define GATE_SNR    1.0f

struct gate {
	float snr, narrow;
};

static struct gate gate_look(const struct burst *burst)
{
	uint32_t from = burst->loud_to > burst->loud_from ? burst->loud_from : 0U;
	uint32_t to_sample = burst->loud_to > burst->loud_from ? burst->loud_to : burst->n;
	uint32_t step = MAX((to_sample - from) / GATE_POINTS, 1U);
	float power_sum = 0.0f, corr_i = 0.0f, corr_q = 0.0f, sig;
	uint32_t pts = 0;
	struct gate look = {0};

	for (uint32_t k = MAX(from, 1U); k < to_sample; k += step, pts++) {
		float cur_i = burst->iq[2U * k], cur_q = burst->iq[2U * k + 1U];
		float prev_i = burst->iq[2U * k - 2U], prev_q = burst->iq[2U * k - 1U];

		power_sum += cur_i * cur_i + cur_q * cur_q;
		corr_i += cur_i * prev_i + cur_q * prev_q;
		corr_q += cur_q * prev_i - cur_i * prev_q;
	}
	sig = power_sum - burst->floor * (float)pts;
	if (sig > 0.0f && pts > 0U) {
		look.snr = burst->floor > 0.0f ? sig / (burst->floor * (float)pts) : 1e9f;
		look.narrow = sqrtf(corr_i * corr_i + corr_q * corr_q) / sig;
	}
	return look;
}

/* gate_look() once per burst. */
static struct gate gate(struct burst *burst)
{
	if ((burst->flags & BURST_F_GATED) == 0U) {
		struct gate look = gate_look(burst);

		burst->gate_snr = look.snr;
		burst->gate_narrow = look.narrow;
		burst->flags |= BURST_F_GATED;
	}
	return (struct gate){.snr = burst->gate_snr, .narrow = burst->gate_narrow};
}

/* On air, at LE 1M: an empty PDU 80 us, the longest 2120 us; LE 2M is shorter. */
#define BLE_US_MIN 64U
#define BLE_US_MAX 2400U
/* An 802.15.4 ACK is 352 us, the longest frame 4256 us. */
#define WPAN_US_MIN 300U
#define WPAN_US_MAX 4500U
/* What a burst of the survey needs for a look at its preamble in the follow mode: WPAN_RUN_HALF
 * symbols, less the filterbank's transient. */
#define WPAN_SAMPLES_SIGHT 120U

static void decode(struct burst *burst)
{
	const uint32_t flags = app_cfg.dec.flags;
	uint32_t loud =
		burst->loud_to > burst->loud_from ? burst->loud_to - burst->loud_from : burst->n;
	uint32_t loud_us = (uint32_t)(axis_ns(loud, burst->rate_hz) / 1000U);
	/* A burst cut at either end may hold part of a packet longer than its loud part (one
	 * shorter than the shortest packet holds none). */
	bool cut = (burst->flags & (BURST_F_TRUNCATED | BURST_F_CUT | BURST_F_DROPPED)) != 0U;
	/* In the follow mode a piece of a frame says where to go, though it decodes to nothing. */
	bool piece = (app_cfg.mode_flags & PCAP_MODE_F_FOLLOW) != 0U && burst->channels > 1U &&
		     burst->n >= WPAN_SAMPLES_SIGHT;

	dc.cur = burst;
	dc.claimed = false;
	if ((flags & PCAP_DEC_BLE) != 0U &&
	    (burst->rate_hz == 4000000U || burst->rate_hz == 2000000U) &&
	    dec_ble_rf_channel(burst->freq_hz) >= 0 && loud_us >= BLE_US_MIN &&
	    (cut || loud_us <= BLE_US_MAX) &&
	    gate(burst).narrow >= (burst->channels == 1U ? GATE_NARROW : GATE_NARROW_BANK)) {
		struct dec_ble_cfg ble_cfg;

		ble_config(&ble_cfg, burst);
		ble_cfg.skip_1m = burst->rate_hz == 4000000U && gate(burst).narrow < GATE_NARROW_1M;
		ble_cfg.phy_2m = ble_cfg.phy_2m && gate(burst).narrow < GATE_NARROW_2M_MAX;
		(void)dec_ble_run(burst, &ble_cfg, scratch, sizeof(scratch), ble_emit, NULL);
	}
	if ((flags & PCAP_DEC_WPAN) != 0U &&
	    (burst->rate_hz == 4000000U || burst->rate_hz == 2000000U) &&
	    dec_wpan_channel(burst->freq_hz) != 0 &&
	    (piece || (loud_us >= WPAN_US_MIN && (cut || loud_us <= WPAN_US_MAX)))) {
		uint8_t run = 0;
		const struct dec_wpan_cfg wpan_cfg = {.keep_bad = (flags & PCAP_DEC_BAD_CRC) != 0U,
						.preamble_run = &run};

		(void)dec_wpan_run(burst, &wpan_cfg, scratch, sizeof(scratch), wpan_emit, NULL);
		sighted(burst, dec_wpan_channel(burst->freq_hz), run);
	}
	if (dc.claimed) {
		burst->flags |= BURST_F_CLAIMED;
	}
}

/* A record of @p burst's metadata alone: modulation @p mod, PCAP_BF_* @p flags added. */
static void record_meta(const struct burst *burst, uint8_t mod, uint16_t flags)
{
	struct burst meta_only = *burst;
	int record_bytes;

	meta_only.n = 0U;
	meta_only.iq = NULL;
	if (dec_generic_run(&meta_only, NULL, NULL, 0U, &dc.meta) != 0) {
		return;
	}
	if (mod != PCAP_MOD_UNKNOWN) {
		dc.meta.hdr.modulation = mod;
	}
	dc.meta.hdr.flags |= flags;
	record_bytes = rec_burst(dc.rec, sizeof(dc.rec), &dc.meta.hdr, NULL);
	if (record_bytes > 0) {
		(void)output_packet(PCAP_IF_BURST, sample_ns(burst, dc.meta.start), dc.rec,
				    (uint32_t)record_bytes, NULL);
	}
}

/*
 * The decoder thread is done with @p burst: back to the pool, or to the generic analysis when no
 * decoder claimed it (a band filling the channel goes out as a wideband record, a burst the
 * analysis has no room for as a record of its metadata).
 */
static void done(struct burst *burst)
{
	uint32_t min_us = app_cfg.dec.min_burst_us != 0U ? app_cfg.dec.min_burst_us : 20U;
	uint32_t loud =
		burst->loud_to > burst->loud_from ? burst->loud_to - burst->loud_from : burst->n;
	struct gate look;

	if ((burst->flags & BURST_F_CLAIMED) != 0U ||
	    (app_cfg.dec.flags & PCAP_DEC_GENERIC) == 0U || burst->n == 0U ||
	    axis_ns(loud, burst->rate_hz) < 1000U * min_us) {
		burst_put(burst);
		return;
	}
	look = gate(burst);
	if (look.snr >= GATE_SNR && look.narrow < GATE_WIDE) {
		record_meta(burst, PCAP_MOD_WIDEBAND, 0U);
		app_stats.generic_wide++;
		burst_put(burst);
		return;
	}
	if (k_msgq_put(&gen_q, &burst, K_NO_WAIT) != 0) {
		record_meta(burst, PCAP_MOD_UNKNOWN, PCAP_BF_SKIPPED);
		app_stats.generic_skipped++;
		burst_put(burst);
	}
}

static void handle(struct item *item)
{
	struct burst *burst = item->b;
	uint64_t start_cycles = esdr_pfbq_cycles();

	if (item->kind == ITEM_WIDE) {
		decode_wide_run(&item->w);
	} else if ((burst->flags & BURST_F_WIDEBAND) != 0U) {
		decode_wideband(burst);
		burst_put(burst);
	} else {
		decode(burst);
		/* The burst before may be this one's neighbour: 802.15.4 between their bins. */
		if (dc.held != NULL) {
			decode_pair(dc.held, burst);
			done(dc.held);
			dc.held = NULL;
		}
		if (burst->rate_hz == 4000000U && burst->channels > 1U) {
			dc.held = burst;
		} else {
			done(burst);
		}
	}
	app_stats.decoded++;
	app_stats.dec_cycles += esdr_pfbq_cycles() - start_cycles;
}

static void dec_fn(void *p1, void *p2, void *p3)
{
	struct item item;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		if (k_msgq_get(&dec_q, &item, K_MSEC(OUTPUT_FLUSH_MS / 2)) == 0) {
			handle(&item);
		} else if (dc.held != NULL) {
			/* Nothing came: the held burst has no neighbour. */
			done(dc.held);
			dc.held = NULL;
		}
		output_poll();
	}
}

/* ---- the generic analysis ---- */

static void analyse(unsigned int k, const struct burst *burst)
{
	const struct dec_generic_cfg generic_cfg = {
		.max_bits = app_cfg.dec.max_bits != 0U ? app_cfg.dec.max_bits : PCAP_BURST_BITS_MAX,
		.max_samples = GEN_SAMPLES,
	};
	struct gen_worker *worker = &gen[k];
	int record_bytes;

	if (dec_generic_run(burst, &generic_cfg, gen_scratch[k], sizeof(gen_scratch[k]),
			    &worker->out) != 0) {
		return;
	}
	record_bytes =
		rec_burst(worker->rec, sizeof(worker->rec), &worker->out.hdr, worker->out.bits);
	if (record_bytes > 0) {
		(void)output_packet(PCAP_IF_BURST, sample_ns(burst, worker->out.start), worker->rec,
				    (uint32_t)record_bytes, NULL);
	}
}

static void gen_fn(void *p1, void *p2, void *p3)
{
	unsigned int k = (unsigned int)(uintptr_t)p1;
	struct burst *burst;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		uint64_t start_cycles;

		(void)k_msgq_get(&gen_q, &burst, K_FOREVER);
		start_cycles = esdr_pfbq_cycles();
		analyse(k, burst);
		burst_put(burst);
		app_stats.generic[k]++;
		app_stats.generic_cycles[k] += esdr_pfbq_cycles() - start_cycles;
	}
}

void decoder_init(void)
{
	size_t need = MAX(dec_ble_scratch(BURST_MAX_SAMPLES), dec_wpan_scratch(BURST_MAX_SAMPLES));

	if (need > sizeof(scratch) ||
	    dec_generic_scratch(BURST_MAX_SAMPLES) > sizeof(gen_scratch[0])) {
		LOG_ERR("decoders need %u and %u bytes of scratch, %u and %u at hand",
			(unsigned int)need, (unsigned int)dec_generic_scratch(BURST_MAX_SAMPLES),
			(unsigned int)sizeof(scratch), (unsigned int)sizeof(gen_scratch[0]));
	}
	k_thread_create(&dec_thread, dec_stack, K_THREAD_STACK_SIZEOF(dec_stack), dec_fn, NULL,
			NULL, NULL, DEC_PRIO, 0, K_FOREVER);
	k_thread_name_set(&dec_thread, "decoder");
	for (unsigned int k = 0; k < APP_GEN_WORKERS; k++) {
		k_thread_create(&gen[k].thread, gen_stacks[k], K_THREAD_STACK_SIZEOF(gen_stacks[k]),
				gen_fn, (void *)(uintptr_t)k, NULL, NULL, GEN_PRIO, 0, K_FOREVER);
		k_thread_name_set(&gen[k].thread, k == 0U ? "generic" : "generic 1");
	}
#if defined(CONFIG_SMP)
	/* Pinned, so the cycle counts (mcycle, per core) stay on one core; the second generic
	 * worker below the stream on its core takes the time the stream leaves.
	 */
	bool pinned = k_thread_cpu_pin(&dec_thread, CONFIG_APP_PCAP_DECODE_CPU) == 0;

	for (unsigned int k = 0; k < APP_GEN_WORKERS; k++) {
		int cpu = k == 0U ? CONFIG_APP_PCAP_DECODE_CPU : CONFIG_APP_PCAP_STREAM_CPU;

		if (k_thread_cpu_pin(&gen[k].thread, cpu) != 0) {
			pinned = false;
		}
	}
	if (!pinned) {
		LOG_ERR("decoder threads not pinned");
	}
#endif
	k_thread_start(&dec_thread);
	for (unsigned int k = 0; k < APP_GEN_WORKERS; k++) {
		k_thread_start(&gen[k].thread);
	}
}
