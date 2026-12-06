/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The ESP32-S31 receiver, ported from esp-sdr at 9b61e7465: main/targets/esp32s31/burst/receiver.c,
 * streaming/receiver.c and tuning.h, main/common/rx_recalibration.c, rx_pll_cal.h and
 * burst_gain_table.c. The PHY offsets and calling conventions belong to esp-phy-lib b88e4b76e090
 * (zephyr/module.yml), the one upstream qualified them on.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <esp_attr.h>
#include <esp_cpu.h>
#include <esp_private/esp_clk.h>
#include <modem/modem_widgets_reg.h>

#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_tx.h>

#if defined(CONFIG_SMP)
#include <esp_mp_stall.h>
#endif

#include "esp_sdr_priv.h"

/* phy_param: the PHY's calibration state word. */
#define PHY_PARAM_STATE    164U
#define PHY_STATE_TABLE    0x200U
#define PHY_STATE_DC_TABLE 0x280U

/* The gain memory: 80 low-table words, 80 high-table words. */
#define GAIN_WORDS 160U
#define GAIN_LOW   80U

/*
 * The dump's fixed gate and clocks. Values from upstream, meaning unknown beyond its names: the
 * MAC's dump source off, and the block's clock gates forced open.
 */
#define DUMP_SRC_GATE_REG   0x201008ccU
#define DUMP_SRC_GATE_M     0x00780000U
#define DUMP_SRC_SEL_REG    0x201070b8U
#define DUMP_SRC_SEL_M      0x7U
#define DUMP_CLK_EN_REG     0x20100800U
#define DUMP_CLK_EN_BIT     BIT(2)
#define DUMP_CLK_FORCE0_REG 0x20109c04U
#define DUMP_CLK_FORCE1_REG 0x20109c08U
#define DUMP_CLK_DIV_REG    0x20109c0cU
#define DUMP_CLK_DIV_M      0xff00f000U
#define DUMP_CLK_DIV_VAL    0x44004000U
#define DUMP_CLK_UPD_REG    0x20109c10U
#define DUMP_CLK_FORCE2_REG 0x20109c14U
#define DUMP_CLK_FORCE2_M   0xe400U

/*
 * Without this bit the receiver gives only the ADC's own noise, whatever the gain. librftest's
 * mac_init() sets it, among much the receive path does not need; the Wi-Fi driver's start must
 * too, as upstream's firmware never writes it.
 */
#define MAC_RX_REG 0x20104ddcU
#define MAC_RX_EN  BIT(4)

/*
 * The aperture: the engine runs in its circular mode even for a burst, its finite mode writes at
 * TCM offset 0, over the image. A burst stops before the first wrap. The first samples are the
 * engine settling; the guard words above the aperture stay sentinels as long as it wrapped there.
 */
#define DUMP_CAPACITY    26624U
#define DUMP_GUARD_WORDS 4U
BUILD_ASSERT(DUMP_FIRST_WORD + ESP_SDR_SAMPLES_MAX < DUMP_CAPACITY, "burst past the aperture");
BUILD_ASSERT((DUMP_CAPACITY + DUMP_GUARD_WORDS) * 4U <= 0x1A010U, "aperture past the bank");

/* A burst takes at most (16380 + 256) / 4 MS/s, 4.2 ms: this is 9.4 ms at 320 MHz. */
#define DUMP_CYCLES_MAX 3000000U

static unsigned int calibrated_mhz;
/* The PLL frequency a table rebuild measures DC at; the PHY's own channels otherwise. */
static unsigned int measurement_mhz;

/* The gain index the AGC falls back to on a quiet band. */
#define AGC_IDLE_INDEX 60U
static uint32_t gain_init, gain_threshold;
static bool gain_saved;
static bool gain_agc = true;
static unsigned int gain_code;

/* Read only where gain_valid says it was written: an app may put it in a region that is not zeroed at boot
 * (apps/vrt_49_2/place.h puts it in group 3, group 0 is full there). */
static uint32_t gain_words[GAIN_WORDS][3] ESP_SDR_DATA_F(STATE, gain_words, NOINIT);
static bool gain_valid[GAIN_WORDS];
static int gain_mirrored = -1;
/* The low-table index a DC correction overwrote. */
static int gain_corrected = -1;

static uint32_t dump_reset_ctrl;
static bool dump_ready;

/* The RF PLL's capacitor (block 0x62), for the low range the vendor calibration does not finish. */
#define RFPLL_BLOCK  0x62U
#define RFPLL_HOST   1U
#define RFPLL_CAP    1U
#define RFPLL_CAP_HI 2U
#define RFPLL_CAP_HI_BIT 0x40U
#define RFPLL_MANUAL 11U
#define RFPLL_MANUAL_BIT 0x40U
#define RFPLL_STATUS 12U
#define RFPLL_CAP_CODES 512U
/* Comparator: 0 in the lock window, 1 more capacitance, 2 less. */
#define PLL_IN_WINDOW 0U
#define PLL_MORE      1U
#define PLL_BROKEN    3U
#define PLL_RECOVER_BELOW_MHZ 2400U
#define PLL_SETTLE_US 50U

static unsigned int pll_read(unsigned int reg)
{
	unsigned int value;

	regi2c_enter_critical();
	value = rom_chip_i2c_readReg(RFPLL_BLOCK, RFPLL_HOST, reg);
	regi2c_exit_critical();
	return value;
}

static void pll_write(unsigned int reg, unsigned int value)
{
	regi2c_enter_critical();
	rom_chip_i2c_writeReg(RFPLL_BLOCK, RFPLL_HOST, reg, value);
	regi2c_exit_critical();
}

static unsigned int pll_status(void)
{
	return (pll_read(RFPLL_STATUS) >> 2) & 3U;
}

static unsigned int pll_probe(unsigned int cap, unsigned int reg2)
{
	pll_write(RFPLL_CAP, cap & 255U);
	pll_write(RFPLL_CAP_HI, (reg2 & ~RFPLL_CAP_HI_BIT) | ((cap >> 2) & RFPLL_CAP_HI_BIT));
	k_busy_wait(PLL_SETTLE_US);
	return pll_status();
}

/*
 * Below the Wi-Fi band the vendor calibration can stop short of the required code: find both
 * edges of the lock window with the PLL's own comparator and take the middle, for drift margin.
 * The frequency stays as programmed.
 */
static bool pll_recover(unsigned int mhz)
{
	unsigned int reg1, reg2, reg11, low, high, first;

	if (mhz >= PLL_RECOVER_BELOW_MHZ || pll_status() == PLL_IN_WINDOW) {
		return true;
	}
	reg1 = pll_read(RFPLL_CAP);
	reg2 = pll_read(RFPLL_CAP_HI);
	reg11 = pll_read(RFPLL_MANUAL);
	pll_write(RFPLL_MANUAL, reg11 | RFPLL_MANUAL_BIT);

	low = 0U;
	high = RFPLL_CAP_CODES;
	while (low < high) {
		unsigned int mid = low + (high - low) / 2U;
		unsigned int status = pll_probe(mid, reg2);

		if (status == PLL_BROKEN) {
			goto restore;
		}
		if (status == PLL_MORE) {
			low = mid + 1U;
		} else {
			high = mid;
		}
	}
	if (low == RFPLL_CAP_CODES || pll_probe(low, reg2) != PLL_IN_WINDOW) {
		goto restore;
	}
	first = low;
	high = RFPLL_CAP_CODES;
	while (low < high) {
		unsigned int mid = low + (high - low) / 2U;
		unsigned int status = pll_probe(mid, reg2);

		if (status == PLL_MORE || status == PLL_BROKEN) {
			goto restore;
		}
		if (status == PLL_IN_WINDOW) {
			low = mid + 1U;
		} else {
			high = mid;
		}
	}
	if (pll_probe(first + (low - first - 1U) / 2U, reg2) != PLL_IN_WINDOW) {
		goto restore;
	}
	for (unsigned int i = 0; i < 3U; i++) {
		k_busy_wait(PLL_SETTLE_US);
		if (pll_status() != PLL_IN_WINDOW) {
			goto restore;
		}
	}
	return true;

restore:
	pll_write(RFPLL_CAP, reg1);
	pll_write(RFPLL_CAP_HI, reg2);
	pll_write(RFPLL_MANUAL, reg11);
	return false;
}

/* The PHY's channel setup programs this; a table rebuild tunes to fixed channels through it. */
extern void __real_phy_set_channel_rfpll_freq(unsigned int mhz, unsigned int crystal,
					      unsigned int mode);
void __wrap_phy_set_channel_rfpll_freq(unsigned int mhz, unsigned int crystal, unsigned int mode)
{
	__real_phy_set_channel_rfpll_freq(measurement_mhz != 0U ? measurement_mhz : mhz, crystal,
					  mode);
	if (measurement_mhz != 0U) {
		(void)pll_recover(measurement_mhz);
	}
}

/*
 * Fresh receive DC at this LO and the gain tables rebuilt from it, keeping the startup IQ
 * correction: its loopback calibration emits a tone through the antenna.
 */
static void rx_recalibrate(unsigned int mhz)
{
	volatile uint32_t *state = (volatile uint32_t *)(phy_param + PHY_PARAM_STATE);

	measurement_mhz = mhz;
	REG_CLR_BIT(AGC_FORCE_REG, AGC_FORCE_EN);
	*state &= ~PHY_STATE_DC_TABLE;
	phy_set_rx_gain_table(mhz, 0);
	measurement_mhz = 0U;
}

/*
 * The AGC reads its gain words from the high table. A forced index only reads as itself when the
 * low-table word is mirrored there, so keep what the calibration wrote, to put it back.
 */
extern void __real_phy_write_gain_mem(uint32_t a, uint32_t b, uint32_t c, uint32_t index);
void __wrap_phy_write_gain_mem(uint32_t a, uint32_t b, uint32_t c, uint32_t index)
{
	if (index < GAIN_WORDS) {
		gain_words[index][0] = a;
		gain_words[index][1] = b;
		gain_words[index][2] = c;
		gain_valid[index] = true;
	}
	__real_phy_write_gain_mem(a, b, c, index);
}

static void gain_mirror(int index)
{
	if (gain_corrected >= 0) {
		unsigned int low = (unsigned int)gain_corrected;

		__real_phy_write_gain_mem(gain_words[low][0], gain_words[low][1],
					  gain_words[low][2], low);
		gain_corrected = -1;
	}
	if (gain_mirrored >= 0) {
		unsigned int high = (unsigned int)gain_mirrored + GAIN_LOW;

		if (gain_valid[high]) {
			__real_phy_write_gain_mem(gain_words[high][0], gain_words[high][1],
						  gain_words[high][2], high);
		}
		gain_mirrored = -1;
	}
	if (index >= 0 && index < (int)GAIN_LOW && gain_valid[index]) {
		__real_phy_write_gain_mem(gain_words[index][0], gain_words[index][1],
					  gain_words[index][2], (uint32_t)index + GAIN_LOW);
		gain_mirrored = index;
	}
}

static void front_end_rx(void)
{
	phy_pbus_workmode();
	phy_pbus_xpd_tx_off();
	phy_pbus_xpd_rx_on(1);
	phy_set_rxclk_en(1);
}

/* Work mode releases a forced gain: force it again. */
void esp_sdr_s31_rx_on(void)
{
	front_end_rx();
	phy_rfrx_sat_rst(gain_agc ? 1U : 0U);
	phy_force_rx_gain(gain_agc ? 0U : 1U, gain_agc ? 0U : gain_code);
}

/* Transmitting: a capture or a stop takes the radio back to receive. */
static bool tx_tone_on;
/* The paced stream's chain (esp_sdr_tx_chain_on()): the tone and the stream exclude each other. */
static bool tx_chain_on;
/* The DAC reader owns group 2 (esp_sdr_s31_dac_start()). */
static bool dac_on;
/* The dump ring runs (esp_sdr_s31_ring_start()): the writer between groups 2 and 3. */
static bool ring_on;

/* What the S31 tunes, and so transmits at. */
#define TX_MIN_MHZ 2200U
#define TX_MAX_MHZ 2900U

int esp_sdr_tx_tone_start(int offset_khz, unsigned int att)
{
	if (att > ESP_SDR_TX_TONE_ATT_MAX) {
		return -EINVAL;
	}
	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	if (tx_chain_on) {
		k_mutex_unlock(&esp_sdr_lock);
		return -EBUSY;
	}
	phy_txcal_debuge_mode_();
	phy_start_tx_tone_step_new(1, offset_khz, (int)att, 0, 0, 0);
	tx_tone_on = true;
	k_mutex_unlock(&esp_sdr_lock);
	return 0;
}

void esp_sdr_tx_tone_stop(void)
{
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	if (tx_tone_on) {
		phy_start_tx_tone_step_new(0, 0, 0, 0, 0, 0);
		phy_txcal_work_mode();
		tx_tone_on = false;
	}
	k_mutex_unlock(&esp_sdr_lock);
}

/*
 * The paced stream's chain (esp_sdr_paced.c), lock held: the tone path turns the transmit chain
 * on at the LO as tuned, then phy_stop_tx_tone_new() stops the tone and hands the DAC to the TX DC
 * value. No retune: the tone path keeps the LO. The power step does nothing here; the level
 * follows the samples alone (doc/radio/gain.md).
 */
int esp_sdr_tx_chain_on(unsigned int power)
{
	ARG_UNUSED(power);
	if (tx_tone_on || tx_chain_on) {
		return -EBUSY;
	}
	if (esp_sdr_freq_mhz < TX_MIN_MHZ || esp_sdr_freq_mhz > TX_MAX_MHZ) {
		return -ERANGE;
	}
	phy_txcal_debuge_mode_();
	phy_start_tx_tone_step_new(1, 0, ESP_SDR_TX_TONE_ATT_MAX, 0, 0, 0);
	phy_stop_tx_tone_new();
	tx_chain_on = true;
	return 0;
}

void esp_sdr_tx_chain_off(void)
{
	phy_start_tx_tone_step_new(0, 0, 0, 0, 0, 0);
	phy_txcal_work_mode();
	esp_sdr_s31_rx_on();
	tx_chain_on = false;
}

void esp_sdr_s31_rx_mute(bool mute)
{
	if (mute) {
		REG_CLR_BIT(MAC_RX_REG, MAC_RX_EN);
	} else {
		REG_SET_BIT(MAC_RX_REG, MAC_RX_EN);
	}
}

int esp_sdr_s31_gain_get(void)
{
	return gain_agc ? -1 : (int)gain_code;
}

void esp_sdr_s31_gain(int index)
{
	gain_agc = index < 0;
	gain_code = gain_agc ? 0U : (unsigned int)index;

	phy_pbus_debugmode();
	phy_pbus_xpd_rx_on(0);
	phy_set_rxclk_en(1);
	phy_set_txclk_en(1);
	gain_mirror(index);
	phy_set_txclk_en(0);
	front_end_rx();
	phy_rfrx_sat_rst(gain_agc ? 1U : 0U);
	if (gain_saved) {
		REG_WRITE(AGC_INIT_REG, gain_agc ? gain_init : ((gain_init & ~AGC_INIT_INDEX) |
								FIELD_PREP(AGC_INIT_INDEX, gain_code)));
		REG_WRITE(AGC_THRESH_REG, gain_agc ? gain_threshold :
					  ((gain_threshold & ~AGC_THRESH_INDEX) |
					   FIELD_PREP(AGC_THRESH_INDEX, gain_code)));
	}
	phy_force_rx_gain(gain_agc ? 0U : 1U, gain_code);
}

/* The group's owner must be the engine, and interrupts off, while the clocks and lanes change. */
static ALWAYS_INLINE void dump_regs(void)
{
	REG_CLR_BIT(DUMP_SRC_GATE_REG, DUMP_SRC_GATE_M);
	REG_WRITE(DUMP_SRC_SEL_REG, (REG_READ(DUMP_SRC_SEL_REG) & ~DUMP_SRC_SEL_M) | 1U);
	REG_SET_BIT(DUMP_CLK_EN_REG, DUMP_CLK_EN_BIT);
	REG_WRITE(DUMP_CLK_FORCE0_REG, UINT32_MAX);
	REG_CLR_BIT(DAC_TRIG_REG, DAC_TRIG_RUN);
	REG_SET_BIT(HP_SYSTEM_TCM_RAM_PWR_CTRL0_REG, HP_SYSTEM_REG_HP_SYSTEM_TCM_CLK_FORCE_ON);
	REG_SET_BIT(DUMP_CLK_FORCE1_REG, BIT(31));
	REG_SET_BIT(DUMP_CLK_FORCE2_REG, DUMP_CLK_FORCE2_M);
	REG_WRITE(DUMP_CLK_DIV_REG,
		  (REG_READ(DUMP_CLK_DIV_REG) & ~DUMP_CLK_DIV_M) | DUMP_CLK_DIV_VAL);
	REG_SET_BIT(DUMP_CLK_UPD_REG, BIT(31));
	REG_CLR_BIT(DUMP_CLK_UPD_REG, BIT(31));
	/* Bits this keeps read 0x03c00000 here: cleared, the writer stalls. */
	dump_reset_ctrl = REG_READ(DUMP_CTRL_REG) & DUMP_CTRL_KEEP;
	REG_WRITE(DUMP_MODE_REG, (REG_READ(DUMP_MODE_REG) & ~(DUMP_MODE_SOURCE | DUMP_MODE_RATE)) |
					 FIELD_PREP(DUMP_MODE_SOURCE, DUMP_SOURCE_IQ));
	REG_WRITE(DUMP_CONFIG_REG, (REG_READ(DUMP_CONFIG_REG) & ~DUMP_CONFIG_LANES) | DUMP_CONFIG_IQ);
}

/*
 * While the engine owns the upper group, nothing may touch it, the ROM data in it included: this
 * core runs with interrupts off and, with two, the other waits in its stall interrupt, which spins
 * in IRAM. The pause comes first, interrupts still open: the other core may hold it and have to
 * park this one before it lets go.
 */
static ALWAYS_INLINE unsigned int group_take(void)
{
#if defined(CONFIG_SMP)
	soc_mp_pause_others();
#endif
	return irq_lock();
}

static ALWAYS_INLINE void group_give(unsigned int key)
{
	irq_unlock(key);
#if defined(CONFIG_SMP)
	soc_mp_resume_others();
#endif
}

/*
 * The engine's clocks and lanes, once. Nothing here may touch ROM data, the PHY or the scheduler:
 * their memory is the engine's meanwhile.
 */
#if defined(CONFIG_ESP_SDR_S31_TXMEM)
/* Group 3 is the CPU's (stacks, buffer pools, MAC descriptors): the setup takes group 2. */
#define SETUP_USAGE DUMP_USAGE_DAC
#else
#define SETUP_USAGE DUMP_USAGE_OWN
#endif

ESP_SDR_CODE(NOCACHE, dump_setup)
static __noinline void dump_setup(void)
{
	unsigned int key = group_take();

	REG_WRITE(DUMP_USAGE_REG, SETUP_USAGE);
	__asm__ volatile("fence" ::: "memory");
	dump_regs();
	REG_WRITE(DUMP_CTRL_REG,
		  dump_reset_ctrl | DUMP_CAPACITY | DUMP_CTRL_CIRCULAR | DUMP_CTRL_DONE);
	REG_WRITE(DUMP_CTRL_REG, dump_reset_ctrl | DUMP_CAPACITY | DUMP_CTRL_CIRCULAR);
	REG_WRITE(DUMP_USAGE_REG, 0U);
	__asm__ volatile("fence" ::: "memory");
	group_give(key);
}

#if defined(CONFIG_ESP_SDR_DIAG16)
/* The ring of the circular mode while the bus runs: nothing reads it, the group goes back. */
#define DIAG_RING_WORDS    16383U
#define DIAG_EXCHANGE      0x32f2U
#define DIAG_FIX_SEL_IQ    (MODEM_WIDGETS_DIAG_BUS_FIX_LOW_EN | (22U << 5))
#define DIAG_PROBE_REG     0x20107c04U
#define DIAG_PROBE_CLEAR   (0xffU | BIT(30))
#define DIAG_LATCH_SPINS   64U
/* The control word diag_start() leaves the engine with, for a burst beside the ring to give back (dump_run()). */
static uint32_t diag_ctrl;

#if defined(CONFIG_ESP_SDR_S31_HDX)
/*
 * Half duplex: group 3 holds the stacks and pools, so the engine never gets it. The group it latches the bus
 * word with is chosen at build time: group 2 (DUMP_USAGE_DAC), where the ring is and nothing runs from,
 * or none. Nothing of the image is in either, so no pause of the other CPU and no IRAM for this code: the
 * ring is not running yet, the other CPU goes on.
 */
#if defined(CONFIG_ESP_SDR_S31_HDX_DIAG_OWNER_NONE)
#define DIAG_USAGE 0U
#else
#define DIAG_USAGE DUMP_USAGE_DAC
#endif
BUILD_ASSERT((DIAG_USAGE & ~DUMP_USAGE_DAC) == 0U,
	     "the diag start gives the engine group 2 or none, never group 0, 1 or 3");
#else
#define DIAG_USAGE DUMP_USAGE_OWN
#endif

/* The engine running with its bank handed back: the bus still carries its word. */
#if defined(CONFIG_ESP_SDR_S31_HDX)
ESP_SDR_CODE(COLD, esp_sdr_s31_diag_start) void esp_sdr_s31_diag_start(void)
#else
ESP_SDR_CODE(NOCACHE, esp_sdr_s31_diag_start) void esp_sdr_s31_diag_start(void)
#endif
{
#if defined(CONFIG_ESP_SDR_S31_HDX)
	unsigned int key = irq_lock();
#else
	unsigned int key = group_take();
#endif
	uint32_t ctrl;

	REG_WRITE(DUMP_USAGE_REG, DIAG_USAGE);
	__asm__ volatile("fence" ::: "memory");
	dump_regs();
	ctrl = dump_reset_ctrl | DIAG_RING_WORDS | DUMP_CTRL_CIRCULAR;
	diag_ctrl = ctrl | DUMP_CTRL_RUN;
	REG_WRITE(DUMP_CTRL_REG, ctrl | DUMP_CTRL_DONE);
	REG_WRITE(DUMP_CTRL_REG, ctrl);
	REG_SET_BIT(HP_SYSTEM_CLK_EN_REG, HP_SYSTEM_REG_CLK_EN);
	REG_SET_BIT(HP_SYSTEM_PROBEA_CTRL_REG, HP_SYSTEM_REG_PROBE_GLOBAL_EN);
	REG_SET_BIT(MODEM_WIDGETS_CLK_CONF_REG, MODEM_WIDGETS_CLK_EN);
	REG_WRITE(MODEM_WIDGETS_MODEM_DIAG_EXCHANGE_REG, DIAG_EXCHANGE);
	REG_WRITE(MODEM_WIDGETS_MODEM_DIAG_FIX_SEL_REG, DIAG_FIX_SEL_IQ);
	REG_WRITE(DIAG_PROBE_REG, REG_READ(DIAG_PROBE_REG) & ~DIAG_PROBE_CLEAR);
	REG_WRITE(HP_SYSTEM_MODEM_DIAG_EN_REG, UINT32_MAX);
	REG_WRITE(DUMP_CTRL_REG, ctrl | DUMP_CTRL_RUN);
	for (volatile unsigned int j = 0; j < DIAG_LATCH_SPINS; j++) {
		__asm__ volatile("nop");
	}
	REG_WRITE(DUMP_USAGE_REG, 0U);
	__asm__ volatile("fence" ::: "memory");
#if defined(CONFIG_ESP_SDR_S31_HDX)
	irq_unlock(key);
#else
	group_give(key);
#endif
}

void esp_sdr_s31_diag_stop(void)
{
	REG_WRITE(HP_SYSTEM_MODEM_DIAG_EN_REG, 0U);
	REG_CLR_BIT(DUMP_CTRL_REG, DUMP_CTRL_RUN);
}
#endif /* CONFIG_ESP_SDR_DIAG16 */

void esp_sdr_s31_tune(unsigned int mhz, int khz, unsigned int cbw)
{
	bool channel = (mhz >= 2412U && mhz <= 2472U && (mhz - 2412U) % 5U == 0U) || mhz == 2484U;
	volatile uint32_t *state = (volatile uint32_t *)(phy_param + PHY_PARAM_STATE);

	REG_SET_BIT(MAC_RX_REG, MAC_RX_EN);

	/* Manual overrides off before the PHY sets the channel up. */
	phy_set_txclk_en(1);
	gain_mirror(-1);
	phy_set_txclk_en(0);
	if (gain_saved) {
		REG_WRITE(AGC_INIT_REG, gain_init);
		REG_WRITE(AGC_THRESH_REG, gain_threshold);
	}
	if (calibrated_mhz != mhz) {
		rx_recalibrate(mhz);
		calibrated_mhz = mhz;
	}
	/* Out of band requests stay out of the channel calibration and its index. */
	phy_chip_set_chan(channel ? mhz : CAL_CHANNEL_MHZ, cbw);
	phy_set_freq(mhz, khz);
	(void)pll_recover(mhz);
	phy_loopback_mode_en(0);
	phy_bb_bss_cbw40_dig(0);
	phy_bb_cbw_chan_cfg(0);
	phy_wifi_fbw_sel(0);
	front_end_rx();
	phy_pbus_debugmode();
	if (!dump_ready) {
		dump_setup();
		dump_ready = true;
		front_end_rx();
	}
	*state &= ~PHY_STATE_TABLE;
	phy_set_rx_gain_table(mhz, 0);
	gain_init = REG_READ(AGC_INIT_REG);
	gain_threshold = REG_READ(AGC_THRESH_REG);
	/*
	 * Where the AGC idles with nothing on the air. The PHY's choice, the table's top, is noise at
	 * -22 dBFS with the DC to match; this is about -34, near the other chips' AGC.
	 */
	gain_threshold = (gain_threshold & ~AGC_THRESH_INDEX) |
			 FIELD_PREP(AGC_THRESH_INDEX,
				    MIN(FIELD_GET(AGC_THRESH_INDEX, gain_threshold), AGC_IDLE_INDEX));
	gain_saved = true;
	if (gain_agc) {
		REG_WRITE(AGC_THRESH_REG, gain_threshold);
	}
}

/*
 * The gate is open for the whole burst, some 4 ms at 4 MS/s. In the upper group, the ROM data's,
 * that means interrupts off, the other core parked, code and stack below the group and no calls.
 * Group 2 holds nothing else: the other core runs on, and only this one's interrupts are off, so
 * that it stops the engine before it wraps (at 80 MS/s 125 us after the burst).
 */
#if defined(CONFIG_ESP_SDR_S31_GROUP2)
#define BURST_USAGE DUMP_USAGE_DAC
#define BURST_PARK  false
/* The whole group but its guard words: what the engine may write past a burst while a hook runs. */
#define BURST_CAPACITY (0x20000U / 4U - 8U)
BUILD_ASSERT((BURST_CAPACITY + DUMP_GUARD_WORDS) * 4U <= 0x20000U, "aperture past group 2");
#else
#define BURST_USAGE DUMP_USAGE_OWN
#define BURST_PARK  true
#define BURST_CAPACITY DUMP_CAPACITY
#endif
BUILD_ASSERT(BURST_CAPACITY <= DUMP_CTRL_COUNT, "aperture past the count field");
/* A burst beside the diag16 ring: where the ring runs (group 2 in the half duplex layout) it cannot go. */
#if defined(CONFIG_ESP_SDR_S31_HDX)
#define BURST_USAGE_LIVE DUMP_USAGE_G1
#else
#define BURST_USAGE_LIVE BURST_USAGE
#endif

/*
 * In group 2 the capture hook runs while the engine writes, interrupts on, and the burst is
 * stopped after it: the engine runs on past the burst meanwhile, up to the aperture's end. A hook
 * that takes longer fails the capture, -EOVERFLOW.
 */
#define HOOK_WORDS_MAX (BURST_CAPACITY - 64U)

/*
 * hook_first: the hook is one register write that must start something the burst is to be found in
 * (diag16's PARLIO). It runs here with this core's interrupts off, with the group the engine owns taken,
 * right before the trigger, so that nothing (an interrupt, the other core's pause) can come between it
 * and the burst, and the stream it starts is there when the burst's words come. Without it the hook
 * runs after the trigger with interrupts on, where the group is the CPU's (esp_sdr_s31_capture()), or
 * before the group is taken, where it is the engine's. t_trigger: the cycle counter at the trigger.
 */
ESP_SDR_CODE(PACED_EVENT, dump_run)
static __noinline int dump_run(size_t words, unsigned int rate_field,
					 uint32_t cycles_per_word, void (*hook)(void *user),
					 void *user, uint32_t usage, bool hook_first, bool restore_diag,
					 uint32_t *cycles, uint32_t *end, uint32_t *t_trigger)
{
	uint32_t ctrl = dump_reset_ctrl | BURST_CAPACITY | DUMP_CTRL_CIRCULAR;
	uint32_t write_index = 0U;
	unsigned int key = BURST_PARK ? group_take() : irq_lock();
	uint32_t start;
	int ret = 0;

	/*
	 * The engine may be running already: diag_start() leaves it circular over DIAG_RING_WORDS with no group (so its words
	 * fall nowhere), and a burst after it gives it a group below. It would write words at its index, wherever that is, in the
	 * group for as long as the three register writes after the usage take (some 15 words): in the half duplex layout that is
	 * group 1, the receive mode's data, and the words land on whatever is there (the sentinel of a thread's stack, a
	 * descriptor of the ring). Stopped first, it writes nothing until the trigger.
	 */
	REG_CLR_BIT(DUMP_CTRL_REG, DUMP_CTRL_RUN);
	__asm__ volatile("fence" ::: "memory");
	REG_WRITE(DUMP_USAGE_REG, usage);
	__asm__ volatile("fence" ::: "memory");
	REG_WRITE(DUMP_MODE_REG, (REG_READ(DUMP_MODE_REG) & ~(DUMP_MODE_SOURCE | DUMP_MODE_RATE)) |
					 FIELD_PREP(DUMP_MODE_RATE, rate_field) |
					 FIELD_PREP(DUMP_MODE_SOURCE, DUMP_SOURCE_IQ));
	REG_WRITE(DUMP_CTRL_REG, ctrl | DUMP_CTRL_DONE);
	REG_WRITE(DUMP_CTRL_REG, ctrl);
	if (hook_first && hook != NULL) {
		hook(user);
	}
	start = (uint32_t)esp_cpu_get_cycle_count();
	REG_SET_BIT(DUMP_CTRL_REG, DUMP_CTRL_RUN);
	REG_SET_BIT(DUMP_CTRL_REG, DUMP_CTRL_TRIGGER);
	REG_CLR_BIT(DUMP_CTRL_REG, DUMP_CTRL_TRIGGER);
	*t_trigger = start;
	if (!BURST_PARK && !hook_first && hook != NULL) {
		irq_unlock(key);
		hook(user);
		key = irq_lock();
		if (((uint32_t)esp_cpu_get_cycle_count() - start) / cycles_per_word >
		    HOOK_WORDS_MAX) {
			ret = -EOVERFLOW;
		}
	}
	while (ret == 0 && write_index < words &&
	       (uint32_t)esp_cpu_get_cycle_count() - start < DUMP_CYCLES_MAX) {
		write_index = REG_READ(DUMP_MODE_REG) & DUMP_MODE_INDEX;
	}
	*cycles = (uint32_t)esp_cpu_get_cycle_count() - start;
	*end = write_index;
	REG_CLR_BIT(DUMP_CTRL_REG, DUMP_CTRL_RUN);
	REG_WRITE(DUMP_USAGE_REG, 0U);
#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
	if (restore_diag) {
		/* The ring's engine setting as diag_start() left it, before anything else runs: a burst changes the count. */
		REG_WRITE(DUMP_CTRL_REG, (diag_ctrl & ~DUMP_CTRL_RUN) | DUMP_CTRL_DONE);
		REG_WRITE(DUMP_CTRL_REG, diag_ctrl & ~DUMP_CTRL_RUN);
		REG_WRITE(DUMP_CTRL_REG, diag_ctrl);
	}
#else
	ARG_UNUSED(restore_diag);
#endif
	__asm__ volatile("fence" ::: "memory");
	if (BURST_PARK) {
		group_give(key);
	} else {
		irq_unlock(key);
	}
	if (ret == 0 && (write_index < words || write_index >= BURST_CAPACITY)) {
		ret = -ETIMEDOUT;
	}
	return ret;
}

/*
 * The burst itself, for esp_sdr_s31_capture() and esp_sdr_s31_diag_burst(); the caller has checked the
 * layout.
 */
static __maybe_unused int capture_run(enum esp_sdr_rate rate, size_t count, void (*hook)(void *user), void *user,
		       bool hook_first, uint32_t *elapsed_us, uint32_t *past, uint32_t *t_trigger)
{
	if (esp_sdr_bank2_reserved) {
		return -EBUSY;
	}
	/* Measured by upstream from capture lengths: 80, 40, 20, 10, 8, 4 MS/s. */
	static const uint8_t rate_field[] = {0, 1, 3, 5, 7, 9};
	volatile uint32_t *bank = ESP_SDR_S31_BURST_BANK;
	size_t last = DUMP_FIRST_WORD + count - 1U;
	uint32_t cycles, end;
	int ret;

	if ((unsigned int)rate >= ARRAY_SIZE(rate_field)) {
		return -EINVAL;
	}
	if (dac_on || ring_on) {
		return -EBUSY;
	}
	if (!dump_ready) {
		return -EAGAIN;
	}
	/* The engine fills the aperture in order: first and last sentinels gone, it all arrived. */
	bank[DUMP_FIRST_WORD] = SENTINEL;
	bank[last] = SENTINEL;
	for (unsigned int j = 0; j < DUMP_GUARD_WORDS; j++) {
		bank[BURST_CAPACITY + j] = SENTINEL;
	}
	esp_sdr_s31_rx_on();
	/* In the ROM data's group nothing runs during the burst: the hook comes first. */
	if (BURST_PARK && !hook_first && hook != NULL) {
		hook(user);
	}
	ret = dump_run(DUMP_FIRST_WORD + count, rate_field[rate],
		       (uint32_t)esp_clk_cpu_freq() / esp_sdr_rx_rate_hz(rate), hook, user, BURST_USAGE,
		       hook_first, false, &cycles, &end, t_trigger);
	if (ret != 0) {
		return ret;
	}
	for (unsigned int j = 0; j < DUMP_GUARD_WORDS; j++) {
		if (bank[BURST_CAPACITY + j] != SENTINEL) {
			return -EOVERFLOW;
		}
	}
	if (bank[DUMP_FIRST_WORD] == SENTINEL || bank[last] == SENTINEL) {
		return -ETIMEDOUT;
	}
	*elapsed_us = (uint32_t)((uint64_t)cycles * USEC_PER_SEC / (uint32_t)esp_clk_cpu_freq());
	*past = end - (DUMP_FIRST_WORD + (uint32_t)count);
	return 0;
}

int esp_sdr_s31_capture(enum esp_sdr_rate rate, size_t count, void (*hook)(void *user),
			void *user, uint32_t *elapsed_us, uint32_t *past)
{
#if defined(CONFIG_ESP_SDR_S31_TXMEM)
	/* A burst would land in group 2, the DAC bank. */
	ARG_UNUSED(rate);
	ARG_UNUSED(count);
	ARG_UNUSED(hook);
	ARG_UNUSED(user);
	ARG_UNUSED(elapsed_us);
	ARG_UNUSED(past);
	return -ENOTSUP;
#else
	uint32_t t_trigger;

	return capture_run(rate, count, hook, user, false, elapsed_us, past, &t_trigger);
#endif
}

#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
/*
 * diag16's start-up bursts (esp_sdr_diag16.c): into ESP_SDR_S31_BURST_BANK, which in the half duplex
 * layout is group 2, the ring's. Not the public capture, which stays refused there. The start-up test's
 * hook starts PARLIO with interrupts off, right before the trigger (esp_sdr_priv.h).
 */
int esp_sdr_s31_diag_burst(size_t count, void (*hook)(void *user), void *user, uint32_t *t_trigger)
{
	uint32_t elapsed_us, past, fallback_trigger;

	return capture_run(ESP_SDR_RATE_80MSPS, count, hook, user, true, &elapsed_us, &past,
			   t_trigger != NULL ? t_trigger : &fallback_trigger);
}

/*
 * A burst beside the running ring (esp_sdr_diag16_ring_burst() and the start's check of the run), in three
 * steps so that what is between the caller's wait for the DMA and the trigger is IRAM code and nothing
 * else: live_prep() (the sentinels, flash code), live_burst() (the engine's burst, IRAM, no calls but the
 * other core's pause where the group is the CPU's) and live_check(). The receiver is on already: no
 * esp_sdr_s31_rx_on(), whose PHY calls would put a gain transient into the ring, and no guard words past the
 * aperture (the last 32 bytes of group 2, where a ring runs there, are its data). The burst lands in
 * ESP_SDR_S31_BURST_BANK_LIVE (group 1 in the half duplex layout: the caller has made sure that the first
 * words of it are free and that nothing reads or writes the group meanwhile: the CPU's loads and stores
 * of an owned group fail, and so would a descriptor access of the ring's DMA), and the engine goes back to
 * the setting diag_start() left it in.
 */
int esp_sdr_s31_live_prep(size_t count)
{
	volatile uint32_t *bank = ESP_SDR_S31_BURST_BANK_LIVE;

	if (esp_sdr_bank2_reserved || dac_on || ring_on) {
		return -EBUSY;
	}
	if (!dump_ready) {
		return -EAGAIN;
	}
	bank[DUMP_FIRST_WORD] = SENTINEL;
	bank[DUMP_FIRST_WORD + count - 1U] = SENTINEL;
	return 0;
}

ESP_SDR_CODE(NOCACHE, esp_sdr_s31_live_burst)
int esp_sdr_s31_live_burst(size_t count, uint32_t *t_trigger, uint32_t *t_end)
{
	uint32_t cycles, end;
	int ret = dump_run(DUMP_FIRST_WORD + count, 0U, 1U, NULL, NULL, BURST_USAGE_LIVE, true, true, &cycles,
			   &end, t_trigger);

	/* Ownership ends in dump_run's last words, a few cycles after this count (also when it timed out). */
	*t_end = *t_trigger + cycles;
	return ret;
}

int esp_sdr_s31_live_check(size_t count)
{
	volatile uint32_t *bank = ESP_SDR_S31_BURST_BANK_LIVE;

	return bank[DUMP_FIRST_WORD] == SENTINEL || bank[DUMP_FIRST_WORD + count - 1U] == SENTINEL ? -ETIMEDOUT
												     : 0;
}
#endif

/*
 * The DAC reader plays group 2 while the CPU runs on: the image ends below it
 * (esp_sdr_bank_s31.ld), so nothing but the samples lives there, and group 3, the ROM data's,
 * stays the CPU's. A capture or the ring would hand the groups back with a 0 in the ownership
 * register, hence dac_on.
 */
bool esp_sdr_s31_dac_busy(void)
{
	return dac_on;
}

/*
 * The radio went down (radio_down(): the modem clock is off, and the engine's and the reader's registers with it): their
 * setup is gone, and the next tune does it again (dump_ready). Until then nothing may touch them, esp_sdr_s31_halt() included.
 */
void esp_sdr_s31_radio_down(void)
{
	dump_ready = false;
}

#if defined(CONFIG_ESP_SDR_S31_TXMEM)
/* Whether the first tune has run the engine's one-time setup (apps/vrt_49_2's boot report). */
bool esp_sdr_s31_dump_ready(void)
{
	return dump_ready;
}
#endif

int esp_sdr_s31_dac_start(unsigned int rate_code, uint32_t ctrl, uint32_t *first_cycles)
{
	if (esp_sdr_bank2_reserved) {
		return -EBUSY;
	}
	unsigned int key;

	if (!dump_ready) {
		return -EAGAIN;
	}
	if (dac_on || ring_on) {
		return -EBUSY;
	}
	key = irq_lock();
	/*
	 * The dump engine may be running (diag_start() leaves it circular with no group): stopped before the grant, so that it
	 * writes nothing into the group it is about to be given (see dump_run()).
	 */
	REG_CLR_BIT(DUMP_CTRL_REG, DUMP_CTRL_RUN);
	__asm__ volatile("fence" ::: "memory");
	REG_WRITE(DUMP_MODE_REG, (REG_READ(DUMP_MODE_REG) & ~DUMP_MODE_RATE) |
					 FIELD_PREP(DUMP_MODE_RATE, rate_code));
	REG_WRITE(DUMP_USAGE_REG, DUMP_USAGE_DAC);
	__asm__ volatile("fence" ::: "memory");
	REG_WRITE(DAC_TRIG_REG, 0U);
	*first_cycles = (uint32_t)esp_cpu_get_cycle_count();
	REG_WRITE(DAC_TRIG_REG, ctrl);
	irq_unlock(key);
	dac_on = true;
	return 0;
}

bool esp_sdr_s31_ring_busy(void)
{
	return ring_on;
}

#if defined(CONFIG_ESP_SDR_DUMPRING)
/*
 * The writer in its circular mode over the first words of whichever group the ownership register
 * names, group 2 to begin with, receiving at a DUMP_MODE rate code. Group 2 holds nothing of the
 * image, so no one waits for this; group 3 is the caller's to take (esp_sdr_s31_group_take()).
 */
int esp_sdr_s31_ring_start(unsigned int rate_code, uint32_t words)
{
	if (esp_sdr_bank2_reserved) {
		return -EBUSY;
	}
	unsigned int key;
	uint32_t ctrl;

	if (!dump_ready) {
		return -EAGAIN;
	}
	if (dac_on || ring_on) {
		return -EBUSY;
	}
	esp_sdr_s31_rx_on();
	ctrl = dump_reset_ctrl | FIELD_PREP(DUMP_CTRL_COUNT, words) | DUMP_CTRL_CIRCULAR;
	key = irq_lock();
	REG_WRITE(DUMP_MODE_REG, (REG_READ(DUMP_MODE_REG) & ~(DUMP_MODE_SOURCE | DUMP_MODE_RATE)) |
					 FIELD_PREP(DUMP_MODE_RATE, rate_code) |
					 FIELD_PREP(DUMP_MODE_SOURCE, DUMP_SOURCE_IQ));
	REG_WRITE(DUMP_CTRL_REG, ctrl | DUMP_CTRL_DONE);
	REG_WRITE(DUMP_CTRL_REG, ctrl);
	REG_WRITE(DUMP_USAGE_REG, DUMP_USAGE_DAC);
	__asm__ volatile("fence" ::: "memory");
	REG_WRITE(DUMP_CTRL_REG, ctrl | DUMP_CTRL_RUN);
	irq_unlock(key);
	ring_on = true;
	return 0;
}

void esp_sdr_s31_ring_stop(void)
{
	if (!ring_on) {
		return;
	}
	REG_CLR_BIT(DUMP_CTRL_REG, DUMP_CTRL_RUN);
	REG_WRITE(DUMP_USAGE_REG, 0U);
	__asm__ volatile("fence" ::: "memory");
	ring_on = false;
}
#endif /* CONFIG_ESP_SDR_DUMPRING */

#if defined(CONFIG_ESP_SDR_DUMPRING) || defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
ESP_SDR_CODE(NOCACHE, esp_sdr_s31_group_take) unsigned int esp_sdr_s31_group_take(void)
{
	return group_take();
}

ESP_SDR_CODE(NOCACHE, esp_sdr_s31_group_give) void esp_sdr_s31_group_give(unsigned int key)
{
	group_give(key);
}
#endif

void esp_sdr_s31_dac_stop(void)
{
	if (!dac_on) {
		return;
	}
	REG_WRITE(DAC_TRIG_REG, REG_READ(DAC_TRIG_REG) & ~DAC_TRIG_RUN);
	REG_WRITE(DAC_TRIG_REG, 0U);
	REG_WRITE(DUMP_USAGE_REG, 0U);
	__asm__ volatile("fence" ::: "memory");
	dac_on = false;
}

/*
 * Before a software reset: the engine and the DAC reader stopped and every group the CPU's again. The reset
 * (esp_restart_noos() on this chip) resets the CPUs only, so a run that goes on keeps its group: the DAC reader loops
 * over the group the ownership register gives it (esp_sdr_s31_dac_start()), a burst (dump_run()) writes into
 * group 1 or 2, and then the ROM and MCUboot load into memory the CPU may not write or the engine overwrites (MCUboot's
 * data is at 0x2F03F250 in group 1, its code in groups 2 and 3). For the reboot wrapper of an image that has MCUboot
 * (lib/app_common/src/reboot_s31.c: apps/vrt_49_2, apps/micropython): plain register writes, no locks, no flags (a fatal error may be the caller; an
 * interrupt or the other core may be in the middle of a run). The other core is stalled first, as esp_restart_noos()
 * does a little later (once: see below): a burst or a DAC start on it could set RUN again behind these writes. The ownership register
 * is in the HP system block and always there; the engine's and the reader's registers only after the first tune
 * (their clocks, dump_regs()), which dump_ready tells.
 */
void esp_sdr_s31_halt(void)
{
#if defined(CONFIG_SMP)
	/*
	 * Only the first core in stalls the other: two cores here at once (a reboot on each) would stall each other, before
	 * esp_restart_noos() has armed the RTC watchdog, and the board would hang for good. The second one goes on to the
	 * restart and is stalled and reset by the first.
	 */
	static atomic_t halt_taken;

	if (atomic_cas(&halt_taken, 0, 1)) {
		esp_cpu_stall(esp_cpu_get_core_id() == 0 ? 1 : 0);
	}
#endif
	if (dump_ready) {
		REG_WRITE(DAC_TRIG_REG, REG_READ(DAC_TRIG_REG) & ~DAC_TRIG_RUN);
		REG_WRITE(DAC_TRIG_REG, 0U);
		REG_WRITE(DUMP_CTRL_REG, REG_READ(DUMP_CTRL_REG) & ~DUMP_CTRL_RUN);
	}
	REG_WRITE(DUMP_USAGE_REG, 0U);
	__asm__ volatile("fence" ::: "memory");
}

/*
 * The DC servo (upstream streaming/dc.c, in integers: the library stays off the FPU). Means are in
 * 1/256 of an 8-bit step. The two baseband DC DACs live in the gain word; which way each moves I
 * and Q is measured every time, the mapping is no contract.
 */
#define DC_GOAL          16384 /* A cost of 0.25: half an 8-bit step. */
#define DC_NUDGE         16
#define DC_CODE_MAX      511
#define DC_STEP_MAX      32
#define DC_RANGE         96
#define DC_STEPS         5
#define DC_TRIALS        3
#define DC_SLOPE_MAX     (4 * 256)
#define DC_DET_MIN       131 /* 0.002 in step^2 per code^2. */
#define DC_APPLY_MS      10
/* An unused entry, latched before the real one, so the front end reloads its DC DACs. */
#define GAIN_SHADOW      79U

extern void phy_pbus_force_test(unsigned int group, unsigned int mode, unsigned int value);

static bool dc_codes(unsigned int index, int codes[2])
{
	if (index >= GAIN_SHADOW || !gain_valid[index] || gain_mirrored != (int)index) {
		return false;
	}
	codes[0] = (int)(((gain_words[index][1] & 255U) << 1) | (gain_words[index][0] >> 31));
	codes[1] = (int)((gain_words[index][0] >> 13) & 511U);
	return true;
}

static void dc_apply(unsigned int index, const int codes[2])
{
	unsigned int i = (unsigned int)codes[0];
	unsigned int q = (unsigned int)codes[1];
	/* Baseband DC only: RF DC, the gains and the I/Q calibration stay. */
	uint32_t word0 = (gain_words[index][0] & ~((511U << 13) | BIT(31))) | (q << 13) |
		     ((i & 1U) << 31);
	uint32_t word1 = (gain_words[index][1] & ~255U) | (i >> 1);
	const unsigned int slots[] = {index, index + GAIN_LOW, GAIN_SHADOW,
				      GAIN_SHADOW + GAIN_LOW};
	uint32_t reg;

	for (unsigned int j = 0; j < ARRAY_SIZE(slots); j++) {
		__real_phy_write_gain_mem(word0, word1, gain_words[index][2], slots[j]);
	}
	gain_corrected = (int)index;
	phy_pbus_force_test(2, 2, i);
	phy_pbus_force_test(3, 2, q);
	reg = REG_READ(AGC_FORCE_REG) & ~AGC_FORCE_INDEX;
	REG_WRITE(AGC_FORCE_REG, reg | FIELD_PREP(AGC_FORCE_INDEX, GAIN_SHADOW));
	REG_WRITE(AGC_FORCE_REG, reg | FIELD_PREP(AGC_FORCE_INDEX, index));
	k_msleep(DC_APPLY_MS);
}

static int64_t dc_cost(const int32_t mean[2])
{
	return (int64_t)mean[0] * mean[0] + (int64_t)mean[1] * mean[1];
}

/* The 2x2 response of the measured I and Q to the I and Q DAC codes, and its determinant. */
struct dc_response {
	int32_t i_per_i, i_per_q, q_per_i, q_per_q;
	int64_t det;
};

/*
 * Nudges each DAC by a few codes from base and measures what the DC does. Puts base back and
 * fails when a measurement fails or the response is too weak or too steep to invert.
 */
static int dc_probe_response(esp_sdr_s31_dc_measure_t measure, void *user, unsigned int index,
			     const int base[2], const struct esp_sdr_rx_dc *out,
			     struct dc_response *resp)
{
	int32_t after_nudge_i[2], after_nudge_q[2];
	int nudge_i = base[0] > DC_CODE_MAX - DC_NUDGE ? -DC_NUDGE : DC_NUDGE;
	int nudge_q = base[1] > DC_CODE_MAX - DC_NUDGE ? -DC_NUDGE : DC_NUDGE;

	dc_apply(index, (int[]){base[0] + nudge_i, base[1]});
	if (!measure(after_nudge_i, user)) {
		dc_apply(index, base);
		return -EIO;
	}
	dc_apply(index, (int[]){base[0], base[1] + nudge_q});
	if (!measure(after_nudge_q, user)) {
		dc_apply(index, base);
		return -EIO;
	}
	resp->i_per_i = (after_nudge_i[0] - out->before[0]) / nudge_i;
	resp->i_per_q = (after_nudge_q[0] - out->before[0]) / nudge_q;
	resp->q_per_i = (after_nudge_i[1] - out->before[1]) / nudge_i;
	resp->q_per_q = (after_nudge_q[1] - out->before[1]) / nudge_q;
	resp->det = (int64_t)resp->i_per_i * resp->q_per_q - (int64_t)resp->i_per_q * resp->q_per_i;
	if ((resp->det < 0 ? -resp->det : resp->det) < DC_DET_MIN ||
	    abs(resp->i_per_i) > DC_SLOPE_MAX || abs(resp->i_per_q) > DC_SLOPE_MAX ||
	    abs(resp->q_per_i) > DC_SLOPE_MAX || abs(resp->q_per_q) > DC_SLOPE_MAX) {
		dc_apply(index, base);
		return -ERANGE;
	}
	return 0;
}

/*
 * Newton steps through the response, each tried at full, half and quarter size; out->after holds
 * the best measurement and best the codes that gave it (from base on entry).
 */
static void dc_descend(esp_sdr_s31_dc_measure_t measure, void *user, unsigned int index,
		       const int base[2], const struct dc_response *resp,
		       struct esp_sdr_rx_dc *out, int best[2])
{
	int64_t best_cost = dc_cost(out->after);

	for (unsigned int step = 0; step < DC_STEPS && best_cost >= DC_GOAL; step++) {
		int32_t want[2] = {
			(int32_t)((-(int64_t)resp->q_per_q * out->after[0] +
				   (int64_t)resp->i_per_q * out->after[1]) / resp->det),
			(int32_t)(((int64_t)resp->q_per_i * out->after[0] -
				   (int64_t)resp->i_per_i * out->after[1]) / resp->det),
		};
		bool improved = false;

		for (unsigned int trial = 0; trial < DC_TRIALS; trial++) {
			int next[2];
			int32_t seen[2];

			for (unsigned int axis = 0; axis < 2U; axis++) {
				int32_t move = CLAMP(want[axis], -DC_STEP_MAX, DC_STEP_MAX) >> trial;

				next[axis] = CLAMP(best[axis] + move, 0, DC_CODE_MAX);
				next[axis] = CLAMP(next[axis], base[axis] - DC_RANGE,
						   base[axis] + DC_RANGE);
			}
			if (next[0] == best[0] && next[1] == best[1]) {
				break;
			}
			dc_apply(index, next);
			out->steps++;
			if (measure(seen, user) && dc_cost(seen) < best_cost) {
				best_cost = dc_cost(seen);
				best[0] = next[0];
				best[1] = next[1];
				out->after[0] = seen[0];
				out->after[1] = seen[1];
				improved = true;
				break;
			}
		}
		if (!improved) {
			break;
		}
	}
}

int esp_sdr_s31_dc_calibrate(esp_sdr_s31_dc_measure_t measure, void *user,
			     struct esp_sdr_rx_dc *out)
{
	unsigned int index = gain_code;
	int base[2], best[2];
	struct dc_response resp;
	int ret;

	*out = (struct esp_sdr_rx_dc){0};
	if (gain_agc || !dc_codes(index, base)) {
		return -ENOTSUP;
	}
	/* The shadow slot is an entry of a table that reaches it: nothing would restore that. */
	if (FIELD_GET(AGC_GAIN_MAX, REG_READ(AGC_FORCE_REG)) >= GAIN_SHADOW) {
		return -ENOTSUP;
	}
	if (!measure(out->before, user)) {
		return -EIO;
	}
	/* A correction from an earlier call is in force, but base holds the PHY's codes. */
	if (gain_corrected == (int)index && dc_cost(out->before) >= DC_GOAL) {
		dc_apply(index, base);
		if (!measure(out->before, user)) {
			return -EIO;
		}
	}
	out->after[0] = out->before[0];
	out->after[1] = out->before[1];
	if (dc_cost(out->before) < DC_GOAL) {
		return 0;
	}
	best[0] = base[0];
	best[1] = base[1];

	ret = dc_probe_response(measure, user, index, base, out, &resp);
	if (ret != 0) {
		return ret;
	}
	dc_descend(measure, user, index, base, &resp, out, best);
	/* The last trial may have been worse: latch the best seen. */
	dc_apply(index, best);
	return 0;
}
