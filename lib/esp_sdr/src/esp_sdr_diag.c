/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Gapless receive on the ESP32-C5 through the modem diagnostic bus (esp_sdr_diag.h): the dump
 * engine runs free, the GPIO matrix loops the bus back into the PARLIO receiver, a GDMA ring
 * collects the bytes. The method is ESPsoup's (github.com/pit711/espsoup-firmware), an
 * independent implementation: PARLIO and GDMA are driven through the HAL's low-level layer,
 * since Zephyr has no PARLIO driver and its GDMA driver builds only linear chains.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/interrupt_controller/intc_esp32.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <esp_rom_gpio.h>
#include <hal/ahb_dma_ll.h>
#include <hal/dma_types.h>
#include <hal/gdma_ll.h>
#include <hal/gpio_ll.h>
#include <hal/hal_utils.h>
#include <hal/parlio_ll.h>
#include <soc/gpio_sig_map.h>
#include <soc/interrupts.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_diag.h>
#include <esp_sdr/esp_sdr_paced.h>
#include <esp_sdr/util/check.h>
#include <esp_sdr/util/lock.h>

#include "esp_sdr_diag_dsp.h"
#include "esp_sdr_dma_desc.h"
#include "esp_sdr_priv.h"

LOG_MODULE_DECLARE(esp_sdr, CONFIG_ESP_SDR_LOG_LEVEL);

#define PLL_HZ 240000000U

/* One GDMA RX channel of the AHB group, fixed: Zephyr's GDMA driver stays disabled. */
#define DMA_CH      0U
/* GDMA trigger id of PARLIO0 (soc/gdma_channel.h). */
#define DMA_TRIG_PARLIO 9
/* Descriptor buffers hold at most 4095 bytes, 4-byte aligned: 16 nodes of 3584 bytes fill the ring. */
#define NODE_BYTES  3584U
#define NODES       (ESP_SDR_DIAG_RING / NODE_BYTES)
/* The dump engine counts 17 bits; counts above 65535 never reach DONE, so it runs for good. */
#define DUMP_ENDLESS 0x1ffffU

BUILD_ASSERT(NODES * NODE_BYTES == ESP_SDR_DIAG_RING, "ring is a whole number of nodes");
BUILD_ASSERT(ESP_SDR_DIAG_RING % ESP_SDR_DIAG_BLOCK == 0U, "ring is a whole number of blocks");

static const int8_t default_pins[ESP_SDR_DIAG_PINS] = {0, 1, 3, 4, 5, 7, 10, 23};

/*
 * The first 64 KiB of the bank are ours: the ring, then 8 KiB for the descriptors, the level
 * histogram and the output samples. The osmosdr (serial variant) image has no RAM to spare.
 */
extern uint8_t __esp_sdr_bank_org[];
#define BANK_LOW_BYTES 0x10000U
static uint8_t *const ring = __esp_sdr_bank_org;
static uint8_t *const spare = __esp_sdr_bank_org + ESP_SDR_DIAG_RING;
static dma_descriptor_t *const desc = (dma_descriptor_t *)(__esp_sdr_bank_org + ESP_SDR_DIAG_RING);
#define SPARE_HIST 1024U
#define SPARE_IQ   2048U
/* Decimated samples reach the sink in chunks of 2 KiB of ring bytes (51 us at 40 MB/s). */
#define IQ_CHUNK   2048U
#define IQ_PAIRS   (IQ_CHUNK / DIAG_BOX / DIAG_CIC_R_MIN + 2U)

BUILD_ASSERT(NODES * sizeof(dma_descriptor_t) <= SPARE_HIST, "descriptors fit");
BUILD_ASSERT(SPARE_IQ + 2U * IQ_PAIRS * sizeof(int32_t) <= BANK_LOW_BYTES - ESP_SDR_DIAG_RING,
	     "output samples fit");

static struct {
	/* Written by the interrupt. */
	volatile uint32_t prod_lo, prod_hi;
	volatile uint32_t head;
	volatile uint64_t tick_first, tick_last;
	volatile uint64_t prod_first, prod_last;
	volatile uint32_t isrs;
	volatile bool overrun;
	struct k_sem sem;
	atomic_t stop;
	bool running;
} st;

static inline uint64_t prod_get(void)
{
	uint32_t high_word, low_word;

	do {
		high_word = st.prod_hi;
		low_word = st.prod_lo;
	} while (high_word != st.prod_hi);
	return ((uint64_t)high_word << 32) | low_word;
}

static void diag_isr(void *arg)
{
	ahb_dma_dev_t *dma = AHB_DMA_LL_GET_HW(0);
	uint32_t status = ahb_dma_ll_rx_get_interrupt_status(dma, DMA_CH, false);
	uint64_t produced_bytes = prod_get(), before = produced_bytes;
	uint32_t head = st.head, walked = 0U;

	ARG_UNUSED(arg);
	ahb_dma_ll_rx_clear_interrupt_status(dma, DMA_CH, status);
	st.isrs++;
	/*
	 * The hardware writes the received length back into every descriptor it finishes. Walk
	 * the ring from the last one seen, so that interrupts merging into one lose nothing.
	 */
	while (walked < NODES) {
		volatile dma_descriptor_t *node = &desc[head];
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
		/* Every node finished since the last visit: the ring may have lapped us. */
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
		st.prod_hi = (uint32_t)(produced_bytes >> 32);
		st.prod_lo = (uint32_t)produced_bytes;
		if ((produced_bytes / ESP_SDR_DIAG_BLOCK) != (before / ESP_SDR_DIAG_BLOCK) ||
		    st.overrun) {
			k_sem_give(&st.sem);
		}
	}
}

/* The diagnostic lane that carries data line k of the nibble window at lsb. */
static unsigned int lane_of(unsigned int k, unsigned int lsb)
{
	return k < 4U ? lsb + k : 10U + lsb + (k - 4U);
}

static void pads_route(const int8_t *pins, unsigned int lsb)
{
	for (unsigned int k = 0; k < ESP_SDR_DIAG_PINS; k++) {
		uint32_t pad = (uint32_t)pins[k];

		gpio_ll_func_sel(&GPIO, pad, PIN_FUNC_GPIO);
		gpio_ll_pullup_dis(&GPIO, pad);
		gpio_ll_pulldown_dis(&GPIO, pad);
		gpio_ll_set_drive_capability(&GPIO, pad, GPIO_DRIVE_CAP_0);
		gpio_ll_input_enable(&GPIO, pad);
		/* The connect call also enables the pad's output. */
		esp_rom_gpio_connect_out_signal(pad, MODEM_DIAG0_IDX + lane_of(k, lsb), false, false);
		esp_rom_gpio_connect_in_signal(pad, PARL_RX_DATA0_IDX + k, false);
	}
}

static void pads_release(const int8_t *pins)
{
	for (unsigned int k = 0; k < ESP_SDR_DIAG_PINS; k++) {
		uint32_t pad = (uint32_t)pins[k];

		gpio_ll_output_disable(&GPIO, pad);
		gpio_ll_input_disable(&GPIO, pad);
		esp_rom_gpio_connect_out_signal(pad, SIG_GPIO_OUT_IDX, false, false);
		gpio_ll_output_disable(&GPIO, pad);
	}
}

static void ring_init(void)
{
	for (unsigned int i = 0; i < NODES; i++) {
		ESP_SDR_DMA_DESC_ARM(&desc[i], ring + i * NODE_BYTES, NODE_BYTES,
				     ESP_SDR_DMA_RING_NEXT(desc, NODES, i));
	}
}

static void parlio_start(unsigned int div, bool falling)
{
	parl_io_dev_t *dev = &PARL_IO;
	hal_utils_clk_div_t clock_div = {.integer = div};

	parlio_ll_enable_bus_clock(0, true);
	parlio_ll_reset_register(0);
	parlio_ll_rx_reset_clock(dev);
	parlio_ll_rx_reset_fifo(dev);
	parlio_ll_rx_enable_clock(dev, false);
	parlio_ll_rx_start(dev, false);
	parlio_ll_rx_set_clock_source(dev, PARLIO_CLK_SRC_PLL_F240M);
	parlio_ll_rx_set_clock_div(dev, &clock_div);
	parlio_ll_rx_set_bus_width(dev, 8);
	parlio_ll_rx_enable_clock_gating(dev, false);

	/* A soft delimiter: reception runs from parlio_ll_rx_start_soft_recv() on, EOF at the ring length. */
	parlio_ll_rx_set_sample_clock_edge(dev, falling ? PARLIO_SAMPLE_EDGE_NEG : PARLIO_SAMPLE_EDGE_POS);
	parlio_ll_rx_set_bit_pack_order(dev, PARLIO_BIT_PACK_ORDER_LSB);
	parlio_ll_rx_set_soft_recv_mode(dev);
	parlio_ll_rx_set_recv_bit_len(dev, ESP_SDR_DIAG_RING * 8U);
	parlio_ll_rx_set_eof_condition(dev, PARLIO_LL_RX_EOF_COND_RX_FULL);
	parlio_ll_rx_enable_timeout(dev, false);
	parlio_ll_rx_update_config(dev);
}

static void dma_start(void)
{
	ahb_dma_dev_t *dma = AHB_DMA_LL_GET_HW(0);

	gdma_ll_enable_bus_clock(0, true);
	gdma_ll_reset_register(0);
	ahb_dma_ll_force_enable_reg_clock(dma, true);
	ahb_dma_ll_set_default_memory_range(dma);
	ahb_dma_ll_rx_reset_channel(dma, DMA_CH);
	ahb_dma_ll_rx_enable_owner_check(dma, DMA_CH, false);
	ahb_dma_ll_rx_disconnect_all(dma, DMA_CH);
	ahb_dma_ll_rx_connect_to_periph(dma, DMA_CH, DMA_TRIG_PARLIO);
	ahb_dma_ll_rx_clear_interrupt_status(dma, DMA_CH, AHB_DMA_LL_RX_EVENT_MASK);
	ahb_dma_ll_rx_enable_interrupt(dma, DMA_CH, GDMA_LL_EVENT_RX_DONE, true);
	ahb_dma_ll_rx_set_desc_addr(dma, DMA_CH, (uint32_t)&desc[0]);
	ahb_dma_ll_rx_start(dma, DMA_CH);
}

static void dma_stop(void)
{
	ahb_dma_dev_t *dma = AHB_DMA_LL_GET_HW(0);

	ahb_dma_ll_rx_enable_interrupt(dma, DMA_CH, AHB_DMA_LL_RX_EVENT_MASK, false);
	ahb_dma_ll_rx_stop(dma, DMA_CH);
	ahb_dma_ll_rx_disconnect_all(dma, DMA_CH);
}

__weak void esp_sdr_diag_armed_hook(void)
{
}

int esp_sdr_diag_level(uint8_t *lsb)
{
	/* Histogram of the magnitudes in the bank's spare bytes: the caller's stack is small. */
	uint16_t *hist = (uint16_t *)(spare + SPARE_HIST);
	struct esp_sdr_rx_burst burst = {0};
	uint32_t total = 0U, acc = 0U, magnitude = 0U;
	int ret = esp_sdr_rx_capture(ESP_SDR_RATE_80MSPS, 4096, &burst);

	if (ret != 0) {
		return ret;
	}
	memset(hist, 0, 513U * sizeof(hist[0]));
	for (size_t i = 0; i < burst.count; i++) {
		uint32_t word = burst.words[i];
		int32_t low_value = ((int32_t)(word << 22)) >> 22;
		int32_t high_value = ((int32_t)(word << 12)) >> 22;

		hist[MIN(512U, (uint32_t)(low_value < 0 ? -low_value : low_value))]++;
		hist[MIN(512U, (uint32_t)(high_value < 0 ? -high_value : high_value))]++;
		total += 2U;
	}
	/* The 99.9 % point of the magnitudes. */
	for (magnitude = 0; magnitude < 512U; magnitude++) {
		acc += hist[magnitude];
		if (acc * 1000U >= total * 999U) {
			break;
		}
	}
	/* A nibble window at L holds magnitudes below 8 << L. */
	*lsb = 0;
	while (*lsb < ESP_SDR_DIAG_LSB_MAX && magnitude >= (8U << *lsb)) {
		(*lsb)++;
	}
	return 0;
}

/*
 * The CIC at -O2 and out of line: inlined into the -Os loop below it kept its integrators on the
 * stack, a store and a load each at every box (the C5 is the diagnostic ring's one core).
 */
static __noinline __attribute__((optimize("O2"))) size_t cic_run(struct diag_cic *cic,
								 const uint32_t *words, size_t nbytes,
								 int32_t *out)
{
	return diag_cic_run(cic, words, nbytes, out);
}

/* State of one esp_sdr_diag_run(): what the consumer loop and the report share. */
struct diag_run {
	const struct esp_sdr_diag_cfg *cfg;
	struct esp_sdr_diag_stats stats;
	uint64_t consumed_bytes;
	uint64_t sink_cycles;
	uint64_t out_index;
	struct diag_cic cic;
	uint32_t inverse;
	/* A chunk holds 128 box16 outputs; a CIC of R emits at most ceil(128 / R) + 1 per chunk. */
	int32_t *iq_samples;
	int64_t end_ms;
};

static int cfg_validate(const struct esp_sdr_diag_cfg *cfg, const int8_t *pins, uint32_t clk_div)
{
	if (clk_div < 2U ||
	    (cfg->lsb != ESP_SDR_DIAG_LSB_AUTO && cfg->lsb > ESP_SDR_DIAG_LSB_MAX)) {
		return -EINVAL;
	}
	if (cfg->decim != 0U &&
	    (cfg->decim < ESP_SDR_DIAG_DECIM_MIN || cfg->decim > ESP_SDR_DIAG_DECIM_MAX)) {
		return -EINVAL;
	}
	for (unsigned int k = 0; k < ESP_SDR_DIAG_PINS; k++) {
		if (pins[k] < 0 || pins[k] > 28) {
			return -EINVAL;
		}
	}
	return 0;
}

static void state_reset(void)
{
	st.prod_lo = 0;
	st.prod_hi = 0;
	st.head = 0;
	st.tick_first = st.tick_last = 0;
	st.prod_first = st.prod_last = 0;
	st.isrs = 0;
	st.overrun = false;
	k_sem_init(&st.sem, 0, 1);
	atomic_set(&st.stop, 0);
}

/* Free-running dump: RUN with an endless count, then the bank goes back to the CPU. */
static uint32_t dump_start_endless(uint32_t usage)
{
	uint32_t saved_usage = esp_sdr_dump_arm(usage);
	uint32_t ctrl = DUMP_CTRL_RUN | FIELD_PREP(DUMP_CTRL_COUNT, DUMP_ENDLESS);

	REG_WRITE(DUMP_MODE_REG, REG_READ(DUMP_MODE_REG) & ~DUMP_MODE_RATE);
	REG_WRITE(DUMP_CTRL_REG, FIELD_PREP(DUMP_CTRL_COUNT, DUMP_ENDLESS) | DUMP_CTRL_DONE);
	REG_WRITE(DUMP_CTRL_REG, ctrl);
	REG_WRITE(DUMP_CTRL_REG, ctrl | DUMP_CTRL_TRIGGER);
	REG_WRITE(DUMP_CTRL_REG, ctrl);
	REG_WRITE(DUMP_USAGE_REG, saved_usage);
	__asm__ volatile("fence rw, rw" ::: "memory");
	(void)REG_READ(DUMP_USAGE_REG);
	esp_sdr_diag_armed_hook();
	return saved_usage;
}

static void receiver_start(unsigned int clk_div, bool falling_edge)
{
	parlio_start(clk_div, falling_edge);
	dma_start();
	/* Order as IDF's PARLIO RX: DMA armed, then the unit and its clock, then the soft delimiter. */
	parlio_ll_rx_start(&PARL_IO, true);
	parlio_ll_rx_enable_clock(&PARL_IO, true);
	parlio_ll_rx_start_soft_recv(&PARL_IO, true);
}

static void receiver_stop(intr_handle_t intr_handle)
{
	parlio_ll_rx_start_soft_recv(&PARL_IO, false);
	parlio_ll_rx_start(&PARL_IO, false);
	parlio_ll_rx_enable_clock(&PARL_IO, false);
	dma_stop();
	esp_intr_free(intr_handle);
}

/* The DMA's state as the run saw it: read before the stop, which changes the status and descriptors. */
static void stats_snapshot_dma(struct diag_run *run)
{
	struct esp_sdr_diag_stats *stats = &run->stats;

	stats->isrs = st.isrs;
	stats->dma_raw = ahb_dma_ll_rx_get_interrupt_status(AHB_DMA_LL_GET_HW(0), DMA_CH, true);
	for (unsigned int k = 0; k < ARRAY_SIZE(stats->dw0); k++) {
		stats->dw0[k] = ((volatile uint32_t *)&desc[k])[0];
	}
}

/* Fill the rest of the report after the receiver has stopped, when the counters no longer move. */
static void stats_finish(struct diag_run *run)
{
	struct esp_sdr_diag_stats *stats = &run->stats;

	stats->bytes = prod_get();
	if (stats->consumed != 0U) {
		stats->sink_cycles_x100 = (uint32_t)(run->sink_cycles * 100U / stats->consumed);
	}
	if (st.prod_last > st.prod_first) {
		/* Bytes between the first and the last interrupt against the system timer. */
		uint64_t ticks = st.tick_last - st.tick_first;
		double expected_bytes =
			(double)ticks / sys_clock_hw_cycles_per_sec() * stats->byte_rate;
		double got_bytes = (double)(st.prod_last - st.prod_first);

		if (expected_bytes > 4.0e6) {
			stats->ppm_x100 = (int32_t)((got_bytes / expected_bytes - 1.0) * 1.0e8);
		}
	}
}

/* The producer is about to overwrite the oldest block: jump to the newest. */
static ALWAYS_INLINE void ring_skip_to_newest(struct diag_run *run, uint64_t produced_bytes)
{
	uint64_t target_bytes = (produced_bytes / ESP_SDR_DIAG_BLOCK - 1U) * ESP_SDR_DIAG_BLOCK;
	uint32_t gone_blocks = (uint32_t)((target_bytes - run->consumed_bytes) / ESP_SDR_DIAG_BLOCK);

	run->stats.skips++;
	run->stats.skipped_blocks += gone_blocks;
	run->consumed_bytes = target_bytes;
	if (run->cfg->decim == 0U) {
		return;
	}
	/* The filter restarts; the output index jumps over what was lost. */
	diag_cic_init(&run->cic, run->cfg->decim);
	run->out_index +=
		(uint64_t)gone_blocks * (ESP_SDR_DIAG_BLOCK / DIAG_BOX) / run->cfg->decim + 3U;
}

/* In chunks, so that the sink can serve a slow consumer such as a USB FIFO often. */
static ALWAYS_INLINE void block_decimate(struct diag_run *run)
{
	const struct esp_sdr_diag_cfg *cfg = run->cfg;

	for (size_t offset = 0; offset < ESP_SDR_DIAG_BLOCK; offset += IQ_CHUNK) {
		const uint8_t *chunk = ring + (run->consumed_bytes % ESP_SDR_DIAG_RING) + offset;
		size_t pairs = cic_run(&run->cic, (const uint32_t *)chunk, IQ_CHUNK,
				       run->iq_samples);

		for (size_t k = 0; k < 2U * pairs; k++) {
			run->iq_samples[k] = diag_norm(run->iq_samples[k], run->inverse);
		}
		if (cfg->iq_sink != NULL) {
			cfg->iq_sink(cfg->iq_user, run->iq_samples, pairs, run->out_index);
		}
		run->out_index += pairs;
	}
}

static ALWAYS_INLINE void block_consume(struct diag_run *run)
{
	const struct esp_sdr_diag_cfg *cfg = run->cfg;
	uint32_t start_cycles = esp_sdr_paced_cycles();

	if (cfg->decim != 0U) {
		block_decimate(run);
	}
	if (cfg->sink != NULL) {
		cfg->sink(cfg->user, ring + (run->consumed_bytes % ESP_SDR_DIAG_RING),
			  ESP_SDR_DIAG_BLOCK, run->consumed_bytes);
	}
	run->sink_cycles += (uint32_t)(esp_sdr_paced_cycles() - start_cycles);
	run->consumed_bytes += ESP_SDR_DIAG_BLOCK;
	run->stats.consumed += ESP_SDR_DIAG_BLOCK;
}

/* Serve every whole block the producer has finished. */
static ALWAYS_INLINE void ring_drain(struct diag_run *run)
{
	uint64_t produced_bytes = prod_get();

	while (run->consumed_bytes + ESP_SDR_DIAG_BLOCK <= produced_bytes) {
		if (produced_bytes - run->consumed_bytes > ESP_SDR_DIAG_RING - ESP_SDR_DIAG_BLOCK) {
			ring_skip_to_newest(run, produced_bytes);
		}
		block_consume(run);
		produced_bytes = prod_get();
	}
}

/* Wait for the interrupt's wake-up. Returns 1 to wait again, 0 for data, else a negative errno. */
static ALWAYS_INLINE int ring_wait_data(int64_t start_ms)
{
	if (k_sem_take(&st.sem, K_MSEC(100)) == 0 || prod_get() != 0U) {
		return 0;
	}
	if (k_uptime_get() - start_ms > 500) {
		LOG_ERR("diag: the ring got no data");
		return -ETIMEDOUT;
	}
	return 1;
}

static ALWAYS_INLINE int ring_serve(struct diag_run *run)
{
	int64_t start_ms = k_uptime_get();

	if (run->cfg->seconds != 0U) {
		run->end_ms = start_ms + (int64_t)run->cfg->seconds * MSEC_PER_SEC;
	}
	while (atomic_get(&st.stop) == 0) {
		int waited = ring_wait_data(start_ms);

		if (waited < 0) {
			return waited;
		}
		if (waited > 0) {
			continue;
		}
		if (st.overrun) {
			run->stats.overrun = true;
			return -EOVERFLOW;
		}
		ring_drain(run);
		if (run->end_ms != 0 && k_uptime_get() >= run->end_ms) {
			break;
		}
	}
	return 0;
}

static void run_init(struct diag_run *run, uint8_t lsb, uint32_t clk_div)
{
	const struct esp_sdr_diag_cfg *cfg = run->cfg;

	run->stats.lsb = lsb;
	run->stats.byte_rate = PLL_HZ / clk_div;
	if (cfg->decim != 0U) {
		run->stats.iq_rate = run->stats.byte_rate / DIAG_BOX / cfg->decim;
		run->inverse = diag_cic_inv(cfg->decim, lsb);
		diag_cic_init(&run->cic, cfg->decim);
	}
}

/* Receive with the bank, the lock and the run flag held; the pads and the dump are undone here. */
static int run_receive(struct diag_run *run, const int8_t *pins, uint32_t clk_div, uint32_t usage)
{
	const struct esp_sdr_diag_cfg *cfg = run->cfg;
	intr_handle_t intr_handle = NULL;
	uint8_t lsb = cfg->lsb;
	uint32_t saved_usage;
	int ret = 0;

	if (lsb == ESP_SDR_DIAG_LSB_AUTO) {
		ret = esp_sdr_diag_level(&lsb);
		if (ret != 0) {
			return ret;
		}
	}
	run_init(run, lsb, clk_div);
	state_reset();
	ring_init();
	saved_usage = dump_start_endless(usage);
	pads_route(pins, lsb);
	ret = esp_intr_alloc(ETS_DMA_IN_CH0_INTR_SOURCE + DMA_CH, ESP_PRIO_TO_FLAGS(1), diag_isr,
			     NULL, &intr_handle);
	if (ret == 0) {
		receiver_start(clk_div, cfg->falling_edge);
		ret = ring_serve(run);
		stats_snapshot_dma(run);
		receiver_stop(intr_handle);
		stats_finish(run);
	}
	pads_release(pins);
	esp_sdr_dump_disarm(saved_usage);
	return ret;
}

int esp_sdr_diag_run(const struct esp_sdr_diag_cfg *cfg, struct esp_sdr_diag_stats *stats)
{
	struct diag_run run = {.cfg = cfg, .iq_samples = (int32_t *)(spare + SPARE_IQ)};
	const int8_t *pins;
	uint32_t usage, clk_div;
	int ret;

	if (cfg == NULL) {
		return -EINVAL;
	}
	clk_div = cfg->clk_div == 0U ? 6U : cfg->clk_div;
	pins = cfg->pins != NULL ? cfg->pins : default_pins;
	ESP_SDR_RETURN_IF_ERROR(cfg_validate(cfg, pins, clk_div));
	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
	if (esp_sdr_bank_usage(&usage) != 0) {
		return -ENOMEM;
	}
	ESP_SDR_MUTEX_GUARD(&esp_sdr_lock);
	if (st.running) {
		return -EBUSY;
	}
	st.running = true;
	esp_sdr_rx_prepare();
	ret = run_receive(&run, pins, clk_div, usage);
	st.running = false;
	if (stats != NULL) {
		*stats = run.stats;
	}
	return ret;
}

void esp_sdr_diag_stop(void)
{
	atomic_set(&st.stop, 1);
	k_sem_give(&st.sem);
}

bool esp_sdr_diag_active(void)
{
	return st.running;
}
