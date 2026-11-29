<!-- svd:registers:Analog I2C block 0x62 (RF PLL) -->

### Analog I2C block 0x62 (RF PLL)

The RF PLL's VCO and its calibration (the S3 has the same block). The library reads
RFPLL_VCO_WINDOW after every tune and drives the LO 5/6 divider through
RFPLL_LO_DIV. The capacitor code is `0x62:5 | 0x62:7[2] << 8` (9 bits; the
vendor clamps to 0x1ff); a higher code means a lower VCO frequency.

Some field meanings come from the S3 vendor code, as the fields and their evidence
say.

Upstream esp-sdr does a manual 512-code search on the ESP32-S2 through the same
fields (RFPLL_MANUAL_CODE, RFPLL_MANUAL_CODE_B8, RFPLL_CODE_SRC, `0x62:0[7]`,
and RFPLL_VCO_WINDOW as the window indication); it does not apply it to the S3 or
the C6 (*upstream* `modules/lib/esp-sdr/main/targets/esp32s2/pll.h:8-36`).

Registers 0 to 18 at 2412 MHz:
`68 bb 8d 61 28 bb 0d 03 80 f0 a0 44 00 00 14 74 07 ff 60` (bench 2026-10-09).
The Init rows below come from this dump.

#### Register RFPLL_R0 (0x62:0)

VCO calibration start

| Bits | 7 | 6 | 5 | 4:0 |
|---|---|---|---|---|
| Field | (unknown) | RFPLL_R0_B6 | RFPLL_CAL_START | (unknown) |
| Init | 0 | 1 | 1 | 0x8 |

**RFPLL_R0_B6** Unknown; toggled around the calibration start (see RFPLL_CAL_START). (R/W)

**RFPLL_CAL_START** `restart_cal()` starts the VCO calibration with a rising edge on this bit while RFPLL_R0_B6 is toggled: the C6 clears RFPLL_R0_B6, pulses this bit and sets RFPLL_R0_B6; the S3 sets it first and clears it after. (WO)

Evidence:

- *decompile* C6 ROM `restart_cal` (0x4000587e), S3 `phy_rfpll.o`; *measured* C6 dump

#### Register RFPLL_R1 (0x62:1)

Manual capacitor code, bits 7:0

| Bits | 7:0 |
|---|---|
| Field | RFPLL_MANUAL_CODE |
| Init | 0xbb |

**RFPLL_MANUAL_CODE** Bits 7:0 of a manual capacitor code. The meaning comes from the S3 vendor code, where `write_pll_cap()` writes the code here. After a tune it holds the low byte of the code in use (on the C6 it reads as RFPLL_R5). (R/W)

Init: 0xbb, the same as RFPLL_R5 (see also [Chip notes](../chips.md#clean-and-stale-registers))

Evidence:

- RFPLL_MANUAL_CODE: *decompile* S3 `phy_rfpll.o`; *measured* C6 dump

#### Register RFPLL_R2 (0x62:2)

Manual code bit 8 and a 4-bit code override

| Bits | 7 | 6:5 | 4 | 3:0 |
|---|---|---|---|---|
| Field | RFPLL_CODE4_OVR | (unknown) | RFPLL_MANUAL_CODE_B8 | RFPLL_CODE4_VAL |
| Init | 1 | 0x0 | 0 | 0xd |

**RFPLL_CODE4_OVR** Cleared before and set after the vendor copies the calibrated 4-bit code into RFPLL_CODE4_VAL (see below). (R/W)

**RFPLL_MANUAL_CODE_B8** Bit 8 of the manual capacitor code, written with RFPLL_MANUAL_CODE. The meaning comes from the S3 vendor code. (R/W)

**RFPLL_CODE4_VAL** The 4-bit code of the override, copied from RFPLL_CODE4_CAL (see below). (R/W)

Init: 0x8d, read with RFPLL_R6 = 0x0d

The 4-bit code override: the S3's `get_rf_freq_init()` clears RFPLL_CODE4_OVR,
calibrates at 2437 MHz, copies RFPLL_CODE4_CAL into RFPLL_CODE4_VAL and sets
RFPLL_CODE4_OVR. What the 4-bit code controls is unknown.

Evidence:

- *decompile* S3 `phy_hw_freq.o` (override sequence); *measured* C6 dump
- RFPLL_MANUAL_CODE_B8: *decompile* S3 `phy_rfpll.o`

#### Register RFPLL_R4 (0x62:4)

Unknown

| Bits | 7:0 |
|---|---|
| Field | (unknown) |
| Init | 0x28 |

Init: 0x28 (40) at every PLL frequency read, 2280 to 2438 MHz

Evidence:

- *measured* bench 2026-10-09

#### Register RFPLL_R5 (0x62:5)

Capacitor code readback, bits 7:0

| Bits | 7:0 |
|---|---|
| Field | RFPLL_CAP_CODE |
| Init | 0xbb |

**RFPLL_CAP_CODE** Bits 7:0 of the capacitor code; bit 8 is RFPLL_CAP_CODE_B8. Values: see [Tuning](../../radio/tuning.md#vco-window-and--erange). (RO)

Evidence:

- RFPLL_CAP_CODE: *decompile* S3 `phy_rfpll.o`; *measured*

#### Register RFPLL_R6 (0x62:6)

Calibrated 4-bit code

| Bits | 7:4 | 3:0 |
|---|---|---|
| Field | (unknown) | RFPLL_CODE4_CAL |
| Init | 0x0 | 0xd |

**RFPLL_CODE4_CAL** The calibrated 4-bit code. The vendor copies it into RFPLL_CODE4_VAL (see RFPLL_R2). (RO)

Evidence:

- RFPLL_CODE4_CAL: *decompile* as RFPLL_R2

#### Register RFPLL_R7 (0x62:7)

Capacitor code bit 8 and calibration done

| Bits | 7:3 | 2 | 1 | 0 |
|---|---|---|---|---|
| Field | (unknown) | RFPLL_CAP_CODE_B8 | RFPLL_CAL_DONE | (unknown) |
| Init | 0x0 | 0 | 1 | 1 |

**RFPLL_CAP_CODE_B8** Bit 8 of the capacitor code readback (see RFPLL_CAP_CODE). (RO)

**RFPLL_CAL_DONE** Calibration done; 1 after every tune. The S3's `wait_rfpll_cal_end()` polls it every 20 us, 100 times, then prints `error: pll_cal exceeds 2ms!!!`. (RO)

Evidence:

- RFPLL_CAP_CODE_B8: *decompile* S3 `phy_rfpll.o`; *measured*
- RFPLL_CAL_DONE: *decompile* S3 `phy_rfpll.o`; *measured*

#### Register RFPLL_R11 (0x62:11)

Capacitor code source

| Bits | 7 | 6 | 5:0 |
|---|---|---|---|
| Field | (unknown) | RFPLL_CODE_SRC | (unknown) |
| Init | 0 | 1 | 0x4 |

**RFPLL_CODE_SRC** Cleared before each software calibration (`set_rfpll_freq()`), set by `rfpll_cap_init_cal()` before it tries manual codes. Inferred: 0 = code from the calibration engine, 1 = code from RFPLL_MANUAL_CODE and RFPLL_MANUAL_CODE_B8. (R/W)

Evidence:

- RFPLL_CODE_SRC: *decompile* C6 ROM `set_rfpll_freq` and `rfpll_cap_init_cal`, S3 `phy_rfpll.o`

#### Register RFPLL_R12 (0x62:12)

VCO window comparator and two unknown status bits

| Bits | 7:4 | 3:2 | 1 | 0 |
|---|---|---|---|---|
| Field | (unknown) | RFPLL_VCO_WINDOW | RFPLL_R12_B1 | RFPLL_R12_B0 |
| Init | 0x0 | 0x0 | 0 | 0 |

**RFPLL_VCO_WINDOW** After calibration: 0 = the VCO inside its tuning window; 1 = target below the window (code pinned at its maximum); 2 = target above it (code 0). Live for the current code: the S3 vendor's `rfpll_cap_correct()` moves the code in steps of 2, up while it reads 1 and down while it reads 2. `esp_sdr_set_freq()` and `esp_sdr_set_freq_offset()` return -ERANGE when it is not 0. Window (PLL): 2140 to 2884 MHz. (RO)

**RFPLL_R12_B1** Unknown; set from about 2700 MHz (PLL) up, on both chips. (RO)

**RFPLL_R12_B0** Unknown; set below about 2412 MHz. (RO)

Evidence:

- RFPLL_VCO_WINDOW: *measured* bench 2026-10-09; *working* `lib/esp_sdr/src/esp_sdr.c:78-97, 194-196, 213-215`; *decompile* S3 `phy_rfpll.o`
- RFPLL_R12_B1: *measured* bench 2026-10-09
- RFPLL_R12_B0: *measured* bench 2026-10-09

#### Register RFPLL_R14 (0x62:14)

Charge pump calibration done and result

| Bits | 7 | 6:5 | 4:0 |
|---|---|---|---|
| Field | RFPLL_CHGP_CAL_DONE | (unknown) | RFPLL_CHGP_CAL_RESULT |
| Init | 0 | 0x0 | 0x14 |

**RFPLL_CHGP_CAL_DONE** Charge pump calibration done (see RFPLL_R15). (RO)

**RFPLL_CHGP_CAL_RESULT** Charge pump calibration result (see RFPLL_R15). (RO)

Evidence:

- *decompile* C6 `libphy.a` `phy_rfpll.o` (`rfpll_chgp_cal`)

#### Register RFPLL_R15 (0x62:15)

Charge pump calibration

| Bits | 7 | 6 | 5 | 4:0 |
|---|---|---|---|---|
| Field | (unknown) | RFPLL_R15_B6 | RFPLL_R15_B5 | RFPLL_CHGP_CODE |
| Init | 0 | 1 | 1 | 0x14 |

**RFPLL_R15_B6** Cleared before the charge pump calibration and set after it (see below). (R/W)

**RFPLL_R15_B5** Pulsed before RFPLL_CHGP_CAL_DONE is polled (see below). (WO)

**RFPLL_CHGP_CODE** Written from the calibration result, min(31, 7r / 6 + 9) (see below). (R/W)

`rfpll_chgp_cal()` clears RFPLL_R15_B6, pulses RFPLL_R15_B5, polls
RFPLL_CHGP_CAL_DONE (20 us, 100 tries), reads r = RFPLL_CHGP_CAL_RESULT, sets
RFPLL_R15_B6 and writes RFPLL_CHGP_CODE = min(31, 7r / 6 + 9). The C6 read
RFPLL_R14 = 0x14 and RFPLL_R15 = 0x74 at 2412 MHz, which this formula does not
produce, so the reading is incomplete or RFPLL_R14 changes later.

Evidence:

- *decompile* C6 `libphy.a` `phy_rfpll.o` (`rfpll_chgp_cal`); *measured* C6 dump

#### Register RFPLL_R16 (0x62:16)

LO 5/6 divider select

| Bits | 7:4 | 3 | 2:0 |
|---|---|---|---|
| Field | (unknown) | RFPLL_LO_DIV | (unknown) |
| Init | 0x0 | 0 | 0x7 |

**RFPLL_LO_DIV** 0: the LO is the PLL. 1: LO = PLL / 1.2 (5/6 conversion). One selector feeds both the receive and the transmit mixer. Mask 0x08; the S3 has the same selector in block 0x65, which the C6 does not have. (R/W)

- Change only the bit (read-modify-write). Clear it before the vendor tuning
  call, which calibrates in normal mode; set it after the receive front-end
  setup.
- The library uses the divider for every frequency below 2210 MHz (PLL at 1.2
  times the LO), upstream only from 1842 MHz.
- A scan of the C6 blob objects found no access to `0x62:16`.
- Upstream qualifies the selector on the ESP32, S2, S3, C2, C3 and C6 and warns
  that the C5, C61, H2 and S31 lay out their analog blocks differently.

Evidence:

- *working* `lib/esp_sdr/src/esp_sdr.c:106-108`, `lib/esp_sdr/src/esp_sdr_rx.c:92-95` (when to clear and set)
- `lib/esp_sdr/src/esp_sdr.c:65-76`, `modules/lib/esp-sdr/main/common/rx_lo.h:15-19` (divider band)
- *decompile*, objdump (no access in the C6 blobs)
- `modules/lib/esp-sdr/docs/rx-controls.md:102-107` (qualified chips)
- RFPLL_LO_DIV: *upstream* `modules/lib/esp-sdr/main/common/rx_lo.h:47-62`, external-tone tests `modules/lib/esp-sdr/docs/rx-controls.md:76-100`; *measured* on air for receive and transmit (bench 2026-10-09)

#### Register RFPLL_R17 (0x62:17)

Unknown

| Bits | 7:0 |
|---|---|
| Field | (unknown) |
| Init | 0xff |

Init: 0xff at 2412 MHz; 0x7e at 2413 MHz

Evidence:

- *measured* C6 dump

#### Register RFPLL_R18 (0x62:18)

Unknown

| Bits | 7:0 |
|---|---|
| Field | (unknown) |
| Init | 0x60 |

Evidence:

- *measured* C6 dump

<!-- svd:end -->
