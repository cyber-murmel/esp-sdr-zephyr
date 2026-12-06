/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The transmit modes on the DAC: BTLE_SLAVE (an ADV_IND every 100 ms), TX_TEST (a looped pattern or
 * carrier) and TX_GENERIC (one CC2400 style packet). The waveform comes from gfsk_mod, a pure function
 * of the sample index that the DAC stream's filler calls for its blocks; the tables and the bits stay in
 * internal RAM (the sample ring's, the receive stream being stopped) until the playback returns.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_tx.h>
#include <esp_sdr/esp_sdr_xtensa.h>

#include "gfsk_mod.h"
#include "ubt_mode.h"
#include "ubt_radio.h"
#include "ubt_tx.h"

LOG_MODULE_DECLARE(ubt_mode);

/* Advertising interval of BTLE_SLAVE (upstream msleep(100)). */
#define ADV_INTERVAL_MS 100

/* Digital amplitude: the analog chain compresses, the power is set with the TX gain step. */
#define TX_AMP GFSK_MOD_AMP

struct tx_ctx {
	struct gfsk_rows rows;
	struct gfsk_lut lut;
	struct gfsk_tab tab;
	struct ubt_tx_pkt pkt;
	struct gfsk_mod mod;
};

/* PALEVEL 0 to 7 (CC2400 FREND bits) onto the TX gain steps 0 to 17. */
static int tx_gain_for(const struct ubt_dev *dev)
{
	int gain = (int)dev->pa_level * 17 / 7;
	int max = esp_sdr_tx_gain_max();

	return gain > max ? max : gain;
}

static struct tx_ctx *tx_begin(struct ubt_dev *dev)
{
	struct tx_ctx *tx_state;
	size_t bytes;

	ubt_radio_rx_stop();
	ubt_radio_take();
	tx_state = ubt_radio_scratch(&bytes);
	if (bytes < sizeof(*tx_state)) {
		LOG_ERR("tx state does not fit (%u > %u)", (unsigned int)sizeof(*tx_state), (unsigned int)bytes);
		ubt_radio_give();
		return NULL;
	}
	memset(tx_state, 0, sizeof(*tx_state));
	gfsk_lut_init(&tx_state->lut, TX_AMP, false);
	if (esp_sdr_tx_set_gain(tx_gain_for(dev)) != 0) {
		LOG_WRN("tx gain %d refused", tx_gain_for(dev));
	}
	return tx_state;
}

static void tx_end(void)
{
	ubt_radio_give();
}

/* Tables and modulator for the packet in c->pkt; the LO goes below the channel by the IF. Samples, or 0. */
static uint32_t tx_prepare(struct tx_ctx *tx_state)
{
	struct gfsk_burst burst;
	uint32_t total;
	int ret;

	ubt_tx_burst(&tx_state->pkt, &burst);
	gfsk_tab_init(&tx_state->tab, tx_state->pkt.dev_hz, GFSK_MOD_IF_HZ);
	total = gfsk_mod_start(&tx_state->mod, &tx_state->tab, &tx_state->lut, &burst);
	if (total == 0U) {
		return 0;
	}
	if (IS_ENABLED(CONFIG_APP_UBERTOOTH_GFSK_REPLAY) && gfsk_rows_init(&tx_state->rows, &tx_state->tab, &tx_state->lut)) {
		gfsk_mod_use_rows(&tx_state->mod, &tx_state->rows);
	}
	ret = esp_sdr_set_freq((uint32_t)tx_state->pkt.channel_mhz - GFSK_MOD_LO_OFFSET_MHZ);
	if (ret != 0) {
		LOG_WRN("tune to %u MHz failed (%d)", tx_state->pkt.channel_mhz, ret);
		return 0;
	}
	return total;
}

static void idle_wait(struct ubt_dev *dev, uint8_t mode, int wait_ms)
{
	while (wait_ms > 0 && dev->requested_mode == mode) {
		k_sleep(K_MSEC(MIN(wait_ms, 10)));
		wait_ms -= 10;
	}
}

void ubt_btle_slave_run(struct ubt_dev *dev)
{
	struct tx_ctx *tx_state = tx_begin(dev);
	uint32_t total;
	int ret;

	if (tx_state == NULL) {
		dev->requested_mode = MODE_IDLE;
		return;
	}
	ret = ubt_tx_build_adv(&tx_state->pkt, dev->slave_mac, dev->adv_data, dev->adv_len, dev->channel,
			       UBT_TX_ADV_CRC_INIT_REV);
	if (ret < 0) {
		LOG_ERR("advertising packet: %d", ret);
		dev->requested_mode = MODE_IDLE;
		tx_end();
		return;
	}
	total = tx_prepare(tx_state);
	if (total == 0U) {
		dev->requested_mode = MODE_IDLE;
		tx_end();
		return;
	}
	dev->plat->led(2, true);
	/* Spam advertising packets, as upstream does. */
	while (dev->requested_mode == MODE_BT_SLAVE_LE) {
		ret = esp_sdr_tx_dac_play_gen(gfsk_mod_gen_cb, &tx_state->mod, total);
		if (ret != 0) {
			LOG_WRN("advertising playback: %d", ret);
		}
		idle_wait(dev, MODE_BT_SLAVE_LE, ADV_INTERVAL_MS);
	}
	dev->plat->led(2, false);
	tx_end();
}

void ubt_tx_test_run(struct ubt_dev *dev)
{
	struct tx_ctx *tx_state = tx_begin(dev);
	uint32_t total;
	uint32_t *buf;
	size_t words;

	if (tx_state == NULL) {
		dev->requested_mode = MODE_IDLE;
		return;
	}
	if (ubt_tx_build_test(&tx_state->pkt, dev->modulation, dev->channel, UBT_TX_TEST_PRBS, 0x1ff) < 0) {
		dev->requested_mode = MODE_IDLE;
		tx_end();
		return;
	}
	total = tx_prepare(tx_state);
	if (total == 0U || esp_sdr_tx_loop_begin(ESP_SDR_RATE_40MSPS) != 0) {
		LOG_WRN("tx test did not start");
		dev->requested_mode = MODE_IDLE;
		tx_end();
		return;
	}
	buf = esp_sdr_tx_loop_buf(0, &words);
	if (buf == NULL || words < total) {
		esp_sdr_tx_loop_end();
		dev->requested_mode = MODE_IDLE;
		tx_end();
		return;
	}
	gfsk_mod_gen(&tx_state->mod, buf, 0, total);
	if (esp_sdr_tx_loop_start(0, total) == 0) {
		dev->plat->led(2, true);
		idle_wait(dev, MODE_TX_TEST, INT32_MAX / 2);
	}
	esp_sdr_tx_loop_halt();
	esp_sdr_tx_loop_end();
	dev->plat->led(2, false);
	tx_end();
}

void ubt_tx_generic_run(struct ubt_dev *dev)
{
	struct tx_ctx *tx_state = tx_begin(dev);
	struct ubt_tx_generic generic;
	uint32_t total;

	if (tx_state == NULL) {
		dev->requested_mode = MODE_IDLE;
		return;
	}
	generic.synch = dev->tx_pkt.synch;
	generic.syncl = dev->tx_pkt.syncl;
	generic.channel = dev->tx_pkt.channel;
	generic.length = dev->tx_pkt.length;
	generic.pa_level = dev->tx_pkt.pa_level;
	memcpy(generic.data, dev->tx_pkt.data, sizeof(generic.data));
	if (ubt_tx_build_generic(&tx_state->pkt, &generic) >= 0) {
		total = tx_prepare(tx_state);
		if (total != 0U) {
			dev->plat->led(2, true);
			(void)esp_sdr_tx_dac_play_gen(gfsk_mod_gen_cb, &tx_state->mod, total);
			dev->plat->led(2, false);
		}
	}
	/* One packet, then back (upstream restores the previous mode). */
	dev->requested_mode = MODE_IDLE;
	tx_end();
}

/* Symbols and samples of the bench's block, from sample 400 (past the ramp and lead symbols). */
#define BENCH_SYMS    40U
#define BENCH_SAMPLES (BENCH_SYMS * GFSK_MOD_SPS)
#define BENCH_AT      400U
#define BENCH_ROUNDS  32U

/* The context and the bench's block in the sample ring's 16 KB of scratch (ubt_radio.c). */
_Static_assert(sizeof(struct tx_ctx) + BENCH_SAMPLES * 4U <= 16384U, "bench block fits the scratch");

/* Best of BENCH_ROUNDS cycles of one block, in tenths of a cycle per sample. */
static uint32_t bench_block(const struct gfsk_mod *mod, uint32_t *dst, bool vec)
{
	uint32_t best = UINT32_MAX;

	for (uint32_t round = 0; round < BENCH_ROUNDS; round++) {
		unsigned int key = 0;
		uint32_t start_cycles, end_cycles;

		/* As the DAC filler: interrupts off, the vector unit on (it takes the vector copy). */
		if (vec) {
			key = arch_irq_lock();
			esp_sdr_pie_enable();
		}
		start_cycles = esp_sdr_ccount();
		gfsk_mod_gen(mod, dst, BENCH_AT, BENCH_SAMPLES);
		end_cycles = esp_sdr_ccount();
		if (vec) {
			arch_irq_unlock(key);
		}
		best = MIN(best, end_cycles - start_cycles);
	}
	return best * 10U / BENCH_SAMPLES;
}

int ubt_tx_bench(uint32_t tenths[3])
{
	static const uint8_t mac[6] = {0x22, 0x44, 0x66, 0x88, 0xaa, 0xcc};
	static const uint8_t adv[3] = {0x02, 0x01, 0x05};
	struct tx_ctx *tx_state;
	size_t bytes;
	uint32_t *dst;
	uint32_t total;

	ubt_radio_rx_stop();
	ubt_radio_take();
	tx_state = ubt_radio_scratch(&bytes);
	if (bytes < sizeof(*tx_state) + BENCH_SAMPLES * sizeof(*dst)) {
		ubt_radio_give();
		return -ENOMEM;
	}
	dst = (uint32_t *)((uint8_t *)tx_state + sizeof(*tx_state));
	memset(tx_state, 0, sizeof(*tx_state));
	gfsk_lut_init(&tx_state->lut, TX_AMP, false);
	if (ubt_tx_build_adv(&tx_state->pkt, mac, adv, sizeof(adv), 2402, UBT_TX_ADV_CRC_INIT_REV) < 0) {
		ubt_radio_give();
		return -EINVAL;
	}
	{
		struct gfsk_burst burst;

		ubt_tx_burst(&tx_state->pkt, &burst);
		gfsk_tab_init(&tx_state->tab, tx_state->pkt.dev_hz, GFSK_MOD_IF_HZ);
		total = gfsk_mod_start(&tx_state->mod, &tx_state->tab, &tx_state->lut, &burst);
	}
	if (total < BENCH_AT + BENCH_SAMPLES || !gfsk_rows_init(&tx_state->rows, &tx_state->tab, &tx_state->lut)) {
		ubt_radio_give();
		return -EINVAL;
	}
	tenths[0] = bench_block(&tx_state->mod, dst, false);
	gfsk_mod_use_rows(&tx_state->mod, &tx_state->rows);
	tenths[1] = bench_block(&tx_state->mod, dst, false);
	tenths[2] = bench_block(&tx_state->mod, dst, true);
	ubt_radio_give();
	return 0;
}
