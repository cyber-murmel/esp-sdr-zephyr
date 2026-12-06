/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Radio core, ported from esp-sdr main/targets/esp32s3/receiver.c and
 * main/targets/esp32c6/chip.h: bring-up, the shared LO (both directions use
 * it) and the dump bank.
 */

#include <errno.h>
#include <stdbool.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#if defined(CONFIG_ESP_SDR_ARB)
#include <esp_sdr/esp_sdr_arb.h>
#endif
#include <esp_sdr/esp_sdr_cal.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/util/check.h>
#include <esp_sdr/util/lock.h>
#include <esp_sdr/esp_sdr_rx.h>
#if defined(CONFIG_ESP_SDR_RING)
#include <esp_sdr/esp_sdr_ring.h>
#endif
#if defined(CONFIG_SOC_SERIES_ESP32S3) && defined(CONFIG_ESP_SDR_TX)
#include <esp_sdr/esp_sdr_tx.h>
#endif
#if defined(CONFIG_SOC_SERIES_ESP32S31)
#include <esp_sdr/esp_sdr_tx.h>
#if defined(CONFIG_ESP_SDR_DIAG16)
#include <esp_sdr/esp_sdr_diag16.h>
#endif
#if defined(CONFIG_ESP_SDR_REPLAY)
#include <esp_sdr/esp_sdr_replay.h>
#endif
#endif

#if defined(CONFIG_ESP_SDR_PHY_ONLY)
#include <zephyr/init.h>

#include <esp_phy_init.h>
#if defined(CONFIG_SOC_SERIES_ESP32C6) || defined(CONFIG_SOC_SERIES_ESP32S31)
#include <esp_private/esp_modem_clock.h>
#else
#include <esp_private/periph_ctrl.h>
#include <hal/clk_gate_ll.h>
#endif
#include <esp_timer.h>
#if defined(CONFIG_SOC_SERIES_ESP32S31)
#include <esp_phy_cert_test.h>
#endif
#else
#include <esp_wifi.h>
#endif

/* Upstream helpers, used unmodified. */
#if !defined(CONFIG_SOC_SERIES_ESP32C5) && !defined(CONFIG_SOC_SERIES_ESP32S31)
#include "rx_lo.h"
#endif
#include "rx_tuning.h"

#include "esp_sdr_priv.h"

LOG_MODULE_REGISTER(esp_sdr, CONFIG_ESP_SDR_LOG_LEVEL);

#if defined(CONFIG_SOC_SERIES_ESP32C6)
#include <zephyr/init.h>
#include <hal/modem_lpcon_ll.h>
#include <hal/modem_syscon_ll.h>

/*
 * A chip reset (USB-Serial-JTAG, esptool) leaves the C6's modem subsystem as
 * the previous firmware left it; ESP-IDF resets it on a restart, a chip reset
 * does not. After the native 802.15.4 radio had run, the receive floor stayed
 * about 25 dB up and the vendor's channel tuning landed MHz off, until a power
 * cycle or deep sleep. Reset it before the Wi-Fi driver brings the radio up.
 */
static int esp_sdr_modem_reset(void)
{
	modem_syscon_ll_reset_all(&MODEM_SYSCON);
	modem_lpcon_ll_reset_all(&MODEM_LPCON);
	return 0;
}
SYS_INIT(esp_sdr_modem_reset, PRE_KERNEL_1, 0);
#endif

K_MUTEX_DEFINE(esp_sdr_lock);
struct esp_sdr_stats esp_sdr_counters;
bool esp_sdr_ready;
uint32_t esp_sdr_freq_mhz = CAL_CHANNEL_MHZ;
int32_t esp_sdr_fofs_khz;
/* Starts at the board's default correction; a stored or set one replaces it. */
int32_t esp_sdr_corr_ppb = CONFIG_ESP_SDR_FREQ_CORR_DEFAULT_PPB;
uint32_t esp_sdr_turn_settle_us = SDR_RETUNE_SETTLE_US;
/* Channel bandwidth flag for the vendor tuning call, 0 = 20 MHz. */
static unsigned int sdr_cbw;
bool esp_sdr_turn_retune = true;

#if !defined(CONFIG_SOC_SERIES_ESP32C5) && !defined(CONFIG_SOC_SERIES_ESP32S31)
static bool is_channel(uint32_t mhz)
{
	return (mhz >= 2412U && mhz <= 2472U && (mhz - 2412U) % 5U == 0U) || mhz == 2484U;
}
#endif

/*
 * LO plan. Upstream's rx_lo_plan() uses the 5/6 divider from 1842 MHz only and
 * tries the PLL directly below. The VCO does not reach below about 2130 MHz
 * (ESP32-C6) to 2180 MHz (ESP32-S3), so below 2210 MHz the divider is always
 * the better choice: it reaches down to the VCO's lower limit / 1.2.
 */
#define LO_DIVIDER_BELOW_MHZ 2210U

bool esp_sdr_lo_divided(void)
{
#if defined(CONFIG_SOC_SERIES_ESP32C5) || defined(CONFIG_SOC_SERIES_ESP32S31)
	/* No divided LO path qualified on these. */
	return false;
#else
	return esp_sdr_freq_mhz < LO_DIVIDER_BELOW_MHZ;
#endif
}

/*
 * RF PLL status after the vendor calibration (both chips, I2C block 0x62):
 * bits 3:2 compare the requested frequency with the VCO's tuning window: 0
 * inside it, 1 below it (capacitor code at its maximum), 2 above it (code 0).
 * Outside the window the PLL may still lock for about 12 MHz (measured on one
 * S3 and one C6), so this errs on the safe side.
 */
#define RFPLL_BLOCK       0x62U
#define RFPLL_STATUS_REG  12U
#define RFPLL_STATUS_VCO  0x0cU

bool esp_sdr_freq_window_checked(void)
{
	return !IS_ENABLED(CONFIG_SOC_SERIES_ESP32);
}

#if defined(CONFIG_SOC_SERIES_ESP32C5)
/*
 * The C5 has no usable PLL lock flag. These are the LO windows (MHz) measured
 * to lock on the bench: the normal path locks 2400 to 2716 MHz and 4734 to
 * 5900 MHz, 2717 to 4733 MHz does not lock, and above 5900 MHz the full channel
 * setup fails. Below 2400 MHz only the offset path works (esp_sdr_tune()).
 * 2140 MHz was the lowest measured lock (2130 failed); C5_LO_MIN_MHZ keeps a
 * 10 MHz margin above it.
 */
#define C5_LO_MIN_MHZ 2150
static const struct {
	int32_t min_mhz;
	int32_t max_mhz;
} c5_lo_windows[] = {
	{C5_LO_MIN_MHZ, 2716},
	{4734, 5900},
};

bool esp_sdr_c5_lo_in_window(void)
{
	/* The tuned LO in kHz: the MHz plus the offset (the crystal correction is ppm). */
	int64_t khz = (int64_t)esp_sdr_freq_mhz * 1000 + esp_sdr_fofs_khz;

	for (size_t i = 0; i < ARRAY_SIZE(c5_lo_windows); i++) {
		if (khz >= (int64_t)c5_lo_windows[i].min_mhz * 1000 &&
		    khz <= (int64_t)c5_lo_windows[i].max_mhz * 1000) {
			return true;
		}
	}
	return false;
}
#endif

static bool pll_in_window(void)
{
	/* Nothing was tuned while the SDR holds no claim (arbiter): its setting waits. */
	if (esp_sdr_arb_gate(esp_sdr_rx_is_passive()) != 0) {
		return true;
	}
#if defined(CONFIG_SOC_SERIES_ESP32C5)
	return esp_sdr_c5_lo_in_window();
#elif defined(CONFIG_SOC_SERIES_ESP32)
	/* The PLL status bits of the ESP32 are not mapped yet. */
	return true;
#elif defined(CONFIG_SOC_SERIES_ESP32S31)
	unsigned int status;

	regi2c_enter_critical();
	status = rom_chip_i2c_readReg(RFPLL_BLOCK, 1U, RFPLL_STATUS_REG);
	regi2c_exit_critical();
	return (status & RFPLL_STATUS_VCO) == 0U;
#else
	unsigned int status;

	regi2c_enter_critical();
	status = rx_lo_read(RFPLL_BLOCK, RX_LO_HOST, RFPLL_STATUS_REG);
	regi2c_exit_critical();
	return (status & RFPLL_STATUS_VCO) == 0U;
#endif
}

/*
 * The crystal correction: a constant (esp_sdr_set_freq_corr_ppb()) or a model of
 * the error over the die temperature (esp_sdr_set_freq_corr_model()), evaluated at
 * every full retune (esp_sdr_rx_prepare(), esp_sdr_tx_prepare(), the paced
 * transmit start), not in the turnarounds, which must stay short; guarded by
 * esp_sdr_lock. A calibration run freezes it, so that all its estimates are
 * against one correction.
 */
static int32_t corr_const_ppb = CONFIG_ESP_SDR_FREQ_CORR_DEFAULT_PPB;
static struct esp_sdr_cal_record corr_model;
/* Writers hold esp_sdr_lock too; esp_sdr_get_freq_corr_model() only this (a ring run holds
 * the other throughout). */
static struct k_spinlock corr_lock;
bool esp_sdr_corr_frozen;

ESP_SDR_CODE(EVENT, esp_sdr_corr_refresh)
void esp_sdr_corr_refresh(void)
{
	int16_t temp_deci_c;
	int32_t ppb;

	if (esp_sdr_corr_frozen) {
		return;
	}
	if (corr_model.points > 0U && esp_sdr_get_temp_dc(&temp_deci_c) == 0 &&
	    esp_sdr_cal_eval(&corr_model, temp_deci_c, &ppb) == 0) {
		esp_sdr_corr_ppb = CLAMP(ppb, -ESP_SDR_FREQ_CORR_MAX_PPB, ESP_SDR_FREQ_CORR_MAX_PPB);
	} else if (corr_model.points == 0U) {
		esp_sdr_corr_ppb = corr_const_ppb;
	}
	/* A model without a temperature now keeps the last value it gave. */
}

void esp_sdr_get_freq_corr_model(struct esp_sdr_cal_record *rec)
{
	k_spinlock_key_t key = k_spin_lock(&corr_lock);

	*rec = corr_model;
	if (rec->points == 0U) {
		*rec = (struct esp_sdr_cal_record){.ppb = corr_const_ppb, .cell_id = -1,
						   .temp_dc = ESP_SDR_CAL_TEMP_UNKNOWN};
	}
	k_spin_unlock(&corr_lock, key);
}

#if !defined(CONFIG_ESP_SDR_TEMP)
int esp_sdr_get_temp_dc(int16_t *deci_celsius)
{
	ARG_UNUSED(deci_celsius);
	return -ENOTSUP;
}
#endif

/*
 * The PLL setting for a PLL frequency of want_hz, in whole kHz (as the vendor calls take
 * them) above base_khz, and the exact setting in Hz. The PLL runs off the crystal, so its
 * error scales every frequency: asking for f / (1 + ppb) gives f.
 */
int32_t esp_sdr_pll_khz(uint64_t want_hz, uint32_t base_khz, int64_t *exact_hz)
{
	int64_t want = (int64_t)want_hz;
	int64_t num = want * esp_sdr_corr_ppb;
	int64_t den = 1000000000LL + esp_sdr_corr_ppb;
	int64_t exact = want - (num + (num < 0 ? -den / 2 : den / 2)) / den;
	int64_t rest = exact - (int64_t)base_khz * 1000;

	*exact_hz = exact;
	return (int32_t)((rest + (rest < 0 ? -500 : 500)) / 1000);
}

/*
 * Where the last tuning left the LO, Hz at the RF (esp_sdr_get_lo_residual_hz()): one word,
 * read without the lock, which a ring run holds throughout.
 */
static int32_t lo_residual_hz;

void esp_sdr_tuned(int64_t pll_err_hz, bool divided)
{
	lo_residual_hz = (int32_t)(divided ? pll_err_hz * 5 / 6 : pll_err_hz);
}

int32_t esp_sdr_get_lo_residual_hz(void)
{
	return lo_residual_hz;
}

#if defined(CONFIG_SOC_SERIES_ESP32C5)
void esp_sdr_tune(void)
{
	uint64_t want = (uint64_t)esp_sdr_freq_mhz * 1000000U + (int64_t)esp_sdr_fofs_khz * 1000;
	int64_t exact;
	int32_t khz = esp_sdr_pll_khz(want, esp_sdr_freq_mhz * 1000U, &exact);

	esp_sdr_tuned((int64_t)esp_sdr_freq_mhz * 1000000 + (int64_t)khz * 1000 - exact, false);
	/*
	 * A full channel setup at any MHz from 2400: the PHY takes values above 14 as MHz.
	 * Below 2400 it writes the channel index (f - 2400) & 0x7f, which wraps and never locks:
	 * set up at 2400, then move the PLL with the offset call, which locks down to 2140 MHz.
	 */
	bool low = esp_sdr_freq_mhz < 2400U;

	phy_set_chanfreq(low ? 2400U : esp_sdr_freq_mhz, sdr_cbw);
	if (khz != 0 || low) {
		phy_set_rf_freq_offset(phy_param[PHY_PARAM_XTAL], esp_sdr_freq_mhz, khz);
	}
}
#elif defined(CONFIG_SOC_SERIES_ESP32S31)
void esp_sdr_tune(void)
{
	uint64_t want = (uint64_t)esp_sdr_freq_mhz * 1000000U + (int64_t)esp_sdr_fofs_khz * 1000;
	int64_t exact;
	int32_t khz = esp_sdr_pll_khz(want, esp_sdr_freq_mhz * 1000U, &exact);

	esp_sdr_tuned((int64_t)esp_sdr_freq_mhz * 1000000 + (int64_t)khz * 1000 - exact, false);
	esp_sdr_s31_tune(esp_sdr_freq_mhz, khz, sdr_cbw);
}
#else
void esp_sdr_tune(void)
{
	bool divided = esp_sdr_lo_divided();
	uint32_t pll_khz = esp_sdr_freq_mhz * (divided ? 1200U : 1000U);
	/* The RF asked for, at the PLL: 6/5 of it, offset too, through the 5/6 divider. */
	uint64_t want = (uint64_t)pll_khz * 1000U +
			(int64_t)esp_sdr_fofs_khz * (divided ? 1200 : 1000);
	int64_t exact;
	int32_t khz = esp_sdr_pll_khz(want, pll_khz, &exact);

	rx_lo_plan_t plan = {pll_khz / 1000U, (int)(pll_khz % 1000U) + khz, divided};
	bool channel = khz == 0 && esp_sdr_fofs_khz == 0 && is_channel(esp_sdr_freq_mhz);

	esp_sdr_tuned((int64_t)pll_khz * 1000 + (int64_t)khz * 1000 - exact, divided);

	regi2c_enter_critical();
	rx_lo_select(false);
	regi2c_exit_critical();
#if defined(CONFIG_SOC_SERIES_ESP32S3)
	set_chanfreq(channel ? esp_sdr_freq_mhz : CAL_CHANNEL_MHZ, sdr_cbw);
	if (!channel) {
		set_rf_freq_offset(0, plan.mhz, plan.offset_khz);
	}
#elif defined(CONFIG_SOC_SERIES_ESP32)
	set_chanfreq(channel ? esp_sdr_freq_mhz : CAL_CHANNEL_MHZ, sdr_cbw);
	if (!channel) {
		int32_t k = plan.offset_khz;
		unsigned int cap;

		/* The channel setup holds its capacitor code; released, the PLL locks anew. */
		regi2c_enter_critical();
		cap = ram_chip_i2c_readReg(RFPLL_BLOCK, RFPLL_HOST, RFPLL_CAP_REG);
		ram_chip_i2c_writeReg(RFPLL_BLOCK, RFPLL_HOST, RFPLL_CAP_REG,
				      cap & ~RFPLL_CAP_HOLD);
		regi2c_exit_critical();
		/* 40 MHz crystal; the ROM takes 1/1024 MHz. */
		int32_t steps = (k * 1024 + (k < 0 ? -500 : 500)) / 1000;

		rom_set_rf_freq_offset(0, plan.mhz, steps);
		esp_sdr_tuned((int64_t)plan.mhz * 1000000 + (int64_t)steps * 1000000 / 1024 - exact,
			      divided);
	}
#else
	/* The channel call goes through mhz2ieee and loses off-grid requests. */
	chip_v7_set_chan(channel ? esp_sdr_freq_mhz : CAL_CHANNEL_MHZ, sdr_cbw);
	if (!channel) {
		phy_set_freq(plan.mhz, plan.offset_khz);
	}
#endif
}
#endif

#if defined(CONFIG_SOC_SERIES_ESP32S31)
bool esp_sdr_bank2_reserved;

void esp_sdr_bank2_reserve(void)
{
	esp_sdr_bank2_reserved = true;
}

int esp_sdr_bank_usage(uint32_t *usage)
{
	if (esp_sdr_bank2_reserved) {
		/* The host lent group 3 out as a heap: no capture, replay, ring or transmit through it. */
		return -EBUSY;
	}
	if (IS_ENABLED(CONFIG_ESP_SDR_S31_TXMEM)) {
		/* No capture bank: group 3 is the image's. */
		return -ENOTSUP;
	}
	if ((uintptr_t)__esp_sdr_bank_start != DUMP_BANK0_ADDR) {
		return -ENOMEM;
	}
	*usage = DUMP_USAGE_OWN;
	return 0;
}
#else
#if defined(CONFIG_SOC_SERIES_ESP32S3)
bool esp_sdr_bank2_reserved;

void esp_sdr_bank2_reserve(void)
{
	esp_sdr_bank2_reserved = true;
}
#endif

int esp_sdr_bank_usage(uint32_t *usage)
{
	uintptr_t base = (uintptr_t)__esp_sdr_bank_start;
	uintptr_t bank = (base - DUMP_BANK0_ADDR) / DUMP_BANK_SIZE;

	if (esp_sdr_bank2_reserved) {
		return -EBUSY;
	}

	if (base < DUMP_BANK0_ADDR || (base - DUMP_BANK0_ADDR) % DUMP_BANK_SIZE != 0U ||
	    bank >= DUMP_BANKS) {
		return -ENOMEM;
	}
#if defined(CONFIG_SOC_SERIES_ESP32)
	*usage = FIELD_PREP(DUMP_USAGE_M, DUMP_USAGE_MODE);
#else
	*usage = (BIT(bank) << DUMP_USAGE_S) | DUMP_USAGE_ALLOC;
#endif
	return 0;
}
#endif

#if defined(CONFIG_ESP_SDR_PHY_ONLY)
/* The Wi-Fi driver's power-up (wifi_init.c, esp_adapter.c) without the driver. */
static int radio_up(void)
{
	/* The PHY's PLL tracking timer needs it; the radio drivers start it at boot. */
	esp_err_t err = esp_timer_init();

	if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
		return -EIO;
	}
	esp_wifi_bt_power_domain_on();
#if defined(CONFIG_SOC_SERIES_ESP32S31)
	esp_phy_rftest_config(1);
#endif
#if defined(CONFIG_SOC_SERIES_ESP32C6) || defined(CONFIG_SOC_SERIES_ESP32S31)
	modem_clock_module_mac_reset(PERIPH_WIFI_MODULE);
	modem_clock_module_enable(PERIPH_WIFI_MODULE);
#else
	/* wifi_module_enable(), which the hal builds only with the Wi-Fi driver. */
#if defined(CONFIG_ESP_SDR_ARB)
	/* A Wi-Fi driver in this boot has done it, and owns the module's clock and reset. */
	if (!esp_sdr_arb_wifi_attached())
#endif
	{
		PERIPH_RCC_ATOMIC() {
			periph_ll_wifi_module_enable_clk_clear_rst();
		}
	}
#endif
#if defined(CONFIG_ESP_SDR_ARB)
	/* The arbiter powers the PHY at the SDR's claim (esp_sdr_arb_claim()). */
	return 0;
#else
	esp_phy_enable(PHY_MODEM_WIFI);
	phy_wifi_enable_set(1);
	return 0;
#endif
}

#if defined(CONFIG_SOC_SERIES_ESP32S31)
/*
 * radio_up() undone, in its order: the PHY's Wi-Fi flag and power (phy_close_rf(), the common
 * clock), the modem clock reference the host counts (a reload of this module would take a second),
 * the power domain (a no-op on this chip). The rftest flag lives in the library and goes with it.
 */
static void radio_down(void)
{
	esp_sdr_s31_radio_down();
	phy_wifi_enable_set(0);
	esp_phy_disable(PHY_MODEM_WIFI);
	modem_clock_module_disable(PERIPH_WIFI_MODULE);
	esp_wifi_bt_power_domain_off();
}
#endif

/*
 * esp_timer takes its interrupt on the CPU that starts it, and radio_up() runs on whichever CPU
 * the first esp_sdr_init() does: in Ubertooth main, which SMP put on CPU 1, so the PHY's PLL
 * tracking timer (every second) opened windows in the ring there. Started at boot, before the
 * second CPU, it stays on CPU 0 as with the radio drivers.
 */
static int esp_sdr_timer_boot(void)
{
	esp_err_t err = esp_timer_init();

	return err == ESP_OK || err == ESP_ERR_INVALID_STATE ? 0 : -EIO;
}
SYS_INIT(esp_sdr_timer_boot, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT);
#else
static int radio_up(void)
{
#if defined(CONFIG_ESP_SDR_WIFI_SHARED)
	/* Wi-Fi keeps its power save, mode and channel. */
	return 0;
#else
	/* The driver already applies its Kconfig power-save mode at boot. */
	if (esp_wifi_set_ps(WIFI_PS_NONE) != ESP_OK) {
		LOG_WRN("power save still enabled");
	}
	/* Promiscuous first: NULL mode only accepts a channel in promiscuous mode. */
	if (esp_wifi_set_promiscuous(true) != ESP_OK) {
		return -EIO;
	}
	if (esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
		(void)esp_wifi_set_promiscuous(false);
		return -EIO;
	}
	return 0;
#endif
}
#endif

#if defined(CONFIG_ESP_SDR_CALSTORE)
/* The stored crystal correction is applied once, at the first claim the SDR holds the radio. */
static bool cal_applied;
#endif

#if defined(CONFIG_ESP_SDR_ARB)
static void arb_prepare(void)
{
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
#if defined(CONFIG_ESP_SDR_CALSTORE)
	if (!cal_applied) {
		cal_applied = true;
		esp_sdr_cal_apply_stored();
	}
#endif
	if (esp_sdr_ready) {
		esp_sdr_rx_prepare();
	}
	k_mutex_unlock(&esp_sdr_lock);
}

static void arb_restore(uint32_t wifi_mhz, unsigned int wifi_cbw)
{
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	esp_sdr_rx_arb_restore(wifi_mhz, wifi_cbw);
	k_mutex_unlock(&esp_sdr_lock);
}

static void arb_register(void)
{
	static const struct esp_sdr_arb_ops ops = {.prepare = arb_prepare, .restore = arb_restore};

	esp_sdr_arb_set_ops(&ops);
}
#endif

int esp_sdr_init(void)
{
	uint32_t usage;

#if !defined(CONFIG_ESP_SDR_PHY_ONLY)
	if (!device_is_ready(DEVICE_DT_GET(DT_NODELABEL(wifi)))) {
		return -ENODEV;
	}
#endif
	if (!IS_ENABLED(CONFIG_ESP_SDR_S31_TXMEM) && esp_sdr_bank_usage(&usage) != 0 &&
	    !esp_sdr_bank2_reserved) {
		LOG_ERR("capture bank %p is not a dump bank", (void *)__esp_sdr_bank_start);
		return -ENOMEM;
	}

	ESP_SDR_MUTEX_GUARD(&esp_sdr_lock);
	if (esp_sdr_ready) {
		return 0;
	}
	ESP_SDR_RETURN_IF_ERROR(radio_up());
#if defined(CONFIG_ESP_SDR_ARB)
	arb_register();
#if defined(CONFIG_ESP_SDR_AS_EXTENSION)
	if (!esp_sdr_arb_wifi_attached()) {
		/* No Wi-Fi in this boot: the radio stays the SDR's, as without the arbiter. */
		ESP_SDR_RETURN_IF_ERROR(esp_sdr_arb_claim(K_NO_WAIT, NULL));
	}
#endif
#endif
#if defined(CONFIG_ESP_SDR_CALSTORE)
	/* Under the arbiter it waits for a claim (arb_prepare()): Wi-Fi may own the PHY now. */
	if (esp_sdr_arb_gate(false) == 0) {
		cal_applied = true;
		esp_sdr_cal_apply_stored();
	}
#endif
	/* With the arbiter the front end is set up at each claim. */
	if (esp_sdr_arb_gate(esp_sdr_rx_is_passive()) == 0) {
		esp_sdr_rx_prepare();
	}
	esp_sdr_ready = true;
	LOG_INF("receiver ready, bank %p", (void *)__esp_sdr_bank_start);
	return 0;
}

#if defined(CONFIG_SOC_SERIES_ESP32S31) && defined(CONFIG_ESP_SDR_PHY_ONLY)
/*
 * The S31's radio is the PHY, the dump engine and the DAC reader: no arbiter, no thread, and the
 * ring's interrupt is taken and freed per run (esp_sdr_diag16_run()). What an app leaves is the
 * app's to stop in its multiapp_app_stop(): a run ends with the app thread that holds esp_sdr_lock
 * for it, and the replay and the paced streams must be stopped by the thread that started them
 * (a mutex belongs to its taker). A lock that stays held is a thread that ended without: -EBUSY.
 */
int esp_sdr_release_radio(void)
{
#if defined(CONFIG_ESP_SDR_DIAG16)
	if (esp_sdr_diag16_active()) {
		esp_sdr_diag16_stop();
		for (int i = 0; esp_sdr_diag16_active() && i < 200; i++) {
			k_msleep(10);
		}
		if (esp_sdr_diag16_active()) {
			return -EBUSY;
		}
	}
#endif
	if (k_mutex_lock(&esp_sdr_lock, K_SECONDS(1)) != 0) {
		return -EBUSY;
	}
	/* Both are nothing if idle: a tone or a DAC loop the app left, the radio back to receive. */
#if defined(CONFIG_ESP_SDR_REPLAY)
	esp_sdr_replay_stop();
#endif
	esp_sdr_tx_tone_stop();
	if (esp_sdr_ready) {
		esp_sdr_ready = false;
		radio_down();
	}
	k_mutex_unlock(&esp_sdr_lock);
	return 0;
}
#else
int esp_sdr_release_radio(void)
{
	int ret = 0;

#if defined(CONFIG_ESP_SDR_RING)
	if (esp_sdr_ring_active()) {
		esp_sdr_ring_stop();
		for (int i = 0; esp_sdr_ring_active() && i < 200; i++) {
			k_msleep(10);
		}
		if (esp_sdr_ring_active()) {
			return -EBUSY;
		}
	}
	esp_sdr_ring_burst_cancel();
#endif
#if defined(CONFIG_SOC_SERIES_ESP32S3) && defined(CONFIG_ESP_SDR_TX)
	(void)esp_sdr_tx_stop();
	ret = esp_sdr_tx_dac_release();
	if (ret != 0) {
		return ret;
	}
#endif
#if defined(CONFIG_ESP_SDR_ARB)
	/* A standing claim, or a window the app left; then the hooks into this module's code. */
	esp_sdr_arb_set_stop_hook(NULL, NULL);
	esp_sdr_arb_release();
	esp_sdr_arb_set_ops(NULL);
#endif
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	esp_sdr_ready = false;
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}
#endif /* CONFIG_SOC_SERIES_ESP32S31 && CONFIG_ESP_SDR_PHY_ONLY */

int esp_sdr_retune(void)
{
	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
	/* Without the radio (arbiter): the setting is kept and applied at the next claim. */
	if (esp_sdr_arb_gate(esp_sdr_rx_is_passive()) == 0) {
		esp_sdr_rx_prepare();
	}
	return 0;
}

int esp_sdr_set_freq(uint32_t mhz)
{
	int ret;

	if (!rx_frequency_valid(mhz)) {
		return -EINVAL;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	esp_sdr_freq_mhz = mhz;
	ret = esp_sdr_retune();
	if (ret == 0 && !pll_in_window()) {
		ret = -ERANGE;
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

uint32_t esp_sdr_get_freq(void)
{
	return esp_sdr_freq_mhz;
}

int32_t esp_sdr_get_freq_offset(void)
{
	return esp_sdr_fofs_khz;
}

int esp_sdr_set_freq_offset(int32_t khz)
{
	int ret;

	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	esp_sdr_fofs_khz = khz;
	ret = esp_sdr_retune();
	if (ret == 0 && !pll_in_window()) {
		ret = -ERANGE;
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

int esp_sdr_set_lo(uint32_t mhz, int32_t khz)
{
	int ret;

	if (!rx_frequency_valid(mhz)) {
		return -EINVAL;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	esp_sdr_freq_mhz = mhz;
	esp_sdr_fofs_khz = khz;
	ret = esp_sdr_retune();
	if (ret == 0 && !pll_in_window()) {
		ret = -ERANGE;
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

int esp_sdr_set_freq_corr_ppb(int32_t ppb)
{
	int ret;

	if (ppb < -ESP_SDR_FREQ_CORR_MAX_PPB || ppb > ESP_SDR_FREQ_CORR_MAX_PPB) {
		return -EINVAL;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	k_spinlock_key_t key = k_spin_lock(&corr_lock);

	corr_const_ppb = ppb;
	corr_model.points = 0U;
	k_spin_unlock(&corr_lock, key);
	esp_sdr_corr_ppb = ppb;
	ret = esp_sdr_ready ? esp_sdr_retune() : 0;
	if (ret == 0 && esp_sdr_ready && !pll_in_window()) {
		ret = -ERANGE;
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

int esp_sdr_set_freq_corr_model(const struct esp_sdr_cal_record *rec)
{
	int ret;

	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	k_spinlock_key_t key = k_spin_lock(&corr_lock);

	corr_model = *rec;
	corr_model.points = MIN(corr_model.points, (uint8_t)ESP_SDR_CAL_POINTS);
	corr_const_ppb = CLAMP(rec->ppb, -ESP_SDR_FREQ_CORR_MAX_PPB, ESP_SDR_FREQ_CORR_MAX_PPB);
	k_spin_unlock(&corr_lock, key);
	esp_sdr_corr_ppb = corr_const_ppb;
	esp_sdr_corr_refresh();
	ret = esp_sdr_ready ? esp_sdr_retune() : 0;
	if (ret == 0 && esp_sdr_ready && !pll_in_window()) {
		ret = -ERANGE;
	}
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

int esp_sdr_cal_update(const struct esp_sdr_cal_record *meas, struct esp_sdr_cal_record *out)
{
	struct esp_sdr_cal_record rec;
	int ret;

	if (meas->ppb < -ESP_SDR_FREQ_CORR_MAX_PPB || meas->ppb > ESP_SDR_FREQ_CORR_MAX_PPB) {
		return -EINVAL;
	}
	esp_sdr_get_freq_corr_model(&rec);
	rec.ppb = meas->ppb;
	rec.spread_ppb = meas->spread_ppb;
	rec.carrier_khz = meas->carrier_khz;
	rec.cell_id = meas->cell_id;
	rec.estimates = meas->estimates;
	rec.temp_dc = meas->temp_dc;
	if (meas->temp_dc != ESP_SDR_CAL_TEMP_UNKNOWN) {
		esp_sdr_cal_add_point(&rec, meas->temp_dc, meas->ppb);
	} else {
		rec.points = 0U;
	}
	ret = esp_sdr_set_freq_corr_model(&rec);
	if (ret != 0 && ret != -ERANGE) {
		return ret;
	}
	if (out != NULL) {
		*out = rec;
	}
	return esp_sdr_cal_save(&rec);
}

int32_t esp_sdr_get_freq_corr_ppb(void)
{
	return esp_sdr_corr_ppb;
}

int esp_sdr_set_turnaround(uint32_t settle_us, bool retune)
{
	if (settle_us > SDR_RETUNE_SETTLE_US) {
		return -EINVAL;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	esp_sdr_turn_settle_us = settle_us;
	esp_sdr_turn_retune = retune;
	k_mutex_unlock(&esp_sdr_lock);
	return 0;
}

int esp_sdr_set_channel_bw(unsigned int cbw)
{
	int ret;

	if (cbw > 2U) {
		return -EINVAL;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	sdr_cbw = cbw;
	ret = esp_sdr_retune();
	k_mutex_unlock(&esp_sdr_lock);
	return ret;
}

int esp_sdr_reset_settings(void)
{
	int ret;

	if (!esp_sdr_ready) {
		return -EAGAIN;
	}
	k_mutex_lock(&esp_sdr_lock, K_FOREVER);
	esp_sdr_freq_mhz = CAL_CHANNEL_MHZ;
	esp_sdr_fofs_khz = 0;
	sdr_cbw = 0;
	esp_sdr_turn_settle_us = SDR_RETUNE_SETTLE_US;
	esp_sdr_turn_retune = true;
	ret = esp_sdr_retune();
	k_mutex_unlock(&esp_sdr_lock);
	if (ret == 0) {
		ret = esp_sdr_rx_set_gain(ESP_SDR_RX_GAIN_AUTO);
	}
	if (ret == 0) {
		ret = esp_sdr_rx_set_lpf(ESP_SDR_RX_LPF_AUTO);
	}
	return ret;
}

void esp_sdr_get_stats(struct esp_sdr_stats *stats)
{
	*stats = esp_sdr_counters;
}
