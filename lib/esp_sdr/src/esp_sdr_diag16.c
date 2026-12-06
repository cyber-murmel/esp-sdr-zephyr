/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Gapless receive on the ESP32-S31 through the modem diagnostic bus (esp_sdr_diag16.h), after
 * upstream's targets/esp32s31/streaming/receiver.c. PARLIO and GDMA are driven through the HAL's
 * low-level layer, as on the C5: Zephyr has no PARLIO driver and its GDMA driver builds only linear
 * chains. Unlike the C5's, the nodes are ring elements with a hole for a header.
 *
 * cfg.wide4 (80 MS/s, a byte a sample) is the same ring with the pads routed twice, through the GPIO
 * synchronisers, and a start-up test of the synchroniser's clock edge in place of the phase search
 * (the wide4 section below).
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/drivers/interrupt_controller/intc_esp32.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/util.h>

#include <esp_attr.h>
#include <esp_cpu.h>
#include <esp_private/esp_clk.h>
#include <esp_private/periph_ctrl.h>
#include <esp_rom_gpio.h>
#include <hal/axi_dma_ll.h>
#include <hal/dma_types.h>
#include <hal/gdma_channel.h>
#include <hal/gdma_ll.h>
#include <hal/gpio_ll.h>
#include <hal/hal_utils.h>
#include <hal/parlio_ll.h>
#include <soc/gpio_sig_map.h>
#include <soc/interrupts.h>
#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
#include <esp_private/esp_clk_tree_common.h>
#include <soc/hp_sys_clkrst_struct.h>
#endif

#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esdr_dma_ring.h>
#include <esp_sdr/esp_sdr_diag16.h>
#include <esp_sdr/util/check.h>
#include <esp_sdr/util/lock.h>

#include "esp_sdr_dma_desc.h"
#include "esp_sdr_priv.h"

BUILD_ASSERT(!IS_ENABLED(CONFIG_DISPLAY_ESP32_LCD_RGB),
	     "every run resets the AXI GDMA group and leaves its pads undriven: the panel is gone "
	     "until a reboot");

LOG_MODULE_DECLARE(esp_sdr, CONFIG_ESP_SDR_LOG_LEVEL);

#define PLL_HZ       160000000U
#define MAX_RATE_HZ  40000000U
#define STALL_MS     500
#define NODES        (CONFIG_ESP_SDR_DIAG16_RING_KB * 1024U / ESP_SDR_DIAG16_NODE)
#define SLAB_NODES   ESP_SDR_DIAG16_SLAB_NODES
#define SLAB_BYTES   (SLAB_NODES * ESP_SDR_DIAG16_NODE)
#ifdef CONFIG_ESP_SDR_DIAG16_ZEROCOPY
#define SPARES       CONFIG_ESP_SDR_DIAG16_SPARE_SLABS
#else
#define SPARES       0U
#endif
/*
 * How far the DMA may be from coming round to a slab for it to be swapped, in nodes. The DMA takes a
 * node's descriptor when it begins the node before, so it needs the lead (nodes finished since the
 * slab's first) to be NODES - 1 for that; the count is the interrupt's and can be a node or two
 * behind the DMA (51 us a node at 40 MS/s, and an interrupt held off by others), and the descriptor
 * burst may read one ahead. A swap needs a lead of at most NODES - SWAP_MARGIN.
 */
#define SWAP_MARGIN  4U

/* One RX channel of the AXI group, fixed: Zephyr's GDMA driver has no use for it. */
#define DMA_GROUP    GDMA_LL_AXI_GROUP_START_ID
#define DMA_CH       0U
#define DMA_BURST    16U

/* A frame's length field holds 65535 bytes, less than the ring: EOF lands on a node's end. */
#define EOF_NODES    16U
#define EOF_BYTES    (EOF_NODES * ESP_SDR_DIAG16_PAYLOAD)

BUILD_ASSERT(NODES % EOF_NODES == 0U, "the frames fill the ring");
BUILD_ASSERT(NODES % SLAB_NODES == 0U, "the slabs fill the ring");
BUILD_ASSERT(NODES / SLAB_NODES + SPARES <= ESDR_DMA_RING_SLABS_MAX, "too many slabs");
#ifdef CONFIG_ESP_SDR_DIAG16_ZEROCOPY
BUILD_ASSERT(NODES > 2U * SLAB_NODES + SWAP_MARGIN, "a slab and its margin fit the ring");
#endif
BUILD_ASSERT(EOF_BYTES * 8U <= PARL_IO_RX_BITLEN_V, "a frame fits the length field");
BUILD_ASSERT(ESP_SDR_DIAG16_HOLE % DMA_BURST == 0U, "the samples are on a burst boundary");
BUILD_ASSERT(ESP_SDR_DIAG16_PAYLOAD % DMA_BURST == 0U, "a node is whole bursts");

#if DT_NODE_HAS_PROP(DT_PATH(zephyr_user), esp_sdr_diag_pads)
static const int8_t default_pins[ESP_SDR_DIAG16_PINS] =
	DT_PROP(DT_PATH(zephyr_user), esp_sdr_diag_pads);
#else
/*
 * All on J2 of the ESP32-S31-Function-CoreBoard-1. Upstream's 33 and 34 are USB-Serial-JTAG's: 47
 * and 48 keep it. Not 35 or 45: lines on them come out unbalanced and mixed with others (measured).
 */
static const int8_t default_pins[ESP_SDR_DIAG16_PINS] = {
	20, 21, 22, 23, 24, 25, 47, 48, 36, 37, 38, 39, 40, 42, 43, 44,
};
#endif

extern uint8_t __esp_sdr_ring_start[];
#if defined(CONFIG_ESP_SDR_S31_HDX)
BUILD_ASSERT(IS_ENABLED(CONFIG_ESP_SDR_S31_TXMEM), "ESP_SDR_S31_HDX is the transmit layout (ESP_SDR_S31_TXMEM) with the ring");
BUILD_ASSERT(!IS_ENABLED(CONFIG_ESP_SDR_DIAG16_ZEROCOPY), "the slab pool is built again at each run in the half duplex layout");
#endif
/*
 * Written at every start, in the receive mode's data (RXMODE: TCM group 1 in the half duplex layout, where
 * a transmit run overwrites it). What the receive mode's stop and the switches to and from it touch stays in
 * group 0: `st` below and its atomics.
 */
static dma_descriptor_align8_t desc[NODES] ESP_SDR_DATA_F(RXMODE, desc, NOINIT) __aligned(8);

#if SPARES != 0
#define SPARE_MEM (&spare_mem[0][0])
/* The memory a consumer holds while the ring goes on without it: the library's, in the image. */
static uint8_t spare_mem[SPARES][SLAB_BYTES] __aligned(64);
#else
#define SPARE_MEM ((uint8_t *)NULL)
#endif

static void ring_set_buf(void *ctx, unsigned int node, uint8_t *buf)
{
	ARG_UNUSED(ctx);
	desc[node].buffer = buf + ESP_SDR_DIAG16_HOLE;
}

static void ring_fence(void *ctx)
{
	ARG_UNUSED(ctx);
	barrier_dmem_fence_full();
}

static const struct esdr_dma_ring_ops ring_ops = {
	.set_buf = ring_set_buf,
	.fence = ring_fence,
};
/*
 * The ring and the spares must be internal SRAM the AXI DMA reaches and no cache covers: the high
 * SRAM (TCM), which holds the image's .bss, the ring and the USB buffers alike. A spare that the
 * linker put anywhere else would be corrupted without a sign.
 */
#define SRAMHP_ADDR DT_REG_ADDR(DT_NODELABEL(sramhp))
#define SRAMHP_SIZE DT_REG_SIZE(DT_NODELABEL(sramhp))

static bool mem_in_axi_window(const void *memory, size_t len)
{
	uintptr_t address = (uintptr_t)memory;

	return address >= SRAMHP_ADDR && address + len <= SRAMHP_ADDR + SRAMHP_SIZE;
}

/*
 * Set up with the first run, never again: it holds what a consumer has out. In the half duplex layout it is in the
 * receive mode's data, built again at each run (no consumer holds a slab across runs without ZEROCOPY).
 */
static struct esdr_dma_ring pool ESP_SDR_DATA_F2(RXMODE, pool, NOINIT, ATOMIC);
static bool pool_ready;

#if defined(CONFIG_ESP_SDR_S31_HDX)
/* pool and desc are not there after a transmit run */
static void pool_forget(void)
{
	pool_ready = false;
}
#else
static void pool_forget(void)
{
}
#endif

static struct {
	/*
	 * Written by the interrupt. The byte count is two words: prod_seq is odd while they change,
	 * so that a reader on the other core never pairs a new high word with an old low one.
	 */
	volatile uint32_t prod_seq, prod_lo, prod_hi;
	volatile uint32_t head;
	volatile uint64_t tick_first, tick_last;
	volatile uint64_t prod_first, prod_last;
	volatile uint32_t isrs;
	uint32_t slab_swaps, slab_nospare, slab_close, slab_stale;
	volatile bool overrun;
	uint32_t wake_bytes;
	/* Where the sink's index starts. */
	uint64_t first;
	atomic_t stop;
	bool running;
} st;

/* Not set up by a run: a stop may come before the first one. */
static K_SEM_DEFINE(ring_sem, 0, 1);

/* One esp_sdr_diag16_run(): the request, what it works out from it, and the report. */
struct diag16_run {
	const struct esp_sdr_diag16_cfg *cfg;
	struct esp_sdr_diag16_stats *report;
	struct esp_sdr_diag16_stats stats;
	const int8_t *pins;
	unsigned int div;
};

static inline uint64_t prod_get(void)
{
	uint32_t seq, high_word, low_word;

	do {
		seq = st.prod_seq;
		barrier_dmem_fence_full();
		high_word = st.prod_hi;
		low_word = st.prod_lo;
		barrier_dmem_fence_full();
	} while ((seq & 1U) != 0U || seq != st.prod_seq);
	return ((uint64_t)high_word << 32) | low_word;
}

static inline void prod_set(uint64_t produced_bytes)
{
	st.prod_seq = st.prod_seq + 1U;
	barrier_dmem_fence_full();
	st.prod_hi = (uint32_t)(produced_bytes >> 32);
	st.prod_lo = (uint32_t)produced_bytes;
	barrier_dmem_fence_full();
	st.prod_seq = st.prod_seq + 1U;
}

uint64_t esp_sdr_diag16_produced(void)
{
	uint64_t produced_bytes = prod_get();

	return produced_bytes > st.first ? produced_bytes - st.first : 0U;
}

bool esp_sdr_diag16_node_valid(uint64_t index)
{
	/* A node's margin, as for skipping: the count moves with the interrupt, after the DMA. */
	return esp_sdr_diag16_produced() - index < (NODES - 1U) * ESP_SDR_DIAG16_PAYLOAD;
}

unsigned int esp_sdr_diag16_node_nr(uint64_t index)
{
	return (unsigned int)((st.first / ESP_SDR_DIAG16_PAYLOAD + index / ESP_SDR_DIAG16_PAYLOAD) %
			      NODES);
}

/* Is the DMA, by the count, far enough from the slab that starts at @p first_index to swap it? */
static bool slab_lead_ok(int64_t first_index)
{
	int64_t lead = (int64_t)esp_sdr_diag16_produced() - first_index;

	return esdr_dma_ring_swap_safe(lead, NODES, ESP_SDR_DIAG16_PAYLOAD, SWAP_MARGIN);
}

/*
 * Where the DMA is, from the hardware: the RX channel's in_dscr register, "the current inlink
 * descriptor" (the HAL calls it the prefetched one: it may be the one being fetched). Read-only, one
 * word, live, so a read is as coherent as a register can be; the two older ones (bf0, bf1) are three
 * separate reads and add nothing. Returns the ring node, or -1 for an address outside desc[].
 */
static ALWAYS_INLINE int hw_node(void)
{
	uintptr_t desc_addr = axi_dma_ll_rx_get_prefetched_desc_addr(AXI_DMA_LL_GET_HW(0), DMA_CH);
	uintptr_t base = (uintptr_t)&desc[0];

	if (desc_addr < base || desc_addr >= base + sizeof(desc)) {
		return -1;
	}
	return (int)((desc_addr - base) / sizeof(desc[0]));
}

/*
 * The DMA is not in [first - HW_PREFETCH, first + SLAB_NODES), modulo the ring: not on the slab, and
 * not so close behind it that it has fetched, or is fetching, the slab's first descriptor. The
 * register may name the descriptor being fetched or the one finishing, and the descriptor burst may
 * read one ahead: HW_PREFETCH is 2.
 */
#define HW_PREFETCH 2U

static bool hw_clear(unsigned int first)
{
	int k = hw_node();
	unsigned int nodes_ahead;

	if (k < 0) {
		return false;
	}
	nodes_ahead = (first + NODES - (unsigned int)k) % NODES; /* nodes from the DMA forward to the slab */
	return nodes_ahead > HW_PREFETCH && nodes_ahead <= NODES - SLAB_NODES;
}

int esp_sdr_diag16_slab_detach(uint64_t index, uint8_t **slab)
{
	unsigned int node_nr = esp_sdr_diag16_node_nr(index);
	unsigned int first = node_nr - node_nr % SLAB_NODES;
	int64_t first_index = (int64_t)index -
			      (int64_t)(node_nr - first) * (int64_t)ESP_SDR_DIAG16_PAYLOAD;
	uint8_t *spare, *old;
	unsigned int key;
	bool before, after;

	if (!st.running || !pool_ready || slab == NULL) {
		return -EINVAL;
	}
	/* Slabs held back after a stale swap, once the count is two laps past them. */
	(void)esdr_dma_ring_reap(&pool, prod_get(), 2ULL * NODES * ESP_SDR_DIAG16_PAYLOAD);
	/* Cheap: the interrupt's count. Not a proof (it lags); the registers below are. */
	if (!slab_lead_ok(first_index) ||
	    esp_sdr_diag16_produced() < (uint64_t)(first_index + (int64_t)SLAB_NODES *
						   ESP_SDR_DIAG16_PAYLOAD)) {
		/*
		 * Too far on, or the slab's last node not finished (by the count, which never runs
		 * ahead): in_dscr may name the node after the one being written, so the hardware
		 * check below accepts the DMA on the node after the slab only if that one is done.
		 */
		st.slab_close++;
		return -EAGAIN;
	}
	spare = esdr_dma_ring_spare_take(&pool);
	if (spare == NULL) {
		st.slab_nospare++;
		return -ENOMEM;
	}
	/*
	 * With interrupts off on this core, so that the three looks and the writes between them span
	 * well under a node (51 us at 40 MS/s): the DMA's place before and after is then one lap's
	 * fraction apart, and a place clear of the slab at both ends cannot hide a lap.
	 */
	key = irq_lock();
	before = hw_clear(first);
	old = before ? esdr_dma_ring_swap(&pool, first, spare) : NULL;
	after = old != NULL && hw_clear(first);
	irq_unlock(key);
	if (!before) {
		(void)esdr_dma_ring_put(&pool, spare);
		st.slab_close++;
		return -EAGAIN;
	}
	if (old == NULL) {
		/* Cannot happen: the spare is out and the node is in range. */
		(void)esdr_dma_ring_put(&pool, spare);
		return -EINVAL;
	}
	if (!after || !slab_lead_ok(first_index)) {
		/*
		 * The DMA may have taken the old descriptors before the swap and be writing the old
		 * memory: it is not a spare until the DMA is past it (reaped by the count, or the
		 * group's reset at the next start).
		 */
		st.slab_stale++;
		(void)esdr_dma_ring_quarantine(&pool, old, prod_get());
		return -ESTALE;
	}
	st.slab_swaps++;
	*slab = old;
	return 0;
}

int esp_sdr_diag16_slab_release(const uint8_t *data)
{
	return pool_ready ? esdr_dma_ring_put(&pool, data) : -EINVAL;
}

unsigned int esp_sdr_diag16_slabs_free(void)
{
	return pool_ready ? esdr_dma_ring_free_count(&pool) : 0U;
}

ESP_SDR_CODE(PACED_CHUNK, ring_isr)
static void ring_isr(void *arg)
{
	axi_dma_dev_t *dma = AXI_DMA_LL_GET_HW(0);
	uint32_t status = axi_dma_ll_rx_get_interrupt_status(dma, DMA_CH, false);
	uint64_t produced_bytes = prod_get(), before = produced_bytes;
	uint32_t head = st.head, walked = 0U;

	ARG_UNUSED(arg);
	axi_dma_ll_rx_clear_interrupt_status(dma, DMA_CH, status);
	st.isrs++;
	/* The DMA writes the received length back into each descriptor: interrupts merging lose nothing. */
	while (walked < NODES) {
		volatile dma_descriptor_align8_t *node = &desc[head];
		uint32_t len = node->dw0.length;

		if (len == 0U) {
			break;
		}
		node->dw0.length = 0;
		node->dw0.owner = DMA_DESCRIPTOR_BUFFER_OWNER_DMA;
		produced_bytes += len;
		head = (head + 1U) % NODES;
		walked++;
	}
	st.head = head;
	if (walked == NODES) {
		st.overrun = true;
	}
	if (walked != 0U) {
		uint64_t now = k_cycle_get_64();

		if (st.prod_first == 0U) {
			st.prod_first = produced_bytes;
			st.tick_first = now;
		}
		st.prod_last = produced_bytes;
		st.tick_last = now;
		prod_set(produced_bytes);
		if ((produced_bytes / st.wake_bytes) != (before / st.wake_bytes) || st.overrun) {
			k_sem_give(&ring_sem);
		}
	}
}

/*
 * Is the bus sampled on its edge? Some of Q's lines then take the next sample's bit: when Q crosses
 * zero with the receiver off, about 85 % of the time (617 to 1645 of a look, at any gain; on air 31 to
 * 82 %, by gain), it comes out around +-34 or +-42. So what counts is Q's crossings: this many with
 * next to no large value is no bad phase, the odds against being some 1e-9 with the receiver off. That
 * gives the ADC's noise alone, under a step rms, whatever is on the air, and any large value there is
 * this. Its DC depends on the LO, though, and can keep Q off zero. Then the look has to be with the
 * receiver on, at a gain that crosses, in a moment with nothing on the air: a frame would hide the
 * wrong values.
 */
#define PHASE_LARGE       32
#define PHASE_SMALL       16
#define PHASE_MAX_BAD     2U
#define PHASE_MIN_CROSS   16U
#define PHASE_NODES       2U
#define PHASE_SKIP_NODES  1U
#define PHASE_SETTLE_US   2000U
/* Some 500000 pairs: tens of crossings at the DC this often sits at, or none at all. */
#define PHASE_MUTED_LOOKS 128U
/* Beyond 3 steps rms (9 in squares) there is more than noise on the air. */
#define PHASE_NOISE_MAX   9U
/* Wrong values are some of the samples; most of them large is a signal. */
#define PHASE_MAX_SHARE   4U
#define PHASE_ON_LOOKS    256U
/* A long frame takes 5 ms: a gain gets some 25 ms before it counts as too much for the band. */
#define PHASE_BUSY_MAX    24U
#define PHASE_BUSY_MS     1
#define PHASE_RX_BACK_MS  2
#define WAIT_POLL_US      20U
#define WAIT_MAX_US       100000U

struct phase_count {
	uint32_t large;
	uint32_t small_sq, small_n;
	uint32_t cross_q;
};

static void node_count(const uint8_t *node, struct phase_count *counts)
{
	const int8_t *samples = (const int8_t *)(node + ESP_SDR_DIAG16_HOLE);

	for (size_t j = 0U; j < ESP_SDR_DIAG16_PAYLOAD; j += 2U) {
		for (size_t k = j; k < j + 2U; k++) {
			if (abs(samples[k]) < PHASE_SMALL) {
				counts->small_sq += (uint32_t)(samples[k] * samples[k]);
				counts->small_n++;
			}
		}
		if (abs(samples[j]) >= PHASE_LARGE || abs(samples[j + 1U]) >= PHASE_LARGE) {
			counts->large++;
		}
		if (j != 0U) {
			counts->cross_q += (uint32_t)((samples[j + 1U] < 0) != (samples[j - 1U] < 0));
		}
	}
}

static bool wait_produced(uint64_t bytes)
{
	for (uint32_t waited_us = 0; waited_us < WAIT_MAX_US; waited_us += WAIT_POLL_US) {
		if (prod_get() >= bytes) {
			return true;
		}
		k_busy_wait(WAIT_POLL_US);
	}
	return false;
}

/* From the descriptor: after a swap the ring's nodes are no longer one run of memory. */
static inline uint8_t *node_at(uint64_t byte)
{
	return (uint8_t *)desc[byte / ESP_SDR_DIAG16_PAYLOAD % NODES].buffer - ESP_SDR_DIAG16_HOLE;
}

/*
 * Restarting the divider lands on the same phase nearly every time. A period of the divider plus
 * one comes 6.25 ns late, half a bus period: an odd number of them moves to the other phase.
 */
static void parlio_clock_slip(unsigned int div)
{
	hal_utils_clk_div_t longer = {.integer = div + 1U};
	hal_utils_clk_div_t normal = {.integer = div};
	unsigned int key = irq_lock();

	PERIPH_RCC_ATOMIC() {
		parlio_ll_rx_set_clock_div(&PARL_IO, &longer);
		parlio_ll_rx_set_clock_div(&PARL_IO, &normal);
	}
	irq_unlock(key);
}

/* The next nodes the DMA finishes, counted. False if it stopped. */
static bool phase_look(struct phase_count *counts)
{
	uint64_t from = (prod_get() / ESP_SDR_DIAG16_PAYLOAD + PHASE_SKIP_NODES) *
			ESP_SDR_DIAG16_PAYLOAD;

	*counts = (struct phase_count){0};
	if (!wait_produced(from + PHASE_NODES * ESP_SDR_DIAG16_PAYLOAD)) {
		return false;
	}
	for (unsigned int i = 0; i < PHASE_NODES; i++) {
		node_count(node_at(from + i * ESP_SDR_DIAG16_PAYLOAD), counts);
	}
	return true;
}

/*
 * Receiver off. In this order: with the receiver running, the bit alone freezes the bus on its last
 * value. Returns the slips, or a negative error; *done when the crossings were enough.
 */
static int phase_look_muted(unsigned int div, bool *done)
{
	uint32_t large = 0U, cross = 0U;
	int slips = 0;

	esp_sdr_s31_rx_mute(true);
	/* The gain does nothing to the ADC's noise; this restarts the front end without the antenna. */
	esp_sdr_s31_gain(0);
	k_busy_wait(PHASE_SETTLE_US);
	for (unsigned int looks = 0; looks < PHASE_MUTED_LOOKS; looks++) {
		struct phase_count counts;

		if (!phase_look(&counts)) {
			slips = -ETIMEDOUT;
			break;
		}
		large += counts.large;
		cross += counts.cross_q;
		if (large > PHASE_MAX_BAD) {
			parlio_clock_slip(div);
			slips++;
			large = 0U;
			cross = 0U;
		} else if (cross >= PHASE_MIN_CROSS) {
			*done = true;
			break;
		}
	}
	esp_sdr_s31_rx_mute(false);
	return slips;
}

/* Less gain for a lasting signal, then more or less for a DC that keeps Q off zero. */
static const uint8_t phase_gains[] = {54U, 48U, 60U, 66U, 30U, 0U};

/* Receiver on. Returns the slips, or a negative error; *done as above. */
static int phase_look_on_air(unsigned int div, bool *done)
{
	unsigned int gain = 0U, busy = 0U;
	int slips = 0;

	esp_sdr_s31_gain(phase_gains[gain]);
	k_busy_wait(PHASE_SETTLE_US);
	for (unsigned int looks = 0; looks < PHASE_ON_LOOKS; looks++) {
		struct phase_count counts;
		bool next_gain = false;

		if (!phase_look(&counts)) {
			return -ETIMEDOUT;
		}
		if (counts.small_n == 0U || counts.small_sq / counts.small_n > PHASE_NOISE_MAX ||
		    counts.large > PHASE_NODES * ESP_SDR_DIAG16_PAYLOAD / 2U / PHASE_MAX_SHARE) {
			/* A signal: no evidence either way. */
			next_gain = ++busy >= PHASE_BUSY_MAX;
			k_msleep(PHASE_BUSY_MS);
		} else if (counts.large > PHASE_MAX_BAD) {
			parlio_clock_slip(div);
			slips++;
		} else if (counts.cross_q >= PHASE_MIN_CROSS) {
			*done = true;
			break;
		} else {
			next_gain = true;
		}
		if (next_gain) {
			busy = 0U;
			if (++gain == ARRAY_SIZE(phase_gains)) {
				break;
			}
			esp_sdr_s31_gain(phase_gains[gain]);
			k_busy_wait(PHASE_SETTLE_US);
		}
	}
	return slips;
}

/* Returns the slips it took, or a negative error. */
static int phase_lock(unsigned int div, bool *bad)
{
	int saved = esp_sdr_s31_gain_get();
	bool done = false;
	int slips = phase_look_muted(div, &done);

	if (slips >= 0 && !done) {
		int more = phase_look_on_air(div, &done);

		slips = more < 0 ? more : slips + more;
	}
	*bad = !done;
	esp_sdr_s31_gain(saved);
	/* The front end's way back stays out of what the sink gets. */
	k_msleep(PHASE_RX_BACK_MS);
	return slips;
}

/* Means over a settled stretch of the ring, in 1/256 of a step: the median of three, for Wi-Fi frames. */
#define DC_SETTLE_MS  50
#define DC_WINDOWS    3U
#define DC_NODES      9U /* Some 16384 samples, as upstream. */

static bool ring_dc_measure(int32_t mean[2], void *user)
{
	int32_t seen[2][DC_WINDOWS];

	ARG_UNUSED(user);
	k_msleep(DC_SETTLE_MS);
	for (unsigned int window = 0; window < DC_WINDOWS; window++) {
		int64_t sum_i = 0, sum_q = 0;
		uint64_t start_bytes = (prod_get() / ESP_SDR_DIAG16_PAYLOAD + 1U) * ESP_SDR_DIAG16_PAYLOAD;

		if (!wait_produced(start_bytes + DC_NODES * ESP_SDR_DIAG16_PAYLOAD)) {
			return false;
		}
		for (unsigned int i = 0; i < DC_NODES; i++) {
			const int8_t *samples = (const int8_t *)(node_at(start_bytes + i * ESP_SDR_DIAG16_PAYLOAD) +
							   ESP_SDR_DIAG16_HOLE);

			for (size_t j = 0; j < ESP_SDR_DIAG16_PAYLOAD; j += 2U) {
				sum_i += samples[j];
				sum_q += samples[j + 1U];
			}
		}
		seen[0][window] = (int32_t)(sum_i * 256 / (int64_t)(DC_NODES * ESP_SDR_DIAG16_PAYLOAD / 2U));
		seen[1][window] = (int32_t)(sum_q * 256 / (int64_t)(DC_NODES * ESP_SDR_DIAG16_PAYLOAD / 2U));
	}
	for (unsigned int channel = 0; channel < 2U; channel++) {
		for (unsigned int i = 1; i < DC_WINDOWS; i++) {
			for (unsigned int j = i; j > 0U && seen[channel][j - 1U] > seen[channel][j]; j--) {
				int32_t swapped = seen[channel][j];

				seen[channel][j] = seen[channel][j - 1U];
				seen[channel][j - 1U] = swapped;
			}
		}
		mean[channel] = seen[channel][DC_WINDOWS / 2U];
	}
	return true;
}

/* What pad k carries: the probe's lines that hold I[9:2] and Q[9:2] under the diagnostic select. */
static unsigned int signal_of(unsigned int k)
{
	if (k < 6U) {
		return HP_PROBE_TOP_OUT0_IDX + k + 2U;
	}
	if (k < 8U) {
		return HP_PROBE_TOP_OUT8_IDX + k - 6U;
	}
	if (k < 12U) {
		return HP_PROBE_TOP_OUT8_IDX + k - 4U;
	}
	return LCD_DATA_OUT_PAD_OUT0_IDX + k - 12U;
}

/* A pad as a plain input and output of the GPIO matrix: no pulls, the weakest drive. */
static void pad_prepare(uint32_t pad)
{
	gpio_ll_func_sel(&GPIO, pad, PIN_FUNC_GPIO);
	gpio_ll_pullup_dis(&GPIO, pad);
	gpio_ll_pulldown_dis(&GPIO, pad);
	gpio_ll_set_drive_capability(&GPIO, pad, GPIO_DRIVE_CAP_0);
	gpio_ll_input_enable(&GPIO, pad);
}

#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
/*
 * 80 MS/s, 4+4 bit (cfg.wide4). A byte is one bus sample, I[lsb+3:lsb] in its high nibble and
 * Q[lsb+3:lsb] in the low one. The bus is too fast for PARLIO's 16 data lines to take 8 bits a sample
 * at 80 MHz, and 40 MHz is its limit: each of the 8 bits is on two pads, set A (the first 8 of the
 * pins) through the GPIO input synchroniser's first stage, set B (the last 8) through its first and
 * second, on the same IO MUX clock edge, so that B is one bus period older than A. PARLIO takes both
 * at 40 MHz, B on its data lines 0 to 7 (the first byte of a word in memory), A on 8 to 15: the
 * stream in time order. The synchroniser's clock is PLL_F80M. After each boot one of its edges is
 * clean and the other is not (spike/rx80 on the s31-rx80 branch: 17 boots, 944 starts of 944), so a
 * start looks for it (w4_find()).
 */
#define W4_DIV         4U /* 160 MHz over 4: PARLIO's 40 MHz, two bus samples a word */
#define W4_NODE        4080U
#define W4_NODES       3U /* the stream of one test: 12240 bytes, 153 us */
#define W4_REF         2048U
#define W4_LEAD        768U /* words of the burst before the reference, after the engine's settling */
#define W4_PROBE       128U
#define W4_FOUND_PCT   20U
#define W4_MIN_TOGGLES 64U
#define W4_WINDOWS     8U /* tests of one edge at the most */
#define W4_CLEAN       3U /* clean tests that make an edge */
#define W4_DIRTY       2U /* tests with a wrong sample that make an edge unclean */
#define W4_SETTLE_US   2000U
#define W4_LSB_TEST    2U /* the bits all toggle on the ADC's noise alone */
#define W4_WAIT_US     500U
#define W4_PRE_US      1000U
/* The check of the run itself (w4_verify()): samples of the burst, nodes of the stream looked in at most, tries. */
#define W4_VREF        ESP_SDR_DIAG16_VERIFY_REF
#define W4_VNODES      ESP_SDR_DIAG16_VERIFY_NODES
#define W4_VTRIES      ESP_SDR_DIAG16_VERIFY_TRIES
#define W4_VATTEMPTS   ESP_SDR_DIAG16_VERIFY_ATTEMPTS /* with the ones the timing spoilt */
#define W4_VSCRATCH    8192U /* bytes into the capture bank, past the burst's words */
#define W4_DUMMY_AT    (ROUND_UP(W4_NODES * W4_NODE + W4_REF, 64U))
#define W4_MEM         (W4_DUMMY_AT + 64U)

/*
 * The test's stream (W4_NODES nodes) and then its reference bytes, and a descriptor's 16 bytes the DMA
 * parks on afterwards. Half duplex: the burst goes to group 2, the ring's, so the stream cannot; it
 * goes to this buffer in the receive mode's data. Elsewhere the burst goes to the capture bank and the
 * stream to the slab in ring position 0, the ring's own memory: idle while the test runs, and never a
 * slab a consumer holds (those are out of the ring), which a fixed address at the ring's start can be
 * after esp_sdr_diag16_slab_detach().
 */
#if defined(CONFIG_ESP_SDR_S31_HDX)
/*
 * Must be the first thing in the receive mode's data (the start of group 1): the engine's burst beside a
 * running ring lands there (esp_sdr_diag16_ring_burst()), and so does the start-up test's stream. The category
 * RXMODE_FIRST (esp_sdr_place.h) is its input section's exact name .esp_sdr_hdx_rx, which esp_sdr_txmem_s31.ld takes
 * before the numbered ones (.esp_sdr_hdx_rx.<n>, the category RXMODE) whatever the link order of the library and an
 * application's own receive mode data. scripts/tcm_groups.py --hdx checks the result after the link, and the burst
 * refuses with -EIO if it is not so.
 */
static uint8_t w4_mem_buf[W4_MEM] ESP_SDR_DATA_F(RXMODE_FIRST, w4_mem_buf, NOINIT) __aligned(64);
static inline uint8_t *w4_memory(void)
{
	return w4_mem_buf;
}
#else
BUILD_ASSERT(SLAB_BYTES >= W4_MEM,
	     "the wide4 start-up test's stream must fit a slab (CONFIG_ESP_SDR_DIAG16_SLAB_NODES >= 4)");
static inline uint8_t *w4_memory(void)
{
	/* After ring_init(): a slab swapped out of position 0 is the consumer's, this is its spare. */
	return esdr_dma_ring_node(&pool, 0);
}
#endif

static struct {
	/* The pads' synchroniser settings before the run, and the IO MUX clock, back at its end. */
	uint8_t sync[ESP_SDR_DIAG16_PINS][2];
	uint32_t iomux;
	bool routed;
	/* The edge that was clean last, tried first. */
	uint8_t last_edge;
	struct esp_sdr_diag16_mode mode;
} w4;

#if defined(CONFIG_ESP_SDR_DIAG16_RING_BURST)
/*
 * esp_sdr_diag16_ring_burst() may come from any thread while a run goes (the run holds the library's lock, so no
 * other caller of the library is in): rb_busy is the one burst that is inside, rb_closed is set when the run ends, so
 * that the burst that began is waited for and none begins after (ring_burst_close()).
 */
static atomic_t rb_busy, rb_closed;
#endif

/* The probe's line of the diagnostic bus: Q[n] is line n, I[n] line 10 + n. */
static unsigned int w4_line_signal(unsigned int line)
{
	if (line < 8U) {
		return HP_PROBE_TOP_OUT0_IDX + line;
	}
	if (line < 16U) {
		return HP_PROBE_TOP_OUT8_IDX + line - 8U;
	}
	return LCD_DATA_OUT_PAD_OUT0_IDX + line - 16U;
}

/* Bit j of a 4+4 byte: Q[lsb + j] for j < 4, then I[lsb + j - 4]. */
static unsigned int w4_bit_signal(unsigned int j, unsigned int lsb)
{
	return w4_line_signal(j < 4U ? lsb + j : 10U + lsb + j - 4U);
}

/*
 * The pads, their synchronisers and the IO MUX clock as a window or the run needs them. Routed already (the
 * last window of the edge the start took, which left them as they were: the run is that, not another go at
 * enabling the clock and the stages), what the pads had before it is kept, and the clock and the
 * synchronisers are left running; only the lines the pads carry (the window) are connected again.
 */
static void w4_pads_route(const int8_t *pins, unsigned int lsb, unsigned int edge)
{
	const bool fresh = !w4.routed;

	if (fresh) {
		/* What every pad had, before any is written: a pad that is on the list twice would save its own writes. */
		for (unsigned int k = 0; k < ESP_SDR_DIAG16_PINS; k++) {
			w4.sync[k][0] = (uint8_t)GPIO.pin[pins[k]].sync1_bypass;
			w4.sync[k][1] = (uint8_t)GPIO.pin[pins[k]].sync2_bypass;
		}
		w4.iomux = HP_SYS_CLKRST.iomux_ctrl0.val;
		(void)esp_clk_tree_enable_src(SOC_MOD_CLK_PLL_F80M, true);
		PERIPH_RCC_ATOMIC() {
			gpio_ll_iomux_set_clk_src(SOC_MOD_CLK_PLL_F80M);
			HP_SYS_CLKRST.iomux_ctrl0.reg_iomux_clk_div_num = 0;
			HP_SYS_CLKRST.iomux_ctrl0.reg_iomux_clk_en = 1;
		}
	}
	for (unsigned int k = 0; k < ESP_SDR_DIAG16_PINS; k++) {
		uint32_t pad = (uint32_t)pins[k];
		unsigned int set = k / 8U, j = k % 8U;

		pad_prepare(pad);
		/* The connect call also enables the pad's output. */
		esp_rom_gpio_connect_out_signal(pad, w4_bit_signal(j, lsb), false, false);
		GPIO.pin[pad].sync1_bypass = edge;
		GPIO.pin[pad].sync2_bypass = set == 1U ? edge : 0U;
		esp_rom_gpio_connect_in_signal(pad, PARLIO_RX_DATA0_PAD_IN_IDX + (set == 0U ? 8U : 0U) + j,
					       false);
	}
	w4.routed = true;
}

/* The synchronisers and the IO MUX clock as the run found them. */
static void w4_restore(const int8_t *pins)
{
	if (!w4.routed) {
		return;
	}
	for (unsigned int k = 0; k < ESP_SDR_DIAG16_PINS; k++) {
		GPIO.pin[pins[k]].sync1_bypass = w4.sync[k][0];
		GPIO.pin[pins[k]].sync2_bypass = w4.sync[k][1];
	}
	PERIPH_RCC_ATOMIC() {
		HP_SYS_CLKRST.iomux_ctrl0.val = w4.iomux;
	}
	(void)esp_clk_tree_enable_src(SOC_MOD_CLK_PLL_F80M, false);
	w4.routed = false;
}
#endif /* CONFIG_ESP_SDR_DIAG16_WIDE4 */

static void pads_route(const int8_t *pins)
{
	for (unsigned int k = 0; k < ESP_SDR_DIAG16_PINS; k++) {
		uint32_t pad = (uint32_t)pins[k];

		pad_prepare(pad);
		/* The connect call also enables the pad's output. */
		esp_rom_gpio_connect_out_signal(pad, signal_of(k), false, false);
	}
	/* Bytes swapped on the way in: line k reads pad k ^ 8. */
	for (unsigned int k = 0; k < ESP_SDR_DIAG16_PINS; k++) {
		esp_rom_gpio_connect_in_signal((uint32_t)pins[k ^ 8U],
					       PARLIO_RX_DATA0_PAD_IN_IDX + k, false);
	}
}

static void pads_release(const int8_t *pins)
{
	for (unsigned int k = 0; k < ESP_SDR_DIAG16_PINS; k++) {
		uint32_t pad = (uint32_t)pins[k];

		gpio_ll_output_disable(&GPIO, pad);
		gpio_ll_input_disable(&GPIO, pad);
		esp_rom_gpio_connect_out_signal(pad, SIG_GPIO_OUT_IDX, false, false);
		gpio_ll_output_disable(&GPIO, pad);
	}
#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
	w4_restore(pins);
#endif
}

/*
 * A restart takes the ring's slabs as they are: the ones a consumer still holds are out of the ring,
 * never in it, so nothing here can reach memory USB is reading.
 */
static void desc_build(void)
{
	for (unsigned int i = 0; i < NODES; i++) {
		ESP_SDR_DMA_DESC_ARM(&desc[i], esdr_dma_ring_node(&pool, i) + ESP_SDR_DIAG16_HOLE,
				     ESP_SDR_DIAG16_PAYLOAD, ESP_SDR_DMA_RING_NEXT(desc, NODES, i));
	}
}

static int ring_init(void)
{
	if (!pool_ready) {
		int ret = esdr_dma_ring_init(&pool, &ring_ops, NULL, NODES, SLAB_NODES,
					     ESP_SDR_DIAG16_NODE, __esp_sdr_ring_start, SPARE_MEM,
					     SPARES);

		if (ret != 0 || !mem_in_axi_window(__esp_sdr_ring_start, NODES * ESP_SDR_DIAG16_NODE) ||
		    (SPARES != 0U && !mem_in_axi_window(SPARE_MEM, SPARES * SLAB_BYTES))) {
			return -EFAULT;
		}
		pool_ready = true;
	}
	desc_build();
	return 0;
}

static void parlio_start(unsigned int div, bool falling)
{
	parl_io_dev_t *dev = &PARL_IO;
	hal_utils_clk_div_t clock_div_cfg = {.integer = div};

	PERIPH_RCC_ATOMIC() {
		parlio_ll_enable_bus_clock(0, true);
		parlio_ll_reset_register(0);
		parlio_ll_rx_reset_clock(dev);
		parlio_ll_rx_enable_clock(dev, false);
		parlio_ll_rx_set_clock_source(dev, PARLIO_CLK_SRC_PLL_F160M);
		parlio_ll_rx_set_clock_div(dev, &clock_div_cfg);
	}
	parlio_ll_rx_reset_fifo(dev);
	parlio_ll_rx_start(dev, false);
	parlio_ll_rx_set_bus_width(dev, ESP_SDR_DIAG16_PINS);
	parlio_ll_rx_enable_clock_gating(dev, false);

	/* A soft delimiter: reception runs from parlio_ll_rx_start_soft_recv() on. */
	parlio_ll_rx_set_sample_clock_edge(dev,
					   falling ? PARLIO_SAMPLE_EDGE_NEG : PARLIO_SAMPLE_EDGE_POS);
	parlio_ll_rx_set_bit_pack_order(dev, PARLIO_BIT_PACK_ORDER_LSB);
	parlio_ll_rx_set_soft_recv_mode(dev);
	parlio_ll_rx_set_recv_bit_len(dev, EOF_BYTES * 8U);
	parlio_ll_rx_set_eof_condition(dev, PARLIO_LL_RX_EOF_COND_RX_FULL);
	parlio_ll_rx_enable_timeout(dev, false);
	parlio_ll_rx_update_config(dev);
}

/* irq: the ring's interrupt on a finished node; off for the wide4 test's chain, which nobody serves. */
static void dma_start(bool irq)
{
	axi_dma_dev_t *dma = AXI_DMA_LL_GET_HW(0);

	PERIPH_RCC_ATOMIC() {
		gdma_ll_enable_bus_clock(DMA_GROUP, true);
		gdma_ll_reset_register(DMA_GROUP);
	}
	/* The reset ends every write in flight: what a stale swap held back is a spare again. */
	if (pool_ready) {
		(void)esdr_dma_ring_quarantine_clear(&pool);
	}
	axi_dma_ll_force_enable_reg_clock(dma, true);
	axi_dma_ll_set_default_memory_range(dma);
	axi_dma_ll_rx_reset_channel(dma, DMA_CH);
	axi_dma_ll_rx_enable_owner_check(dma, DMA_CH, false);
	axi_dma_ll_rx_enable_data_burst(dma, DMA_CH, true);
	axi_dma_ll_rx_enable_descriptor_burst(dma, DMA_CH, true);
	axi_dma_ll_rx_set_burst_size(dma, DMA_CH, DMA_BURST);
	axi_dma_ll_rx_disconnect_all(dma, DMA_CH);
	axi_dma_ll_rx_connect_to_periph(dma, DMA_CH, SOC_GDMA_TRIG_PERIPH_PARLIO0);
	axi_dma_ll_rx_clear_interrupt_status(dma, DMA_CH, AXI_DMA_LL_RX_EVENT_MASK);
	axi_dma_ll_rx_enable_interrupt(dma, DMA_CH, GDMA_LL_EVENT_RX_DONE, irq);
	axi_dma_ll_rx_set_desc_addr(dma, DMA_CH, (uint32_t)&desc[0]);
	axi_dma_ll_rx_start(dma, DMA_CH);
}

static void dma_stop(void)
{
	axi_dma_dev_t *dma = AXI_DMA_LL_GET_HW(0);

	axi_dma_ll_rx_enable_interrupt(dma, DMA_CH, AXI_DMA_LL_RX_EVENT_MASK, false);
	axi_dma_ll_rx_stop(dma, DMA_CH);
	axi_dma_ll_rx_disconnect_all(dma, DMA_CH);
}

#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
/*
 * The start-up test of the synchroniser's clock edge. A window: the pads as the run will have them
 * (the window at W4_LSB_TEST, where all 8 bits toggle on the ADC's noise), PARLIO and the DMA into a
 * chain of W4_NODES nodes that ends on a 16 byte descriptor of its own (so nothing already written is
 * overwritten), and a burst of the dump engine, the other path from the same modem word with no pads
 * and no PARLIO. The burst starts the stream (w4_go()) right before its trigger, with interrupts off
 * and the engine's group taken, so that nothing comes between them: the reference, which begins
 * DUMP_FIRST_WORD + W4_LEAD words (12.8 us) after the trigger, is in the stream; where, the search
 * finds. Every byte of the reference must be there, bit for bit.
 */
struct w4_win {
	/* The reference was found in the stream, and every bit of the 8 changed often enough to tell. */
	bool located, power;
	/* Reference samples that differ from the stream in any bit. */
	uint32_t bad;
	/* Where the reference begins in the stream, in bytes (the stream's first byte is 0). */
	uint32_t at;
	/* PARLIO's start after the burst's trigger, in 0.1 us (negative: the stream was there first). */
	int32_t start_x10us;
};

/* The cycle counter when PARLIO was started (w4_go()). */
static uint32_t w4_started;

/* From the burst, with interrupts off and the engine's group taken: in IRAM, one register write. */
ESP_SDR_CODE(NOCACHE, w4_go)
static void w4_go(void *user)
{
	unsigned int key = irq_lock();

	ARG_UNUSED(user);
	parlio_ll_rx_start_soft_recv(&PARL_IO, true);
	w4_started = (uint32_t)esp_cpu_get_cycle_count();
	irq_unlock(key);
}

static inline uint32_t w4_load32(const uint8_t *bytes)
{
	uint32_t value;

	memcpy(&value, bytes, sizeof(value));
	return value;
}

/* Wrong bits between two runs of bytes, giving up above limit. */
static uint32_t w4_diff_bits(const uint8_t *first, const uint8_t *second, size_t len, uint32_t limit)
{
	uint32_t wrong_bits = 0U;

	for (size_t k = 0; k + 4U <= len; k += 4U) {
		wrong_bits += (uint32_t)__builtin_popcount(w4_load32(first + k) ^ w4_load32(second + k));
		if (wrong_bits > limit) {
			break;
		}
	}
	return wrong_bits;
}

/* Samples of ref[0..n) that differ from win[0..n) in any bit, giving up at limit. */
static uint32_t w4_bad(const uint8_t *win, const uint8_t *ref, size_t count, uint32_t limit)
{
	uint32_t bad = 0U;

	for (size_t k = 0; k < count && bad < limit; k++) {
		bad += win[k] != ref[k];
	}
	return bad;
}

/*
 * Finds ref[0..n) in win[0..win_len). Every offset whose first W4_PROBE bytes have at most
 * W4_FOUND_PCT percent wrong bits is a candidate (noise that is nearly periodic has several), and the
 * window's wrong samples are those of the best candidate: all of ref, bit for bit, where it is there.
 */
static void w4_compare(const uint8_t *win, size_t win_len, const uint8_t *ref, size_t ref_len,
		       struct w4_win *window)
{
	const uint32_t probe_max = W4_PROBE * 8U * W4_FOUND_PCT / 100U;
	uint32_t toggles[8] = {0};

	window->bad = UINT32_MAX;
	for (size_t offset = 0; offset + ref_len <= win_len && window->bad != 0U; offset++) {
		uint32_t wrong_bits = w4_diff_bits(win + offset, ref, W4_PROBE, probe_max);

		if (wrong_bits <= probe_max) {
			uint32_t bad = w4_bad(win + offset, ref, ref_len, window->bad);

			window->located = true;
			if (bad < window->bad) {
				window->bad = bad;
				window->at = (uint32_t)offset;
			}
		}
	}
	for (size_t k = 1U; k < ref_len; k++) {
		uint8_t toggled = ref[k] ^ ref[k - 1U];

		for (unsigned int bit = 0; bit < 8U; bit++) {
			toggles[bit] += (toggled >> bit) & 1U;
		}
	}
	if (!window->located) {
		window->bad = 0U;
		window->at = 0U;
	}
	window->power = true;
	for (unsigned int bit = 0; bit < 8U; bit++) {
		window->power = window->power && toggles[bit] >= W4_MIN_TOGGLES;
	}
}

/*
 * One test of an edge. 0, or a burst's error (the window says nothing then). It leaves the pads, the
 * synchronisers and the clocks routed (w4_find() releases them, unless it keeps them for the run).
 */
static int w4_window(const int8_t *pins, unsigned int edge, bool falling, struct w4_win *window)
{
	uint8_t *mem = w4_memory();
	uint8_t *ref = mem + W4_NODES * W4_NODE;
	uint8_t *dummy = mem + W4_DUMMY_AT;
	const uint32_t *words = ESP_SDR_S31_BURST_BANK + DUMP_FIRST_WORD + W4_LEAD;
	uint32_t t_trigger = 0U;
	int ret;

	*window = (struct w4_win){0};
	for (unsigned int i = 0; i < W4_NODES + 1U; i++) {
		ESP_SDR_DMA_DESC_ARM(&desc[i], i < W4_NODES ? mem + i * W4_NODE : dummy,
				     i < W4_NODES ? W4_NODE : DMA_BURST,
				     &desc[i < W4_NODES ? i + 1U : i]);
	}
	barrier_dmem_fence_full();
	esp_sdr_s31_diag_start();
	w4_pads_route(pins, W4_LSB_TEST, edge);
	parlio_start(W4_DIV, falling);
	dma_start(false);
	parlio_ll_rx_start(&PARL_IO, true);
	PERIPH_RCC_ATOMIC() {
		parlio_ll_rx_enable_clock(&PARL_IO, true);
	}
	/* The pads and the synchronisers have been running a while when the stream starts. */
	k_busy_wait(W4_PRE_US);
	w4_started = 0U;
	ret = esp_sdr_s31_diag_burst(W4_LEAD + W4_REF, w4_go, NULL, &t_trigger);
	if (ret == 0) {
		window->start_x10us = (int32_t)((int64_t)(int32_t)(w4_started - t_trigger) * 10 * USEC_PER_SEC /
					   (int64_t)esp_clk_cpu_freq());
		/* The last node of the stream done: the DMA writes the descriptor's length back. */
		volatile dma_descriptor_align8_t *last = &desc[W4_NODES - 1U];

		for (uint32_t waited_us = 0; waited_us < W4_WAIT_US && last->dw0.length == 0U; waited_us++) {
			k_busy_wait(1);
		}
		if (last->dw0.length == 0U) {
			ret = -ETIMEDOUT;
		}
	}
	parlio_ll_rx_start_soft_recv(&PARL_IO, false);
	parlio_ll_rx_start(&PARL_IO, false);
	PERIPH_RCC_ATOMIC() {
		parlio_ll_rx_enable_clock(&PARL_IO, false);
	}
	dma_stop();
	esp_sdr_s31_diag_stop();
	if (ret != 0) {
		return ret;
	}
	for (size_t k = 0; k < W4_REF; k++) {
		uint32_t word = words[k];

		ref[k] = (uint8_t)(((((word >> (10U + W4_LSB_TEST)) & 15U) << 4) |
				    ((word >> W4_LSB_TEST) & 15U)));
	}
	w4_compare(mem, W4_NODES * W4_NODE, ref, W4_REF, window);
	return 0;
}

/*
 * The window of 4 bits that holds 99.9 % of the magnitudes of a burst at the gain of the run (as
 * esp_sdr_diag_level()), the lowest one: a burst of the engine alone, no pads.
 */
static int w4_level(unsigned int *lsb)
{
	const uint32_t *words = ESP_SDR_S31_BURST_BANK + DUMP_FIRST_WORD;
	uint32_t over[4] = {0};
	int ret = esp_sdr_s31_diag_burst(W4_REF, NULL, NULL, NULL);
	unsigned int level = ESP_SDR_DIAG16_LSB_MIN;

	if (ret != 0) {
		return ret;
	}
	for (size_t k = 0; k < W4_REF; k++) {
		int32_t i = esp_sdr_rx_i(words[k]), q = esp_sdr_rx_q(words[k]);

		for (unsigned int j = 0; j < ARRAY_SIZE(over); j++) {
			over[j] += (uint32_t)abs(i) >= (32U << j);
			over[j] += (uint32_t)abs(q) >= (32U << j);
		}
	}
	/* A window at l holds the magnitudes below 8 << l. */
	while (level < ESP_SDR_DIAG16_LSB_MAX && over[level - 2U] * 1000U > 2U * W4_REF) {
		level++;
	}
	*lsb = level;
	return 0;
}

/* The ADC's noise alone at this gain toggles all 8 bits of a window at W4_LSB_TEST. */
static const uint8_t w4_gains[] = {71U, 54U, 36U};

/* What the windows of one edge showed, summed. */
struct w4_edge_totals {
	unsigned int ok, dirty, lost;
	uint32_t bad, at_min, at_max;
	int32_t start_x10us;
};

static void w4_totals_add(struct w4_edge_totals *totals, const struct w4_win *window)
{
	totals->start_x10us = MAX(totals->start_x10us, window->start_x10us);
	if (!window->located) {
		totals->lost++;
		return;
	}
	totals->at_min = MIN(totals->at_min, window->at);
	totals->at_max = MAX(totals->at_max, window->at);
	if (!window->power) {
		return;
	}
	if (window->bad == 0U) {
		totals->ok++;
		return;
	}
	totals->dirty++;
	totals->bad += window->bad;
}

/* Windows of one edge until it is clean or unclean; the gain steps down while no bit toggles. */
static void w4_edge_test(const int8_t *pins, unsigned int edge, bool falling,
			 struct esp_sdr_diag16_mode *mode, unsigned int *gain_index,
			 struct w4_edge_totals *totals)
{
	for (unsigned int attempt = 0;
	     attempt < W4_WINDOWS && totals->ok < W4_CLEAN && totals->dirty < W4_DIRTY; attempt++) {
		struct w4_win window;
		int window_ret = w4_window(pins, edge, falling, &window);

		mode->windows = (uint8_t)MIN(mode->windows + 1U, UINT8_MAX);
		if (window_ret != 0) {
			mode->burst_err = mode->burst_err != 0 ? mode->burst_err : (int16_t)window_ret;
			totals->lost++;
			pads_release(pins);
			continue;
		}
		w4_totals_add(totals, &window);
		if (totals->ok != W4_CLEAN || totals->dirty >= W4_DIRTY) {
			pads_release(pins);
		}
		if (window.located && !window.power && *gain_index + 1U < ARRAY_SIZE(w4_gains)) {
			esp_sdr_s31_gain(w4_gains[++*gain_index]);
			k_busy_wait(W4_SETTLE_US);
		}
	}
}

/* Put an edge's totals into the mode; a clean edge is the run's. */
static void w4_edge_record(struct esp_sdr_diag16_mode *mode, unsigned int edge,
			   const struct w4_edge_totals *totals)
{
	mode->edge_bad[edge - 1U] = totals->bad;
	mode->edge_dirty[edge - 1U] = (uint8_t)MIN(totals->dirty, UINT8_MAX);
	mode->edge_lost[edge - 1U] = (uint8_t)MIN(totals->lost, UINT8_MAX);
	if (totals->ok != W4_CLEAN || totals->dirty >= W4_DIRTY) {
		LOG_DBG("diag16: sync edge %u: %u clean, %u unclean, %u wrong samples", edge,
			totals->ok, totals->dirty, totals->bad);
		mode->other_bad = totals->bad;
		return;
	}
	mode->sync_edge = (uint8_t)edge;
	mode->windows_ok = (uint8_t)totals->ok;
	mode->windows_dirty = (uint8_t)totals->dirty;
	mode->windows_lost = (uint8_t)MIN(totals->lost, UINT8_MAX);
	mode->ref_at_min = (uint16_t)MIN(totals->at_min, UINT16_MAX);
	mode->ref_at_max = (uint16_t)MIN(totals->at_max, UINT16_MAX);
	mode->start_x10us_max = (int16_t)CLAMP(totals->start_x10us, INT16_MIN, INT16_MAX);
}

/* The run's window: the given one, or the level's with the margin above it. */
static int w4_lsb_select(const int8_t *pins, int lsb, unsigned int margin,
			 struct esp_sdr_diag16_mode *mode)
{
	unsigned int level = (unsigned int)MAX(lsb, 0);
	int ret;

	mode->lsb_auto = lsb == ESP_SDR_DIAG16_LSB_AUTO;
	ret = mode->lsb_auto ? w4_level(&level) : 0;
	if (mode->lsb_auto && ret == 0) {
		/* margin: windows above the level's choice, where the signal is bursty and the burst a moment's */
		level = MIN(level + margin, (unsigned int)ESP_SDR_DIAG16_LSB_MAX);
	}
	mode->lsb = (uint8_t)level;
	if (ret != 0) {
		mode->burst_err = mode->burst_err != 0 ? mode->burst_err : (int16_t)ret;
		mode->sync_edge = 0U;
		pads_release(pins);
	}
	return ret;
}

/*
 * The clean edge, the one tried last first: windows (at most W4_WINDOWS) until W4_CLEAN of them have
 * the reference found with every bit right and every bit toggling, or W4_DIRTY of them a wrong sample
 * (that edge is not it). A window that found nothing or that a burst failed in says nothing; a gain
 * without toggling bits gives way to a lower one. No edge that way fails the start with -EIO, whatever
 * the windows' bursts said (the first burst error is in mode->burst_err; mode->edge_* and the windows' totals
 * tell what each edge showed). The edge the next start tries first is remembered by the start (wide4_check_start()), once
 * the level and the check of the run went through.
 *
 * Each window releases the pads, the synchronisers and the clocks as its test is over, but the one that
 * makes the edge: the run is that window's configuration, not another go at enabling the clock and
 * the stages (w4_pads_route() finds them routed). The edge is a property of that setting.
 *
 * margin (cfg.lsb_margin): windows above the one the level chose, with lsb auto, up to ESP_SDR_DIAG16_LSB_MAX.
 *
 * force (cfg.force_edge, a test hook): no windows, that edge, and the pads not routed. What the start does with the
 * edge it is given is the caller's (wide4_check_start(): the check of the run, and the edge the next start tries first).
 */
static int w4_find(const int8_t *pins, bool falling, int lsb, unsigned int margin,
		   struct esp_sdr_diag16_mode *mode, unsigned int force)
{
	unsigned int order[2];
	int saved_gain = esp_sdr_s31_gain_get();
	unsigned int gain_index = 0U;

	order[0] = w4.last_edge == ESP_SDR_DIAG16_SYNC_POS ? ESP_SDR_DIAG16_SYNC_POS
							   : ESP_SDR_DIAG16_SYNC_NEG;
	order[1] = order[0] == ESP_SDR_DIAG16_SYNC_POS ? ESP_SDR_DIAG16_SYNC_NEG
						       : ESP_SDR_DIAG16_SYNC_POS;
	*mode = (struct esp_sdr_diag16_mode){0};
	if (force != 0U) {
		mode->sync_edge = (uint8_t)force;
	} else {
		esp_sdr_s31_gain(w4_gains[gain_index]);
		k_busy_wait(W4_SETTLE_US);
	}
	for (unsigned int edge_index = 0; edge_index < 2U && mode->sync_edge == 0U; edge_index++) {
		struct w4_edge_totals totals = {.at_min = UINT32_MAX, .start_x10us = INT32_MIN};

		w4_edge_test(pins, order[edge_index], falling, mode, &gain_index, &totals);
		w4_edge_record(mode, order[edge_index], &totals);
	}
	/* The level is the run's gain's. */
	if (force == 0U) {
		esp_sdr_s31_gain(saved_gain);
		k_busy_wait(W4_SETTLE_US);
	}
	if (mode->sync_edge == 0U) {
		mode->windows_dirty = (uint8_t)MIN(mode->edge_dirty[0] + mode->edge_dirty[1], UINT8_MAX);
		mode->windows_lost = (uint8_t)MIN(mode->edge_lost[0] + mode->edge_lost[1], UINT8_MAX);
		return -EIO;
	}
	return w4_lsb_select(pins, lsb, margin, mode);
}

/*
 * The run itself against a burst of the engine, once, before the consumer sees a byte: a start that took an
 * edge by its windows (at the test's window and gain, in a setting of its own) is not by that a run whose
 * bytes are the engine's (a boot had 402 of 768 samples wrong after 3 clean windows). The ring runs; a burst
 * is taken, the stream around it copied from the ring's nodes into a window beyond the burst's words (the ring is
 * idle for the consumer, the window is nobody's), and the burst searched for in it, bit for bit, as a window does. Not
 * found, or not all right, in W4_VTRIES goes: -EIO, which a caller tries again. A try that the timing spoilt (the other
 * core's pause let the burst slip over more nodes than the window holds, or the DMA lapped the copy, or the
 * source skipped it) is not one of the W4_VTRIES, and counts in mode->verify_skipped; W4_VATTEMPTS of them in all.
 * A reference that is one byte throughout (no bit of the window changes: the level is under the window) shows
 * nothing: the start goes through, not verified.
 *
 * Two sources of the burst: the capture bank layouts take it in the bank as the start goes (w4_verify(), here the
 * burst is the start's own); the half duplex layout has no bank, its engine has no group that the ring's DMA does not
 * use, so the start does not check, and esp_sdr_diag16_ring_verify() does it afterwards, from the application's
 * own thread, with esp_sdr_diag16_ring_burst() as the source.
 */
#if !defined(CONFIG_ESP_SDR_S31_HDX) || defined(CONFIG_ESP_SDR_DIAG16_RING_BURST)
struct w4_vsrc {
	/* One burst: its words (valid until the next call), or a negative errno. */
	int (*burst)(const struct w4_vsrc *src, const uint32_t **words);
	/*
	 * Before a try's reading of the ring's position, and after its burst: 0 or, on, a reason to skip this try. May be
	 * NULL.
	 */
	int (*hold)(const struct w4_vsrc *src, bool on);
	/* A burst's -EAGAIN (no descriptor change of the DMA in time) is a try the timing spoilt, not an error. */
	bool again_skips;
	void *arg;
};

/* The run has ended, or is ending (the ring torn down: what is read from its nodes now is no stream): nothing to compare. */
static inline bool w4_run_over(void)
{
#if defined(CONFIG_ESP_SDR_DIAG16_RING_BURST)
	if (atomic_get(&rb_closed) != 0) {
		return true;
	}
#endif
	return !st.running;
}

/* Result of a try that the timing spoilt: the next one is taken (a burst's errors are errnos). */
#define W4_TRY_SKIP INT32_MIN

static void w4_verify_skipped_add(struct esp_sdr_diag16_mode *mode)
{
	mode->verify_skipped = (uint8_t)MIN(mode->verify_skipped + 1U, UINT8_MAX);
}

/*
 * One burst of the source, with the ring's position read before it (in nodes, to *first_node).
 * 0, W4_TRY_SKIP, or the burst's error.
 */
static int w4_verify_burst(struct esp_sdr_diag16_mode *mode, const struct w4_vsrc *src,
			   const uint32_t **words, uint64_t *first_node)
{
	int ret;

	if (src->hold != NULL && src->hold(src, true) != 0) {
		w4_verify_skipped_add(mode);
		return W4_TRY_SKIP;
	}
	*first_node = prod_get() / ESP_SDR_DIAG16_PAYLOAD;
	ret = src->burst(src, words);
	if (src->hold != NULL) {
		(void)src->hold(src, false);
	}
	if (ret == -EAGAIN && src->again_skips) {
		w4_verify_skipped_add(mode);
		return W4_TRY_SKIP;
	}
	if (ret == 0) {
		return 0;
	}
	if (w4_run_over()) {
		/* the run ended under the check: no error of the burst's */
		return -EINVAL;
	}
	mode->burst_err = mode->burst_err != 0 ? mode->burst_err : (int16_t)ret;
	LOG_ERR("diag16: the burst of the check of the run failed (%d)", ret);
	return ret;
}

/* The burst's samples as the bytes the ring holds; false if all are one byte (no bit changes). */
static bool w4_ref_build(const struct esp_sdr_diag16_mode *mode, const uint32_t *words, uint8_t *ref)
{
	uint8_t changes = 0U;

	for (size_t k = 0; k < W4_VREF; k++) {
		ref[k] = (uint8_t)(((((words[k] >> 10U) >> mode->lsb) & 15U) << 4) |
				   ((words[k] >> mode->lsb) & 15U));
		changes |= ref[k] ^ ref[0];
	}
	return changes != 0U;
}

/*
 * The ring's nodes around the burst, copied into @p win. 0 (the nodes up to *end_node, exclusive),
 * W4_TRY_SKIP, or -EINVAL when the run ended meanwhile.
 */
static int w4_verify_copy(struct esp_sdr_diag16_mode *mode, uint8_t *win, uint64_t first_node,
			  uint64_t *end_node)
{
	/*
	 * The burst began after the count read before it and ended before the one after: the interrupt's
	 * count lags the DMA by a node or two and a node is under way, so up to 4 nodes past the second.
	 */
	*end_node = prod_get() / ESP_SDR_DIAG16_PAYLOAD + 4U;
	if (*end_node - first_node > W4_VNODES || !wait_produced(*end_node * ESP_SDR_DIAG16_PAYLOAD)) {
		w4_verify_skipped_add(mode);
		return W4_TRY_SKIP;
	}
	if (w4_run_over()) {
		return -EINVAL;
	}
	for (uint64_t node_nr = first_node; node_nr < *end_node; node_nr++) {
		memcpy(win + (node_nr - first_node) * ESP_SDR_DIAG16_PAYLOAD,
		       node_at(node_nr * ESP_SDR_DIAG16_PAYLOAD) + ESP_SDR_DIAG16_HOLE,
		       ESP_SDR_DIAG16_PAYLOAD);
	}
	if (w4_run_over()) {
		/* torn down while it was copied: the nodes are not a stream any more */
		return -EINVAL;
	}
	if (prod_get() - first_node * ESP_SDR_DIAG16_PAYLOAD >= (NODES - 1U) * ESP_SDR_DIAG16_PAYLOAD) {
		/* The DMA came round to the oldest of them meanwhile. */
		w4_verify_skipped_add(mode);
		return W4_TRY_SKIP;
	}
	return 0;
}

static int w4_verify_core(struct esp_sdr_diag16_mode *mode, uint8_t *win, uint8_t *ref,
			  const struct w4_vsrc *src)
{
	uint32_t best = UINT32_MAX;
	unsigned int tried = 0U;

	mode->verified = false;
	for (unsigned int attempt = 0; attempt < W4_VATTEMPTS && tried < W4_VTRIES; attempt++) {
		const uint32_t *words;
		uint64_t first_node, end_node;
		struct w4_win window = {0};
		int ret = w4_verify_burst(mode, src, &words, &first_node);

		if (ret == W4_TRY_SKIP) {
			continue;
		}
		if (ret != 0) {
			return ret;
		}
		if (!w4_ref_build(mode, words, ref)) {
			LOG_WRN("diag16: the burst of the check is one byte throughout (level %u): not verified",
				mode->lsb);
			return 0;
		}
		ret = w4_verify_copy(mode, win, first_node, &end_node);
		if (ret == W4_TRY_SKIP) {
			continue;
		}
		if (ret != 0) {
			return ret;
		}
		tried++;
		mode->verify_tried = (uint8_t)tried;
		w4_compare(win, (end_node - first_node) * ESP_SDR_DIAG16_PAYLOAD, ref, W4_VREF, &window);
		if (window.located && window.bad == 0U) {
			mode->verified = true;
			return 0;
		}
		best = MIN(best, window.located ? window.bad : UINT32_MAX);
	}
	if (tried == 0U) {
		/*
		 * Nothing could be compared, whatever the timing did: no verdict either way. The start goes through
		 * unverified (a refusal under such a load would be worse).
		 */
		LOG_WRN("diag16: all %u tries of the check of the run were spoilt by the timing: the run is not verified",
			mode->verify_skipped);
		return 0;
	}
	/* a burst found in no try is all wrong: a refused check always has verify_bad above 0 */
	mode->verify_bad = best == UINT32_MAX ? W4_VREF : best;
	LOG_ERR("diag16: the run does not match the engine (%u of %u samples differ in the best match, %u tries "
		"compared, %u skipped)", mode->verify_bad, W4_VREF, tried, mode->verify_skipped);
	return -EIO;
}
#endif /* the layouts with a capture bank, and esp_sdr_diag16_ring_verify() */

#if !defined(CONFIG_ESP_SDR_S31_HDX)
/* The burst of the start's check: into the capture bank (the layouts that have one), the other core parked by it. */
static int w4_bank_burst(const struct w4_vsrc *src, const uint32_t **words)
{
	uint32_t t_trigger, t_end;
	int ret = esp_sdr_s31_live_prep(W4_VREF);

	ARG_UNUSED(src);
	if (ret == 0) {
		ret = esp_sdr_s31_live_burst(W4_VREF, &t_trigger, &t_end);
	}
	if (ret == 0) {
		ret = esp_sdr_s31_live_check(W4_VREF);
	}
	*words = ESP_SDR_S31_BURST_BANK_LIVE + DUMP_FIRST_WORD;
	return ret;
}
#endif

static int w4_verify(struct esp_sdr_diag16_mode *mode)
{
#if defined(CONFIG_ESP_SDR_S31_HDX)
	/* no bank: esp_sdr_diag16_ring_verify(), from the application's own thread */
	mode->verified = false;
	return 0;
#else
	uint8_t *win = (uint8_t *)ESP_SDR_S31_BURST_BANK_LIVE + W4_VSCRATCH;
	uint8_t *ref = win + W4_VNODES * ESP_SDR_DIAG16_PAYLOAD;
	const struct w4_vsrc src = {.burst = w4_bank_burst};

	return w4_verify_core(mode, win, ref, &src);
#endif
}

/* 80 MS/s only; the DC servo reads 8+8 bytes, and the phase search is the edge test. */
static int wide4_divider(const struct esp_sdr_diag16_cfg *cfg, unsigned int *div)
{
	if (cfg->rate_hz != ESP_SDR_DIAG16_WIDE4_RATE_HZ || cfg->dc_correct ||
	    cfg->force_edge > ESP_SDR_DIAG16_SYNC_POS ||
	    (cfg->lsb != ESP_SDR_DIAG16_LSB_AUTO &&
	     (cfg->lsb < ESP_SDR_DIAG16_LSB_MIN || cfg->lsb > ESP_SDR_DIAG16_LSB_MAX)) ||
	    (cfg->lsb_margin != 0U && cfg->lsb != ESP_SDR_DIAG16_LSB_AUTO)) {
		return -EINVAL;
	}
	*div = W4_DIV;
	return 0;
}

/* Nothing of an earlier run is reported for this one, whatever becomes of its start. */
static void wide4_mode_reset(void)
{
	w4.mode = (struct esp_sdr_diag16_mode){0};
}

/* Which edge: tests of their own, before the ring's start, which they leave as they found it. */
static int wide4_find_edge(struct diag16_run *run)
{
	const struct esp_sdr_diag16_cfg *cfg = run->cfg;
	int ret;

	if (!cfg->wide4) {
		return 0;
	}
	ret = w4_find(run->pins, cfg->falling_edge, cfg->lsb, cfg->lsb_margin, &run->stats.mode,
		      cfg->force_edge);
	if (ret != 0) {
		LOG_ERR("diag16: no clean synchroniser edge (%d)", ret);
		return ret;
	}
	LOG_INF("diag16: 80 MS/s, sync edge %u%s, lsb %u", run->stats.mode.sync_edge,
		cfg->force_edge != 0U ? " (forced)" : "", run->stats.mode.lsb);
	desc_build();
	return 0;
}

static void run_route_pads(const struct diag16_run *run)
{
	if (run->cfg->wide4) {
		w4_pads_route(run->pins, run->stats.mode.lsb, run->stats.mode.sync_edge);
		return;
	}
	pads_route(run->pins);
}

/*
 * wide4 has no phase to find: its edge test came before the start; the run is checked against a
 * burst. Returns the windows the test took, or a negative error.
 */
static int wide4_check_start(struct diag16_run *run)
{
	struct esp_sdr_diag16_mode *mode = &run->stats.mode;
	int ret;

	if (!wait_produced(2U * ESP_SDR_DIAG16_PAYLOAD)) {
		/* A start that failed has no edge in its stats, as no mode is reported (w4.mode is not set). */
		mode->sync_edge = 0U;
		LOG_ERR("diag16: the ring got no data");
		return -ETIMEDOUT;
	}
	ret = w4_verify(mode);
	if (ret != 0) {
		/* A refused start has no edge, whatever its windows found. */
		mode->sync_edge = 0U;
		return ret;
	}
	/* The run reports its mode, and the next start tries this edge first, from here on. */
	w4.mode = *mode;
	if (run->cfg->force_edge == 0U) {
		w4.last_edge = mode->sync_edge;
	}
	return mode->windows;
}

static void wide4_collect_bursts(struct diag16_run *run)
{
	if (!run->cfg->wide4) {
		return;
	}
	run->stats.mode.bursts = w4.mode.bursts;
	run->stats.mode.bursts_late = w4.mode.bursts_late;
	run->stats.mode.burst_own_us_max = w4.mode.burst_own_us_max;
}
#else
static int wide4_divider(const struct esp_sdr_diag16_cfg *cfg, unsigned int *div)
{
	ARG_UNUSED(cfg);
	ARG_UNUSED(div);
	return -ENOTSUP;
}

static void wide4_mode_reset(void)
{
}

static int wide4_find_edge(struct diag16_run *run)
{
	ARG_UNUSED(run);
	return 0;
}

static void run_route_pads(const struct diag16_run *run)
{
	pads_route(run->pins);
}

static int wide4_check_start(struct diag16_run *run)
{
	ARG_UNUSED(run);
	return -ENOTSUP;
}

static void wide4_collect_bursts(struct diag16_run *run)
{
	ARG_UNUSED(run);
}
#endif /* CONFIG_ESP_SDR_DIAG16_WIDE4 */

#if defined(CONFIG_ESP_SDR_DIAG16_RING_BURST)
static void ring_burst_open(void)
{
	atomic_clear(&rb_closed);
}

/* A burst of another thread that began has its time (some 150 us at the most), and no other begins. */
static void ring_burst_close(void)
{
	atomic_set(&rb_closed, 1);
	while (atomic_get(&rb_busy) != 0) {
		k_msleep(1);
	}
}
#else
static void ring_burst_open(void)
{
}

static void ring_burst_close(void)
{
}
#endif

static int plain_divider(const struct esp_sdr_diag16_cfg *cfg, unsigned int *div)
{
	if (cfg->rate_hz > MAX_RATE_HZ || PLL_HZ % cfg->rate_hz != 0U || cfg->force_edge != 0U ||
	    cfg->lsb_margin != 0U) {
		return -EINVAL;
	}
	*div = PLL_HZ / cfg->rate_hz;
	return 0;
}

static int pins_validate(const int8_t *pins)
{
	for (unsigned int k = 0; k < ESP_SDR_DIAG16_PINS; k++) {
		if (pins[k] < 0 || !GPIO_IS_VALID_OUTPUT_GPIO(pins[k])) {
			return -EINVAL;
		}
		/* A pad twice carries two lines, and a start would save, and so restore, what it had written itself. */
		for (unsigned int j = 0; j < k; j++) {
			if (pins[j] == pins[k]) {
				return -EINVAL;
			}
		}
	}
	return 0;
}

/* The request is sound and the library free: works out the divider and the pads. */
static int run_validate(struct diag16_run *run)
{
	const struct esp_sdr_diag16_cfg *cfg = run->cfg;

	if (cfg == NULL || cfg->sink == NULL || cfg->rate_hz == 0U || cfg->wake_nodes > NODES / 2U) {
		return -EINVAL;
	}
	ESP_SDR_RETURN_IF_ERROR(cfg->wide4 ? wide4_divider(cfg, &run->div)
					   : plain_divider(cfg, &run->div));
	/*
	 * An odd divider puts every second sample on the bus's edge, which no slip mends. A slip takes
	 * one more than the divider, which must fit too.
	 */
	if (run->div % 2U != 0U || run->div + 1U > PARLIO_LL_RX_MAX_CLK_INT_DIV) {
		return -EINVAL;
	}
	run->pins = cfg->pins != NULL ? cfg->pins : default_pins;
	ESP_SDR_RETURN_IF_ERROR(pins_validate(run->pins));
	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
	/* Ahead of the lock too: a run holds it to its end. */
	return st.running ? -EBUSY : 0;
}

static void run_state_reset(const struct esp_sdr_diag16_cfg *cfg)
{
	wide4_mode_reset();
	prod_set(0U);
	st.head = 0;
	st.tick_first = st.tick_last = 0;
	st.prod_first = st.prod_last = 0;
	st.isrs = 0;
	st.slab_swaps = st.slab_nospare = st.slab_close = st.slab_stale = 0U;
	st.overrun = false;
	ring_burst_open();
	st.wake_bytes = MAX(cfg->wake_nodes, 1U) * ESP_SDR_DIAG16_PAYLOAD;
	st.first = 0U;
	k_sem_reset(&ring_sem);
	atomic_set(&st.stop, 0);
}

static void receiver_start(const struct diag16_run *run)
{
	parlio_start(run->div, run->cfg->falling_edge);
	dma_start(true);
	/* Order as IDF's PARLIO RX: DMA armed, then the unit and its clock, then the soft delimiter. */
	parlio_ll_rx_start(&PARL_IO, true);
	PERIPH_RCC_ATOMIC() {
		parlio_ll_rx_enable_clock(&PARL_IO, true);
	}
	parlio_ll_rx_start_soft_recv(&PARL_IO, true);
}

static void receiver_stop(intr_handle_t intr_handle)
{
	parlio_ll_rx_start_soft_recv(&PARL_IO, false);
	parlio_ll_rx_start(&PARL_IO, false);
	PERIPH_RCC_ATOMIC() {
		parlio_ll_rx_enable_clock(&PARL_IO, false);
	}
	dma_stop();
	esp_intr_free(intr_handle);
}

static void run_dc_servo(struct esp_sdr_diag16_stats *stats)
{
	struct esp_sdr_rx_dc dc_result;

	stats->dc_ret = (int16_t)esp_sdr_s31_dc_calibrate(ring_dc_measure, NULL, &dc_result);
	stats->dc_before[0] = dc_result.before[0];
	stats->dc_before[1] = dc_result.before[1];
	stats->dc_after[0] = dc_result.after[0];
	stats->dc_after[1] = dc_result.after[1];
}

/* Hand the ring's nodes to the sink until stop, the end time or an error; returns 0 or an errno. */
static int ring_serve(struct diag16_run *run)
{
	const struct esp_sdr_diag16_cfg *cfg = run->cfg;
	struct esp_sdr_diag16_stats *stats = &run->stats;
	/*
	 * What the sink sees starts here, at the next node: at the lowest rates the one in progress
	 * can have begun before the gain came back.
	 */
	const uint64_t first = (prod_get() / ESP_SDR_DIAG16_PAYLOAD + 1U) * ESP_SDR_DIAG16_PAYLOAD;
	uint64_t cons = first, sink_cycles = 0, seen = 0;
	int64_t t_start = k_uptime_get();
	int64_t t_seen = t_start, t_end = 0;
	int ret = 0;

	st.first = first;
	if (cfg->seconds != 0U) {
		t_end = t_start + (int64_t)cfg->seconds * MSEC_PER_SEC;
	}

	while (atomic_get(&st.stop) == 0) {
		uint64_t produced_bytes;

		if (k_sem_take(&ring_sem, K_MSEC(100)) != 0 && prod_get() == seen) {
			/* Even the slowest rate wakes well within this. */
			if (k_uptime_get() - t_seen > STALL_MS) {
				LOG_ERR("diag16: the ring stopped");
				ret = -ETIMEDOUT;
				break;
			}
			continue;
		}
		if (st.overrun) {
			stats->overrun = true;
			ret = -EOVERFLOW;
			break;
		}
		produced_bytes = prod_get();
		if (produced_bytes != seen) {
			seen = produced_bytes;
			t_seen = k_uptime_get();
		}
		/* A ring's worth at a time: a sink slower than the DMA still sees stop and time. */
		for (unsigned int i = 0U; i < NODES && cons + ESP_SDR_DIAG16_PAYLOAD <= produced_bytes; i++) {
			uint32_t start_cycles;
			int core;

			if (produced_bytes - cons >= (NODES - 1U) * ESP_SDR_DIAG16_PAYLOAD) {
				/* The DMA is about to overwrite the oldest node: on to the newest. */
				uint64_t newest_bytes =
					(produced_bytes / ESP_SDR_DIAG16_PAYLOAD - 1U) * ESP_SDR_DIAG16_PAYLOAD;

				stats->skips++;
				stats->skipped_nodes +=
					(uint32_t)((newest_bytes - cons) / ESP_SDR_DIAG16_PAYLOAD);
				cons = newest_bytes;
			}
			/* The cycle counter is per core: a sink that moved to the other goes uncounted. */
			core = esp_cpu_get_core_id();
			start_cycles = (uint32_t)esp_cpu_get_cycle_count();
			cfg->sink(cfg->user, node_at(cons), cons - first);
			if (esp_cpu_get_core_id() == core) {
				sink_cycles += (uint32_t)((uint32_t)esp_cpu_get_cycle_count() - start_cycles);
			}
			cons += ESP_SDR_DIAG16_PAYLOAD;
			stats->consumed += ESP_SDR_DIAG16_PAYLOAD;
			produced_bytes = prod_get();
		}
		if (t_end != 0 && k_uptime_get() >= t_end) {
			break;
		}
	}
	if (stats->consumed != 0U) {
		stats->sink_cycles_x100 = (uint32_t)(sink_cycles * 100U / stats->consumed);
	}
	return ret;
}

static int run_phase_lock(struct diag16_run *run)
{
	int ret = phase_lock(run->div, &run->stats.phase_bad);

	if (ret < 0) {
		LOG_ERR("diag16: the ring got no data");
	}
	return ret;
}

/* The receiver runs: find the sampling phase or check the edge, servo the DC, serve the sink. */
static int run_receive(struct diag16_run *run)
{
	const struct esp_sdr_diag16_cfg *cfg = run->cfg;
	struct esp_sdr_diag16_stats *stats = &run->stats;
	int ret = cfg->wide4 ? wide4_check_start(run) : run_phase_lock(run);

	if (ret < 0) {
		return ret;
	}
	stats->phase_tries = (uint8_t)MIN(ret, UINT8_MAX);
	if (stats->phase_bad) {
		LOG_WRN("diag16: no clean sampling phase");
		if (cfg->phase_required) {
			return -EIO;
		}
	}
	if (cfg->dc_correct && !cfg->wide4 && esp_sdr_s31_gain_get() >= 0) {
		run_dc_servo(stats);
	}
	return ring_serve(run);
}

/* The interrupt's counters into the report, before the receiver stops. */
static void stats_collect_counters(struct esp_sdr_diag16_stats *stats)
{
	stats->isrs = st.isrs;
	stats->slab_swaps = st.slab_swaps;
	stats->slab_nospare = st.slab_nospare;
	stats->slab_close = st.slab_close;
	stats->slab_stale = st.slab_stale;
	stats->dma_raw = axi_dma_ll_rx_get_interrupt_status(AXI_DMA_LL_GET_HW(0), DMA_CH, true);
}

/* Bytes and rate error of the whole run, after the receiver has stopped. */
static void stats_collect_rate(struct esp_sdr_diag16_stats *stats)
{
	stats->bytes = prod_get();
	if (st.prod_last > st.prod_first) {
		/* Bytes between the first and the last interrupt against the system timer. */
		int64_t ticks = (int64_t)(st.tick_last - st.tick_first);
		int64_t got = (int64_t)(st.prod_last - st.prod_first);
		int64_t clock_hz = sys_clock_hw_cycles_per_sec();
		/* In two parts: ticks times the rate alone overflows after some hours. */
		int64_t want = ticks / clock_hz * stats->byte_rate +
			       ticks % clock_hz * stats->byte_rate / clock_hz;

		if (want > 4000000) {
			stats->ppm_x100 = (int32_t)((got - want) * 100000000 / want);
		}
	}
}

/* From the ring's interrupt to its end; the pads and the dump are the caller's. */
static int run_ring(struct diag16_run *run)
{
	intr_handle_t intr_handle = NULL;
	int ret = esp_intr_alloc(ETS_AXI_PDMA_IN_CH0_INTR_SOURCE + DMA_CH, ESP_PRIO_TO_FLAGS(1),
				 ring_isr, NULL, &intr_handle);

	if (ret != 0) {
		return ret;
	}
	receiver_start(run);
	ret = run_receive(run);
	ring_burst_close();
	wide4_collect_bursts(run);
	stats_collect_counters(&run->stats);
	receiver_stop(intr_handle);
	stats_collect_rate(&run->stats);
	return ret;
}

/* The dump engine and the pads are up for the run, and are undone after it. */
static int run_dump(struct diag16_run *run)
{
	int ret = wide4_find_edge(run);

	if (ret == 0) {
		esp_sdr_s31_diag_start();
		run_route_pads(run);
		ret = run_ring(run);
	}
	pads_release(run->pins);
	esp_sdr_s31_diag_stop();
	esp_sdr_s31_rx_on();
	return ret;
}

static int run_locked(struct diag16_run *run)
{
	int ret;

	ESP_SDR_MUTEX_GUARD(&esp_sdr_lock);
	/* A replay or the dump ring from this thread (the lock is recursive) has the group. */
	if (st.running || esp_sdr_s31_dac_busy() || esp_sdr_s31_ring_busy()) {
		return -EBUSY;
	}
	st.running = true;
	run_state_reset(run->cfg);
	run->stats.byte_rate = run->cfg->wide4 ? run->cfg->rate_hz : run->cfg->rate_hz * 2U;
	ret = ring_init();
	if (ret != 0) {
		st.running = false;
		return ret;
	}
	esp_sdr_s31_rx_on();
	ret = run_dump(run);
	st.running = false;
	pool_forget();
	if (run->report != NULL) {
		*run->report = run->stats;
	}
	return ret;
}

int esp_sdr_diag16_run(const struct esp_sdr_diag16_cfg *cfg, struct esp_sdr_diag16_stats *stats)
{
	struct diag16_run run = {.cfg = cfg, .report = stats};
	int ret = run_validate(&run);

	return ret != 0 ? ret : run_locked(&run);
}

void esp_sdr_diag16_stop(void)
{
	atomic_set(&st.stop, 1);
	k_sem_give(&ring_sem);
}

bool esp_sdr_diag16_mode_get(struct esp_sdr_diag16_mode *mode)
{
#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
	if (mode != NULL) {
		*mode = w4.mode;
	}
	return w4.mode.sync_edge != 0U;
#else
	if (mode != NULL) {
		*mode = (struct esp_sdr_diag16_mode){0};
	}
	return false;
#endif
}

#if defined(CONFIG_ESP_SDR_DIAG16_RING_BURST)
#if defined(CONFIG_ESP_SDR_S31_HDX)
/*
 * Half duplex: the burst of a running ring goes to group 1, the receive mode's data, at its start, which is
 * w4_mem_buf's (idle while a ring runs). The ring's descriptors are in that group too: while the engine owns
 * it (the burst) a load or a store of the CPU fails, and so do the descriptor accesses of the ring's DMA: a
 * write-back lost is a node the interrupt never counts, and the ring stops. So nothing else runs on either
 * core (as for the capture bank elsewhere), and the burst keeps clear of those accesses by their timing:
 * measured on the CoreBoard at 80 MS/s (a node is 51 us), the descriptor register of the DMA changes to the
 * next descriptor at a time c, and the ring dies when the ownership covers c + 32 us or so (in 3 of 3 tries
 * each at 28 and 32 us after c with a burst of 5 us, at 16 us and later with one of 18 us), and not when it
 * ends before. The burst starts RB_LAG_US after c; it takes (256 settling words and count) 12.5 ns each, so it
 * ends 15 us after c for 768 samples and 19 us for ESP_SDR_DIAG16_BURST_MAX, 13 us before the first of the DMA's
 * accesses. The burst measures its own ownership (the cycle counter at c and where the engine lets go): one that
 * ran past RB_OWN_MAX_US is -ETIME and counted (w4.mode.bursts_late), the ring may be dead.
 */
#define RB_WAIT_US    120U
#define RB_LAG_US     2U
#define RB_OWN_MAX_US 24U
BUILD_ASSERT((DUMP_FIRST_WORD + ESP_SDR_DIAG16_BURST_MAX + 64U) * 4U <= W4_MEM,
	     "a burst fits the buffer at the start of the receive mode's data");

/*
 * From the DMA's descriptor change to the trigger: IRAM, and nothing in between but the wait of RB_LAG_US
 * (no flash code, no call into the kernel or the PHY: what is between the change and the trigger is what
 * the ring's DMA can run into). change_cycles gets the cycle counter at the change.
 */
ESP_SDR_CODE(NOCACHE, w4_live_poll)
static __noinline int w4_live_poll(size_t count, uint32_t wait_cycles, uint32_t lag_cycles, uint32_t *change_cycles,
			uint32_t *t_trigger, uint32_t *t_end)
{
	const int node_before = hw_node();
	const uint32_t start_cycles = (uint32_t)esp_cpu_get_cycle_count();

	if (node_before < 0) {
		return -EAGAIN;
	}
	while (hw_node() == node_before) {
		if ((uint32_t)esp_cpu_get_cycle_count() - start_cycles > wait_cycles) {
			return -EAGAIN;
		}
	}
	*change_cycles = (uint32_t)esp_cpu_get_cycle_count();
	while ((uint32_t)esp_cpu_get_cycle_count() - *change_cycles < lag_cycles) {
	}
	return esp_sdr_s31_live_burst(count, t_trigger, t_end);
}
#endif

/* Count a burst by the time its engine owned the group, whether it came or timed out. */
static void ring_burst_note_own_us(uint32_t own_us)
{
	w4.mode.bursts++;
	w4.mode.burst_own_us_max = (uint8_t)MAX(w4.mode.burst_own_us_max, MIN(own_us, UINT8_MAX));
}

#if defined(CONFIG_ESP_SDR_S31_HDX)
/* A caller whose stack is in the receive mode's data would lose it with the group. */
static ALWAYS_INLINE bool stack_in_receive_data(void)
{
	const uintptr_t stack_ptr = (uintptr_t)__builtin_frame_address(0);

	return stack_ptr >= (uintptr_t)__esp_sdr_hdx_start && stack_ptr < (uintptr_t)__esp_sdr_hdx_end;
}

/* One burst of the running ring into the bank, checked; 0 or an errno. */
static int ring_burst_take(size_t count)
{
	const uint32_t mhz = (uint32_t)esp_clk_cpu_freq() / USEC_PER_SEC;
	uint32_t change_cycles = 0U, t_trigger = 0U, t_end = 0U;
	bool began = false;
	int ret;

	if ((uintptr_t)w4_mem_buf != (uintptr_t)__esp_sdr_hdx_start) {
		/* The burst would land on something else of the receive mode's data. */
		return -EIO;
	}
	ret = esp_sdr_s31_live_prep(count);
	if (ret == 0) {
		unsigned int key = esp_sdr_s31_group_take();

		ret = w4_live_poll(count, RB_WAIT_US * mhz, RB_LAG_US * mhz, &change_cycles,
				   &t_trigger, &t_end);
		esp_sdr_s31_group_give(key);
		/* Not -EAGAIN: the engine ran. live_prep()'s -EBUSY and -EAGAIN (no poll) ran no burst. */
		began = ret != -EAGAIN;
	}
	if (began) {
		/*
		 * The burst began, and its end is known whether it came (the engine that timed out held the
		 * group for milliseconds: the ring is dead, and the call says what the engine said).
		 */
		const uint32_t own_us = (t_end - change_cycles) / mhz;

		ring_burst_note_own_us(own_us);
		if (own_us > RB_OWN_MAX_US) {
			w4.mode.bursts_late++;
			ret = ret == 0 ? -ETIME : ret;
		}
	}
	return ret == 0 ? esp_sdr_s31_live_check(count) : ret;
}
#else
static ALWAYS_INLINE bool stack_in_receive_data(void)
{
	return false;
}

/* One burst of the running ring into the bank, checked; 0 or an errno. */
static int ring_burst_take(size_t count)
{
	const uint32_t mhz = (uint32_t)esp_clk_cpu_freq() / USEC_PER_SEC;
	uint32_t t_trigger, t_end;
	int ret;

	/* The capture bank is the other group, the burst parks the other core itself. */
	ret = esp_sdr_s31_live_prep(count);
	if (ret != 0) {
		return ret;
	}
	ret = esp_sdr_s31_live_burst(count, &t_trigger, &t_end);
	/*
	 * Counted and timed whether the engine finished or timed out, as in the half duplex layout: live_prep()
	 * having run, the burst began, and its end is known (t_end is the trigger and the engine's cycles
	 * either way). What the time is here is the burst's own length: the ring's DMA is not in its group.
	 */
	ring_burst_note_own_us((t_end - t_trigger) / mhz);
	return ret == 0 ? esp_sdr_s31_live_check(count) : ret;
}
#endif

int esp_sdr_diag16_ring_burst(uint32_t *dst, size_t count)
{
	const uint32_t *words = ESP_SDR_S31_BURST_BANK_LIVE + DUMP_FIRST_WORD;
	int ret;

	if (dst == NULL || count == 0U || count > ESP_SDR_DIAG16_BURST_MAX) {
		return -EINVAL;
	}
	if (!st.running || w4.mode.sync_edge == 0U || stack_in_receive_data()) {
		return -EINVAL;
	}
	/* One burst at a time, from any thread; the run's end waits for it (ring_burst_close()), and none begins once it has. */
	if (!atomic_cas(&rb_busy, 0, 1)) {
		return -EBUSY;
	}
	if (atomic_get(&rb_closed) != 0 || !st.running) {
		atomic_clear(&rb_busy);
		return -EINVAL;
	}
	ret = ring_burst_take(count);
	if (ret == 0) {
		memcpy(dst, words, count * sizeof(*dst));
	}
	atomic_clear(&rb_busy);
	return ret;
}

/* The burst of esp_sdr_diag16_ring_verify(): esp_sdr_diag16_ring_burst() into the caller's scratch. */
struct rv_ctx {
	uint32_t *words;
	int (*hold)(bool on, void *user);
	void *user;
};

static int rv_burst(const struct w4_vsrc *src, const uint32_t **words)
{
	const struct rv_ctx *context = src->arg;
	int ret = esp_sdr_diag16_ring_burst(context->words, W4_VREF);

	*words = context->words;
	return ret;
}

static int rv_hold(const struct w4_vsrc *src, bool engage)
{
	const struct rv_ctx *context = src->arg;

	return context->hold != NULL ? context->hold(engage, context->user) : 0;
}

int esp_sdr_diag16_ring_verify(void *scratch, size_t size, int (*hold)(bool on, void *user), void *user,
			       struct esp_sdr_diag16_verify *result)
{
	struct esp_sdr_diag16_mode mode = {0};
	struct rv_ctx context = {.words = scratch, .hold = hold, .user = user};
	struct w4_vsrc src = {.burst = rv_burst, .hold = rv_hold, .again_skips = true, .arg = &context};
	uint8_t *ref;
	int ret;

	if (scratch == NULL || result == NULL || size < ESP_SDR_DIAG16_VERIFY_SCRATCH || ((uintptr_t)scratch & 3U) != 0U) {
		return -EINVAL;
	}
	*result = (struct esp_sdr_diag16_verify){0};
	if (!st.running || w4.mode.sync_edge == 0U) {
		return -EINVAL;
	}
	mode.lsb = w4.mode.lsb;
	ref = (uint8_t *)scratch + W4_VREF * sizeof(uint32_t);
	ret = w4_verify_core(&mode, ref + W4_VREF, ref, &src);
	result->verified = mode.verified;
	result->bad = mode.verify_bad;
	result->tried = mode.verify_tried;
	result->skipped = mode.verify_skipped;
	result->burst_err = mode.burst_err;
	return ret;
}
#else
int esp_sdr_diag16_ring_burst(uint32_t *dst, size_t count)
{
	ARG_UNUSED(dst);
	ARG_UNUSED(count);
	return -ENOTSUP;
}

int esp_sdr_diag16_ring_verify(void *scratch, size_t size, int (*hold)(bool on, void *user), void *user,
			       struct esp_sdr_diag16_verify *result)
{
	ARG_UNUSED(scratch);
	ARG_UNUSED(size);
	ARG_UNUSED(hold);
	ARG_UNUSED(user);
	ARG_UNUSED(result);
	return -ENOTSUP;
}
#endif

void esp_sdr_diag16_edge_first(unsigned int edge)
{
#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
	if (edge == ESP_SDR_DIAG16_SYNC_NEG || edge == ESP_SDR_DIAG16_SYNC_POS) {
		w4.last_edge = (uint8_t)edge;
	}
#else
	ARG_UNUSED(edge);
#endif
}

bool esp_sdr_diag16_active(void)
{
	return st.running;
}
