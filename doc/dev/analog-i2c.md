# Analog I2C

<!-- nav-start -->
Previous: [Transceiver registers](transceiver-registers.md) · Up: [Reference](index.md) · Next: [Vendor PHY](vendor-phy.md)
<!-- nav-end -->

This page holds how the library reaches the analog blocks over the internal I2C bus on the ESP32-S3 and ESP32-C6: routing, locking, cost and a block map. The blocks sit behind the bus, not in the memory map. Two ROM functions read and write their 8-bit registers: `rom_chip_i2c_readReg(block, host, reg)` and `rom_chip_i2c_writeReg(block, host, reg, value)`.

## ROM functions and masters

The Zephyr link maps the two functions into the ROM:

| Chip | ROM addresses | Through the stubs at |
|---|---|---|
| ESP32-S3 | 0x40035548 and 0x40035818 | 0x40005cd0 and 0x40005cdc |
| ESP32-C6 | 0x40003dc0 and 0x400040b4 | |

The I2C masters themselves are memory-mapped: I2C_ANA_MST_I2C0_CTRL_REG and
I2C_ANA_MST_I2C1_CTRL_REG
([ESP32-S3 registers](registers-esp32s3.md#analog-i2c-master),
[ESP32-C6 registers](registers-esp32c6.md#analog-i2c-master)).

### Master routing

- The `host` argument is ignored.
- 0x62, 0x63, 0x64, 0x67 and 0x6b go to master 1, every other block to master 0 (bit mask 0x227
  over `block - 0x62`).
- On the S3 the ROM's own `get_i2c_hostid()` (0x400354bc) sends only 0x62 to 0x64 to master 1.
  libphy replaces it at PHY init (`g_phyFuns + 0x15c`, `ram_get_i2c_hostid()`), which adds 0x67
  and 0x6b (*decompile*: S3 `phy_init.o`).
- Evidence, ESP32-S3: *decompile*: S3 ROM `rom_chip_i2c_writeReg` overwrites the host register
  with the block, `rom_chip_i2c_readReg` never reads it; S3 `phy_i2c.o`.
- Evidence, ESP32-C6: *decompile*: C6 ROM `rom_chip_i2c_readReg` and `rom_get_i2c_hostid`
  (0x40003d4a, `andi 551`); *measured*: host 0 and 1 read identically in every register of blocks
  0x60 to 0x6f (bench 2026-10-09).

### Host values in code

The host values in code are therefore cosmetic, and inconsistent across the chips:

- ESP32-S3: the library passes 0 for BBTOP and 1 for the RF PLL and the LO selector.
- ESP32-C6: the library passes 1 for BBTOP, the RF PLL and the LO selector.
- Upstream's docs say host 1 for BBTOP on every chip, while its S3 code passes 0.
- The HAL headers give hosts that do not match the routing (`I2C_BBPLL_HOSTID 1` for a master 0
  block).
- Evidence, ESP32-S3: `BBTOP_HOST` in `lib/esp_sdr/src/esp_sdr_priv.h`;
  `modules/lib/esp-sdr/main/targets/esp32s3/receiver.c:76`;
  `modules/hal/espressif/components/soc/esp32s3/include/soc/regi2c_bbpll.h:18-19`.
- Evidence, ESP32-C6: `BBTOP_HOST` in `lib/esp_sdr/src/esp_sdr_priv.h`.
- Evidence, upstream's docs: `modules/lib/esp-sdr/docs/rx-controls.md:43`.

## Locking

- The ROM functions take no lock: on the S3, `rom_enter_critical_phy` and `rom_exit_critical_phy`
  (0x40055bb8 and 0x40055bc0) are empty (*decompile*: S3 `phy_i2c.o`).
- The vendor PHY serializes its own analog I2C traffic: libphy's `ram_chip_i2c_*` call
  `phy_i2c_enter_critical()`, which the HAL maps to `regi2c_enter_critical()`
  (`modules/hal/espressif/components/esp_phy/src/phy_override.c:50-58`).
- The Wi-Fi PHY code may run a sequence at any time, on two cores even at the same time as the
  library. So every `rom_chip_i2c_*` sequence in the library takes `regi2c_enter_critical()` too
  (*working*: its declaration in `lib/esp_sdr/src/esp_sdr_priv.h`).

## Cost

An access costs tens of microseconds, so the library writes the filter codes at front-end setup,
not around every capture (*measured*: the comment above `lpf_apply()` in
`lib/esp_sdr/src/esp_sdr_rx.c`).

## Block map

Register counts are the loop bounds of the vendor's debug dump `phy_i2c_check()`. The S3 names are
the dump's strings, the C6 names the HAL's comment.

| Block | Diagram block | ESP32-S3 name, registers | Used by `esp_sdr` | ESP32-C6 name, registers | Used by `esp_sdr` |
|---|---|---|---|---|---|
| 0x61 | | `i2c_ulp`, 9 | no | ULP, 11 | no (a symptom of stale modem state) |
| 0x62 | VCO and its calibration | `i2c_rfpll`, 13 (0 to 12) | VCO status | PLL, 19 (0 to 18) | VCO status, LO divider |
| 0x63 | sigma-delta divider | `i2c_rfpll_sdm`, 6 | no (read on the bench) | SDM, 7 | no (read on the bench) |
| 0x64 | LNA side (by name) | `i2c_rfrx`, 11 | no | absent | |
| 0x65 | 5/6 divider | `i2c_ckgen`, 9 | LO divider | absent | |
| 0x66 | ADC clock | `i2c_bbpll`, 11 | no | BBPLL, 11 | no |
| 0x67 | low-pass filters | `i2c_bbtop`, 57 | RX and TX filter codes | BB, 57 | RX filter codes |
| 0x69 | | `i2c_sar`, 8 | no | SAR, 9 | no |
| 0x6a | RC calibration | `i2c_bias`, 8 | no | BIAS, 4 | no |
| 0x6b | PA side (by name) | `i2c_txrf`, 12 | no | TXRF, 1 to 15 | no |
| 0x6d | | `i2c_dig_reg`, 15 | no | PMU, 15 | no |

- The HAL defines fields only for 0x61, 0x66, 0x69 and 0x6d on the S3, and for 0x61, 0x66, 0x69,
  0x6a and 0x6d on the C6.
- On the C6, blocks 0x60, 0x64, 0x65, 0x68, 0x6c, 0x6e and 0x6f read 0xff in every register
  (*measured*, bench 2026-10-09).
- Evidence: *decompile* S3 `phy_debug.o` and C6 `libphy.a` `phy_debug.o` (`phy_i2c_check`);
  `modules/hal/espressif/components/esp_hal_regi2c/esp32c6/regi2c_impl.c:9-19`.

## Taught in

- [Transceiver](../radio/transceiver.md): the analog chain these blocks belong to.
- [Filters](../radio/filters.md): why the filter codes are written at setup.
- [ESP32-S3 registers](registers-esp32s3.md#analog-i2c-master) and [ESP32-C6 registers](registers-esp32c6.md#analog-i2c-master): the masters' registers.

<!-- nav-start -->
Previous: [Transceiver registers](transceiver-registers.md) · Up: [Reference](index.md) · Next: [Vendor PHY](vendor-phy.md)
<!-- nav-end -->
