<!-- svd:registers:Analog I2C block 0x62 (RF PLL) -->

### Analog I2C block 0x62 (RF PLL)

The RF PLL's VCO and its calibration. The library reads RFPLL_VCO_WINDOW after
every tune. The capacitor code is `0x62:5 | 0x62:7[2] << 8` (9 bits; the vendor
clamps to 0x1ff); a higher code means a lower VCO frequency.

- After `set_rf_freq_offset()` the code is a manual one: `rfpll_cap_init_cal()`
  tries about 10 codes on either side of the calibrated one and keeps the average
  of those that read in-window (*decompile* S3 `phy_rfpll.o`).
- The Wi-Fi PHY's temperature tracking (`rfpll_cap_track()`, after a change of 10
  temperature units by default) reruns `rfpll_cap_correct()`, so the code can move
  after a tune (*decompile* S3 `phy_track.o`).
- Upstream esp-sdr does a manual 512-code search on the ESP32-S2 through the same
  fields (`0x62:1`, `0x62:2[4]`, `0x62:11[6]`, `0x62:0[7]`, and `0x62:12[3:2]` as
  the window indication); it does not apply it to the S3 or the C6 (*upstream*
  `modules/lib/esp-sdr/main/targets/esp32s2/pll.h:8-36`).

#### Register RFPLL_R0 (0x62:0)

VCO calibration start

| Bits | 7 | 6 | 5 | 4:0 |
|---|---|---|---|---|
| Field | (unknown) | RFPLL_R0_B6 | RFPLL_CAL_START | (unknown) |
| Init | 1 | 0 | 1 | 0x8 |

**RFPLL_R0_B6** Unknown; set around the pulse on RFPLL_CAL_START. (R/W)

**RFPLL_CAL_START** Calibration start: a rising edge starts the VCO calibration. (WO)

Init: 0xa8, written by the vendor's PHY init

`restart_cal()` starts the VCO calibration with a rising edge on bit 5 while
bit 6 is toggled: it sets bit 6, pulses bit 5, clears bit 6. Bit 6 and the
other bits: unknown.

Evidence:

- *decompile* S3 `phy_rfpll.o`, S3 `phy_i2c.o`

#### Register RFPLL_R1 (0x62:1)

Manual capacitor code, bits 7:0

| Bits | 7:0 |
|---|---|
| Field | RFPLL_MANUAL_CODE |

**RFPLL_MANUAL_CODE** `write_pll_cap()` writes the code here (`rf_test` prints it as `ir_cap_ext`). After a tune it holds the low byte of the code in use: 127 with code 383, 208 at 2412 MHz. (R/W)

Evidence:

- RFPLL_MANUAL_CODE: *decompile* S3 `phy_rfpll.o`, `rf_test.o`; *measured* bench 2026-10-09

#### Register RFPLL_R2 (0x62:2)

4-bit code override and manual capacitor code bit 8

| Bits | 7 | 6:5 | 4 | 3:0 |
|---|---|---|---|---|
| Field | RFPLL_CODE4_OVR | (unknown) | RFPLL_MANUAL_CODE_B8 | RFPLL_CODE4_VAL |
| Init | 1 | 0x0 | 0 | 0x8 |

**RFPLL_CODE4_OVR** 4-bit code override: cleared before and set after the copy into RFPLL_CODE4_VAL. (R/W)

**RFPLL_MANUAL_CODE_B8** Manual capacitor code, bit 8. Written with RFPLL_MANUAL_CODE. (R/W)

**RFPLL_CODE4_VAL** The 4-bit code, copied from RFPLL_CODE4_CAL. (R/W)

Init: 0x88, written by the vendor's PHY init

`get_rf_freq_init()` clears RFPLL_CODE4_OVR, calibrates at 2437 MHz, copies
RFPLL_CODE4_CAL into RFPLL_CODE4_VAL and sets RFPLL_CODE4_OVR. What the 4-bit
code controls is unknown.

Evidence:

- *decompile* S3 `phy_hw_freq.o`, `phy_i2c.o`
- RFPLL_MANUAL_CODE_B8: *decompile* S3 `phy_rfpll.o`

#### Register RFPLL_R5 (0x62:5)

Capacitor code readback, bits 7:0

| Bits | 7:0 |
|---|---|
| Field | RFPLL_CAP_CODE |

**RFPLL_CAP_CODE** Capacitor code readback, bits 7:0. Values: see [Tuning](../../radio/tuning.md#vco-window-and--erange). (RO)

Evidence:

- RFPLL_CAP_CODE: *decompile* S3 `phy_rfpll.o`; *measured*

#### Register RFPLL_R6 (0x62:6)

Calibrated 4-bit code

| Bits | 7:4 | 3:0 |
|---|---|---|
| Field | (unknown) | RFPLL_CODE4_CAL |

**RFPLL_CODE4_CAL** Copied into RFPLL_CODE4_VAL by the vendor. (RO)

Evidence:

- RFPLL_CODE4_CAL: *decompile* S3 `phy_hw_freq.o`, `phy_i2c.o` (as RFPLL_R2)

#### Register RFPLL_R7 (0x62:7)

Capacitor code bit 8 and calibration done

| Bits | 7:3 | 2 | 1 | 0 |
|---|---|---|---|---|
| Field | (unknown) | RFPLL_CAP_CODE_B8 | RFPLL_CAL_DONE | RFPLL_R7_B0 |

**RFPLL_CAP_CODE_B8** Capacitor code readback, bit 8. (RO)

**RFPLL_CAL_DONE** Calibration done; 1 after every tune. `wait_rfpll_cal_end()` polls it every 20 us, 100 times, then prints `error: pll_cal exceeds 2ms!!!`. (RO)

**RFPLL_R7_B0** Unknown; 1 in every read (RFPLL_R7 = 0x03 or 0x07). (RO)

Evidence:

- RFPLL_CAP_CODE_B8: *decompile* S3 `phy_rfpll.o`; *measured*
- RFPLL_CAL_DONE: *decompile* S3 `phy_rfpll.o`; *measured*
- RFPLL_R7_B0: *measured* bench 2026-10-09

#### Register RFPLL_R11 (0x62:11)

Capacitor code source

| Bits | 7 | 6 | 5:0 |
|---|---|---|---|
| Field | (unknown) | RFPLL_CODE_SRC | (unknown) |
| Init | 0 | 1 | 0x8 |

**RFPLL_CODE_SRC** Cleared before each software calibration (`set_rfpll_freq()`), set by `rfpll_cap_init_cal()` before it tries manual codes. Inferred: 0 = code from the calibration engine, 1 = code from RFPLL_MANUAL_CODE and RFPLL_MANUAL_CODE_B8. (R/W)

Init: 0x48, written by the vendor's PHY init

Evidence:

- RFPLL_CODE_SRC: *decompile* S3 `phy_rfpll.o`

#### Register RFPLL_R12 (0x62:12)

VCO window comparator and two unknown status bits

| Bits | 7:4 | 3:2 | 1 | 0 |
|---|---|---|---|---|
| Field | (unknown) | RFPLL_VCO_WINDOW | RFPLL_R12_B1 | RFPLL_R12_B0 |
| Init | 0x0 | 0x0 | 0 | 0 |

**RFPLL_VCO_WINDOW** After calibration: 0 = the VCO inside its tuning window; 1 = target below the window (code pinned at its maximum); 2 = target above it (code 0). Live for the current code: the vendor's `rfpll_cap_correct()` moves the code in steps of 2, up while it reads 1 and down while it reads 2. `esp_sdr_set_freq()` and `esp_sdr_set_freq_offset()` return -ERANGE when it is not 0. Window (PLL): 2193 to 2781 MHz. (RO)

**RFPLL_R12_B1** Unknown; set from about 2700 MHz (PLL) up. (RO)

**RFPLL_R12_B0** Unknown; always 0. (RO)

Init: 0x00, read at 2412 MHz (see [Tuning](../../radio/tuning.md#vco-window-and--erange))

Evidence:

- RFPLL_VCO_WINDOW: *measured* bench 2026-10-09; *working* `lib/esp_sdr/src/esp_sdr.c:78-97, 194-196, 213-215`; *decompile* S3 `phy_rfpll.o`
- RFPLL_R12_B1: *measured* bench 2026-10-09
- RFPLL_R12_B0: *measured* bench 2026-10-09

<!-- svd:end -->

<!-- svd:registers:Analog I2C block 0x63 (RF PLL fractional-N divider) -->

### Analog I2C block 0x63 (RF PLL fractional-N divider)

The S3 sets the PLL frequency through registers 0 and 3 to 5:

`f_PLL = 0.75 * f_xtal * (32 + r3 + r4 / 2^8 + r5 / 2^16)`

With the 40 MHz crystal that is 30 MHz per integer step and about 458 Hz per
LSB. `write_rfpll_sdm()` writes reg 0 = 0x07, regs 3 to 5, then reg 0 = 0x17
(bit 4 presumably loads the word).

| PLL MHz | reg 3 | reg 4 | reg 5 | Decoded |
|---|---|---|---|---|
| 2412 | 0x30 | 0x66 | 0x66 | 30 MHz x 80.4 |
| 2500 | 0x33 | 0x55 | 0x55 | 30 MHz x 83.33 |
| 2700 | 0x3a | 0x00 | 0x00 | 30 MHz x 90 |

Evidence: *decompile* S3 `phy_rfpll.o` (`rfpll_set_freq()`), S3 `phy_rfpll.o`
(`write_rfpll_sdm()`); *measured* bench 2026-10-09: the raw values match the
formula exactly.

The crystal selector of the vendor calls picks the divisor, as on the C6: 1 =
26 MHz, 2 = 32 MHz, anything else = 40 MHz (*decompile* S3 `phy_rfpll.o`).

#### Register RFPLL_SDM_R0 (0x63:0)

Divider word load (presumed)

| Bits | 7:5 | 4 | 3:0 |
|---|---|---|---|
| Field | (unknown) | RFPLL_SDM_LOAD | (unknown) |

**RFPLL_SDM_LOAD** Presumably loads the word: `write_rfpll_sdm()` writes the register as 0x07 before registers 3 to 5 and as 0x17 after them. (R/W)

Evidence:

- RFPLL_SDM_LOAD: *decompile* S3 `phy_rfpll.o` (`write_rfpll_sdm()`)

#### Register RFPLL_SDM_R3 (0x63:3)

Integer part above 32

| Bits | 7:0 |
|---|---|
| Field | RFPLL_SDM_INTEGER |

**RFPLL_SDM_INTEGER** `r3` in the formula above: 30 MHz per step with the 40 MHz crystal. (R/W)

#### Register RFPLL_SDM_R4 (0x63:4)

Fraction, high byte

| Bits | 7:0 |
|---|---|
| Field | RFPLL_SDM_FRAC_H |

**RFPLL_SDM_FRAC_H** `r4` in the formula above, weight 1 / 2^8. (R/W)

#### Register RFPLL_SDM_R5 (0x63:5)

Fraction, low byte

| Bits | 7:0 |
|---|---|
| Field | RFPLL_SDM_FRAC_L |

**RFPLL_SDM_FRAC_L** `r5` in the formula above, weight 1 / 2^16: about 458 Hz per LSB with the 40 MHz crystal. (R/W)

<!-- svd:end -->

<!-- svd:registers:Analog I2C block 0x65 (clock generator, LO 5/6 divider) -->

### Analog I2C block 0x65 (clock generator, LO 5/6 divider)

Register 0 bit 4 (mask 0x10) selects the LO 5/6 divider. The ESP32-C6 has no
block 0x65; its selector is in block 0x62.

- The S3 libphy and librftest objects only read block 0x65 in their debug dump
  (*decompile* S3 `phy_debug.o`).
- Upstream qualifies the selector on the ESP32, S2, S3, C2, C3 and C6 and warns
  that the C5, C61, H2 and S31 lay out their analog blocks differently
  (`modules/lib/esp-sdr/docs/rx-controls.md:102-107`).

#### Register CKGEN_R0 (0x65:0)

LO 5/6 divider select

| Bits | 7:5 | 4 | 3:0 |
|---|---|---|---|
| Field | (unknown) | CKGEN_LO_DIV | (unknown) |

**CKGEN_LO_DIV** 0: the LO is the PLL. 1: LO = PLL / 1.2 (5/6 conversion). One selector feeds both the receive and the transmit mixer. (R/W)

- Change only the bit (read-modify-write). Clear it before the vendor tuning
  call, which calibrates in normal mode; set it after the receive or transmit
  front-end setup.
- Without the select on the transmit side, transmissions in the divider band
  went out at 6/5 of the target.
- The library uses the divider for every frequency below 2210 MHz (PLL at 1.2
  times the LO), upstream only from 1842 MHz.

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr.c:106-108`, `lib/esp_sdr/src/esp_sdr_rx.c:92-95`, `lib/esp_sdr/src/esp_sdr_tx.c:25-26, 77-83` (read-modify-write and order)
- *measured* bench 2026-10-09 (6/5 of the target on transmit)
- `lib/esp_sdr/src/esp_sdr.c:65-76`, `modules/lib/esp-sdr/main/common/rx_lo.h:15-19` (divider band)
- CKGEN_LO_DIV: *upstream* `modules/lib/esp-sdr/main/common/rx_lo.h:47-62`, external-tone tests `modules/lib/esp-sdr/docs/rx-controls.md:76-100`; *measured* on air for receive and transmit (bench 2026-10-09)

<!-- svd:end -->

<!-- svd:registers:Analog I2C block 0x66 (BBPLL) -->

### Analog I2C block 0x66 (BBPLL)

Documented by the HAL. Upstream's never-released `SAMPLE_RATE_PROBE` builds write
`0x66:4[3:2]` (`I2C_BBPLL_DIV_ADC`) around a capture to look for other ADC rates
and record no result (*upstream*
`modules/lib/esp-sdr/main/targets/esp32s3/receiver.c:140-155`). esp_sdr does not
touch the block.

<!-- svd:end -->
