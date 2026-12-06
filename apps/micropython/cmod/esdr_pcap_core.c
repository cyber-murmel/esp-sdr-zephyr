/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The Pcap app's packet capture (esdr_pcap_core.h). The detector is apps/pcap's src/narrow.c
 * on int16 samples; the decoding of a closed burst is its src/decoder.c (decode(), done(),
 * record_meta()) for one channel, at once (esdr_pcap_feed()) or by the other end of a queue.
 * The detector's fields are its thread's, the decoders' theirs; the two queues of buffer
 * numbers are the only shared state (one producer, one consumer each).
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include "dec_util.h"
#include "decode.h"
#include "esdr_pcap_core.h"
#include "pcap_proto.h"
#include "pcapng.h"
#include "records.h"

/* The detector (apps/pcap/src/narrow.c): samples a block, the pre-roll, quiet blocks before
 * closing, loud blocks a burst needs, blocks the floor is first learnt from and its follow
 * rate. */
#define NB_BLOCK    16U
#define NB_PRE      64U
#define NB_HANG     6U
#define NB_MIN_LOUD 3U
#define NB_LEARN    32U
#define NB_FOLLOW   64.0f

/* The decoders' gates and limits (apps/pcap/src/decoder.c, which gives their reasons). */
#define GATE_POINTS        256U
#define GATE_NARROW        0.45f
#define GATE_NARROW_1M     0.85f
#define GATE_NARROW_2M_MAX 0.92f
#define GATE_WIDE          0.5f
#define GATE_SNR           1.0f
#define BLE_US_MIN         64U
#define BLE_US_MAX         2400U
#define WPAN_US_MIN        300U
#define WPAN_US_MAX        4500U
#define MIN_BURST_US       20U
#define GEN_SAMPLES        8192U
#define AA_LEARNT          4U

/* Packets one call keeps at most. */
#define OUT_MAX 128U

#define MAX_OF(a, b) ((a) > (b) ? (a) : (b))
#define MIN_OF(a, b) ((a) < (b) ? (a) : (b))

struct out_item {
	int64_t at;
	int32_t offset_hz;
	uint32_t duration_us;
	int16_t power_x10, floor_x10;
	uint16_t len, comment_len;
	uint8_t iface;
	bool ok;
};

struct esdr_pcap {
	struct esdr_pcap_cfg cfg;
	/* The detector's floor, the current block's power sum and samples, quiet blocks in a row
	 * while open, blocks learnt. */
	float floor;
	uint64_t acc;
	uint32_t in_block, quiet, learnt;
	float learn[NB_LEARN];
	/* The last NB_PRE samples (a word each: an I, Q pair in memory), oldest at pre_at once
	 * full. */
	uint32_t pre[NB_PRE];
	uint32_t pre_at, pre_n;
	/* The next sample's index on the caller's axis. */
	int64_t next;
	bool have_next, open, skip, loud_set;
	uint32_t loud_blocks;
	/* The burst being assembled (in the pool), NULL while none is open, and buffers the
	 * detector holds besides (taken from free_q, or its own bursts that went unseen). */
	struct burst *cur;
	uint8_t own[ESDR_PCAP_POOL_MAX];
	uint32_t own_n;
	/* esdr_pcap_feed(): each burst decoded as it closes. */
	bool sync;
	/* The pool: burst buffers (iq: burst_max samples each), free ones for the detector and
	 * closed ones for the decoders. */
	struct burst slot[ESDR_PCAP_POOL_MAX];
	struct queue {
		uint32_t head, tail;
		uint8_t idx[ESDR_PCAP_POOL_MAX];
	} free_q, closed_q;
	/* Bursts no decoder can claim, by their numbers alone (the detector's copies, no samples),
	 * so that their buffers stay free for the others while the decoders are behind. */
	struct meta_queue {
		uint32_t head, tail;
		struct burst b[ESDR_PCAP_POOL_MAX];
	} meta_q;
	/* The burst being decoded. */
	struct burst *b;
	/* Access addresses of CONNECT_IND PDUs seen, the newest AA_LEARNT. */
	struct dec_ble_aa learnt_aa[AA_LEARNT];
	uint8_t learnt_n, learnt_next;
	bool claimed;
	uint32_t analyse_left;
	void *scratch;
	size_t scratch_len;
	uint8_t rec[REC_BURST_MAX + REC_BLE_MAX] __attribute__((aligned(4)));
	char comment[REC_COMMENT_MAX];
	struct dec_generic_out gen;
	/* The packets of the last call: ESDR_PCAP_OUT_BYTES at out, where each starts. */
	uint8_t *out;
	uint32_t out_fill, out_n;
	uint32_t off[OUT_MAX];
	struct esdr_pcap_stats st;
};

static uint32_t now(const struct esdr_pcap *pcap)
{
	return pcap->cfg.clock != NULL ? pcap->cfg.clock() : 0U;
}

static size_t al16(size_t bytes)
{
	return (bytes + 15U) & ~(size_t)15U;
}

static uint32_t burst_max(const struct esdr_pcap_cfg *cfg)
{
	return cfg->burst_max != 0U ? cfg->burst_max : cfg->rate_hz / 200U;
}

static uint32_t pool_size(const struct esdr_pcap_cfg *cfg)
{
	return cfg->pool != 0U ? cfg->pool : 2U;
}

/* ---- the queues: one thread puts, one takes ---- */

static bool q_put(struct queue *q, uint8_t slot_index)
{
	uint32_t head = q->head;

	if (head - __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE) >= ESDR_PCAP_POOL_MAX) {
		return false;
	}
	q->idx[head % ESDR_PCAP_POOL_MAX] = slot_index;
	__atomic_store_n(&q->head, head + 1U, __ATOMIC_RELEASE);
	return true;
}

static bool q_get(struct queue *q, uint8_t *slot_index)
{
	uint32_t tail = q->tail;

	if (tail == __atomic_load_n(&q->head, __ATOMIC_ACQUIRE)) {
		return false;
	}
	*slot_index = q->idx[tail % ESDR_PCAP_POOL_MAX];
	__atomic_store_n(&q->tail, tail + 1U, __ATOMIC_RELEASE);
	return true;
}

static uint32_t q_len(const struct queue *q)
{
	return __atomic_load_n(&q->head, __ATOMIC_ACQUIRE) -
	       __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE);
}

/* The decoders' side: a buffer back to the detector. */
static void slot_free(struct esdr_pcap *pcap, struct burst *burst_info)
{
	(void)q_put(&pcap->free_q, (uint8_t)(burst_info - pcap->slot));
}

/* The detector's side: a buffer it keeps, and one for a new burst (NULL: none free). */
static void slot_keep(struct esdr_pcap *pcap, struct burst *burst_info)
{
	pcap->own[pcap->own_n++] = (uint8_t)(burst_info - pcap->slot);
}

static struct burst *slot_take(struct esdr_pcap *pcap)
{
	uint8_t k;

	if (pcap->own_n != 0U) {
		return &pcap->slot[pcap->own[--pcap->own_n]];
	}
	return q_get(&pcap->free_q, &k) ? &pcap->slot[k] : NULL;
}

/* The metadata queue: the detector puts copies without samples, the decoders take them. */
static bool m_put(struct meta_queue *q, const struct burst *burst_info)
{
	uint32_t head = q->head;

	if (head - __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE) >= ESDR_PCAP_POOL_MAX) {
		return false;
	}
	q->b[head % ESDR_PCAP_POOL_MAX] = *burst_info;
	q->b[head % ESDR_PCAP_POOL_MAX].iq = NULL;
	__atomic_store_n(&q->head, head + 1U, __ATOMIC_RELEASE);
	return true;
}

static bool m_get(struct meta_queue *q, struct burst *burst_info)
{
	uint32_t tail = q->tail;

	if (tail == __atomic_load_n(&q->head, __ATOMIC_ACQUIRE)) {
		return false;
	}
	*burst_info = q->b[tail % ESDR_PCAP_POOL_MAX];
	__atomic_store_n(&q->tail, tail + 1U, __ATOMIC_RELEASE);
	return true;
}

static uint32_t m_len(const struct meta_queue *q)
{
	return __atomic_load_n(&q->head, __ATOMIC_ACQUIRE) -
	       __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE);
}

static size_t scratch_size(uint32_t burst_samples)
{
	return MAX_OF(MAX_OF(dec_ble_scratch(burst_samples), dec_wpan_scratch(burst_samples)),
		      dec_generic_scratch(burst_samples));
}

size_t esdr_pcap_size(const struct esdr_pcap_cfg *cfg)
{
	uint32_t burst_samples;

	if (cfg == NULL || (cfg->rate_hz != 2000000U && cfg->rate_hz != 4000000U) ||
	    cfg->shift > 8U) {
		return 0;
	}
	burst_samples = burst_max(cfg);
	if (burst_samples < 2U * NB_PRE || burst_samples > BURST_MAX_SAMPLES ||
	    pool_size(cfg) < 2U || pool_size(cfg) > ESDR_PCAP_POOL_MAX) {
		return 0;
	}
	return 16U + al16(sizeof(struct esdr_pcap)) +
	       pool_size(cfg) * al16(4U * (size_t)burst_samples) +
	       al16(scratch_size(burst_samples)) + ESDR_PCAP_OUT_BYTES;
}

static void detector_reset(struct esdr_pcap *pcap)
{
	pcap->floor = 0.0f;
	pcap->acc = 0U;
	pcap->in_block = 0U;
	pcap->quiet = 0U;
	pcap->learnt = 0U;
	pcap->pre_at = 0U;
	pcap->pre_n = 0U;
	pcap->have_next = false;
	pcap->open = false;
	pcap->skip = false;
	if (pcap->cur != NULL) {
		slot_keep(pcap, pcap->cur);
		pcap->cur = NULL;
	}
}

struct esdr_pcap *esdr_pcap_init(void *mem, size_t size, const struct esdr_pcap_cfg *cfg)
{
	size_t need = esdr_pcap_size(cfg);
	uint8_t *cursor = mem;
	struct esdr_pcap *pcap;
	uint32_t burst_samples;

	if (need == 0U || mem == NULL || size < need) {
		return NULL;
	}
	cursor = (uint8_t *)al16((uintptr_t)cursor);
	pcap = (struct esdr_pcap *)cursor;
	memset(pcap, 0, sizeof(*pcap));
	pcap->cfg = *cfg;
	if (!(pcap->cfg.ratio > 1.0f)) {
		pcap->cfg.ratio = 4.0f;
	}
	burst_samples = burst_max(cfg);
	pcap->cfg.burst_max = burst_samples;
	pcap->cfg.pool = pool_size(cfg);
	cursor += al16(sizeof(*pcap));
	for (uint32_t k = 0; k < pcap->cfg.pool; k++) {
		pcap->slot[k].iq = (int16_t *)cursor;
		cursor += al16(4U * (size_t)burst_samples);
		(void)q_put(&pcap->free_q, (uint8_t)k);
	}
	pcap->scratch = cursor;
	pcap->scratch_len = al16(scratch_size(burst_samples));
	cursor += pcap->scratch_len;
	pcap->out = cursor;
	detector_reset(pcap);
	return pcap;
}

void esdr_pcap_tune(struct esdr_pcap *pcap, uint64_t freq_hz, uint8_t gain)
{
	pcap->cfg.freq_hz = freq_hz;
	pcap->cfg.gain = gain;
	detector_reset(pcap);
}

void esdr_pcap_get_stats(const struct esdr_pcap *pcap, struct esdr_pcap_stats *stats)
{
	*stats = pcap->st;
}

uint32_t esdr_pcap_rate(const struct esdr_pcap *pcap)
{
	return pcap->cfg.rate_hz;
}

/* ---- the packets of a call ---- */

static void put(struct esdr_pcap *pcap, uint8_t iface, bool crc_ok, int64_t start_at,
		int16_t power_x10, int32_t offset_hz, uint32_t duration_us, const uint8_t *rec,
		uint32_t len, const char *comment)
{
	size_t comment_bytes = comment != NULL ? strlen(comment) + 1U : 0U;
	size_t need = (sizeof(struct out_item) + len + comment_bytes + 7U) & ~(size_t)7U;
	struct out_item item = {
		.at = start_at,
		.offset_hz = offset_hz,
		.duration_us = duration_us,
		.power_x10 = power_x10,
		.floor_x10 = dec_dbfs_x10(pcap->b->floor),
		.len = (uint16_t)len,
		.comment_len = (uint16_t)comment_bytes,
		.iface = iface,
		.ok = crc_ok,
	};
	uint8_t *dest;

	if (pcap->out_n >= OUT_MAX || pcap->out_fill + need > ESDR_PCAP_OUT_BYTES ||
	    len > UINT16_MAX) {
		pcap->st.lost++;
		return;
	}
	dest = pcap->out + pcap->out_fill;
	memcpy(dest, &item, sizeof(item));
	memcpy(dest + sizeof(item), rec, len);
	if (comment_bytes != 0U) {
		memcpy(dest + sizeof(item) + len, comment, comment_bytes);
	}
	pcap->off[pcap->out_n++] = pcap->out_fill;
	pcap->out_fill += (uint32_t)need;
}

bool esdr_pcap_next(const struct esdr_pcap *pcap, uint32_t k, struct esdr_pcap_pkt *pkt)
{
	struct out_item item;
	const uint8_t *q;

	if (k >= pcap->out_n) {
		return false;
	}
	q = pcap->out + pcap->off[k];
	memcpy(&item, q, sizeof(item));
	*pkt = (struct esdr_pcap_pkt){
		.iface = item.iface,
		.ok = item.ok,
		.power_x10 = item.power_x10,
		.floor_x10 = item.floor_x10,
		.at = item.at,
		.offset_hz = item.offset_hz,
		.duration_us = item.duration_us,
		.rec = q + sizeof(item),
		.len = item.len,
		.comment =
			item.comment_len != 0U ? (const char *)q + sizeof(item) + item.len : NULL,
	};
	return true;
}

/* ---- decoding a closed burst (apps/pcap/src/decoder.c) ---- */

static uint32_t span_us(uint32_t samples, uint32_t rate_hz)
{
	return (uint32_t)((uint64_t)samples * 1000000U / rate_hz);
}

static const char *comment(struct esdr_pcap *pcap, int32_t offset_hz, float power,
			   uint32_t duration_us, const char *phy)
{
	const struct burst *burst_info = pcap->b;
	const struct rec_meta meta = {
		.freq_hz = burst_info->freq_hz,
		.offset_hz = offset_hz,
		.power_dbfs_x10 = dec_dbfs_x10(power),
		.floor_dbfs_x10 = dec_dbfs_x10(burst_info->floor),
		.gain = burst_info->gain,
		.channel = burst_info->chan,
		.channels = burst_info->channels,
		.rate_hz = burst_info->rate_hz,
		.duration_us = duration_us,
		.phy = phy,
	};

	if ((pcap->cfg.decoders & PCAP_DEC_COMMENTS) == 0U ||
	    rec_comment(pcap->comment, sizeof(pcap->comment), &meta) < 0) {
		return NULL;
	}
	return pcap->comment;
}

static void aa_learn(struct esdr_pcap *pcap, uint32_t access_addr, uint32_t crc_init)
{
	for (unsigned int k = 0; k < pcap->learnt_n; k++) {
		if (pcap->learnt_aa[k].aa == access_addr) {
			pcap->learnt_aa[k].crc_init = crc_init;
			return;
		}
	}
	pcap->learnt_aa[pcap->learnt_next] =
		(struct dec_ble_aa){.aa = access_addr, .crc_init = crc_init};
	pcap->learnt_next = (uint8_t)((pcap->learnt_next + 1U) % AA_LEARNT);
	pcap->learnt_n = (uint8_t)MIN_OF(pcap->learnt_n + 1U, AA_LEARNT);
}

void esdr_pcap_learn(struct esdr_pcap *pcap, uint32_t access_addr, uint32_t crc_init)
{
	aa_learn(pcap, access_addr, crc_init);
}

bool esdr_pcap_learnt(const struct esdr_pcap *pcap, uint32_t k, uint32_t *access_addr,
		      uint32_t *crc_init)
{
	if (k >= pcap->learnt_n) {
		return false;
	}
	*access_addr = pcap->learnt_aa[k].aa;
	*crc_init = pcap->learnt_aa[k].crc_init;
	return true;
}

static void ble_emit(const struct dec_ble_pkt *pkt, void *user)
{
	struct esdr_pcap *pcap = user;
	const struct burst *burst_info = pcap->b;
	/* On air: the preamble (1 byte at LE 1M, 2 at LE 2M) and the bytes from the address on. */
	uint32_t air_us = pkt->phy == DEC_BLE_PHY_2M ? (2U + pkt->len) * 4U : (1U + pkt->len) * 8U;
	bool crc_good = pkt->crc_ok || !pkt->crc_checked;
	int rec_len;

	if (crc_good) {
		pcap->claimed = true;
	}
	if (pkt->conn_aa != 0U) {
		aa_learn(pcap, pkt->conn_aa, pkt->conn_crc_init);
	}
	rec_len =
		rec_ble(pcap->rec, sizeof(pcap->rec), pkt, dec_ble_rf_channel(burst_info->freq_hz));
	if (rec_len <= 0) {
		return;
	}
	if (crc_good) {
		pcap->st.ble++;
	} else {
		pcap->st.ble_bad++;
	}
	put(pcap, PCAP_IF_BLE, crc_good, (int64_t)burst_info->m0 + pkt->start,
	    dec_dbfs_x10(pkt->power), pkt->offset_hz, air_us, pcap->rec, (uint32_t)rec_len,
	    comment(pcap, pkt->offset_hz, pkt->power, air_us,
		    pkt->phy == DEC_BLE_PHY_2M ? "LE 2M" : "LE 1M"));
}

static void wpan_emit(const struct dec_wpan_pkt *pkt, void *user)
{
	struct esdr_pcap *pcap = user;
	const struct burst *burst_info = pcap->b;
	uint32_t air_us = (6U + pkt->len) * 32U;
	int rec_len;

	if (pkt->fcs_ok) {
		pcap->claimed = true;
	}
	rec_len = rec_wpan(pcap->rec, sizeof(pcap->rec), pkt, burst_info->freq_hz);
	if (rec_len <= 0) {
		return;
	}
	if (pkt->fcs_ok) {
		pcap->st.wpan++;
	} else {
		pcap->st.wpan_bad++;
	}
	put(pcap, PCAP_IF_WPAN, pkt->fcs_ok, (int64_t)burst_info->m0 + pkt->start,
	    dec_dbfs_x10(pkt->power), pkt->offset_hz, air_us, pcap->rec, (uint32_t)rec_len,
	    comment(pcap, pkt->offset_hz, pkt->power, air_us, "O-QPSK"));
}

struct gate {
	float snr, narrow;
};

/* decoder.c's gate_look(): power above the floor over the floor, and the correlation one
 * sample apart over that power, at up to GATE_POINTS points of the loud part. */
static struct gate gate_look(const struct burst *burst_info)
{
	uint32_t from = burst_info->loud_to > burst_info->loud_from ? burst_info->loud_from : 0U;
	uint32_t until =
		burst_info->loud_to > burst_info->loud_from ? burst_info->loud_to : burst_info->n;
	uint32_t step = MAX_OF((until - from) / GATE_POINTS, 1U);
	float power_sum = 0.0f, corr_re = 0.0f, corr_im = 0.0f, sig;
	uint32_t pts = 0;
	struct gate verdict = {0};

	for (uint32_t k = MAX_OF(from, 1U); k < until; k += step, pts++) {
		float cur_i = burst_info->iq[2U * k], cur_q = burst_info->iq[2U * k + 1U];
		float prev_i = burst_info->iq[2U * k - 2U], prev_q = burst_info->iq[2U * k - 1U];

		power_sum += cur_i * cur_i + cur_q * cur_q;
		corr_re += cur_i * prev_i + cur_q * prev_q;
		corr_im += cur_q * prev_i - cur_i * prev_q;
	}
	sig = power_sum - burst_info->floor * (float)pts;
	if (sig > 0.0f && pts > 0U) {
		verdict.snr =
			burst_info->floor > 0.0f ? sig / (burst_info->floor * (float)pts) : 1e9f;
		verdict.narrow = sqrtf(corr_re * corr_re + corr_im * corr_im) / sig;
	}
	return verdict;
}

/* gate_look() once per burst (decoder.c's gate()): the detector may have looked already. */
static struct gate gate(struct burst *burst_info)
{
	if ((burst_info->flags & BURST_F_GATED) == 0U) {
		struct gate verdict = gate_look(burst_info);

		burst_info->gate_snr = verdict.snr;
		burst_info->gate_narrow = verdict.narrow;
		burst_info->flags |= BURST_F_GATED;
	}
	return (struct gate){.snr = burst_info->gate_snr, .narrow = burst_info->gate_narrow};
}

/* A record of the burst's metadata alone (decoder.c's record_meta()). */
static void record_meta(struct esdr_pcap *pcap, uint8_t mod, uint16_t flags)
{
	struct burst meta_copy = *pcap->b;
	struct pcap_burst_hdr *hdr = &pcap->gen.hdr;
	int rec_len;

	meta_copy.n = 0U;
	meta_copy.iq = NULL;
	if (dec_generic_run(&meta_copy, NULL, NULL, 0U, &pcap->gen) != 0) {
		return;
	}
	if (mod != PCAP_MOD_UNKNOWN) {
		hdr->modulation = mod;
	}
	hdr->flags |= flags;
	rec_len = rec_burst(pcap->rec, sizeof(pcap->rec), hdr, NULL);
	if (rec_len > 0) {
		put(pcap, PCAP_IF_BURST, true, (int64_t)pcap->b->m0 + pcap->gen.start,
		    hdr->power_dbfs_x10, hdr->offset_hz, hdr->duration_us, pcap->rec,
		    (uint32_t)rec_len, NULL);
	}
}

static void analyse(struct esdr_pcap *pcap)
{
	const struct dec_generic_cfg generic_cfg = {
		.max_bits = PCAP_BURST_BITS_MAX,
		.max_samples = GEN_SAMPLES,
	};
	struct pcap_burst_hdr *hdr = &pcap->gen.hdr;
	int rec_len;

	if (dec_generic_run(pcap->b, &generic_cfg, pcap->scratch, pcap->scratch_len, &pcap->gen) !=
	    0) {
		return;
	}
	rec_len = rec_burst(pcap->rec, sizeof(pcap->rec), hdr, pcap->gen.bits);
	if (rec_len > 0) {
		put(pcap, PCAP_IF_BURST, true, (int64_t)pcap->b->m0 + pcap->gen.start,
		    hdr->power_dbfs_x10, hdr->offset_hz, hdr->duration_us, pcap->rec,
		    (uint32_t)rec_len, NULL);
	}
}

/* What no decoder claimed: a band filling the channel as a record unanalysed, the rest
 * analysed while the call's budget lasts, then as records of their metadata (decoder.c's
 * done()). */
static void unclaimed(struct esdr_pcap *pcap)
{
	struct burst *burst_info = pcap->b;
	uint32_t loud = burst_info->loud_to > burst_info->loud_from
				? burst_info->loud_to - burst_info->loud_from
				: burst_info->n;
	struct gate verdict;

	if ((pcap->cfg.decoders & PCAP_DEC_GENERIC) == 0U || burst_info->n == 0U ||
	    span_us(loud, burst_info->rate_hz) < MIN_BURST_US) {
		return;
	}
	verdict = gate(burst_info);
	if (verdict.snr >= GATE_SNR && verdict.narrow < GATE_WIDE) {
		record_meta(pcap, PCAP_MOD_WIDEBAND, 0U);
		pcap->st.wide++;
	} else if (pcap->analyse_left == 0U) {
		record_meta(pcap, PCAP_MOD_UNKNOWN, PCAP_BF_SKIPPED);
		pcap->st.skipped++;
	} else {
		uint32_t start_cycles = now(pcap);

		pcap->analyse_left--;
		analyse(pcap);
		pcap->st.generic++;
		pcap->st.cyc_generic += now(pcap) - start_cycles;
	}
}

#define WANT_BLE  0x1U
#define WANT_WPAN 0x2U

/* The decoders decode() gives @p burst_info (decoder.c's decode()'s conditions); looks at it once.
 */
static uint32_t wants(const struct esdr_pcap *pcap, struct burst *burst_info)
{
	const uint32_t flags = pcap->cfg.decoders;
	uint32_t loud = burst_info->loud_to > burst_info->loud_from
				? burst_info->loud_to - burst_info->loud_from
				: burst_info->n;
	uint32_t loud_us = span_us(loud, burst_info->rate_hz);
	bool cut = (burst_info->flags & (BURST_F_TRUNCATED | BURST_F_CUT | BURST_F_DROPPED)) != 0U;
	uint32_t wanted = 0;

	if ((flags & PCAP_DEC_BLE) != 0U && dec_ble_rf_channel(burst_info->freq_hz) >= 0 &&
	    loud_us >= BLE_US_MIN && (cut || loud_us <= BLE_US_MAX) &&
	    gate(burst_info).narrow >= GATE_NARROW) {
		wanted |= WANT_BLE;
	}
	if ((flags & PCAP_DEC_WPAN) != 0U && dec_wpan_channel(burst_info->freq_hz) != 0 &&
	    loud_us >= WPAN_US_MIN && (cut || loud_us <= WPAN_US_MAX)) {
		wanted |= WANT_WPAN;
	}
	return wanted;
}

static void decode(struct esdr_pcap *pcap)
{
	struct burst *burst_info = pcap->b;
	const uint32_t flags = pcap->cfg.decoders;
	const uint32_t wanted = wants(pcap, burst_info);
	struct gate verdict = gate(burst_info);

	pcap->claimed = false;
	if ((wanted & WANT_BLE) != 0U) {
		struct dec_ble_cfg ble_cfg = {
			.max_errors = 2,
			.phy_2m = burst_info->rate_hz == 4000000U &&
				  verdict.narrow < GATE_NARROW_2M_MAX,
			.skip_1m =
				burst_info->rate_hz == 4000000U && verdict.narrow < GATE_NARROW_1M,
			.keep_bad = (flags & PCAP_DEC_BAD_CRC) != 0U,
		};

		ble_cfg.aa[ble_cfg.aa_count++] =
			(struct dec_ble_aa){.aa = DEC_BLE_ADV_AA, .crc_init = DEC_BLE_ADV_CRC_INIT};
		if ((flags & PCAP_DEC_BLE_DATA) != 0U) {
			for (unsigned int k = 0;
			     k < pcap->learnt_n && ble_cfg.aa_count < DEC_BLE_AA_MAX; k++) {
				ble_cfg.aa[ble_cfg.aa_count++] = pcap->learnt_aa[k];
			}
		}
		uint32_t start_cycles = now(pcap);

		(void)dec_ble_run(burst_info, &ble_cfg, pcap->scratch, pcap->scratch_len, ble_emit,
				  pcap);
		pcap->st.cyc_ble += now(pcap) - start_cycles;
	}
	if ((wanted & WANT_WPAN) != 0U) {
		const struct dec_wpan_cfg wpan_cfg = {.keep_bad = (flags & PCAP_DEC_BAD_CRC) != 0U};
		uint32_t start_cycles = now(pcap);

		(void)dec_wpan_run(burst_info, &wpan_cfg, pcap->scratch, pcap->scratch_len,
				   wpan_emit, pcap);
		pcap->st.cyc_wpan += now(pcap) - start_cycles;
	}
	if (!pcap->claimed) {
		unclaimed(pcap);
	}
}

/* ---- the detector (apps/pcap/src/narrow.c) ---- */

/*
 * A closed burst no decoder takes (two threads only): one too short for a record goes, one that
 * fills the channel (a wideband record, never analysed) or one the generic analysis would see
 * while half the pool is in use goes to the decoders as its numbers alone. Its buffer stays with
 * the detector for the next burst. Returns whether it was dealt with.
 */
static bool triage(struct esdr_pcap *pcap, struct burst *burst_info)
{
	uint32_t loud = burst_info->loud_to > burst_info->loud_from
				? burst_info->loud_to - burst_info->loud_from
				: burst_info->n;
	struct gate verdict;

	if ((pcap->cfg.decoders & PCAP_DEC_GENERIC) == 0U ||
	    span_us(loud, burst_info->rate_hz) < MIN_BURST_US) {
		slot_keep(pcap, burst_info);
		return true;
	}
	verdict = gate(burst_info);
	if (!(verdict.snr >= GATE_SNR && verdict.narrow < GATE_WIDE) &&
	    2U * (q_len(&pcap->free_q) + pcap->own_n) >= pcap->cfg.pool) {
		return false;
	}
	if (!m_put(&pcap->meta_q, burst_info)) {
		pcap->st.pool_full++;
	}
	slot_keep(pcap, burst_info);
	return true;
}

static void close_burst(struct esdr_pcap *pcap, uint16_t flags)
{
	struct burst *burst_info = pcap->cur;

	if (!pcap->open) {
		return;
	}
	pcap->open = false;
	pcap->cur = NULL;
	burst_info->flags |= flags;
	if (flags == 0U && pcap->loud_blocks < NB_MIN_LOUD) {
		pcap->st.blips++;
		slot_keep(pcap, burst_info);
		return;
	}
	pcap->st.bursts++;
	if ((flags & BURST_F_TRUNCATED) != 0U) {
		pcap->st.truncated++;
	}
	if (pcap->sync) {
		pcap->b = burst_info;
		decode(pcap);
		slot_keep(pcap, burst_info);
		return;
	}
	if (wants(pcap, burst_info) == 0U && triage(pcap, burst_info)) {
		return;
	}
	/* Never full: the pool has at most as many buffers as the queue has room. */
	(void)q_put(&pcap->closed_q, (uint8_t)(burst_info - pcap->slot));
}

/* A new burst from the pre-roll on, which ends with the opening block (@p end: the index after
 * its last sample); none when the pool has no free buffer (counted). */
static void open_burst(struct esdr_pcap *pcap, int64_t end)
{
	struct burst *burst_info = slot_take(pcap);
	uint32_t pre_count = pcap->pre_n;
	uint32_t first = (pcap->pre_at + NB_PRE - pre_count) % NB_PRE;
	uint32_t first_run = MIN_OF(pre_count, NB_PRE - first);

	if (burst_info == NULL) {
		pcap->st.pool_full++;
		pcap->skip = true;
		return;
	}
	burst_info->chan = 0U;
	burst_info->channels = 1U;
	burst_info->rate_hz = pcap->cfg.rate_hz;
	burst_info->freq_hz = pcap->cfg.freq_hz;
	burst_info->floor = pcap->floor;
	burst_info->power = 0.0f;
	burst_info->flags = 0U;
	burst_info->gain = pcap->cfg.gain;
	burst_info->ref = 0U;
	burst_info->wide_lo = 0U;
	burst_info->wide_hi = 0U;
	burst_info->gate_snr = 0.0f;
	burst_info->gate_narrow = 0.0f;
	burst_info->m0 = (uint64_t)(end - (int64_t)pre_count);
	/* The pre-roll, oldest first. */
	memcpy(burst_info->iq, &pcap->pre[first], 4U * first_run);
	memcpy(&burst_info->iq[2U * first_run], pcap->pre, 4U * (pre_count - first_run));
	burst_info->n = pre_count;
	burst_info->loud_from = 0U;
	burst_info->loud_to = 0U;
	pcap->cur = burst_info;
	pcap->open = true;
	pcap->quiet = 0U;
	pcap->loud_set = false;
	pcap->loud_blocks = 0U;
}

/* The end of a detector block (@p end: the index after its last sample): learn, open,
 * follow, close. */
static void block_done(struct esdr_pcap *pcap, int64_t end)
{
	/* In two halves: a uint64_t to float is a library call on these CPUs. */
	float power =
		((float)(uint32_t)(pcap->acc >> 32) * 4294967296.0f + (float)(uint32_t)pcap->acc) *
		(1.0f / NB_BLOCK);
	bool loud;

	pcap->acc = 0U;
	pcap->in_block = 0U;
	if (pcap->learnt < NB_LEARN) {
		/* Kept sorted as it fills: the lower quartile is then one read. */
		uint32_t j = pcap->learnt++;

		for (; j > 0U && pcap->learn[j - 1U] > power; j--) {
			pcap->learn[j] = pcap->learn[j - 1U];
		}
		pcap->learn[j] = power;
		if (pcap->learnt == NB_LEARN) {
			pcap->floor = MAX_OF(pcap->learn[NB_LEARN / 4U], 1.0f);
		}
		return;
	}
	loud = power > pcap->floor * pcap->cfg.ratio;
	if (!loud) {
		pcap->floor += (power - pcap->floor) / NB_FOLLOW;
	}
	if (pcap->skip) {
		/* Cut short or without a buffer: nothing until a quiet block. */
		pcap->skip = loud;
		return;
	}
	if (!pcap->open) {
		if (!loud) {
			return;
		}
		open_burst(pcap, end);
		if (!pcap->open) {
			return;
		}
	}
	if (loud) {
		struct burst *burst_info = pcap->cur;

		pcap->quiet = 0U;
		pcap->loud_blocks++;
		if (!pcap->loud_set) {
			burst_info->loud_from =
				burst_info->n >= NB_BLOCK ? burst_info->n - NB_BLOCK : 0U;
			pcap->loud_set = true;
		}
		burst_info->loud_to = burst_info->n;
		burst_info->power = MAX_OF(burst_info->power, power);
	} else if (++pcap->quiet >= NB_HANG) {
		close_burst(pcap, 0U);
	}
}

_Static_assert((NB_PRE & (NB_PRE - 1U)) == 0U, "NB_PRE: a power of 2");

/*
 * @p count samples (at most the rest of a block) into the pre-roll, the open burst and the block's
 * power. A sample is one word (iq 4-byte aligned), shifted whole to full scale 16384: the bits
 * of I that cross into Q's half are cleared, each half wraps as an int16 would. The whole
 * detector, measured on the S3 (CPU 0, 240 MHz): 35 cycles a sample, 43 with an int16 loop, a
 * shift pass and memcpy() calls.
 */
static void take(struct esdr_pcap *pcap, const int16_t *samples, uint32_t count)
{
	const uint32_t *words = (const uint32_t *)(const void *)samples;
	const uint32_t shift = pcap->cfg.shift;
	const uint32_t keep = ~((((uint32_t)1U << shift) - 1U) << 16);
	uint32_t ring_at = pcap->pre_at;
	uint64_t acc = pcap->acc;

	for (uint32_t k = 0; k < count; k++) {
		const uint32_t shifted = (words[k] << shift) & keep;
		const int32_t i = (int16_t)(shifted & 0xFFFFU), q = (int16_t)(shifted >> 16);

		pcap->pre[(ring_at + k) & (NB_PRE - 1U)] = shifted;
		acc += (uint32_t)(i * i) + (uint32_t)(q * q);
	}
	pcap->acc = acc;
	pcap->pre_at = (ring_at + count) & (NB_PRE - 1U);
	pcap->pre_n = MIN_OF(pcap->pre_n + count, NB_PRE);
	if (pcap->open) {
		struct burst *burst_info = pcap->cur;
		uint32_t room = MIN_OF(count, pcap->cfg.burst_max - burst_info->n);
		uint32_t *dst = (uint32_t *)(void *)&burst_info->iq[2U * burst_info->n];

		for (uint32_t k = 0; k < room; k++) {
			dst[k] = pcap->pre[(ring_at + k) & (NB_PRE - 1U)];
		}
		burst_info->n += room;
		if (burst_info->n >= pcap->cfg.burst_max) {
			close_burst(pcap, BURST_F_TRUNCATED);
			pcap->skip = true;
		}
	}
	pcap->in_block += count;
}

static void call_start(struct esdr_pcap *pcap, uint32_t analyse)
{
	pcap->out_fill = 0U;
	pcap->out_n = 0U;
	pcap->analyse_left = analyse;
}

static void detect(struct esdr_pcap *pcap, const int16_t *samples, uint32_t sample_count,
		   int64_t start_at)
{
	uint32_t k = 0;

	if (pcap->have_next && start_at != pcap->next) {
		/* A gap: what was open ends, the pre-roll and the block start again. */
		pcap->st.gaps++;
		close_burst(pcap, BURST_F_DROPPED);
		pcap->pre_n = 0U;
		pcap->in_block = 0U;
		pcap->acc = 0U;
		pcap->skip = false;
	}
	while (k < sample_count) {
		uint32_t chunk = MIN_OF(NB_BLOCK - pcap->in_block, sample_count - k);

		take(pcap, samples + 2U * k, chunk);
		k += chunk;
		if (pcap->in_block == NB_BLOCK) {
			block_done(pcap, start_at + (int64_t)k);
		}
	}
	pcap->st.samples += sample_count;
	pcap->next = start_at + (int64_t)sample_count;
	pcap->have_next = true;
}

uint32_t esdr_pcap_feed(struct esdr_pcap *pcap, const int16_t *samples, uint32_t sample_count,
			int64_t start_at, uint32_t analyse)
{
	call_start(pcap, analyse);
	pcap->sync = true;
	detect(pcap, samples, sample_count, start_at);
	return pcap->out_n;
}

void esdr_pcap_detect(struct esdr_pcap *pcap, const int16_t *samples, uint32_t sample_count,
		      int64_t start_at)
{
	pcap->sync = false;
	detect(pcap, samples, sample_count, start_at);
}

void esdr_pcap_end(struct esdr_pcap *pcap)
{
	pcap->sync = false;
	close_burst(pcap, BURST_F_CUT);
}

/* Metadata records a call makes at most (each some 70 bytes of its output). */
#define META_CALL (OUT_MAX / 2U)

static void decode_meta(struct esdr_pcap *pcap)
{
	uint32_t keep = pcap->analyse_left;
	struct burst meta;

	/* Records of their numbers only: the samples are gone. */
	pcap->analyse_left = 0U;
	for (uint32_t k = 0; k < META_CALL && m_get(&pcap->meta_q, &meta); k++) {
		pcap->b = &meta;
		pcap->claimed = false;
		unclaimed(pcap);
	}
	pcap->analyse_left = keep;
}

static void decode_queued(struct esdr_pcap *pcap, uint32_t max)
{
	uint8_t k;

	decode_meta(pcap);
	for (uint32_t done = 0; done < max && q_get(&pcap->closed_q, &k); done++) {
		pcap->b = &pcap->slot[k];
		decode(pcap);
		slot_free(pcap, pcap->b);
	}
}

uint32_t esdr_pcap_decode(struct esdr_pcap *pcap, uint32_t max, uint32_t analyse)
{
	call_start(pcap, analyse);
	decode_queued(pcap, max);
	return pcap->out_n;
}

uint32_t esdr_pcap_analyses_left(const struct esdr_pcap *pcap)
{
	return pcap->analyse_left;
}

uint32_t esdr_pcap_pending(const struct esdr_pcap *pcap)
{
	return q_len(&pcap->closed_q) + m_len(&pcap->meta_q);
}

uint32_t esdr_pcap_flush(struct esdr_pcap *pcap, uint32_t analyse)
{
	call_start(pcap, analyse);
	/* The detector has stopped: this thread is both ends now. */
	decode_queued(pcap, ESDR_PCAP_POOL_MAX);
	decode_meta(pcap);
	pcap->sync = true;
	close_burst(pcap, BURST_F_CUT);
	return pcap->out_n;
}

/* ---- pcapng, the interfaces of apps/pcap/src/output.c ---- */

static const struct pcapng_idb idbs[PCAP_IF_COUNT] = {
	[PCAP_IF_BLE] = {.linktype = PCAP_LINKTYPE_BLE_LL_WITH_PHDR, .name = "esdr-ble",
			 .description = "Bluetooth LE link layer, decoded on the board",
			 .tsresol = 9},
	[PCAP_IF_WPAN] = {.linktype = PCAP_LINKTYPE_IEEE802_15_4_TAP, .name = "esdr-wpan",
			  .description = "IEEE 802.15.4 O-QPSK 2.4 GHz frames, decoded on the board",
			  .tsresol = 9},
	[PCAP_IF_BURST] = {.linktype = PCAP_LINKTYPE_USER0, .name = "esdr-burst",
			   .description = "Bursts no decoder claimed, with their metadata "
					  "(apps/pcap/tools/esdr_burst.lua)",
			   .tsresol = 9},
};

int esdr_pcap_head(uint8_t *buf, size_t cap, const char *hardware, const char *os_name,
		   const char *appl)
{
	int written = pcapng_shb(buf, cap, hardware, os_name, appl);
	size_t len;

	if (written < 0) {
		return written;
	}
	len = (size_t)written;
	for (unsigned int k = 0; k < PCAP_IF_COUNT; k++) {
		written = pcapng_idb(buf + len, cap - len, &idbs[k]);
		if (written < 0) {
			return written;
		}
		len += (size_t)written;
	}
	return (int)len;
}

int esdr_pcap_epb(uint8_t *buf, size_t cap, uint32_t iface, uint64_t t_ns, const void *rec,
		  uint32_t len, const char *comment)
{
	const struct pcapng_epb epb = {
		.interface = iface,
		.timestamp = t_ns,
		.data = rec,
		.len = len,
		.comment = comment,
		.flags = PCAPNG_EPB_FLAG_INBOUND,
		.dropcount = UINT64_MAX,
	};

	if (iface >= PCAP_IF_COUNT) {
		return -EINVAL;
	}
	return pcapng_epb(buf, cap, &epb);
}

size_t esdr_pcap_epb_size(uint32_t len, const char *comment)
{
	return pcapng_epb_size(len, comment != NULL ? strlen(comment) : 0U, 1, 0);
}
