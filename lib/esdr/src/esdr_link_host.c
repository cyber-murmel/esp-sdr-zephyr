/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The host side of the serial transport (esdr_link_host.h).
 */

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esdr_link_host.h>

void esdr_link_init(struct esdr_link *link)
{
	k_mutex_init(&link->req_lock);
	k_sem_init(&link->reply_sem, 0, 1);
	memset(&link->pend, 0, sizeof(link->pend));
	link->blk = NULL;
	link->have = 0;
	link->in_blk = false;
	link->resyncs = 0;
}

int esdr_link_request(struct esdr_link *link, uint8_t req, uint16_t value, const void *data,
		      uint16_t len, void *reply, uint16_t reply_max)
{
	struct esdr_ser_hdr ser_hdr = {
		.magic = sys_cpu_to_le32(ESDR_SER_MAGIC),
		.req = req,
		.flags = reply != NULL ? ESDR_SER_IN : 0U,
		.value = sys_cpu_to_le16(value),
		.len = sys_cpu_to_le16(reply != NULL ? reply_max : len),
	};
	k_spinlock_key_t key;
	int ret;

	k_mutex_lock(&link->req_lock, K_FOREVER);
	k_sem_reset(&link->reply_sem);
	key = k_spin_lock(&link->pend_lock);
	link->pend.req = req;
	link->pend.buf = reply;
	link->pend.max = reply_max;
	link->pend.len = 0;
	link->pend.status = 0;
	link->pend.waiting = true;
	k_spin_unlock(&link->pend_lock, key);
	ret = link->send(&ser_hdr, sizeof(ser_hdr), data, reply == NULL ? len : 0U);
	if (ret == 0) {
		k_timepoint_t end = sys_timepoint_calc(K_MSEC(ESDR_LINK_TIMEOUT_MS));
		bool waiting = true;

		/* A give without the reply is an earlier request's, late: wait on. */
		while (waiting && k_sem_take(&link->reply_sem, sys_timepoint_timeout(end)) == 0) {
			key = k_spin_lock(&link->pend_lock);
			waiting = link->pend.waiting;
			k_spin_unlock(&link->pend_lock, key);
		}
		if (waiting) {
			ret = -ETIMEDOUT;
		} else {
			ret = link->pend.status < 0 ? link->pend.status : (int)link->pend.len;
		}
	}
	/* A reply after this finds nobody: the buffer may be gone (a USB request's). */
	key = k_spin_lock(&link->pend_lock);
	link->pend.waiting = false;
	k_spin_unlock(&link->pend_lock, key);
	k_mutex_unlock(&link->req_lock);
	return ret;
}

int esdr_link_send_tx(struct esdr_link *link, const void *data, size_t len)
{
	struct esdr_ser_hdr ser_hdr = {
		.magic = sys_cpu_to_le32(ESDR_SER_MAGIC),
		.req = ESDR_SER_TX_DATA,
		.len = sys_cpu_to_le16((uint16_t)len),
	};

	return link->send(&ser_hdr, sizeof(ser_hdr), data, len);
}

/* A reply is in: to its request, if it still waits. */
static void reply_done(struct esdr_link *link)
{
	struct esdr_ser_hdr ser_hdr;
	k_spinlock_key_t key;
	bool done;

	memcpy(&ser_hdr, link->hdr, sizeof(ser_hdr));
	key = k_spin_lock(&link->pend_lock);
	done = link->pend.waiting && ser_hdr.req == link->pend.req;
	if (done) {
		link->pend.status = (int16_t)sys_le16_to_cpu((uint16_t)ser_hdr.status);
		link->pend.len = MIN(sys_le16_to_cpu(ser_hdr.len), link->pend.max);
		if (link->pend.buf != NULL) {
			memcpy(link->pend.buf, link->hdr + sizeof(ser_hdr), link->pend.len);
		}
		link->pend.waiting = false;
	}
	k_spin_unlock(&link->pend_lock, key);
	/* Outside the lock (it masks interrupts); the request checks that its reply came. */
	if (done) {
		k_sem_give(&link->reply_sem);
	}
}

/* Whether the bytes in hand are a prefix of @p magic (all of it once 4 bytes are in). */
static ALWAYS_INLINE bool hdr_starts_with(const struct esdr_link *link, uint32_t magic)
{
	uint8_t want[4];

	sys_put_le32(magic, want);
	return memcmp(link->hdr, want, MIN(link->have, 4U)) == 0;
}

/* A block's magic starts the block: what is in hand goes to its buffer. */
static ALWAYS_INLINE void block_begin(struct esdr_link *link)
{
	link->in_blk = true;
	link->blk = link->get_block(link->user);
	if (link->blk != NULL) {
		memcpy(link->blk, link->hdr, link->have);
	}
}

/* A frame or block starts with its magic: drop bytes until what is in hand starts like one. */
static void resync(struct esdr_link *link)
{
	static const uint32_t magics[] = {ESDR_SER_MAGIC, ESDR_BLOCK_MAGIC};

	while (link->have > 0U) {
		for (size_t magic_index = 0; magic_index < ARRAY_SIZE(magics); magic_index++) {
			if (!hdr_starts_with(link, magics[magic_index])) {
				continue;
			}
			if (link->have >= 4U && magics[magic_index] == ESDR_BLOCK_MAGIC) {
				block_begin(link);
			}
			return;
		}
		memmove(link->hdr, link->hdr + 1, --link->have);
		link->resyncs++;
	}
}

void esdr_link_feed(struct esdr_link *link, const uint8_t *bytes, size_t bytes_left)
{
	while (bytes_left > 0U) {
		uint32_t chunk_bytes, len;

		if (link->in_blk) {
			chunk_bytes = MIN((uint32_t)bytes_left, ESDR_BLOCK_BYTES - link->have);
			if (link->blk != NULL) {
				memcpy(link->blk + link->have, bytes, chunk_bytes);
			}
			link->have += chunk_bytes;
			bytes += chunk_bytes;
			bytes_left -= chunk_bytes;
			if (link->have == ESDR_BLOCK_BYTES) {
				uint8_t *block = link->blk;

				link->in_blk = false;
				link->blk = NULL;
				link->have = 0;
				link->on_block(block, link->user);
			}
			continue;
		}
		if (link->have < 4U) {
			uint8_t byte = *bytes++;

			bytes_left--;
			if (link->have == 0U && byte == 0U) {
				/* Padding to whole words between frames (SDIO). */
				continue;
			}
			link->hdr[link->have++] = byte;
			resync(link);
			continue;
		}
		/* A reply: its header, then its data. */
		len = sizeof(struct esdr_ser_hdr);
		if (link->have >= len) {
			len += sys_get_le16(link->hdr + offsetof(struct esdr_ser_hdr, len));
		}
		chunk_bytes = MIN((uint32_t)bytes_left, len - link->have);
		memcpy(link->hdr + link->have, bytes, chunk_bytes);
		link->have += chunk_bytes;
		bytes += chunk_bytes;
		bytes_left -= chunk_bytes;
		if (link->have < sizeof(struct esdr_ser_hdr)) {
			continue;
		}
		len = sys_get_le16(link->hdr + offsetof(struct esdr_ser_hdr, len));
		if (len > ESDR_SER_MAX_DATA) {
			/* Not a reply: look for the next magic. */
			memmove(link->hdr, link->hdr + 1, --link->have);
			link->resyncs++;
			resync(link);
			continue;
		}
		if (link->have == sizeof(struct esdr_ser_hdr) + len) {
			reply_done(link);
			link->have = 0;
		}
	}
}

uint8_t *esdr_link_abort(struct esdr_link *link)
{
	uint8_t *block = link->blk;

	if (link->have != 0U) {
		link->resyncs++;
	}
	link->have = 0;
	link->in_blk = false;
	link->blk = NULL;
	return block;
}
