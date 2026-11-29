<!-- svd:registers:Modem clocks and reset -->

### Modem clocks and reset

Documented registers; the entries give the behaviour the HAL does not document.

#### Register MODEM_SYSCON_CLK_CONF_REG (0x600a9804)

Modem clock enables, forced on for the dump engine

| Bits | 31 | 30:22 | 21 | 20:0 |
|---|---|---|---|---|
| Field | MODEM_SYSCON_CLK_DATA_DUMP_EN | (documented) | MODEM_SYSCON_CLK_DATA_DUMP_MUX | (unknown) |

**MODEM_SYSCON_CLK_DATA_DUMP_EN** Written 1 with the rest of the register (0xffffffff). (R/W)

**MODEM_SYSCON_CLK_DATA_DUMP_MUX** Written 1 with the rest of the register (0xffffffff). (R/W)

The dump engine needs this register, MODEM_SYSCON_CLK_CONF1_REG and
MODEM_SYSCON_CLK_CONF_POWER_ST_REG forced on before each capture and each
playback, as the vendor's `rftest_init()`/`phy_set_clk_conf()` does. The
library writes 0xffffffff here, then 0x7ffff to MODEM_SYSCON_CLK_CONF1_REG,
then 0xffffffff to MODEM_SYSCON_CLK_CONF_POWER_ST_REG. What playback needs
besides: see DUMP_DAC_TRIG_REG.

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr_rx.c:255-257`; *measured* bench 2026-10-11 (playback); *upstream* `modules/lib/esp-sdr/main/targets/esp32c6/chip.h:35-36`; `modules/hal/espressif/components/soc/esp32c6/include/modem/modem_syscon_reg.h:21-27, 82-87`

#### Register MODEM_SYSCON_CLK_CONF_POWER_ST_REG (0x600a980c)

Forced to 0xffffffff for the dump engine

| Bits | 31:8 | 7:0 |
|---|---|---|
| Field | (documented) | (unknown) |

Written 0xffffffff before each capture and each playback, the last of the three
clock writes (see MODEM_SYSCON_CLK_CONF_REG).

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr_rx.c:255-257`; *measured* bench 2026-10-11 (playback); *upstream* `modules/lib/esp-sdr/main/targets/esp32c6/chip.h:35-36`; `modules/hal/espressif/components/soc/esp32c6/include/modem/modem_syscon_reg.h:151`

#### Register MODEM_SYSCON_MODEM_RST_CONF_REG (0x600a9810)

Modem resets, pulsed at boot against stale modem state

| Bits | 31:29 | 28 | 27:24 | 23 | 22 | 21:19 | 18:14 | 13:11 | 10 | 9 | 8 | 7:0 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Field | (documented) | (unknown) | (documented) | (unknown) | (documented) | (unknown) | (documented) | (unknown) | (documented) | (unknown) | (documented) | (unknown) |

Undocumented: the modem subsystem keeps the previous firmware's state across a
chip reset (USB-Serial-JTAG, esptool). The library writes 0xffffffff, then 0,
here and 0xf, then 0, to MODEM_LPCON_RST_CONF_REG at `PRE_KERNEL_1`, before the
Wi-Fi driver starts, through `modem_syscon_ll_reset_all()` and
`modem_lpcon_ll_reset_all()`, as ESP-IDF's
`esp_system_reset_modules_on_exit()` does on a restart.

Evidence:

- *measured* bench 2026-10-09 (symptoms in [Chip notes](../chips.md#modem-state-survives-a-chip-reset)); *working* `lib/esp_sdr/src/esp_sdr.c:29-48`; `modules/hal/espressif/components/hal/esp32c6/include/hal/modem_syscon_ll.h:325-329`, `modules/hal/espressif/components/esp_system/port/soc/esp32c6/system_internal.c:45-46`

#### Register MODEM_SYSCON_CLK_CONF1_REG (0x600a9814)

Bits 18:0 forced on for the dump engine

| Bits | 31:24 | 23:0 |
|---|---|---|
| Field | (unknown) | (documented) |

Bits 18:0 written 1 (0x7ffff) before each capture and each playback, the second
of the three clock writes (see MODEM_SYSCON_CLK_CONF_REG).

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr_rx.c:255-257`; *measured* bench 2026-10-11 (playback); *upstream* `modules/lib/esp-sdr/main/targets/esp32c6/chip.h:35-36`; `modules/hal/espressif/components/soc/esp32c6/include/modem/modem_syscon_reg.h:281`

#### Register MODEM_SYSCON_WIFI_BB_CFG_REG (0x600a981c)

Wi-Fi baseband configuration; the 802.11p clock mode in bits 4:2

| Bits | 31:0 |
|---|---|
| Field | MODEM_SYSCON_WIFI_BB_CFG |

**MODEM_SYSCON_WIFI_BB_CFG** Bits 4:2: `phy_11p_set(1, m)` writes 4 for m = 0, else 5, presumably for 10 and 5 MHz channels, and clears AGC_R30_REG bit 5. Whether the dump follows the slower clock is unknown (a lead under "Dump and DAC engine"). (R/W)

Evidence:

- MODEM_SYSCON_WIFI_BB_CFG: *decompile* C6 `libphy.a` `phy_feature.o`

<!-- svd:end -->

<!-- svd:registers:Modem LP reset -->

### Modem LP reset

Documented register; the behaviour the HAL does not document is under
MODEM_SYSCON_MODEM_RST_CONF_REG.

#### Register MODEM_LPCON_RST_CONF_REG (0x600af024)

Modem LP resets, pulsed at boot against stale modem state

| Bits | 31:4 | 3 | 2 | 1 | 0 |
|---|---|---|---|---|---|
| Field | (unknown) | MODEM_LPCON_RST_LP_TIMER | MODEM_LPCON_RST_I2C_MST | MODEM_LPCON_RST_COEX | MODEM_LPCON_RST_WIFIPWR |

**MODEM_LPCON_RST_LP_TIMER** Set, then cleared, at boot (0xf, then 0). (WO)

**MODEM_LPCON_RST_I2C_MST** Set, then cleared, at boot (0xf, then 0). (WO)

**MODEM_LPCON_RST_COEX** Set, then cleared, at boot (0xf, then 0). (WO)

**MODEM_LPCON_RST_WIFIPWR** Set, then cleared, at boot (0xf, then 0). (WO)

The library writes 0xf, then 0, at `PRE_KERNEL_1` through
`modem_lpcon_ll_reset_all()`, with MODEM_SYSCON_MODEM_RST_CONF_REG (see there
for why).

Evidence:

- *measured* bench 2026-10-09 (symptoms in [Chip notes](../chips.md#modem-state-survives-a-chip-reset)); *working* `lib/esp_sdr/src/esp_sdr.c:29-48`; `modules/hal/espressif/components/hal/esp32c6/include/hal/modem_lpcon_ll.h:266-270`, `modules/hal/espressif/components/esp_system/port/soc/esp32c6/system_internal.c:45-46`

<!-- svd:end -->

<!-- svd:registers:Modem diagnostic lines -->

### Modem diagnostic lines

#### Register IO_MUX_MODEM_DIAG_EN_REG (0x600900bc)

Routes modem diagnostic lines into the GPIO matrix

| Bits | 31:0 |
|---|---|
| Field | IO_MUX_MODEM_DIAG_EN |

**IO_MUX_MODEM_DIAG_EN** Bit i routes modem_diag[i] into the GPIO matrix. After writing their selectors (DUMP_DIAG_SEL0_REG, DUMP_DIAG_SEL1_REG), `gpio_diag_init_ble()` enables 0xffff0000 here and `coex_hw_debug_matrix_config()` 0x0000000f. A lead for a continuous receive below 80 MS/s (see "Dump and DAC engine"). (R/W)

Evidence:

- IO_MUX_MODEM_DIAG_EN: `modules/hal/espressif/components/soc/esp32c6/register/soc/io_mux_reg.h:325-336`; *decompile* C6 `libble_app.a` `gpio_diag.c.o`, `libcoexist.a` `coexist_hw.o`

<!-- svd:end -->

<!-- svd:registers:BTBB page (0x600a2000) -->

### BTBB page (0x600a2000)

#### Register BTBB_RB4_REG (0x600a20b4)

Dump gate in bit 0

| Bits | 31:1 | 0 |
|---|---|---|
| Field | (unknown) | BTBB_DUMP_GATE |

**BTBB_DUMP_GATE** Cleared before every capture, as the stock sequence. The C6 `adctrig()` clears it in every mode but 8, the BLE baseband dump, which sets it (see "Receive rate" under "Dump and DAC engine"); upstream's ESP32-H2 notes call it the trigger source. (R/W)

Evidence:

- BTBB_DUMP_GATE: *working* `lib/esp_sdr/src/esp_sdr_rx.c:261`; *decompile* C6 `librftest.a` `mac_common.o`; *upstream* `modules/lib/esp-sdr/main/targets/esp32c6/chip.h:40`, `modules/lib/esp-sdr/docs/esp32h2.md:20`

#### Register BTBB_R8A0_REG (0x600a28a0)

Unknown; bits 31:30 written by the BT branch of `force_txon_mode()`

| Bits | 31:30 | 29:0 |
|---|---|---|
| Field | BTBB_B31_30 | (unknown) |

**BTBB_B31_30** Only with the BT flag (its second argument), `force_txon_mode(on, bt, idx)` stops the hardware frequency engine (FE_HW_FREQ_STOP, 0x600a00c0 bit 26), writes 0x600af4b4 bit 0, FE_BT_FORCE (0x600a0910 bits 13:12) and these bits (all ones with `on`, 0 without), and restarts the engine if it ran before (see "Front end"). (R/W)

<!-- svd:end -->

<!-- svd:registers:Wi-Fi MAC page (0x600a4000) -->

### Wi-Fi MAC page (0x600a4000)

#### Register WIFIMAC_EVENT_SEL_REG (0x600a4e30)

Wi-Fi MAC event selector, used by the dump's `adctrig()` mode 7

| Bits | 31:9 | 8 | 7:0 |
|---|---|---|---|
| Field | (unknown) | WIFIMAC_B8 | WIFIMAC_EVENT |

**WIFIMAC_B8** Set by `adctrig()` mode 7. (R/W)

**WIFIMAC_EVENT** The event, written by `adctrig()` mode 7 (DUMP_SRC 5; see "Receive rate" under "Dump and DAC engine"). (R/W)

Evidence:

- *decompile* C6 `librftest.a` `mac_common.o`

<!-- svd:end -->

<!-- svd:registers:AGC force -->

### AGC force

#### Register AGC_FORCE_REG (0x600a702c)

Forced receive gain index, force bit and largest calibrated index

| Bits | 31:24 | 23 | 22:15 | 14:8 | 7:0 |
|---|---|---|---|---|---|
| Field | AGC_FORCE_INDEX | AGC_FORCE_EN | (unknown) | AGC_GAIN_MAX | (unknown) |

**AGC_FORCE_INDEX** Forced receive gain index. (R/W)

**AGC_FORCE_EN** Force: 1 holds the index, 0 hands the gain to the AGC. (R/W)

**AGC_GAIN_MAX** Largest calibrated gain index, as on the S3: below 80 (library cap 79). Larger reads point at uncalibrated slots; the library treats them as 0. (R/W)

Same layout as the S3's 0x6001c02c; upstream calls the register AGCPWR_CTRL7.
On the C6, `force_rx_gain(force, index, 0)` writes only this register. A new
forced index alone can leave stale receive state, so a gain change reruns the
front-end setup.

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr_priv.h:111-113`; *decompile* C6 `librftest.a` `phy_test.o` (`force_rx_gain`); *upstream* `modules/lib/esp-sdr/main/common/burst_gain.h:11-12, 36`
- `lib/esp_sdr/src/esp_sdr_rx.c:164-166` (front-end rerun)

#### Register AGC_R30_REG (0x600a7030)

Unknown; bit 5 cleared in the 802.11p clock mode

| Bits | 31:6 | 5 | 4:0 |
|---|---|---|---|
| Field | (unknown) | AGC_B5 | (unknown) |

**AGC_B5** `phy_11p_set(1, m)` writes MODEM_SYSCON_WIFI_BB_CFG_REG bits 4:2 and clears this bit (the 802.11p clock mode, a lead under "Dump and DAC engine"). (R/W)

Evidence:

- AGC_B5: *decompile* C6 `libphy.a` `phy_feature.o`

#### Register AGC_RB8_REG (0x600a70b8)

Unknown; bits 2:0 written by `set_dump_mode()`

| Bits | 31:3 | 2:0 |
|---|---|---|
| Field | (unknown) | AGC_B2_0 |

**AGC_B2_0** `set_dump_mode(x)` clears FE_R958_REG (0x600a0958) bits 1:0 and writes 1 here when x is 0, else 0. (R/W)

Evidence:

- AGC_B2_0: C6 `librftest.a` `phy_test.o`

#### Register AGC_RDC_REG (0x600a70dc)

Unknown; bit 16 cleared by `force_txon()`

| Bits | 31:17 | 16 | 15:0 |
|---|---|---|---|
| Field | (unknown) | AGC_B16 | (unknown) |

**AGC_B16** `force_txon(on)` clears it and sets FE_RX_FORCE (0x600a0910 bits 9:8) to 2, then FE_TX_FORCE (bits 11:10) to 3; off goes in reverse. `force_txon_mode()` calls `force_txon(0)`, then `force_txon(on)` (see "Front end"). (R/W)

<!-- svd:end -->
