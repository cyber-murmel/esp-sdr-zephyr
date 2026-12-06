/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Library internals shared by esp_sdr.c, esp_sdr_rx.c, esp_sdr_tx.c, the DAC
 * stream and the other sources: registers, ROM entry points, the shared state and the
 * DAC session.
 */

#ifndef ESP_SDR_PRIV_H_
#define ESP_SDR_PRIV_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_rx.h>

#include <soc/soc.h>

#if defined(CONFIG_SOC_SERIES_ESP32S3)
#include <soc/sensitive_reg.h>

/* Undocumented Wi-Fi MAC dump engine; layout from upstream. */
#define DUMP_CTRL_REG     0x60033d5cU
#define DUMP_CTRL_RUN     BIT(31)
#define DUMP_CTRL_TRIGGER BIT(19)
#define DUMP_CTRL_DONE    BIT(18)
#define DUMP_CTRL_16MSPS  BIT(16)
#define DUMP_CTRL_40MSPS  BIT(15)
#define DUMP_CTRL_COUNT   GENMASK(13, 0)
#define DUMP_CONFIG_REG   0x60033d90U
/* Four 6-bit lane selectors on sources 0..3: receive I/Q. */
#define DUMP_CONFIG_IQ    0x000c2040U
#define DUMP_TIMEOUT_US   20000U

/*
 * The dump engine's DAC-side mirror, 8 bytes above DUMP_CTRL_REG. Same RUN/
 * TRIGGER/DONE/rate bit positions as the ADC side; librftest.a's dactrig()
 * fills the bank with a ramp before arming this, which esp_sdr_tx_play() skips
 * so the caller's own samples survive.
 */
#define DAC_TRIG_REG 0x60033d64U
/* Measured: the DAC side runs at 40 MS/s, bit 15 selects 80 MS/s; bits 16 and 27:20 do
 * nothing to the rate (dactrig() writes 27:20).
 */
#define DAC_CTRL_80MSPS BIT(15)

/* The dump engine writes one of four 64 KiB banks, one-hot in MAC_DUMP_USAGE. */
#define DUMP_BANK0_ADDR 0x3fcb0000U
#define DUMP_BANK_SIZE  0x10000U
#define DUMP_BANKS      3U /* bank 3 also holds ROM data */
#define DUMP_USAGE_REG  SENSITIVE_INTERNAL_SRAM_USAGE_3_REG
#define DUMP_USAGE_M    SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE_M
#define DUMP_USAGE_S    SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE_S

/* BBTOP analog baseband: I/Q low-pass capacitor codes in registers 4 and 5. */
#define BBTOP_BLOCK    0x67U
#define BBTOP_HOST     0U
#define BBTOP_LPF_REG  4U
#define BBTOP_LPF_DCAP GENMASK(5, 0)

/* Wi-Fi AGC: forced index 31:24, force 23, largest calibrated index 14:8. */
#define AGC_FORCE_REG      0x6001c02cU
#define AGC_FORCE_INDEX    GENMASK(31, 24)
#define AGC_GAIN_MAX       GENMASK(14, 8)
/* Larger maxima on the S3 point at uncalibrated table slots. */
#define AGC_GAIN_MAX_VALID 82U

#elif defined(CONFIG_SOC_SERIES_ESP32C6)

/*
 * C6 dump engine (upstream families/c5_c6_c61 and ring_capture.c): same
 * control bits as the S3 at another address, raw source 15, 80 MS/s only.
 */
#define DUMP_CTRL_REG     0x600a9004U
#define DUMP_CTRL_RUN     BIT(31)
#define DUMP_CTRL_TRIGGER BIT(19)
#define DUMP_CTRL_DONE    BIT(18)
#define DUMP_CTRL_COUNT   GENMASK(13, 0)
/*
 * 40 MS/s: the S3's rate bit works on the C6 too; the ring index advanced 2003 samples in
 * 8000 CPU cycles against 4005 without it (bench 2026-10-27). Bit 16 gave 1335 (26.7 MS/s).
 */
#define DUMP_CTRL_40MSPS  BIT(15)
#define DUMP_MODE_REG     0x600a9008U
#define DUMP_MODE_SOURCE  GENMASK(18, 15)
#define DUMP_SOURCE_IQ    15U
#define DUMP_CONFIG_REG   0x600a9014U
#define DUMP_CONFIG_LANES GENMASK(24, 0)
#define DUMP_CONFIG_IQ    (BIT(6) | (2U << 12) | (3U << 18))
/* Clock forces from the C6 rftest_init/phy_set_clk_conf. */
#define DUMP_CLK_FORCE0_REG 0x600a9804U
#define DUMP_CLK_FORCE1_REG 0x600a980cU
#define DUMP_CLK_FORCE2_REG 0x600a9814U
#define DUMP_CLK_FORCE2     GENMASK(18, 0)
#define DUMP_GATE_REG       0x600a20b4U
#define DUMP_GATE_BIT       BIT(0)
#define DUMP_TIMEOUT_US     20000U

/* 128 KiB SRAM blocks; the engine writes the one selected one-hot in bits 11:8. */
#define DUMP_BANK0_ADDR 0x40800000U
#define DUMP_BANK_SIZE  0x20000U
#define DUMP_BANKS      3U
#define DUMP_USAGE_REG  0x60095004U
#define DUMP_USAGE_M    GENMASK(11, 8)
#define DUMP_USAGE_S    8U

#define BBTOP_BLOCK    0x67U
#define BBTOP_HOST     1U
#define BBTOP_LPF_REG  4U
#define BBTOP_LPF_DCAP GENMASK(5, 0)

#define AGC_FORCE_REG      0x600a702cU
#define AGC_GAIN_MAX       GENMASK(14, 8)
#define AGC_GAIN_MAX_VALID 79U

/*
 * IQ estimator (ROM rom_iq_est_enable, dc_iq_est): sums 80 MHz baseband
 * samples; the sums (>> 6) can be read while it counts.
 */
#define IQE_CTRL0_REG    0x600a0470U
#define IQE_CTRL0_MODE   GENMASK(27, 26)
#define IQE_CTRL1_REG    0x600a0474U
#define IQE_CTRL1_SRC    GENMASK(20, 19)
#define IQE_CTRL1_COUNT  GENMASK(16, 2)
#define IQE_CTRL1_START  BIT(1)
#define IQE_CTRL1_EN     BIT(0)
#define IQE_SUM_I_REG    0x600a0488U
#define IQE_SUM_Q_REG    0x600a048cU
#define IQE_COUNT_MAX    32768U
/* TX DC value: I 9:0, Q 19:10, drives the DAC once ram_stop_tx_tone() selected the data path. */
#define TXDC_REG         0x600a0444U
#define TXDC_IQ          GENMASK(19, 0)
#define TXDC_INJECT      0U

#elif defined(CONFIG_SOC_SERIES_ESP32C5)
#include <soc/hp_system_reg.h>

/*
 * C5 dump engine (librftest adctrig(), upstream's C61 capture): the C6
 * control bits with a 17-bit count, raw source 15 in bits 20:17, the rate
 * index (80, 40, 20, 10, 8, 4 MS/s) in bits 23:21.
 */
#define DUMP_CTRL_REG       0x600a9004U
#define DUMP_CTRL_RUN       BIT(31)
#define DUMP_CTRL_TRIGGER   BIT(19)
#define DUMP_CTRL_DONE      BIT(18)
#define DUMP_CTRL_COUNT     GENMASK(16, 0)
#define DUMP_MODE_REG       0x600a9008U
#define DUMP_MODE_SOURCE    GENMASK(20, 17)
#define DUMP_MODE_RATE      GENMASK(23, 21)
#define DUMP_SOURCE_IQ      15U
#define DUMP_CONFIG_REG     0x600a9018U
#define DUMP_CONFIG_LANES   GENMASK(24, 0)
#define DUMP_CONFIG_IQ      (24U | (25U << 6) | (26U << 12) | (27U << 18) | BIT(24))
/* Clock forces as adctrig() sets them. */
#define DUMP_CLK_FORCE_REG  0x600a9c04U
#define DUMP_CLK_EN_REG     0x600a0800U
#define DUMP_CLK_EN_BIT     BIT(2)
/* No source gate write: 0x600a20b4 reads 0 and any access stalls 1.6 ms here. */
#define DUMP_TIMEOUT_US     20000U

/*
 * 128 KiB SRAM blocks, owned one-hot in SRAM_USAGE; the owner takes the whole
 * block from the CPU. MAC_DUMP_ALLOC puts the samples 64 KiB into the block.
 * Block 2 holds ROM data, so only block 1 serves.
 */
#define DUMP_BANK0_ADDR     (0x40800000U + DUMP_ALLOC_OFFSET)
#define DUMP_BANK_SIZE      0x20000U
#define DUMP_BANKS          2U
#define DUMP_ALLOC_OFFSET   0x10000U
#define DUMP_USAGE_REG      HP_SYSTEM_SRAM_USAGE_CONF_REG
#define DUMP_USAGE_M        (HP_SYSTEM_SRAM_USAGE_M | HP_SYSTEM_MAC_DUMP_ALLOC_M)
#define DUMP_USAGE_S        HP_SYSTEM_SRAM_USAGE_S
#define DUMP_USAGE_ALLOC    HP_SYSTEM_MAC_DUMP_ALLOC

/* The I/Q low-pass capacitor codes sit in registers 6 and 7 here. */
#define BBTOP_BLOCK    0x67U
#define BBTOP_HOST     1U
#define BBTOP_LPF_REG  6U
#define BBTOP_LPF_DCAP GENMASK(5, 0)

#define AGC_FORCE_REG      0x600a702cU
#define AGC_GAIN_MAX       GENMASK(14, 8)
/* Upstream's C5 limit. */
#define AGC_GAIN_MAX_VALID 89U

/* IQ estimator: the C6 block 0x24 lower (libphy phy_iq_est_enable_new, dc_iq_est_test). */
#define IQE_CTRL0_REG    0x600a044cU
#define IQE_CTRL0_MODE   GENMASK(27, 26)
#define IQE_CTRL1_REG    0x600a0450U
#define IQE_CTRL1_SRC    GENMASK(20, 19)
#define IQE_CTRL1_COUNT  GENMASK(16, 2)
#define IQE_CTRL1_START  BIT(1)
#define IQE_CTRL1_EN     BIT(0)
#define IQE_SUM_I_REG    0x600a0464U
#define IQE_SUM_Q_REG    0x600a0468U
#define IQE_COUNT_MAX    32768U
/*
 * TX DC value as upstream's first C5 transmit used it (git show
 * e605684:main/c5_main.c, emit_iq()): I 9:0, Q 19:10, bit 26 enables the
 * injection, bit 25 is the band's I/Q swap (kept).
 */
#define TXDC_REG         0x600a0c08U
#define TXDC_IQ          GENMASK(19, 0)
#define TXDC_INJECT      BIT(26)

/*
 * DAC engine: plays words (I 9:0, Q 19:10) from the dump bank, as upstream's
 * first C5 transmit (git show e605684:main/c5_main.c, emit_dma(), and
 * main/continuous_replay.h). Repeat count 0 with LOOP set plays until RUN
 * clears. DAC_TRIG_HALF is upstream's 40 MS/s bit.
 */
#define DAC_TRIG_REG     0x600a900cU
#define DAC_TRIG_RUN     BIT(31)
#define DAC_TRIG_REPEAT  GENMASK(27, 20)
#define DAC_TRIG_LOOP    BIT(19)
#define DAC_TRIG_DONE    BIT(18)
#define DAC_TRIG_HALF    BIT(17)
#define DAC_TRIG_COUNT   GENMASK(13, 0)
/* DAC digital scale, one byte per branch in 23:16 and 15:8; the tone stop leaves it at full scale. */
#define DAC_SCALE_REG    0x600a0c04U
#define DAC_SCALE_M      GENMASK(23, 8)

#elif defined(CONFIG_SOC_SERIES_ESP32S31)
#include <soc/hp_system_reg.h>

/*
 * S31 dump engine (esp_sdr_s31.c, upstream targets/esp32s31): the C5's control bits. No done
 * flag for a burst: the write index counts in DUMP_MODE_REG, raw source 3, the rate in 24:21.
 */
#define DUMP_CTRL_REG      0x20109004U
#define DUMP_CTRL_RUN      BIT(31)
#define DUMP_CTRL_TRIGGER  BIT(19)
#define DUMP_CTRL_DONE     BIT(18)
#define DUMP_CTRL_CIRCULAR BIT(17)
#define DUMP_CTRL_COUNT    GENMASK(16, 0)
/* Everything but RUN and bits 21:0 holds its reset value. */
#define DUMP_CTRL_KEEP     (~0x803fffffU)
#define DUMP_MODE_REG      0x20109008U
#define DUMP_MODE_INDEX    GENMASK(16, 0)
#define DUMP_MODE_SOURCE   GENMASK(20, 17)
#define DUMP_MODE_RATE     GENMASK(24, 21)
#define DUMP_SOURCE_IQ     3U
/*
 * The DAC reader (esp_sdr_replay.c), DUMP_CTRL + 8 as on the C5, measured: it plays the owned
 * group from its word 0 at the rate in DUMP_MODE_RATE (0, 1, 3: 4, 8, 16 CPU cycles a word),
 * writes nothing, and wraps at the group's 32768 words. A count past 0x10000 never finishes; bit
 * 17 does not latch (no rate bit here).
 */
#define DAC_TRIG_REG       0x2010900cU
#define DAC_TRIG_RUN       BIT(31)
#define DAC_TRIG_REPEAT    GENMASK(27, 20)
#define DAC_TRIG_LOOP      BIT(19)
#define DAC_TRIG_DONE      BIT(18)
#define DAC_TRIG_COUNT     GENMASK(16, 0)
#define DAC_SCALE_REG      0x20100c04U
#define DAC_SCALE_M        GENMASK(23, 8)
#define DUMP_CONFIG_REG    0x20109018U
#define DUMP_CONFIG_LANES  GENMASK(23, 0)
#define DUMP_CONFIG_IQ     (24U | (25U << 6) | (26U << 12) | (27U << 18) | BIT(24))
/* The first words of a burst are the engine settling. */
#define DUMP_FIRST_WORD    256U

/* One bank: the TCM's upper 128 KiB group, the engine's while DUMP_USAGE_REG says so. */
#define DUMP_BANK0_ADDR 0x2f060000U
#define DUMP_BANK_SIZE  0x20000U
#define DUMP_BANKS      1U
#define DUMP_USAGE_REG  HP_SYSTEM_TCM_DATA_DUMP_CTRL_REG
#define DUMP_USAGE_OWN  0xff000000U
#define DUMP_USAGE_M    DUMP_USAGE_OWN
#define DUMP_USAGE_S    24U
/* The group below, 0x2F040000, the DAC reader's while it plays (esp_sdr_bank_s31.ld). */
#define DUMP_USAGE_DAC  0x00ff0000U
/* And the one below that, 0x2F020000 (esp_sdr_txmem_s31.ld: the half duplex layout's receive mode data). */
#define DUMP_USAGE_G1   0x0000ff00U

/* BBTOP as on the C6: the I/Q low-pass capacitor codes in registers 4 and 5. */
#define BBTOP_BLOCK    0x67U
#define BBTOP_HOST     1U
#define BBTOP_LPF_REG  4U
#define BBTOP_LPF_DCAP GENMASK(5, 0)

#define AGC_FORCE_REG      0x2010702cU
#define AGC_FORCE_INDEX    GENMASK(31, 24)
#define AGC_FORCE_EN       BIT(23)
#define AGC_GAIN_MAX       GENMASK(14, 8)
#define AGC_GAIN_MAX_VALID 79U
/* The AGC's starting index and its threshold's: a forced gain sets both (upstream). */
#define AGC_INIT_REG       0x20107094U
#define AGC_INIT_INDEX     GENMASK(8, 2)
#define AGC_THRESH_REG     0x2010713cU
#define AGC_THRESH_INDEX   GENMASK(24, 18)

/*
 * TX DC value, the C5's register: I 9:0, Q 19:10 drive the DAC once the tone path has turned the
 * chain on and phy_stop_tx_tone_new() has given the DAC back. Always injected (bit 26 is no
 * enable here). Linear to some 250 counts, flat from 400; neither the DAC scale (0x20100c04) nor
 * the tone's attenuation acts on it.
 */
#define TXDC_REG         0x20100c08U
#define TXDC_IQ          GENMASK(19, 0)
#define TXDC_INJECT      0U

#elif defined(CONFIG_SOC_SERIES_ESP32)
#include <soc/dport_access.h>
#include <soc/dport_reg.h>

#if defined(CONFIG_ESP32_REGION_1_NOINIT)
#error "esp_sdr: the capture bank in SRAM1 needs CONFIG_ESP32_REGION_1_NOINIT=n"
#endif

/*
 * ESP32 dump engine (librftest adctrig() and mac_init(), upstream
 * targets/esp32): the S3's control bits 0x34 higher in the MAC block, a
 * 15-bit count, the write index in the next register and a lane selector of
 * four bytes. The ESP32 reaches the block through 0x6000xxxx as well.
 */
#define DUMP_CTRL_REG     0x60033d90U
#define DUMP_CTRL_RUN     BIT(31)
#define DUMP_CTRL_TRIGGER BIT(19)
#define DUMP_CTRL_DONE    BIT(18)
#define DUMP_CTRL_16MSPS  BIT(16)
#define DUMP_CTRL_40MSPS  BIT(15)
#define DUMP_CTRL_COUNT   GENMASK(14, 0)
#define DUMP_CONFIG_REG   0x60033dc4U
/* The value mac_init() leaves: lanes 0..3 on receive I/Q. */
#define DUMP_CONFIG_IQ    0x03020100U
#define DUMP_TIMEOUT_US   20000U

/*
 * The engine writes SRAM1's 64 KiB from 0x3ffe8000 (the IRAM alias
 * 0x400a8000..0x400b7fff), given to the MAC by MAC_DUMP_MODE 3; mode 2 gives
 * only 32 KiB. Not one-hot: one bank.
 */
#define DUMP_BANK0_ADDR 0x3ffe8000U
#define DUMP_BANK_SIZE  0x10000U
#define DUMP_BANKS      1U
#define DUMP_USAGE_REG  DPORT_IRAM_DRAM_AHB_SEL_REG
#define DUMP_USAGE_M    DPORT_MAC_DUMP_MODE_M
#define DUMP_USAGE_S    DPORT_MAC_DUMP_MODE_S
#define DUMP_USAGE_MODE 3U

/* BBTOP: the I/Q low-pass capacitor codes in registers 1 and 2. */
#define BBTOP_BLOCK    0x67U
#define BBTOP_HOST     1U
#define BBTOP_LPF_REG  1U
#define BBTOP_LPF_DCAP GENMASK(6, 0)

/* RF PLL: bit 7 of register 0 holds the capacitor code the channel setup chose. */
#define RFPLL_HOST     1U
#define RFPLL_CAP_REG  0U
#define RFPLL_CAP_HOLD BIT(7)

/* Wi-Fi AGC as on the S3; forced without librftest. */
#define AGC_FORCE_REG      0x3ff5c02cU
#define AGC_FORCE_INDEX    GENMASK(31, 24)
#define AGC_FORCE_EN       BIT(23)
#define AGC_GAIN_MAX       GENMASK(14, 8)
/* Not measured: the PHY's maximum is taken as it is. */
#define AGC_GAIN_MAX_VALID 127U

#else
#error "esp_sdr: unsupported SoC"
#endif

#ifndef DUMP_USAGE_ALLOC
#define DUMP_USAGE_ALLOC 0U
#endif

#ifndef DUMP_FIRST_WORD
#define DUMP_FIRST_WORD 0U
#endif

#if defined(CONFIG_SOC_SERIES_ESP32S3) || defined(CONFIG_SOC_SERIES_ESP32C6)
/*
 * DUMP_CTRL_REG circular mode (upstream's ring): bit 17, with the count field's 16384
 * (bit 14). The ring stays 16384 words whatever the count.
 */
#define DUMP_CTRL_CIRCULAR (BIT(17) | BIT(14))
#endif

#if defined(CONFIG_SOC_SERIES_ESP32C6)
/*
 * The estimator's sums over its inputs since its start (wrap at 2^32): I^2 + Q^2 over 8 here,
 * I^2, Q^2 and I*Q over 4 in the three after it.
 */
#define IQE_POW_REG 0x600a0490U
#endif

#if defined(IQE_CTRL1_REG)
/*
 * The estimator summing source 2 over its longest count; returns its IQE_CTRL1_REG value with
 * START and EN clear, for iqe_restart().
 */
static inline uint32_t iqe_window_mode(void)
{
	uint32_t ctrl0 = sys_read32(IQE_CTRL0_REG);

	sys_write32((ctrl0 & ~IQE_CTRL0_MODE) | FIELD_PREP(IQE_CTRL0_MODE, 1), IQE_CTRL0_REG);
	return (sys_read32(IQE_CTRL1_REG) &
		~(IQE_CTRL1_SRC | IQE_CTRL1_COUNT | IQE_CTRL1_START | IQE_CTRL1_EN)) |
	       FIELD_PREP(IQE_CTRL1_SRC, 2) | FIELD_PREP(IQE_CTRL1_COUNT, IQE_COUNT_MAX - 1U);
}

/* The sums from zero again: stop, enable, start, back to back. */
static ALWAYS_INLINE void iqe_restart(uint32_t ctrl1)
{
	sys_write32(ctrl1, IQE_CTRL1_REG);
	sys_write32(ctrl1 | IQE_CTRL1_EN, IQE_CTRL1_REG);
	sys_write32(ctrl1 | IQE_CTRL1_EN | IQE_CTRL1_START, IQE_CTRL1_REG);
}
#endif

#if defined(CONFIG_SOC_SERIES_ESP32)
/* DPORT registers want the read workaround while the other CPU runs. */
#define DUMP_USAGE_READ()   DPORT_REG_READ(DUMP_USAGE_REG)
#define DUMP_USAGE_WRITE(v) DPORT_REG_WRITE(DUMP_USAGE_REG, (v))
#else
#define DUMP_USAGE_READ()   REG_READ(DUMP_USAGE_REG)
#define DUMP_USAGE_WRITE(v) REG_WRITE(DUMP_USAGE_REG, (v))
#endif

#define SENTINEL 0xa5a0055aU

/* Housekeeping counters (esp_sdr_get_stats()). */
extern struct esp_sdr_stats esp_sdr_counters;

/* Index upstream passes while the hardware AGC is in charge. */
#define AGC_DEFAULT_INDEX  40U

/* Default calibration channel for direct PLL tuning. */
#define CAL_CHANNEL_MHZ 2412U

/* ROM and PHY library entry points. */
#if defined(CONFIG_SOC_SERIES_ESP32S3)
extern void rom_pbus_workmode(void);
extern void rom_pbus_xpd_rx_on(unsigned int en);
extern void rom_pbus_xpd_tx_off(void);
extern void rom_pbus_xpd_tx_on(unsigned int en);
extern void rom_set_rxclk_en(unsigned int en);
extern void set_chanfreq(unsigned int mhz, unsigned int bw);
/* xtal selects the crystal divisor: 1 = 26 MHz, 2 = 32 MHz, other = 40 MHz (0 on the XIAO). */
extern void set_rf_freq_offset(unsigned int xtal, unsigned int mhz, int khz);
extern void stop_tx_tone(unsigned int en);
#define phy_pbus_workmode   rom_pbus_workmode
#define phy_pbus_xpd_rx_on  rom_pbus_xpd_rx_on
#define phy_pbus_xpd_tx_off rom_pbus_xpd_tx_off
#define phy_set_rxclk_en    rom_set_rxclk_en
#define phy_stop_tx_tone    stop_tx_tone
#elif defined(CONFIG_SOC_SERIES_ESP32C5)
/* The C5 PHY's entry points all carry the phy_ prefix. */
extern void phy_pbus_workmode(void);
extern void phy_pbus_xpd_rx_on(unsigned int en);
extern void phy_pbus_xpd_tx_off(void);
extern void phy_set_rxclk_en(unsigned int en);
extern void phy_stop_tx_tone(unsigned int en);
/* libphy: channel setup at any MHz above 14 (5 GHz path from 4500 MHz), mode 1 the wide RX path. */
extern void phy_set_chanfreq(unsigned int mhz, unsigned int mode);
extern void phy_set_rf_freq_offset(unsigned int xtal, unsigned int mhz, int khz);
/* The PHY's calibration parameters; byte 49 is the crystal selector. */
extern unsigned char phy_param[];
#define PHY_PARAM_XTAL 49
extern unsigned int phy_chip_i2c_readReg(unsigned int block, unsigned int host, unsigned int reg);
extern void phy_i2c_writeReg(unsigned int block, unsigned int host, unsigned int reg,
			     unsigned int val);
#define rom_chip_i2c_readReg  phy_chip_i2c_readReg
#define rom_chip_i2c_writeReg phy_i2c_writeReg
#elif defined(CONFIG_SOC_SERIES_ESP32)
extern void rom_pbus_workmode(void);
extern void rom_pbus_xpd_rx_on(unsigned int en);
extern void rom_pbus_xpd_tx_off(void);
extern void rom_set_rxclk_en(unsigned int en);
extern unsigned int rom_chip_i2c_readReg(unsigned int block, unsigned int host, unsigned int reg);
extern void rom_chip_i2c_writeReg(unsigned int block, unsigned int host, unsigned int reg,
				  unsigned int val);
/* libphy: the I2C hosts the ROM versions do not reach (the RF PLL's). */
extern unsigned int ram_chip_i2c_readReg(unsigned int block, unsigned int host, unsigned int reg);
extern void ram_chip_i2c_writeReg(unsigned int block, unsigned int host, unsigned int reg,
				  unsigned int val);
/* libphy: channel setup on a Wi-Fi channel. */
extern void set_chanfreq(unsigned int mhz, unsigned int bw);
/* ROM: offset in 1/1024 MHz; xtal 0 = 40 MHz, 1 = 26 MHz, 2 = 24 MHz. */
extern void rom_set_rf_freq_offset(unsigned int xtal, unsigned int mhz, int offset);
#define phy_pbus_workmode   rom_pbus_workmode
#define phy_pbus_xpd_rx_on  rom_pbus_xpd_rx_on
#define phy_pbus_xpd_tx_off rom_pbus_xpd_tx_off
#define phy_set_rxclk_en    rom_set_rxclk_en
#elif defined(CONFIG_SOC_SERIES_ESP32S31)
/* All in the S31 ROM (esp32s31.rom.phy.ld) but the two the PHY library keeps. */
extern void phy_pbus_workmode(void);
extern void phy_pbus_debugmode(void);
extern void phy_pbus_xpd_rx_on(unsigned int en);
extern void phy_pbus_xpd_tx_off(void);
extern void phy_set_rxclk_en(unsigned int en);
extern void phy_set_txclk_en(unsigned int en);
extern void phy_loopback_mode_en(unsigned int en);
extern void phy_bb_bss_cbw40_dig(unsigned int en);
extern void phy_bb_cbw_chan_cfg(unsigned int cfg);
extern void phy_wifi_fbw_sel(unsigned int sel);
extern void phy_force_rx_gain(unsigned int force, unsigned int index);
extern void phy_rfrx_sat_rst(unsigned int en);
extern void phy_set_freq(unsigned int mhz, int khz);
extern unsigned int phy_i2c_readReg(unsigned int block, unsigned int host, unsigned int reg);
extern void phy_i2c_writeReg(unsigned int block, unsigned int host, unsigned int reg,
			     unsigned int val);
#define rom_chip_i2c_readReg  phy_i2c_readReg
#define rom_chip_i2c_writeReg phy_i2c_writeReg
/* libphy. */
extern void phy_chip_set_chan(unsigned int mhz, unsigned int mode);
extern void phy_set_rx_gain_table(unsigned int mhz, unsigned int mode);
extern unsigned char phy_param[];
/*
 * Transmit, as librftest's wifiscwout(): the ROM's TX calibration debug mode (the PHY bus in
 * debug mode, the TX front end on, a TX gain) and back to work mode, and libphy's tone generator:
 * tone 1 on/off, its offset (kHz) and attenuation, the same for tone 2.
 */
extern void phy_txcal_debuge_mode_(void);
extern void phy_txcal_work_mode(void);
extern void phy_start_tx_tone_step_new(int en1, int khz1, int att1, int en2, int khz2, int att2);
/* libphy: both tones' enables off, the DAC's source back to data, the chain left on. */
extern void phy_stop_tx_tone_new(void);
#elif defined(CONFIG_SOC_SERIES_ESP32C6)
extern void pbus_workmode(void);
extern void ram_pbus_xpd_rx_on(unsigned int en);
extern void rom_pbus_xpd_tx_off(void);
extern void set_rxclk_en(unsigned int en);
extern void ram_stop_tx_tone(unsigned int en);
/* libphy: channel setup on a Wi-Fi channel, then direct PLL programming. */
extern void chip_v7_set_chan(unsigned int mhz, unsigned int mode);
extern void phy_set_freq(unsigned int mhz, int khz);
#define phy_pbus_workmode   pbus_workmode
#define phy_pbus_xpd_rx_on  ram_pbus_xpd_rx_on
#define phy_pbus_xpd_tx_off rom_pbus_xpd_tx_off
#define phy_set_rxclk_en    set_rxclk_en
#define phy_stop_tx_tone    ram_stop_tx_tone
#else
#error "esp_sdr: no PHY entry points for this SoC"
#endif
#if defined(CONFIG_ESP_SDR_RFTEST)
/* librftest.a: force, index, bt (0 selects the Wi-Fi AGC). */
extern void force_rx_gain(unsigned int force, unsigned int index, unsigned int bt);
#if defined(CONFIG_SOC_SERIES_ESP32S3)
/*
 * librftest.a: gain memory index, baseband gain code, digital gain. Writes
 * gain memory slot 0 (the one force_txon_mode(1, 0, 0) selects) and turns
 * the vendor's TX power tracking off.
 */
extern void force_tx_gain(unsigned int gain, unsigned int bb, int dig);
/* librftest.a: en sets the front end's force-TX-on bit (0x60006000 bit 1). */
extern void force_txon_mode(unsigned int en, unsigned int mode, unsigned int ofs);
#endif
#endif

/*
 * The vendor PHY serializes its analog I2C traffic with this lock (hal
 * regi2c_ctrl.c); every rom_chip_i2c_* sequence of ours takes it too.
 */
void regi2c_enter_critical(void);
void regi2c_exit_critical(void);

/* Reserved by the module linker snippet. */
extern uint32_t __esp_sdr_bank_start[];
/* Second bank, only linked with CONFIG_ESP_SDR_BANK1 (esp_sdr_bank_s3.ld). */
extern uint32_t __esp_sdr_bank1_start[];
/* The S31's TCM group 2, only linked with CONFIG_ESP_SDR_S31_GROUP2 (esp_sdr_bank_s31.ld). */
extern uint32_t __esp_sdr_group2_start[];
/*
 * Where an S31 burst lands (its first DUMP_FIRST_WORD words the engine settling): group 2 where
 * the image leaves it, which holds neither the image nor the ROM's data, so the other core runs
 * on while the engine writes it; else the capture bank, in the ROM data's group.
 */
#if defined(CONFIG_ESP_SDR_S31_GROUP2)
#define ESP_SDR_S31_BURST_BANK __esp_sdr_group2_start
#else
#define ESP_SDR_S31_BURST_BANK __esp_sdr_bank_start
#endif
/* Where a burst beside a running diag16 ring lands (esp_sdr_diag16_ring_burst()): group 1 in the half duplex layout. */
#if defined(CONFIG_ESP_SDR_S31_HDX)
extern uint32_t __esp_sdr_hdx_start[], __esp_sdr_hdx_end[];
#define ESP_SDR_S31_BURST_BANK_LIVE __esp_sdr_hdx_start
#else
#define ESP_SDR_S31_BURST_BANK_LIVE ESP_SDR_S31_BURST_BANK
#endif

/* Radio state, guarded by esp_sdr_lock (esp_sdr.c). */
extern struct k_mutex esp_sdr_lock;
extern bool esp_sdr_ready;
extern uint32_t esp_sdr_freq_mhz;
extern int32_t esp_sdr_fofs_khz;
/* Crystal correction (esp_sdr_set_freq_corr_ppb()). */
extern int32_t esp_sdr_corr_ppb;

/* The PLL setting in whole kHz above base_khz for a PLL frequency of want_hz, with the crystal
 * correction; exact_hz gets the setting before the rounding. */
int32_t esp_sdr_pll_khz(uint64_t want_hz, uint32_t base_khz, int64_t *exact_hz);
/* Every tuning notes what it programmed less the exact setting (Hz at the PLL) and whether the
 * RF is the PLL through the 5/6 divider, for esp_sdr_get_lo_residual_hz(). */
void esp_sdr_tuned(int64_t pll_err_hz, bool divided);
/* Set esp_sdr_corr_ppb from the temperature model, if any: full retunes only (it may read
 * the sensor), lock held, outside regi2c critical sections. */
void esp_sdr_corr_refresh(void);
/* A calibration run holds esp_sdr_corr_ppb where it is (esp_sdr_lte.c). */
extern bool esp_sdr_corr_frozen;
/* Load the stored correction into esp_sdr_corr_ppb (esp_sdr_calstore.c). */
void esp_sdr_cal_apply_stored(void);
/* Tune the LO to esp_sdr_freq_mhz (plus offset). */
void esp_sdr_tune(void);
#if defined(CONFIG_SOC_SERIES_ESP32C5)
/* Whether the tuned LO (esp_sdr_freq_mhz plus the offset) is inside a measured lock window. */
bool esp_sdr_c5_lo_in_window(void);
#endif
/* The LO plan puts esp_sdr_freq_mhz behind the 5/6 divider (below 2210 MHz). */
bool esp_sdr_lo_divided(void);
#if defined(CONFIG_SOC_SERIES_ESP32S31)
/* The S31 receiver (esp_sdr_s31.c); lock held. */
void esp_sdr_s31_tune(unsigned int mhz, int khz, unsigned int cbw);
/* Gain index, or negative for the hardware AGC. */
void esp_sdr_s31_gain(int index);
int esp_sdr_s31_gain_get(void);
void esp_sdr_s31_rx_on(void);
/* The ADC's noise alone, at any gain, or the antenna again. */
void esp_sdr_s31_rx_mute(bool mute);
/*
 * A burst into ESP_SDR_S31_BURST_BANK; hook (or NULL) runs during it in group 2, else before it.
 * past: the words the engine wrote after the burst before it stopped.
 */
int esp_sdr_s31_capture(enum esp_sdr_rate rate, size_t count, void (*hook)(void *user),
			void *user, uint32_t *elapsed_us, uint32_t *past);
/* The dump engine running for the diagnostic bus (esp_sdr_diag16.c). */
void esp_sdr_s31_diag_start(void);
void esp_sdr_s31_diag_stop(void);
#if defined(CONFIG_ESP_SDR_DIAG16_WIDE4)
/*
 * A burst of count words past DUMP_FIRST_WORD into ESP_SDR_S31_BURST_BANK for diag16's wide4 start
 * (lock held): in the half duplex layout group 2, which the public capture refuses. The hook runs
 * with this core's interrupts off and the burst's group taken (the other core stopped where it is
 * the CPU's), right before the trigger. t_trigger (may be NULL) gets the cycle counter at the trigger.
 */
int esp_sdr_s31_diag_burst(size_t count, void (*hook)(void *user), void *user, uint32_t *t_trigger);
/*
 * A burst beside a running diag16 ring, in three steps (esp_sdr_s31.c): prep, then burst (IRAM; interrupts
 * off and, where the group is the CPU's, the other core stopped by the burst itself; t_trigger and t_end are
 * the cycle counter at the trigger and where the engine's ownership ends), then check. Lock held.
 */
int esp_sdr_s31_live_prep(size_t count);
int esp_sdr_s31_live_burst(size_t count, uint32_t *t_trigger, uint32_t *t_end);
int esp_sdr_s31_live_check(size_t count);
#endif
/* Mean I and Q in 1/256 of an 8-bit step; false if none could be had. */
typedef bool (*esp_sdr_s31_dc_measure_t)(int32_t mean[2], void *user);
int esp_sdr_s31_dc_calibrate(esp_sdr_s31_dc_measure_t measure, void *user,
			     struct esp_sdr_rx_dc *out);
/*
 * The DAC reader on group 2 (esp_sdr_replay.c), lock held: start it with ctrl at a DUMP_MODE rate
 * code, setting *first_cycles to the cycle count at the trigger; while it plays, captures and the ring give
 * -EBUSY, since both write the ownership register. -EAGAIN before the first tune.
 */
int esp_sdr_s31_dac_start(unsigned int rate_code, uint32_t ctrl, uint32_t *first_cycles);
void esp_sdr_s31_dac_stop(void);
bool esp_sdr_s31_dac_busy(void);
/* Every group the CPU's again, the engine and the reader stopped, for a reset (esp_sdr_s31.c). */
void esp_sdr_s31_halt(void);
/* The radio is down, the engine's setup gone: the next tune does it again (esp_sdr_s31.c). */
void esp_sdr_s31_radio_down(void);
/*
 * The dump ring (esp_sdr_dumpring.c), lock held: the writer circular over the first words of the
 * owned group, group 2 first; captures, a replay and the bus's ring give -EBUSY meanwhile. The
 * other core parked and this one's interrupts off while group 3, the ROM data's, is the engine's.
 */
int esp_sdr_s31_ring_start(unsigned int rate_code, uint32_t words);
void esp_sdr_s31_ring_stop(void);
bool esp_sdr_s31_ring_busy(void);
unsigned int esp_sdr_s31_group_take(void);
void esp_sdr_s31_group_give(unsigned int key);
#endif
/* Back to the resting RX-ready state after a tuning change; lock held. */
int esp_sdr_retune(void);
/* MAC_DUMP_USAGE one-hot bits of the capture bank. */
int esp_sdr_bank_usage(uint32_t *usage);
#if defined(CONFIG_SOC_SERIES_ESP32S3) || defined(CONFIG_SOC_SERIES_ESP32S31)
/* esp_sdr_bank2_reserve(): bank 2 (S31: group 3) belongs to the application for the boot. */
extern bool esp_sdr_bank2_reserved;
#else
#define esp_sdr_bank2_reserved false
#endif
/* Settling after a retune (PLL lock), and the TX/RX turnaround (esp_sdr_set_turnaround()). */
#define SDR_RETUNE_SETTLE_US 3000U
extern uint32_t esp_sdr_turn_settle_us;
extern bool esp_sdr_turn_retune;

/*
 * Front end to RX (the resting state) after a retune, back to RX after a
 * transmission, or to TX, at the current gains; lock held.
 */
void esp_sdr_rx_prepare(void);

#if defined(CONFIG_ESP_SDR_ARB)
/*
 * The radio arbiter (esp_sdr_arb.c): 0 if the radio may be used now, else -EBUSY (the SDR holds
 * no claim) or, for a passive caller, -EAGAIN (Wi-Fi has the PHY powered down). Passive callers
 * need Wi-Fi's PHY on, the others the SDR's claim.
 */
int esp_sdr_arb_gate(bool passive);
/*
 * Hand the PHY's state back to Wi-Fi at the end of a claim, lock held: TX forcing off, the AGC
 * in charge, the PHY's filter codes, the 5/6 divider off, then Wi-Fi's channel (MHz 0: unknown,
 * left as is; cbw nonzero for HT40).
 */
void esp_sdr_rx_arb_restore(uint32_t wifi_mhz, unsigned int wifi_cbw);
#else
static inline int esp_sdr_arb_gate(bool passive)
{
	ARG_UNUSED(passive);
	return 0;
}
#endif
/* Re-force a fixed receive gain last applied more than @p max_age_ms ago; lock held. Returns whether it did. */
bool esp_sdr_rx_gain_refresh(void);
/* The same with another age, for a ring run that never transmits (the loss follows transmissions). */
bool esp_sdr_rx_gain_refresh_after(uint32_t max_age_ms);
/*
 * Force receive gain @p index now, without the front end setup esp_sdr_rx_set_gain() does
 * (the gapless gain servo, interrupts off); returns the cycles it took. Lock held.
 */
uint32_t esp_sdr_rx_gain_force_locked(int index);
#define SDR_GAIN_REFRESH_RX_ONLY_MS 1000U
void esp_sdr_rx_resume(void);
/*
 * Point the dump engine at the receive I/Q and give it the SRAM bank per usage;
 * returns the bank usage to restore with esp_sdr_dump_disarm(). Lock held.
 */
uint32_t esp_sdr_dump_arm(uint32_t usage);
void esp_sdr_dump_disarm(uint32_t saved);
/*
 * Transmit chain on through the vendor CW, its tone stopped so that the DAC
 * takes data, at esp_sdr_freq_mhz and a power step 0 to 15 (esp_sdr_paced.c,
 * the S31's in esp_sdr_s31.c); off again, back to receive. Lock held.
 */
int esp_sdr_tx_chain_on(unsigned int power);
void esp_sdr_tx_chain_off(void);
void esp_sdr_tx_prepare(void);
/* esp_sdr_tx_prepare() without the settle time. */
void esp_sdr_tx_front_end(void);

/* Take the receiver lock and switch the front end to TX at the current step. */
int esp_sdr_dac_begin(enum esp_sdr_rate rate);

/* Bank idx and its size in words. */
uint32_t *esp_sdr_dac_buf(int idx, size_t *words);

/*
 * Loop mode: with the trigger bit held the engine replays the first count
 * words of the selected bank back to back, gapless, at exactly the DAC rate
 * (stores to other banks do not slow it), until esp_sdr_dac_halt(). It reads
 * whichever bank is selected at the moment, so esp_sdr_dac_select() switches
 * mid-pass at the current offset. Call with interrupts locked to timestamp
 * the start: sample s plays s DAC periods after the call.
 */
void esp_sdr_dac_loop(int idx, size_t count);

/* Hand bank idx to the engine (the CPUs keep every other one). */
void esp_sdr_dac_select(int idx);

/* Stop the engine at once. */
void esp_sdr_dac_halt(void);

/* Back to RX and release the lock. */
void esp_sdr_dac_end(void);

/*
 * The DAC stream behind esp_sdr_tx_start(), esp_sdr_tx_write() and esp_sdr_tx_stop()
 * (esp_sdr_tx_dac.c), called by the front end with its lock held.
 */
int esp_sdr_dac_stream_start(uint64_t freq_hz, uint32_t rate_hz);
int esp_sdr_dac_stream_write(const struct esp_sdr_iq16 *samples, size_t count);
int esp_sdr_dac_stream_stop(void);

/*
 * Hold off the Wi-Fi MAC interrupt on the calling CPU (esp_sdr_ring.c); returns whether the
 * line was enabled, for esp_sdr_ring_wmac_release() on the same CPU. The ring does this on
 * its own CPU for a run. The handler runs for hundreds of microseconds per packet the receiver
 * decodes, on the CPU that started Wi-Fi: a consumer of the ring's output on that CPU (the
 * channelizer) holds it off from a thread pinned there while the run lasts.
 */
bool esp_sdr_ring_wmac_hold(void);
void esp_sdr_ring_wmac_release(bool was_enabled);

#endif /* ESP_SDR_PRIV_H_ */
