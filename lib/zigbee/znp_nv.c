/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ZNP item store: see include/zigbee/znp_nv.h.
 */
#include <errno.h>
#include <string.h>

#include <zigbee/znp_nv.h>

static bool key_eq(const struct znp_nv_key *left, const struct znp_nv_key *right)
{
	return left->sys == right->sys && left->item == right->item && left->sub == right->sub;
}

static struct znp_nv_item *find(struct znp_nv *nv_store, const struct znp_nv_key *key)
{
	for (int i = 0; i < CONFIG_ZNP_NV_ITEMS; i++) {
		if (nv_store->items[i].used && key_eq(&nv_store->items[i].key, key)) {
			return &nv_store->items[i];
		}
	}
	return NULL;
}

/* A free slot, @p want first when it is free. */
static struct znp_nv_item *alloc_slot(struct znp_nv *nv_store, int want)
{
	if (want >= 0 && want < CONFIG_ZNP_NV_ITEMS && !nv_store->items[want].used) {
		return &nv_store->items[want];
	}
	for (int i = 0; i < CONFIG_ZNP_NV_ITEMS; i++) {
		if (!nv_store->items[i].used) {
			return &nv_store->items[i];
		}
	}
	return NULL;
}

static int create(struct znp_nv *nv_store, int want_slot, struct znp_nv_key key, uint16_t len,
		  const void *init, uint16_t init_len)
{
	if (len == 0U || init_len > len || find(nv_store, &key) != NULL) {
		return find(nv_store, &key) != NULL ? -EEXIST : -EINVAL;
	}
	if (nv_store->pool_used + len > CONFIG_ZNP_NV_POOL_SIZE) {
		return -ENOMEM;
	}

	struct znp_nv_item *item = alloc_slot(nv_store, want_slot);

	if (item == NULL) {
		return -ENOMEM;
	}
	item->key = key;
	item->len = len;
	item->off = nv_store->pool_used;
	item->used = true;
	memset(&nv_store->pool[item->off], 0, len);
	if (init_len > 0U) {
		memcpy(&nv_store->pool[item->off], init, init_len);
	}
	nv_store->pool_used += len;
	return 0;
}

void znp_nv_init(struct znp_nv *nv_store, const struct znp_nv_backend *backend)
{
	memset(nv_store->items, 0, sizeof(nv_store->items));
	nv_store->pool_used = 0;
	nv_store->be = backend != NULL ? *backend : (struct znp_nv_backend){0};
	k_mutex_init(&nv_store->lock);
}

uint16_t znp_nv_len(struct znp_nv *nv_store, struct znp_nv_key key)
{
	struct znp_nv_item *item;
	uint16_t len;

	k_mutex_lock(&nv_store->lock, K_FOREVER);
	item = find(nv_store, &key);
	len = item != NULL ? item->len : 0U;
	k_mutex_unlock(&nv_store->lock);
	return len;
}

int znp_nv_create(struct znp_nv *nv_store, struct znp_nv_key key, uint16_t len, const void *init,
		  uint16_t init_len)
{
	int ret;

	k_mutex_lock(&nv_store->lock, K_FOREVER);
	ret = create(nv_store, -1, key, len, init, init_len);
	if (ret == 0) {
		find(nv_store, &key)->dirty = true;
	}
	k_mutex_unlock(&nv_store->lock);
	return ret;
}

int znp_nv_read(struct znp_nv *nv_store, struct znp_nv_key key, uint16_t off, void *buf, uint16_t len)
{
	struct znp_nv_item *item;
	int ret;

	k_mutex_lock(&nv_store->lock, K_FOREVER);
	item = find(nv_store, &key);
	if (item == NULL) {
		ret = -ENOENT;
	} else if (off > item->len) {
		ret = -EINVAL;
	} else {
		ret = MIN(len, item->len - off);
		memcpy(buf, &nv_store->pool[item->off + off], ret);
	}
	k_mutex_unlock(&nv_store->lock);
	return ret;
}

int znp_nv_write(struct znp_nv *nv_store, struct znp_nv_key key, uint16_t off, const void *buf,
		 uint16_t len)
{
	struct znp_nv_item *item;
	int ret = 0;

	k_mutex_lock(&nv_store->lock, K_FOREVER);
	item = find(nv_store, &key);
	if (item == NULL) {
		ret = -ENOENT;
	} else if ((uint32_t)off + len > item->len) {
		ret = -EINVAL;
	} else {
		memcpy(&nv_store->pool[item->off + off], buf, len);
		item->dirty = true;
	}
	k_mutex_unlock(&nv_store->lock);
	return ret;
}

static int del(struct znp_nv *nv_store, struct znp_nv_item *item)
{
	uint16_t off = item->off, len = item->len;

	memmove(&nv_store->pool[off], &nv_store->pool[off + len], nv_store->pool_used - off - len);
	nv_store->pool_used -= len;
	for (int i = 0; i < CONFIG_ZNP_NV_ITEMS; i++) {
		if (nv_store->items[i].used && nv_store->items[i].off > off) {
			nv_store->items[i].off -= len;
		}
	}
	/* Kept dirty and unused: the flush erases the slot in the backend. */
	item->used = false;
	item->dirty = true;
	item->len = 0;
	return 0;
}

int znp_nv_delete(struct znp_nv *nv_store, struct znp_nv_key key)
{
	struct znp_nv_item *item;
	int ret = 0;

	k_mutex_lock(&nv_store->lock, K_FOREVER);
	item = find(nv_store, &key);
	ret = item == NULL ? -ENOENT : del(nv_store, item);
	k_mutex_unlock(&nv_store->lock);
	return ret;
}

int znp_nv_set(struct znp_nv *nv_store, struct znp_nv_key key, const void *data, uint16_t len)
{
	struct znp_nv_item *item;
	int ret = 0;

	k_mutex_lock(&nv_store->lock, K_FOREVER);
	item = find(nv_store, &key);
	if (item != NULL && item->len == len) {
		memcpy(&nv_store->pool[item->off], data, len);
		item->dirty = true;
	} else {
		if (item != NULL) {
			del(nv_store, item);
		}
		ret = create(nv_store, -1, key, len, data, len);
		if (ret == 0) {
			find(nv_store, &key)->dirty = true;
		}
	}
	k_mutex_unlock(&nv_store->lock);
	return ret;
}

int znp_nv_restore(struct znp_nv *nv_store, uint16_t slot, struct znp_nv_key key, const void *data,
		   uint16_t len)
{
	int ret;

	k_mutex_lock(&nv_store->lock, K_FOREVER);
	ret = create(nv_store, slot, key, len, data, len);
	k_mutex_unlock(&nv_store->lock);
	return ret;
}

int znp_nv_flush(struct znp_nv *nv_store)
{
	int first = 0;

	k_mutex_lock(&nv_store->lock, K_FOREVER);
	for (int i = 0; i < CONFIG_ZNP_NV_ITEMS; i++) {
		struct znp_nv_item *item = &nv_store->items[i];

		if (!item->dirty) {
			continue;
		}
		if (nv_store->be.store != NULL) {
			int ret = nv_store->be.store(nv_store->be.ctx, (uint16_t)i, &item->key,
					     item->used ? &nv_store->pool[item->off] : NULL, item->len);

			if (ret != 0) {
				first = first != 0 ? first : ret;
				continue;
			}
		}
		item->dirty = false;
	}
	k_mutex_unlock(&nv_store->lock);
	return first;
}

bool znp_nv_dirty(struct znp_nv *nv_store)
{
	bool dirty = false;

	k_mutex_lock(&nv_store->lock, K_FOREVER);
	for (int i = 0; i < CONFIG_ZNP_NV_ITEMS && !dirty; i++) {
		dirty = nv_store->items[i].dirty;
	}
	k_mutex_unlock(&nv_store->lock);
	return dirty;
}
