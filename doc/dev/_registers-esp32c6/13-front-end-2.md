<!-- svd:registers:Front end::Register FE_IQE_POW_Q_REG (0x600a0498) -->

#### Register FE_IQE_POW_Q_REG (0x600a0498)

IQ estimator: sum of Q squared since the run started, over 4

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

Measured as FE_IQE_POW_REG.

Evidence:

- *measured* bench 2026-10-20

#### Register FE_IQE_CORR_REG (0x600a049c)

IQ estimator: sum of I times Q since the run started, over 4 (signed)

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

Measured as FE_IQE_POW_REG, with DCs and cross products of both signs.

Evidence:

- *measured* bench 2026-10-20

#### Register FE_FORCE_REG (0x600a0910)

Receive, transmit and BT mode force pairs; receive and transmit clocks

| Bits | 31:18 | 17:16 | 15:14 | 13:12 | 11:10 | 9:8 | 7:0 |
|---|---|---|---|---|---|---|---|
| Field | (unknown) | FE_TX_CLK | FE_RX_CLK | FE_BT_FORCE | FE_TX_FORCE | FE_RX_FORCE | (unknown) |

**FE_TX_CLK** Transmit clock, 3 on, 0 off, as ROM `set_txclk_en()` (0x40005268) writes it. (R/W)

**FE_RX_CLK** Receive clock, 3 on, 0 off, as ROM `set_rxclk_en()` (0x4000528c) writes it. (R/W)

**FE_BT_FORCE** BT mode force pair: 3 from the BT branch of `force_txon_mode()`, `txon_set(1)` and `bt_rx_force()`. (R/W)

**FE_TX_FORCE** Transmit force pair: 3 from `force_txon(1)` and `txon_set(1)`; 2 from `force_txrx_off(1)` and ROM `phy_close_pa(1)`. (R/W)

**FE_RX_FORCE** Receive force pair: 2 from `force_txon(1)`, `txon_set(1)` and `force_txrx_off(1)`; 3 from `bt_rx_force()` and ROM `fe_adc_on()`. (R/W)

FE_RX_FORCE, FE_TX_FORCE and FE_BT_FORCE are force pairs, high bit force, low bit
value: 0 released, 2 forced off, 3 forced on (inferred from all writers).

Evidence:

- *decompile*

#### Register FE_R958_REG (0x600a0958)

Unknown; `set_dump_mode()` clears bits 1:0

| Bits | 31:2 | 1:0 |
|---|---|---|
| Field | (unknown) | FE_B1_0 |

**FE_B1_0** Cleared by `set_dump_mode(x)`. (R/W)

Evidence:

- FE_B1_0: C6 `librftest.a` `phy_test.o`

<!-- svd:end -->

<!-- svd:registers:Analog I2C master -->

### Analog I2C master

`I2C_ANA_MST` at 0x600af800 is in the HAL; the register names are the HAL's.

#### Register I2C_ANA_MST_I2C0_CTRL_REG, I2C_ANA_MST_I2C1_CTRL_REG (0x600af800, 0x600af804)

Command word of master 0 and master 1

| Bits | 31:27 | 26 | 25 | 24 | 23:16 | 15:8 | 7:0 |
|---|---|---|---|---|---|---|---|
| Field | (unknown) | I2C_ANA_MST_B26 | I2C_ANA_MST_BUSY | I2C_ANA_MST_WRITE | I2C_ANA_MST_DATA | I2C_ANA_MST_REG_ADDR | I2C_ANA_MST_BLOCK |

**I2C_ANA_MST_B26** Unknown. The ROM sets it in every command word, as on the ESP32-S3; the HAL's own access code does not set it. (R/W)

**I2C_ANA_MST_BUSY** Busy; polled after each command word. (RO)

**I2C_ANA_MST_WRITE** Set for a write, clear for a read. (R/W)

**I2C_ANA_MST_DATA** Data to write; after a read, the result. (R/W)

**I2C_ANA_MST_REG_ADDR** Register number in the block. (R/W)

**I2C_ANA_MST_BLOCK** Analog block id. (R/W)

The ROM uses the same command word as the ESP32-S3: one command word per access,
then poll I2C_ANA_MST_BUSY; block, register and I2C_ANA_MST_B26 for a read
(0x04000000 base), plus data and I2C_ANA_MST_WRITE for a write (0x05000000 base).
The result is in I2C_ANA_MST_DATA.

Evidence:

- `modules/hal/espressif/components/soc/esp32c6/include/modem/i2c_ana_mst_reg.h:15-45`; *decompile* C6 ROM 0x40003d88
- I2C_ANA_MST_B26: `modules/hal/espressif/components/esp_hal_regi2c/esp32c6/regi2c_impl.c:112-180`

#### Register I2C_ANA_MST_ANA_CONF1_REG (0x600af81c)

Read mask

| Bits | 31:24 | 23:0 |
|---|---|---|
| Field | (documented) | I2C_ANA_MST_ANA_CONF1 |

**I2C_ANA_MST_ANA_CONF1** The read mask. (R/W)

Evidence:

- `modules/hal/espressif/components/soc/esp32c6/include/modem/i2c_ana_mst_reg.h:105-150`

#### Register I2C_ANA_MST_ANA_CONF2_REG (0x600af820)

Master select

| Bits | 31:24 | 23:0 |
|---|---|---|
| Field | (documented) | I2C_ANA_MST_ANA_CONF2 |

**I2C_ANA_MST_ANA_CONF2** The master select. The ROM's `get_i2c_hostid()` keeps the register's bits outside 17:4 and ORs in 0x1fe00. (R/W)

Evidence:

- `modules/hal/espressif/components/soc/esp32c6/include/modem/i2c_ana_mst_reg.h:105-150`
- I2C_ANA_MST_ANA_CONF2: *decompile* C6 ROM 0x40003d4a

<!-- svd:end -->

<!-- svd:registers:Analog I2C block 0x61 (ULP) -->

### Analog I2C block 0x61 (ULP)

Registers 0 to 10 at 2412 MHz: `1f 02 08 49 53 40 51 2f 33 59 20` (bench
2026-10-09). The Init rows below come from this dump.

#### Register ULP_R4 (0x61:4)

HAL `I2C_ULP_OCODE`, function undocumented

| Bits | 7:0 |
|---|---|
| Field | ULP_OCODE |
| Init | 0x53 |

**ULP_OCODE** HAL name `I2C_ULP_OCODE`; the function is undocumented. Reads 0x4f instead of 0x53 after the native 802.15.4 radio ran in the previous firmware (see [Chip notes](../chips.md#clean-and-stale-registers)). (R/W)

Evidence:

- ULP_OCODE: *measured* bench 2026-10-09; `modules/hal/espressif/components/soc/esp32c6/include/soc/regi2c_lp_bias.h:45`

#### Register ULP_R9 (0x61:9)

Unknown

| Bits | 7:0 |
|---|---|
| Field | (unknown) |
| Init | 0x59 |

Reads 0x5a in the same stale state as ULP_OCODE (see
[Chip notes](../chips.md#clean-and-stale-registers)).

Evidence:

- *measured* bench 2026-10-09

<!-- svd:end -->
