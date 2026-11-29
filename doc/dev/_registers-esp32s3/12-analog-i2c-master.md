<!-- svd:registers:Analog I2C master -->

### Analog I2C master

Base 0x6000e000. The HAL defines only 0x6000e040 (`I2C_MST_ANA_CONF0_REG`), bits
17 and 18 of 0x6000e044 (`ANA_CONFIG_REG`) and bit 16 of 0x6000e048
(`ANA_CONFIG2_REG`)
(`modules/hal/espressif/components/soc/esp32s3/include/soc/regi2c_defs.h:12-26`).
The names I2C0_CTRL and I2C1_CTRL are the ESP32-C6 HAL's for its command
registers.

**Frequency hop engine** (*speculative* field meanings, *decompile* flow). The S3
PHY can tune Wi-Fi channels with a hardware I2C sequencer in this block instead of
a software calibration. `set_channel_rfpll_freq()` takes this path when
`phy_param + 0x120` bit 5 is set, which `get_rf_freq_init()` does at PHY init
after filling an 85-entry table (2400 to 2484 MHz, capacitor codes interpolated
between calibrations at 2400 and 2464 MHz); otherwise it calls
`set_rf_freq_offset()`. So `set_chanfreq()` on a channel frequency probably loads a
table entry without a fresh VCO calibration (S3 `phy_rfpll.o`, `phy_hw_freq.o`).
Its registers are I2C_ANA_MST_HOP_CTRL_REG, I2C_ANA_MST_R130_REG,
I2C_ANA_MST_HOP_WDATA_REG, I2C_ANA_MST_R150_REG and I2C_ANA_MST_R170_REG.

#### Register I2C_ANA_MST_I2C0_CTRL_REG, I2C_ANA_MST_I2C1_CTRL_REG (0x6000e000, 0x6000e004)

Command word, master 0 (I2C0) and master 1 (I2C1)

| Bits | 31:27 | 26 | 25 | 24 | 23:16 | 15:8 | 7:0 |
|---|---|---|---|---|---|---|---|
| Field | (unknown) | I2C_ANA_MST_B26 | I2C_ANA_MST_BUSY | I2C_ANA_MST_WRITE | I2C_ANA_MST_DATA | I2C_ANA_MST_REG_ADDR | I2C_ANA_MST_BLOCK |

**I2C_ANA_MST_B26** Unknown; always set. (R/W)

**I2C_ANA_MST_BUSY** Busy, polled after each command. (RO)

**I2C_ANA_MST_WRITE** Set for a write. (R/W)

**I2C_ANA_MST_DATA** Data to write, or the read result. (R/W)

**I2C_ANA_MST_REG_ADDR** Register. (R/W)

**I2C_ANA_MST_BLOCK** Block. (R/W)

One command word per access, then poll I2C_ANA_MST_BUSY: block, register and
bit 26 for a read (0x04000000 base), plus data and I2C_ANA_MST_WRITE for a
write (0x05000000 base). The result is in bits 23:16.

Evidence:

- *decompile* S3 ROM `rom_chip_i2c_readReg_org` (0x400354fc), `rom_chip_i2c_writeReg`; S3 `phy_i2c.o`

#### Register I2C_ANA_MST_ANA_CONFIG_REG (0x6000e044)

Readback enable, one bit per block

| Bits | 31:23 | 22 | 21:19 | 18 | 17 | 16 | 15 | 14 | 13 | 12 | 11 | 10 | 9 | 8 | 7:0 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Field | (unknown) | I2C_ANA_MST_ULP | (unknown) | I2C_ANA_MST_SAR | I2C_ANA_MST_BBPLL | I2C_ANA_MST_CKGEN | I2C_ANA_MST_BLK68 | I2C_ANA_MST_DIG | I2C_ANA_MST_BIAS | I2C_ANA_MST_TXRF | I2C_ANA_MST_RFPLL | I2C_ANA_MST_BBTOP | I2C_ANA_MST_RFPLL_SDM | I2C_ANA_MST_RFRX | (unknown) |

**I2C_ANA_MST_ULP** Block 0x61 (`i2c_ulp`); clear = readback enabled. (R/W)

**I2C_ANA_MST_SAR** Block 0x69 (`i2c_sar`); clear = readback enabled. (R/W)

**I2C_ANA_MST_BBPLL** Block 0x66 (`i2c_bbpll`); clear = readback enabled. (R/W)

**I2C_ANA_MST_CKGEN** Block 0x65 (`i2c_ckgen`); clear = readback enabled. (R/W)

**I2C_ANA_MST_BLK68** Block 0x68; clear = readback enabled. (R/W)

**I2C_ANA_MST_DIG** Block 0x6d (`i2c_dig_reg`); clear = readback enabled. (R/W)

**I2C_ANA_MST_BIAS** Block 0x6a (`i2c_bias`); clear = readback enabled. (R/W)

**I2C_ANA_MST_TXRF** Block 0x6b (`i2c_txrf`); clear = readback enabled. (R/W)

**I2C_ANA_MST_RFPLL** Block 0x62 (`i2c_rfpll`); clear = readback enabled. (R/W)

**I2C_ANA_MST_BBTOP** Block 0x67 (`i2c_bbtop`); clear = readback enabled. (R/W)

**I2C_ANA_MST_RFPLL_SDM** Block 0x63 (`i2c_rfpll_sdm`); clear = readback enabled. (R/W)

**I2C_ANA_MST_RFRX** Block 0x64 (`i2c_rfrx`); clear = readback enabled. (R/W)

The HAL's `ANA_CONFIG_REG`. Before a read the ROM writes the inverse of the
block's bit (clear = readback enabled).

Evidence:

- *decompile* ROM table at 0x3ff193dc (`rom_get_i2c_read_mask`), `rom_chip_i2c_readReg_org`

#### Register I2C_ANA_MST_ANA_CONFIG2_REG (0x6000e048)

Master select, one bit per block

| Bits | 31:17 | 16 | 15 | 14 | 13 | 12 | 11 | 10 | 9 | 8 | 7 | 6 | 5 | 4 | 3:0 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Field | (unknown) | I2C_ANA_MST_SAR | I2C_ANA_MST_ULP | I2C_ANA_MST_BBPLL | I2C_ANA_MST_CKGEN | (unknown) | I2C_ANA_MST_BLK68 | I2C_ANA_MST_DIG | I2C_ANA_MST_BIAS | I2C_ANA_MST_TXRF | I2C_ANA_MST_RFPLL | I2C_ANA_MST_BBTOP | I2C_ANA_MST_RFPLL_SDM | I2C_ANA_MST_RFRX | (unknown) |

**I2C_ANA_MST_SAR** Block 0x69 (`i2c_sar`); 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_ULP** Block 0x61 (`i2c_ulp`); 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_BBPLL** Block 0x66 (`i2c_bbpll`); 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_CKGEN** Block 0x65 (`i2c_ckgen`); 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_BLK68** Block 0x68; 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_DIG** Block 0x6d (`i2c_dig_reg`); 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_BIAS** Block 0x6a (`i2c_bias`); 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_TXRF** Block 0x6b (`i2c_txrf`); 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_RFPLL** Block 0x62 (`i2c_rfpll`); 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_BBTOP** Block 0x67 (`i2c_bbtop`); 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_RFPLL_SDM** Block 0x63 (`i2c_rfpll_sdm`); 1 = master 0, 0 = master 1. (R/W)

**I2C_ANA_MST_RFRX** Block 0x64 (`i2c_rfrx`); 1 = master 0, 0 = master 1. (R/W)

The HAL's `ANA_CONFIG2_REG`. Bits 16:4 hold one master bit per block: set =
master 0, clear = master 1. The ROM's `get_i2c_hostid()` writes bits 16:4 from
0x1ff40 (0x62 to 0x64 on master 1), libphy's from 0x1fe00 (0x62, 0x63, 0x64,
0x67, 0x6b), on every access.

Evidence:

- *decompile* ROM table at 0x3ff193a8 (`rom_get_i2c_mst0_mask`), `rom_get_i2c_hostid` (0x400354bc); S3 `phy_i2c.o`

#### Register I2C_ANA_MST_HOP_CTRL_REG (0x6000e0c4)

Frequency hop engine control (speculative)

| Bits | 31:26 | 25 | 24 | 23:20 | 19:16 | 15:10 | 9 | 8 | 7:0 |
|---|---|---|---|---|---|---|---|---|---|
| Field | (unknown) | I2C_ANA_MST_HOP_OFF | I2C_ANA_MST_HOP_EN | I2C_ANA_MST_HOP_PARAM1 | I2C_ANA_MST_HOP_PARAM0 | (unknown) | I2C_ANA_MST_HOP_MEM_WR | I2C_ANA_MST_HOP_START | I2C_ANA_MST_HOP_MEM_ADDR |

**I2C_ANA_MST_HOP_OFF** 1 = hardware frequency setting off (`phy_dis_hw_set_freq()`). (R/W)

**I2C_ANA_MST_HOP_EN** Enable, set at init. (R/W)

**I2C_ANA_MST_HOP_PARAM1** Init parameter, 4 at init. (R/W)

**I2C_ANA_MST_HOP_PARAM0** Init parameter, 2 at init. (R/W)

**I2C_ANA_MST_HOP_MEM_WR** Table memory write strobe. (WO)

**I2C_ANA_MST_HOP_START** Start pulse. (WO)

**I2C_ANA_MST_HOP_MEM_ADDR** Table memory address (entry x 3 + word for writes). (R/W)

Evidence:

- *speculative* field meanings, *decompile* flow

#### Register I2C_ANA_MST_R130_REG (0x6000e130)

Frequency hop engine module reset (speculative)

| Bits | 31:18 | 17 | 16:0 |
|---|---|---|---|
| Field | (unknown) | I2C_ANA_MST_HOP_RST_N | (unknown) |

**I2C_ANA_MST_HOP_RST_N** Module reset, active low. (R/W)

Evidence:

- *speculative* field meanings, *decompile* flow

#### Register I2C_ANA_MST_HOP_WDATA_REG (0x6000e148)

Frequency hop engine table write data (speculative)

| Bits | 31:0 |
|---|---|
| Field | I2C_ANA_MST_HOP_WDATA |

**I2C_ANA_MST_HOP_WDATA** Table write data: word 0 = `0x62:1` + (`0x62:2` image << 8), word 1 = the block 0x63 bytes. (R/W)

Evidence:

- *speculative* field meanings, *decompile* flow

#### Register I2C_ANA_MST_R150_REG (0x6000e150)

Frequency hop engine channel index (speculative)

| Bits | 31:28 | 27:20 | 19:0 |
|---|---|---|---|
| Field | (unknown) | I2C_ANA_MST_HOP_CHAN | (unknown) |

**I2C_ANA_MST_HOP_CHAN** Channel index (MHz - 2400). (R/W)

Evidence:

- *speculative* field meanings, *decompile* flow

#### Register I2C_ANA_MST_R170_REG (0x6000e170)

Frequency hop engine current channel (speculative)

| Bits | 31:24 | 23:17 | 16:0 |
|---|---|---|---|
| Field | (unknown) | I2C_ANA_MST_HOP_CUR_CHAN | (unknown) |

**I2C_ANA_MST_HOP_CUR_CHAN** Current channel, read back. (RO)

Evidence:

- *speculative* field meanings, *decompile* flow

<!-- svd:end -->

<!-- svd:registers:Analog I2C block 0x61 (ULP) -->

### Analog I2C block 0x61 (ULP)

One bit of this block takes part in the RC calibration of block 0x6a.

#### Register ULP_R8 (0x61:8)

Bit 2 set during the RC time-constant measurement

| Bits | 7:3 | 2 | 1:0 |
|---|---|---|---|
| Field | (unknown) | ULP_R8_B2 | (unknown) |

**ULP_R8_B2** Set for the RC time-constant measurement in `get_rc_dout()`, cleared after (see block 0x6a). (R/W)

Evidence:

- ULP_R8_B2: *decompile* S3 `phy_analog_cal.o`

<!-- svd:end -->
