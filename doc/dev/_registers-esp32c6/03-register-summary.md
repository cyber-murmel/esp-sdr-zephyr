<!-- svd:summary -->

| Name | Description | Address | Access |
|---|---|---|---|
| **Dump and DAC engine** | | | |
| [DUMP_CTRL_REG](#register-dump_ctrl_reg-0x600a9004) | Receive side: run, trigger and count of a capture | 0x600a9004 | varies |
| [DUMP_MODE_REG](#register-dump_mode_reg-0x600a9008) | Dump source; the live write index in upstream's ring | 0x600a9008 | varies |
| [DUMP_DAC_TRIG_REG](#register-dump_dac_trig_reg-0x600a900c) | Transmit side: run, loop, rate and count of a playback | 0x600a900c | varies |
| [DUMP_CONFIG_REG](#register-dump_config_reg-0x600a9014) | Lane selectors: the sources packed into a dump word | 0x600a9014 | R/W |
| [DUMP_DIAG_SEL0_REG, DUMP_DIAG_SEL1_REG](#register-dump_diag_sel0_reg-dump_diag_sel1_reg-0x600a9018-0x600a901c) | Modem diagnostic bus selectors | 0x600a9018, 0x600a901c | R/W |
| **SRAM bank ownership** | | | |
| [HP_SYSTEM_SRAM_USAGE_CONF_REG](#register-hp_system_sram_usage_conf_reg-0x60095004) | Hands an SRAM block to the dump engine | 0x60095004 | R/W |
| **Modem clocks and reset** | | | |
| [MODEM_SYSCON_CLK_CONF_REG](#register-modem_syscon_clk_conf_reg-0x600a9804) | Modem clock enables, forced on for the dump engine | 0x600a9804 | R/W |
| [MODEM_SYSCON_CLK_CONF_POWER_ST_REG](#register-modem_syscon_clk_conf_power_st_reg-0x600a980c) | Forced to 0xffffffff for the dump engine | 0x600a980c | R/W |
| [MODEM_SYSCON_MODEM_RST_CONF_REG](#register-modem_syscon_modem_rst_conf_reg-0x600a9810) | Modem resets, pulsed at boot against stale modem state | 0x600a9810 | R/W |
| [MODEM_SYSCON_CLK_CONF1_REG](#register-modem_syscon_clk_conf1_reg-0x600a9814) | Bits 18:0 forced on for the dump engine | 0x600a9814 | R/W |
| [MODEM_SYSCON_WIFI_BB_CFG_REG](#register-modem_syscon_wifi_bb_cfg_reg-0x600a981c) | Wi-Fi baseband configuration; the 802.11p clock mode in bits 4:2 | 0x600a981c | R/W |
| **Modem LP reset** | | | |
| [MODEM_LPCON_RST_CONF_REG](#register-modem_lpcon_rst_conf_reg-0x600af024) | Modem LP resets, pulsed at boot against stale modem state | 0x600af024 | WO |
| **Modem diagnostic lines** | | | |
| [IO_MUX_MODEM_DIAG_EN_REG](#register-io_mux_modem_diag_en_reg-0x600900bc) | Routes modem diagnostic lines into the GPIO matrix | 0x600900bc | R/W |
| **BTBB page (0x600a2000)** | | | |
| [BTBB_RB4_REG](#register-btbb_rb4_reg-0x600a20b4) | Dump gate in bit 0 | 0x600a20b4 | R/W |
| [BTBB_R8A0_REG](#register-btbb_r8a0_reg-0x600a28a0) | Unknown; bits 31:30 written by the BT branch of `force_txon_mode()` | 0x600a28a0 | R/W |
| **Wi-Fi MAC page (0x600a4000)** | | | |
| [WIFIMAC_EVENT_SEL_REG](#register-wifimac_event_sel_reg-0x600a4e30) | Wi-Fi MAC event selector, used by the dump's `adctrig()` mode 7 | 0x600a4e30 | R/W |
| **AGC force** | | | |
| [AGC_FORCE_REG](#register-agc_force_reg-0x600a702c) | Forced receive gain index, force bit and largest calibrated index | 0x600a702c | R/W |
| [AGC_R30_REG](#register-agc_r30_reg-0x600a7030) | Unknown; bit 5 cleared in the 802.11p clock mode | 0x600a7030 | R/W |
| [AGC_RB8_REG](#register-agc_rb8_reg-0x600a70b8) | Unknown; bits 2:0 written by `set_dump_mode()` | 0x600a70b8 | R/W |
| [AGC_RDC_REG](#register-agc_rdc_reg-0x600a70dc) | Unknown; bit 16 cleared by `force_txon()` | 0x600a70dc | R/W |
| **Front end** | | | |
| [FE_RC0_REG](#register-fe_rc0_reg-0x600a00c0) | Hardware frequency engine stop | 0x600a00c0 | R/W |
| [FE_PWR_INDEX_REG](#register-fe_pwr_index_reg-0x600a0410) | Power index force | 0x600a0410 | R/W |
| [FE_DAC_SRC_REG](#register-fe_dac_src_reg-0x600a0414) | DAC source select | 0x600a0414 | R/W |
| [FE_TXDC_CAL_REG](#register-fe_txdc_cal_reg-0x600a0418) | TX DC calibration comparator | 0x600a0418 | varies |
| [FE_TONE0_REG, FE_TONE1_REG](#register-fe_tone0_reg-fe_tone1_reg-0x600a0420-0x600a0424) | Tones 0 and 1: enable, attenuation, frequency | 0x600a0420, 0x600a0424 | R/W |
| [FE_TONE_FREQ_LO_REG](#register-fe_tone_freq_lo_reg-0x600a042c) | Fine tone frequency: the low two bits of each tone's frequency | 0x600a042c | R/W |
| [FE_TXDC_REG](#register-fe_txdc_reg-0x600a0444) | TX DC value | 0x600a0444 | R/W |
| [FE_R44C_REG](#register-fe_r44c_reg-0x600a044c) | Unknown; init sets bits 27 and 25 and clears bit 22 | 0x600a044c | R/W |
| [FE_IQE_CTRL0_REG](#register-fe_iqe_ctrl0_reg-0x600a0470) | IQ estimator: mode | 0x600a0470 | R/W |
| [FE_IQE_CTRL1_REG](#register-fe_iqe_ctrl1_reg-0x600a0474) | IQ estimator: source, input count, start and enable | 0x600a0474 | R/W |
| [FE_IQE_SUM_I_REG](#register-fe_iqe_sum_i_reg-0x600a0488) | IQ estimator: sum of I since the run started, times 64 (signed) | 0x600a0488 | RO |
| [FE_IQE_SUM_Q_REG](#register-fe_iqe_sum_q_reg-0x600a048c) | IQ estimator: sum of Q since the run started, times 64 (signed) | 0x600a048c | RO |
| [FE_IQE_POW_REG](#register-fe_iqe_pow_reg-0x600a0490) | IQ estimator: sum of I squared plus Q squared since the run started, over 8 | 0x600a0490 | RO |
| [FE_IQE_POW_I_REG](#register-fe_iqe_pow_i_reg-0x600a0494) | IQ estimator: sum of I squared since the run started, over 4 | 0x600a0494 | RO |
| [FE_IQE_POW_Q_REG](#register-fe_iqe_pow_q_reg-0x600a0498) | IQ estimator: sum of Q squared since the run started, over 4 | 0x600a0498 | RO |
| [FE_IQE_CORR_REG](#register-fe_iqe_corr_reg-0x600a049c) | IQ estimator: sum of I times Q since the run started, over 4 (signed) | 0x600a049c | RO |
| [FE_FORCE_REG](#register-fe_force_reg-0x600a0910) | Receive, transmit and BT mode force pairs; receive and transmit clocks | 0x600a0910 | R/W |
| [FE_R958_REG](#register-fe_r958_reg-0x600a0958) | Unknown; `set_dump_mode()` clears bits 1:0 | 0x600a0958 | R/W |
| **Analog I2C master** | | | |
| [I2C_ANA_MST_I2C0_CTRL_REG, I2C_ANA_MST_I2C1_CTRL_REG](#register-i2c_ana_mst_i2c0_ctrl_reg-i2c_ana_mst_i2c1_ctrl_reg-0x600af800-0x600af804) | Command word of master 0 and master 1 | 0x600af800, 0x600af804 | varies |
| [I2C_ANA_MST_ANA_CONF1_REG](#register-i2c_ana_mst_ana_conf1_reg-0x600af81c) | Read mask | 0x600af81c | R/W |
| [I2C_ANA_MST_ANA_CONF2_REG](#register-i2c_ana_mst_ana_conf2_reg-0x600af820) | Master select | 0x600af820 | R/W |
| **Analog I2C block 0x61 (ULP)** | | | |
| [ULP_R4](#register-ulp_r4-0x614) | HAL `I2C_ULP_OCODE`, function undocumented | 0x61:4 | R/W |
| [ULP_R9](#register-ulp_r9-0x619) | Unknown | 0x61:9 | R/W |
| **Analog I2C block 0x62 (RF PLL)** | | | |
| [RFPLL_R0](#register-rfpll_r0-0x620) | VCO calibration start | 0x62:0 | varies |
| [RFPLL_R1](#register-rfpll_r1-0x621) | Manual capacitor code, bits 7:0 | 0x62:1 | R/W |
| [RFPLL_R2](#register-rfpll_r2-0x622) | Manual code bit 8 and a 4-bit code override | 0x62:2 | R/W |
| [RFPLL_R4](#register-rfpll_r4-0x624) | Unknown | 0x62:4 | R/W |
| [RFPLL_R5](#register-rfpll_r5-0x625) | Capacitor code readback, bits 7:0 | 0x62:5 | RO |
| [RFPLL_R6](#register-rfpll_r6-0x626) | Calibrated 4-bit code | 0x62:6 | RO |
| [RFPLL_R7](#register-rfpll_r7-0x627) | Capacitor code bit 8 and calibration done | 0x62:7 | RO |
| [RFPLL_R11](#register-rfpll_r11-0x6211) | Capacitor code source | 0x62:11 | R/W |
| [RFPLL_R12](#register-rfpll_r12-0x6212) | VCO window comparator and two unknown status bits | 0x62:12 | RO |
| [RFPLL_R14](#register-rfpll_r14-0x6214) | Charge pump calibration done and result | 0x62:14 | RO |
| [RFPLL_R15](#register-rfpll_r15-0x6215) | Charge pump calibration | 0x62:15 | varies |
| [RFPLL_R16](#register-rfpll_r16-0x6216) | LO 5/6 divider select | 0x62:16 | R/W |
| [RFPLL_R17](#register-rfpll_r17-0x6217) | Unknown | 0x62:17 | R/W |
| [RFPLL_R18](#register-rfpll_r18-0x6218) | Unknown | 0x62:18 | R/W |
| **Analog I2C block 0x63 (RF PLL fractional-N divider)** | | | |
| [RFPLL_SDM_R0](#register-rfpll_sdm_r0-0x630) | Bit 3 cleared and set around a divider write; other bits unknown | 0x63:0 | R/W |
| [RFPLL_SDM_R1](#register-rfpll_sdm_r1-0x631) | Unknown | 0x63:1 | R/W |
| [RFPLL_SDM_R3](#register-rfpll_sdm_r3-0x633) | Divider integer part | 0x63:3 | R/W |
| [RFPLL_SDM_R4](#register-rfpll_sdm_r4-0x634) | Divider fraction, high byte | 0x63:4 | R/W |
| [RFPLL_SDM_R5](#register-rfpll_sdm_r5-0x635) | Divider fraction, middle byte | 0x63:5 | R/W |
| [RFPLL_SDM_R6](#register-rfpll_sdm_r6-0x636) | Divider fraction, low 3 bits | 0x63:6 | R/W |
| **Analog I2C block 0x66 (BBPLL)** | | | |
| **Analog I2C block 0x67 (BBTOP, analog baseband)** | | | |
| [BBTOP_R4, BBTOP_R5](#register-bbtop_r4-bbtop_r5-0x674-0x675) | Receive low-pass capacitor code, I (BBTOP_R4) and Q (BBTOP_R5) | 0x67:4, 0x67:5 | R/W |
| [BBTOP_R12, BBTOP_R13](#register-bbtop_r12-bbtop_r13-0x6712-0x6713) | Probably the transmit low-pass pair A, as on the S3 | 0x67:12, 0x67:13 | R/W |
| [BBTOP_R14, BBTOP_R15](#register-bbtop_r14-bbtop_r15-0x6714-0x6715) | Probably the transmit low-pass pair B, as on the S3 | 0x67:14, 0x67:15 | R/W |
| **Analog I2C block 0x6a (bias)** | | | |

<!-- svd:end -->
