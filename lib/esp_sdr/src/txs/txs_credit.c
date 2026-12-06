/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Transmit stream, credits and the status record: see txs_credit.h.
 */

#include <esp_sdr/esp_sdr_place.h>

#include "txs_credit.h"

ESP_SDR_CODE(PACED_CHUNK, txs_status_make)
void txs_status_make(struct txs_status *status, uint32_t session, uint64_t play,
		     const struct txs_jit *jit, const struct txs_flip *flip, uint32_t depth)
{
	status->session = session;
	status->play = play;
	status->contig = jit->cursor;
	/* before the first data word only the window itself: the sender fills it, the engine starts, and
	 * the room beyond it opens with the data (a flood into the buffers before that is not asked for) */
	status->credit = txs_credit_limit(play, jit->cursor,
					  jit->started || jit->hi == 0U ? depth : 0U, jit->hi);
	status->restart = txs_jit_restart(jit);
	status->underruns = jit->underruns;
	status->lost = txs_jit_lost(jit);
	status->late = jit->late;
	status->stale = flip->stale_words;
}

static inline __attribute__((always_inline)) void put32(uint8_t *out, uint32_t value)
{
	out[0] = (uint8_t)(value >> 24);
	out[1] = (uint8_t)(value >> 16);
	out[2] = (uint8_t)(value >> 8);
	out[3] = (uint8_t)value;
}

static inline __attribute__((always_inline)) void put64(uint8_t *out, uint64_t value)
{
	put32(out, (uint32_t)(value >> 32));
	put32(out + 4, (uint32_t)value);
}

static inline __attribute__((always_inline)) uint32_t get32(const uint8_t *i)
{
	return ((uint32_t)i[0] << 24) | ((uint32_t)i[1] << 16) | ((uint32_t)i[2] << 8) | i[3];
}

static inline __attribute__((always_inline)) uint64_t get64(const uint8_t *i)
{
	return ((uint64_t)get32(i) << 32) | get32(i + 4);
}

ESP_SDR_CODE(PACED_CHUNK, txs_status_put)
void txs_status_put(uint8_t *out, const struct txs_status *status)
{
	put32(out, status->session);
	put64(out + 4, status->play);
	put64(out + 12, status->contig);
	put64(out + 20, status->credit);
	put64(out + 28, status->restart);
	put32(out + 36, status->underruns);
	put64(out + 40, status->lost);
	put64(out + 48, status->late);
	put64(out + 56, status->stale);
}

/* the decode: for the shell, the tests and the host tool; nothing on the stream's path reads a record back */
ESP_SDR_CODE(COLD, txs_status_get)
int txs_status_get(struct txs_status *status, const uint8_t *raw, uint32_t len)
{
	if (len != TXS_STATUS_BYTES) {
		return -1;
	}
	status->session = get32(raw);
	status->play = get64(raw + 4);
	status->contig = get64(raw + 12);
	status->credit = get64(raw + 20);
	status->restart = get64(raw + 28);
	status->underruns = get32(raw + 36);
	status->lost = get64(raw + 40);
	status->late = get64(raw + 48);
	status->stale = get64(raw + 56);
	return 0;
}

void txs_snap_init(struct txs_snap *snap)
{
	atomic_init(&snap->seq, 0);
	for (uint32_t i = 0; i < TXS_STATUS_BYTES / 4U; i++) {
		atomic_init(&snap->w[i], 0);
	}
}

ESP_SDR_CODE(PACED_CHUNK, txs_snap_begin)
void txs_snap_begin(struct txs_snap *snap)
{
	uint32_t seq = atomic_load_explicit(&snap->seq, memory_order_relaxed);

	atomic_store_explicit(&snap->seq, seq + 1U, memory_order_relaxed);
	atomic_thread_fence(memory_order_release);
}

ESP_SDR_CODE(PACED_CHUNK, txs_snap_put)
void txs_snap_put(struct txs_snap *snap, const struct txs_status *status)
{
	uint8_t raw[TXS_STATUS_BYTES];

	txs_status_put(raw, status);
	for (uint32_t i = 0; i < TXS_STATUS_BYTES / 4U; i++) {
		atomic_store_explicit(&snap->w[i], get32(raw + 4U * i), memory_order_relaxed);
	}
}

ESP_SDR_CODE(PACED_CHUNK, txs_snap_end)
void txs_snap_end(struct txs_snap *snap)
{
	uint32_t seq = atomic_load_explicit(&snap->seq, memory_order_relaxed);

	atomic_store_explicit(&snap->seq, seq + 1U, memory_order_release);
}

ESP_SDR_CODE(PACED_CHUNK, txs_snap_read_raw)
bool txs_snap_read_raw(const struct txs_snap *snap, uint8_t raw[TXS_STATUS_BYTES])
{
	uint32_t seq_before = atomic_load_explicit(&snap->seq, memory_order_acquire);

	if ((seq_before & 1U) != 0U) {
		return false;
	}
	for (uint32_t i = 0; i < TXS_STATUS_BYTES / 4U; i++) {
		put32(raw + 4U * i, atomic_load_explicit(&snap->w[i], memory_order_relaxed));
	}
	atomic_thread_fence(memory_order_acquire);
	return atomic_load_explicit(&snap->seq, memory_order_relaxed) == seq_before;
}

bool txs_snap_read(const struct txs_snap *snap, struct txs_status *status)
{
	uint8_t raw[TXS_STATUS_BYTES];

	return txs_snap_read_raw(snap, raw) && txs_status_get(status, raw, sizeof(raw)) == 0;
}
