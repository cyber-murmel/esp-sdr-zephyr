/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The slab bookkeeping of a DMA receive ring, see esdr_dma_ring.h. No hardware in here: the
 * descriptors are the caller's, through set_buf().
 */

#include <errno.h>
#include <stdbool.h>

#include <esp_sdr/esdr_dma_ring.h>

static inline atomic_val_t bit(unsigned int id)
{
	return (atomic_val_t)1 << id;
}

static int slab_of(const struct esdr_dma_ring *ring, const uint8_t *addr)
{
	for (unsigned int id = 0; id < ring->n_slabs; id++) {
		if (addr >= ring->mem[id] && addr < ring->mem[id] + ring->slab_bytes) {
			return (int)id;
		}
	}
	return -1;
}

static bool in_ring(const struct esdr_dma_ring *ring, unsigned int id)
{
	for (unsigned int pos = 0; pos < ring->n_ring; pos++) {
		if (ring->ring[pos] == id) {
			return true;
		}
	}
	return false;
}

int esdr_dma_ring_init(struct esdr_dma_ring *ring, const struct esdr_dma_ring_ops *ops, void *ctx,
		       unsigned int nodes, unsigned int slab_nodes, uint32_t node_bytes,
		       uint8_t *ring_mem, uint8_t *spare_mem, unsigned int spares)
{
	unsigned int n_ring;

	if (ring == NULL || ops == NULL || ops->set_buf == NULL || slab_nodes == 0U ||
	    nodes % slab_nodes != 0U || ring_mem == NULL || node_bytes == 0U ||
	    (spares != 0U && spare_mem == NULL)) {
		return -EINVAL;
	}
	n_ring = nodes / slab_nodes;
	if (n_ring + spares > ESDR_DMA_RING_SLABS_MAX) {
		return -EINVAL;
	}
	*ring = (struct esdr_dma_ring){
		.ops = ops,
		.ctx = ctx,
		.node_bytes = node_bytes,
		.slab_bytes = slab_nodes * node_bytes,
		.nodes = (uint16_t)nodes,
		.slab_nodes = (uint16_t)slab_nodes,
		.n_ring = (uint8_t)n_ring,
		.n_slabs = (uint8_t)(n_ring + spares),
	};
	for (unsigned int id = 0; id < ring->n_slabs; id++) {
		ring->mem[id] = id < n_ring ? ring_mem + (size_t)id * ring->slab_bytes :
					   spare_mem + (size_t)(id - n_ring) * ring->slab_bytes;
		if (id < n_ring) {
			ring->ring[id] = (uint8_t)id;
		} else {
			atomic_or(&ring->free_mask, bit(id));
		}
	}
	return 0;
}

uint8_t *esdr_dma_ring_node(const struct esdr_dma_ring *ring, unsigned int node)
{
	return ring->mem[ring->ring[node / ring->slab_nodes]] + (size_t)(node % ring->slab_nodes) * ring->node_bytes;
}

void esdr_dma_ring_relink(const struct esdr_dma_ring *ring)
{
	for (unsigned int node_index = 0; node_index < ring->nodes; node_index++) {
		ring->ops->set_buf(ring->ctx, node_index, esdr_dma_ring_node(ring, node_index));
	}
	if (ring->ops->fence != NULL) {
		ring->ops->fence(ring->ctx);
	}
}

uint8_t *esdr_dma_ring_spare_take(struct esdr_dma_ring *ring)
{
	for (;;) {
		atomic_val_t free_bits = atomic_get(&ring->free_mask);

		if (free_bits == 0) {
			return NULL;
		}
		for (unsigned int id = 0; id < ring->n_slabs; id++) {
			/* put() only ever adds bits: a clear that finds the bit set is ours. */
			if ((free_bits & bit(id)) != 0 && (atomic_and(&ring->free_mask, ~bit(id)) & bit(id)) != 0) {
				return ring->mem[id];
			}
		}
	}
}

uint8_t *esdr_dma_ring_swap(struct esdr_dma_ring *ring, unsigned int first_node, uint8_t *spare)
{
	unsigned int pos, base;
	int id;
	uint8_t *old;

	if (first_node >= ring->nodes || spare == NULL) {
		return NULL;
	}
	id = slab_of(ring, spare);
	/* A slab out is not free and not in the ring, and the spare is a slab's start. */
	if (id < 0 || spare != ring->mem[id] || (ring->quar_mask & (1U << id)) != 0U || (atomic_get(&ring->free_mask) & bit((unsigned int)id)) != 0 ||
	    in_ring(ring, (unsigned int)id)) {
		return NULL;
	}
	pos = first_node / ring->slab_nodes;
	base = pos * ring->slab_nodes;
	old = ring->mem[ring->ring[pos]];
	/* The oldest node first: the DMA, if it comes at all, comes to that one first. */
	for (unsigned int k = 0; k < ring->slab_nodes; k++) {
		ring->ops->set_buf(ring->ctx, base + k, spare + (size_t)k * ring->node_bytes);
	}
	if (ring->ops->fence != NULL) {
		ring->ops->fence(ring->ctx);
	}
	ring->ring[pos] = (uint8_t)id;
	return old;
}

int esdr_dma_ring_put(struct esdr_dma_ring *ring, const uint8_t *addr)
{
	int id = slab_of(ring, addr);

	if (id < 0 || in_ring(ring, (unsigned int)id)) {
		return -EINVAL;
	}
	if ((ring->quar_mask & (1U << id)) != 0U) {
		return -EBUSY;
	}
	if ((atomic_or(&ring->free_mask, bit((unsigned int)id)) & bit((unsigned int)id)) != 0) {
		return -EALREADY;
	}
	return 0;
}

int esdr_dma_ring_quarantine(struct esdr_dma_ring *ring, const uint8_t *addr, uint64_t stamp)
{
	int id = slab_of(ring, addr);

	if (id < 0 || in_ring(ring, (unsigned int)id) ||
	    (atomic_get(&ring->free_mask) & bit((unsigned int)id)) != 0 ||
	    (ring->quar_mask & (1U << id)) != 0U) {
		return -EINVAL;
	}
	ring->quar_mask |= 1U << id;
	ring->quar_stamp[id] = stamp;
	return 0;
}

static unsigned int quar_release(struct esdr_dma_ring *ring, uint64_t now, uint64_t horizon, bool all)
{
	unsigned int released_count = 0;

	for (unsigned int id = 0; id < ring->n_slabs; id++) {
		if ((ring->quar_mask & (1U << id)) != 0U && (all || now - ring->quar_stamp[id] >= horizon)) {
			ring->quar_mask &= ~(1U << id);
			atomic_or(&ring->free_mask, bit(id));
			released_count++;
		}
	}
	return released_count;
}

unsigned int esdr_dma_ring_reap(struct esdr_dma_ring *ring, uint64_t now, uint64_t horizon)
{
	return quar_release(ring, now, horizon, false);
}

unsigned int esdr_dma_ring_quarantine_clear(struct esdr_dma_ring *ring)
{
	return quar_release(ring, 0U, 0U, true);
}

unsigned int esdr_dma_ring_quarantined(const struct esdr_dma_ring *ring)
{
	return (unsigned int)__builtin_popcount(ring->quar_mask);
}

unsigned int esdr_dma_ring_free_count(const struct esdr_dma_ring *ring)
{
	atomic_val_t free_bits = atomic_get(&ring->free_mask);
	unsigned int free_slabs = 0;

	for (unsigned int id = 0; id < ring->n_slabs; id++) {
		free_slabs += (free_bits & bit(id)) != 0 ? 1U : 0U;
	}
	return free_slabs;
}

int esdr_dma_ring_check(const struct esdr_dma_ring *ring)
{
	atomic_val_t free_bits = atomic_get(&ring->free_mask);
	int out = 0;

	if ((free_bits >> ring->n_slabs) != 0) {
		return -EFAULT;
	}
	for (unsigned int id = 0; id < ring->n_slabs; id++) {
		unsigned int places = ((free_bits & bit(id)) != 0 ? 1U : 0U);

		for (unsigned int pos = 0; pos < ring->n_ring; pos++) {
			places += ring->ring[pos] == id ? 1U : 0U;
		}
		if (places > 1U) {
			return -EFAULT;
		}
		if ((ring->quar_mask & (1U << id)) != 0U && places != 0U) {
			return -EFAULT;
		}
		out += places == 0U ? 1 : 0;
	}
	return out;
}
