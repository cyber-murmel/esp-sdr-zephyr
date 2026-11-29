<!-- svd:registers:Analog I2C block 0x63 (RF PLL fractional-N divider) -->

### Analog I2C block 0x63 (RF PLL fractional-N divider)

Registers 0 and 3 to 6:

`f_PLL = 1.5 * f_xtal * (32 + r3 + (r4 * 2^11 + r5 * 2^3 + r6[2:0]) / 2^19)`

That is 60 MHz per integer step with the 40 MHz crystal. The vendor computes a
word `W = r3 << 19 | r4 << 11 | r5 << 3 | r6` with
`f_PLL = 3 * f_xtal * (16 + W / 2^20)`; W bit 27 is computed but not written.
`write_rfpll_sdm()` clears RFPLL_SDM_R0_B3 (`0x63:0[3]`), writes registers 3 to 6
and sets the bit again.

| PLL MHz | reg 3 | reg 4 | reg 5 | reg 6 | Note |
|---|---|---|---|---|---|
| 2412 | 0x08 | 0x33 | 0x33 | 0x01 | |
| 2413 | 0x08 | 0x37 | 0x77 | 0x03 | |
| 2417 | 0x08 | 0x48 | 0x88 | 0x04 | |
| 2437 | 0x08 | 0x9d | 0xdd | 0x06 | |
| 2438 | 0x08 | 0xa2 | 0x22 | 0x01 | |
| 2280 | 0x06 | 0x00 | 0x00 | 0x00 | LO 1900 MHz through the divider |
| 2404 | 0x08 | 0x11 | 0x11 | 0x00 | asked for 2412 MHz in the stale modem state |

Evidence: *measured* bench 2026-10-09; *decompile* C6 ROM `write_rfpll_sdm`
(0x400058ee), C6 `libphy.a` `phy_rfpll.o` (`ram_rfpll_set_freq`).

The bench reading `60 MHz * (N + F / 2^20)` with N = 32 + reg 3 and
`F = r4 << 12 | r5 << 4 | r6` is the same formula except that the vendor
code weights reg 6 twice as much (it holds W bits 2:0), a difference below
0.2 kHz. The bench reading also took reg 3 as the low 4 bits of N; the vendor code
puts 8 bits there (N - 32), which agrees for every value seen.

The crystal selector of the vendor calls picks the divisor, as on the S3: 1 =
26 MHz, 2 = 32 MHz, anything else = 40 MHz (*decompile* C6 `ram_rfpll_set_freq`).

The Init rows below are the values at 2412 MHz.

#### Register RFPLL_SDM_R0 (0x63:0)

Bit 3 cleared and set around a divider write; other bits unknown

| Bits | 7:4 | 3 | 2:0 |
|---|---|---|---|
| Field | (unknown) | RFPLL_SDM_R0_B3 | (unknown) |
| Init | 0x5 | 1 | 0x3 |

**RFPLL_SDM_R0_B3** `write_rfpll_sdm()` clears it, writes RFPLL_SDM_R3 to RFPLL_SDM_R6 and sets it again. (R/W)

Evidence:

- *measured* bench 2026-10-09
- RFPLL_SDM_R0_B3: *decompile* C6 ROM `write_rfpll_sdm` (0x400058ee)

#### Register RFPLL_SDM_R1 (0x63:1)

Unknown

| Bits | 7:0 |
|---|---|
| Field | (unknown) |
| Init | 0xab |

Evidence:

- *measured* bench 2026-10-09

#### Register RFPLL_SDM_R3 (0x63:3)

Divider integer part

| Bits | 7:0 |
|---|---|
| Field | RFPLL_SDM_INTEGER |
| Init | 0x8 |

**RFPLL_SDM_INTEGER** r3 in the formula: N - 32. The vendor code puts 8 bits here. (R/W)

#### Register RFPLL_SDM_R4 (0x63:4)

Divider fraction, high byte

| Bits | 7:0 |
|---|---|
| Field | RFPLL_SDM_FRAC_H |
| Init | 0x33 |

**RFPLL_SDM_FRAC_H** r4 in the formula. (R/W)

#### Register RFPLL_SDM_R5 (0x63:5)

Divider fraction, middle byte

| Bits | 7:0 |
|---|---|
| Field | RFPLL_SDM_FRAC_M |
| Init | 0x33 |

**RFPLL_SDM_FRAC_M** r5 in the formula. (R/W)

#### Register RFPLL_SDM_R6 (0x63:6)

Divider fraction, low 3 bits

| Bits | 7:3 | 2:0 |
|---|---|---|
| Field | (unknown) | RFPLL_SDM_FRAC_L |
| Init | 0x0 | 0x1 |

**RFPLL_SDM_FRAC_L** r6[2:0] in the formula: W bits 2:0. (R/W)

<!-- svd:end -->

<!-- svd:registers:Analog I2C block 0x66 (BBPLL) -->

### Analog I2C block 0x66 (BBPLL)

Documented by the HAL; esp_sdr does not touch the block. Upstream looked for other
ADC rates (on the S3 through this block); for the C6 it reports that no reliable
lower-rate path was found (*upstream* `modules/lib/esp-sdr/docs/rx-controls.md:59-61`).

Registers 0 to 10 at 2412 MHz: `18 25 50 08 6b 80 73 00 c2 96 03` (bench
2026-10-09).

<!-- svd:end -->

<!-- svd:registers:Analog I2C block 0x67 (BBTOP, analog baseband) -->

### Analog I2C block 0x67 (BBTOP, analog baseband)

The C6 libphy groups the filter codes as the S3 does (`filter_dcap_set()`:
registers 4, 5, 12, 13 from one PHY parameter, 6, 7, 14, 15 from the next), so the
transmit pairs are probably at the same place as on the S3 (*decompile* C6
`libphy.a` `phy_i2c.o`). `esp_sdr_tx_set_lpf()` returns -ENOTSUP on the C6.
`esp_sdr_bbtop_read()` and `esp_sdr_bbtop_write()` give unchecked access
(`lib/esp_sdr/src/esp_sdr_rx.c:689-708`).

#### Register BBTOP_R4, BBTOP_R5 (0x67:4, 0x67:5)

Receive low-pass capacitor code, I (BBTOP_R4) and Q (BBTOP_R5)

| Bits | 7:6 | 5:0 |
|---|---|---|
| Field | (unknown) | BBTOP_RX_LPF |

**BBTOP_RX_LPF** Values 0 to 63; larger is narrower, 54 to 12 MHz on the C6. 0 is the widest setting, not a bypass. (R/W)

Bits 7:6 are kept.

Evidence:

- BBTOP_RX_LPF: *working* `lib/esp_sdr/src/esp_sdr_rx.c:126-148`; *upstream* curves `modules/lib/esp-sdr/main/common/rx_bandwidth.h:79-84`

#### Register BBTOP_R12, BBTOP_R13 (0x67:12, 0x67:13)

Probably the transmit low-pass pair A, as on the S3

| Bits | 7:0 |
|---|---|
| Field | (unknown) |

`filter_dcap_set()` writes them from the same PHY parameter as BBTOP_R4 and
BBTOP_R5 (see the introduction).

Evidence:

- *decompile* C6 `libphy.a` `phy_i2c.o`

#### Register BBTOP_R14, BBTOP_R15 (0x67:14, 0x67:15)

Probably the transmit low-pass pair B, as on the S3

| Bits | 7:0 |
|---|---|
| Field | (unknown) |

`filter_dcap_set()` writes them from the same PHY parameter as registers 6 and 7
(see the introduction).

Evidence:

- *decompile* C6 `libphy.a` `phy_i2c.o`

<!-- svd:end -->

<!-- svd:registers:Analog I2C block 0x6a (bias) -->

### Analog I2C block 0x6a (bias)

The HAL names the block (`I2C_BIAS`). Registers 0 to 3 at 2412 MHz read
`cf 7c 1a 07` (bench 2026-10-09).

<!-- svd:end -->
