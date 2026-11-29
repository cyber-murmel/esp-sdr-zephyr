<!-- svd:registers:Analog I2C block 0x67 (BBTOP, analog baseband) -->

### Analog I2C block 0x67 (BBTOP, analog baseband)

esp_sdr writes the receive and transmit filter codes here.

- BBTOP_R4 and BBTOP_R6 both reading 0x10 is the vendor's sign that BBTOP lost
  its state; it then reruns its init (*decompile* S3 `phy_i2c.o`).
- Writing the other pairs (0x06/0x07 up to 0x1e/0x1f) disturbed reception until a
  reboot (*measured* bench 2026-10-06). `esp_sdr_bbtop_read()` and
  `esp_sdr_bbtop_write()` give unchecked access
  (`lib/esp_sdr/src/esp_sdr_rx.c:689-708`).
- The PHY's channel bandwidth mode changes these filters too
  ([Filters](../../radio/filters.md#channel-bandwidth-mode)).

Registers 0x24 to 0x38 (36 to 56) take init constants, bits 7:0 (*decompile* S3
`phy_i2c.o`):

| Registers | Value |
|---|---|
| 0x24, 0x28 | 0x48 |
| 0x25, 0x29 | 0x08 |
| 0x2c, 0x2d, 0x30, 0x31 | 0x88 |
| 0x34, 0x35 | 0x11 |
| 0x38 | 0xff |

#### Register BBTOP_R2 (0x67:2)

Unknown 2-bit field, 1 at init

| Bits | 7:4 | 3:2 | 1:0 |
|---|---|---|---|
| Field | (unknown) | BBTOP_R2_B3_2 | (unknown) |

**BBTOP_R2_B3_2** Unknown; 1 at init. (R/W)

`phy_close_rf()` writes the register as 6.

Evidence:

- *decompile* S3 `phy_i2c.o`, `phy_init.o`

#### Register BBTOP_R3 (0x67:3)

Unknown bit, changed by the receive calibration

| Bits | 7:3 | 2 | 1:0 |
|---|---|---|---|
| Field | (unknown) | BBTOP_R3_B2 | (unknown) |

**BBTOP_R3_B2** Unknown; saved, changed and restored by the receive calibration. (R/W)

The S3 frequency hop engine (see "Analog I2C master") writes the register as
0xf0 and 0xf4.

Evidence:

- *speculative* S3 `phy_rx_cal.o`, `phy_hw_freq.o`

#### Register BBTOP_R4, BBTOP_R5 (0x67:4, 0x67:5)

Receive low-pass capacitor code, I (BBTOP_R4) and Q (BBTOP_R5)

| Bits | 7:6 | 5:0 |
|---|---|---|
| Field | (unknown) | BBTOP_RX_LPF |

**BBTOP_RX_LPF** Receive low-pass capacitor code, 0 to 63. Larger is narrower; 0 is the widest setting, not a bypass: about 69 MHz (0) to 13 MHz (60) two-sided, PHY default about 22 MHz. Bits 7:6 are kept. (R/W)

Vendor scaling: the corner goes as 1 / (code + 8). `phy_rx_band_set(1, bw)`
writes `clamp((base + 8) * 19 / min(bw, 19) - 8, 2, 60)` to both; `base` comes
from the RC calibration (block 0x6a).

Evidence:

- *decompile* S3 `phy_api.o` (vendor scaling)
- BBTOP_RX_LPF: *working* `lib/esp_sdr/src/esp_sdr_rx.c:126-148`; *upstream* curves `modules/lib/esp-sdr/main/common/rx_bandwidth.h:79-84`; *measured* (S3 default) bench 2026-10-05

#### Register BBTOP_R6, BBTOP_R7 (0x67:6, 0x67:7)

Second capacitor pair, unknown

| Bits | 7:6 | 5:0 |
|---|---|---|
| Field | (unknown) | BBTOP_CAP2 |

**BBTOP_CAP2** Capacitor code, unknown. (R/W)

Probably a second receive stage. Written at init and, with BBTOP_R14 and
BBTOP_R15 (0x0e, 0x0f), for 10 and 5 MHz channels. The library leaves it alone.

Evidence:

- *speculative*; *decompile* S3 `phy_i2c.o`, `phy_feature.o`

#### Register BBTOP_R12, BBTOP_R13 (0x67:12, 0x67:13)

Transmit low-pass pair A (0x0c, 0x0d)

| Bits | 7:6 | 5:0 |
|---|---|---|
| Field | (unknown) | BBTOP_TX_LPF_A |

**BBTOP_TX_LPF_A** Transmit low-pass code, pair A. 63 narrows TX to about +-6 MHz; codes below the calibrated one (about 35) do not widen it. (R/W)

Evidence:

- BBTOP_TX_LPF_A: *measured* bench 2026-10-06; *decompile* S3 `rf_test.o`

#### Register BBTOP_R14, BBTOP_R15 (0x67:14, 0x67:15)

Transmit low-pass pair B (0x0e, 0x0f)

| Bits | 7:6 | 5:0 |
|---|---|---|
| Field | (unknown) | BBTOP_TX_LPF_B |

**BBTOP_TX_LPF_B** Transmit low-pass code, pair B. (R/W)

Evidence:

- BBTOP_TX_LPF_B: *decompile* S3 `rf_test.o`; *working* `lib/esp_sdr/src/esp_sdr_rx.c:621-678`

#### Register BBTOP_R20, BBTOP_R21, BBTOP_R22, BBTOP_R23 (0x67:20, 0x67:21, 0x67:22, 0x67:23)

Unknown pairs (0x14 to 0x17), written from PHY parameters at init

| Bits | 7:6 | 5:0 |
|---|---|---|
| Field | (unknown) | BBTOP_B5_0 |

**BBTOP_B5_0** Unknown. (R/W)

Evidence:

- *speculative* S3 `phy_i2c.o`

#### Register BBTOP_R28, BBTOP_R29, BBTOP_R30, BBTOP_R31 (0x67:28, 0x67:29, 0x67:30, 0x67:31)

Unknown pairs (0x1c to 0x1f), written from PHY parameters at init

| Bits | 7:6 | 5:0 |
|---|---|---|
| Field | (unknown) | BBTOP_B5_0 |

**BBTOP_B5_0** Unknown. (R/W)

Stepped with BBTOP_R12 and BBTOP_R13 (0x0c, 0x0d) in a TX DC calibration test.

Evidence:

- *speculative* S3 `phy_i2c.o`, `phy_test.o`

<!-- svd:end -->

<!-- svd:registers:Analog I2C block 0x6a (bias): RC calibration -->

### Analog I2C block 0x6a (bias): RC calibration

Not used by esp_sdr. `get_rc_dout(mode)` measures an on-chip RC time constant: it
writes `0x6a:2[6:5]` = 2, `0x6a:6[4:0]` = 2, `0x6a:4[7:4]` = 7, 11 or 6 by mode,
`0x61:8[2]` = 1 and `0x6a:4[0]` = 1, pulses `0x6a:4[3]`, waits 100 us, reads
`0x6a:5[5:0]` and clears `0x61:8[2]` and `0x6a:4[0]`. `rc_cal()` turns the result
into the receive filter base code, `clamp((dout + 56) * 82 / 190 - 8, 2, 63)`, so
the filter codes follow process spread. Evidence: *decompile* S3
`phy_analog_cal.o`.

#### Register BIAS_R2 (0x6a:2)

RC measurement setting in bits 6:5

| Bits | 7 | 6:5 | 4:0 |
|---|---|---|---|
| Field | (unknown) | BIAS_R2_B6_5 | (unknown) |

**BIAS_R2_B6_5** Unknown; `get_rc_dout()` writes 2. (R/W)

Evidence:

- *decompile* S3 `phy_analog_cal.o`

#### Register BIAS_R4 (0x6a:4)

RC measurement mode and control bits

| Bits | 7:4 | 3 | 2:1 | 0 |
|---|---|---|---|---|
| Field | BIAS_R4_B7_4 | BIAS_R4_B3 | (unknown) | BIAS_R4_B0 |

**BIAS_R4_B7_4** `get_rc_dout(mode)` writes 7, 11 or 6 by mode. (R/W)

**BIAS_R4_B3** Pulsed by `get_rc_dout()`, which then waits 100 us and reads BIAS_RC_DOUT. (WO)

**BIAS_R4_B0** Set by `get_rc_dout()` before the pulse on BIAS_R4_B3, cleared after the read. (R/W)

Evidence:

- *decompile* S3 `phy_analog_cal.o`

#### Register BIAS_R5 (0x6a:5)

RC measurement result

| Bits | 7:6 | 5:0 |
|---|---|---|
| Field | (unknown) | BIAS_RC_DOUT |

**BIAS_RC_DOUT** The RC time-constant measurement, read by `get_rc_dout()` 100 us after the pulse on BIAS_R4_B3; `rc_cal()` turns it into the receive filter base code. (RO)

Evidence:

- *decompile* S3 `phy_analog_cal.o`

#### Register BIAS_R6 (0x6a:6)

RC measurement setting in bits 4:0

| Bits | 7:5 | 4:0 |
|---|---|---|
| Field | (unknown) | BIAS_R6_B4_0 |

**BIAS_R6_B4_0** Unknown; `get_rc_dout()` writes 2. (R/W)

Evidence:

- *decompile* S3 `phy_analog_cal.o`

<!-- svd:end -->
