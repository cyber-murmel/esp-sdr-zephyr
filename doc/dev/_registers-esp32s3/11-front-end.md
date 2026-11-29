<!-- svd:registers:Front end -->

### Front end

The FE block, `DR_REG_FE_BASE` 0x60006000: the HAL has the base, no registers.

#### Register FE_TX_CTRL_REG (0x60006000)

Force TX on and the TX gain memory index

| Bits | 31:26 | 25:18 | 17:10 | 9:2 | 1 | 0 |
|---|---|---|---|---|---|---|
| Field | (unknown) | FE_BASE_INDEX | FE_TX_GAIN_INDEX | (unknown) | FE_FORCE_TXON | (unknown) |

**FE_BASE_INDEX** Base index, read by `force_txon_mode()` and by the tone generator. (R/W)

**FE_TX_GAIN_INDEX** TX gain memory index (inferred). `force_txon_mode(en, mode, ofs)` writes `(ofs + (mode ? 16 : 0) + bits[25:18]) & 0xff`; the tone generator writes `bits[25:18] + 9`. (R/W)

**FE_FORCE_TXON** Force TX on. Without a frame in flight the MAC never enables the transmitter; `force_txon_mode(1, ...)` sets the bit, `(0, ...)` clears it, the vendor tone generator does the same. Without it only a spur near -6 MHz leaks; with it a tone stands 35 to 37 dB over the TX-off noise. (R/W)

The library calls `force_txon_mode(1, 0, 0)` and `force_tx_gain()`, which writes
gain memory slot 0. That this is the slot the front end then uses holds only
while FE_BASE_INDEX reads 0; the code does not check it.

Evidence:

- `lib/esp_sdr/src/esp_sdr_priv.h:165-170` (slot 0)
- FE_BASE_INDEX: *decompile*
- FE_TX_GAIN_INDEX: *decompile* S3 `phy_test.o`, `phy_feature.o`
- FE_FORCE_TXON: *measured* bench 2026-10-05; *working* `lib/esp_sdr/src/esp_sdr_tx.c:84-87`, `lib/esp_sdr/src/esp_sdr_rx.c:84-86`; *decompile* S3 `phy_test.o`, `phy_feature.o`

#### Register FE_R100_REG (0x60006100)

Unknown; bits 18:16 listed by upstream's filter probe

| Bits | 31:19 | 18:16 | 15:0 |
|---|---|---|---|
| Field | (unknown) | FE_B18_16 | (unknown) |

**FE_B18_16** Unknown; listed by upstream's filter probe. Could not be written from the shell (`devmem`). (RO)

Evidence:

- FE_B18_16: *measured* bench 2026-10-06; *speculative* `modules/lib/esp-sdr/main/diagnostics/filter_probe.h:19-20`

#### Register FE_R110_REG (0x60006110)

Unknown; written by `force_txon_mode()` and `bt_rx_force(0)`

| Bits | 31:14 | 13:12 | 11:10 | 9:8 | 7:0 |
|---|---|---|---|---|---|
| Field | (unknown) | FE_B13_12 | (unknown) | FE_B9_8 | (unknown) |

**FE_B13_12** 3 when `force_txon_mode()`'s mode is not 0, else 0. (R/W)

**FE_B9_8** Stepped 0x200, 0x300, 0 (2, 3 and 0 in the field) by `bt_rx_force(0)`, which `force_rx_gain(force, index, 0)` calls (see AGC_FORCE_REG). (R/W)

Evidence:

- FE_B13_12: *decompile* S3 `phy_test.o`
- FE_B9_8: *decompile* S3 `phy_test.o`

#### Register FE_IQ_EST_CONF0_REG (0x60006140)

IQ estimator configuration; lead, not tried

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

The vendor's `ram_iq_est_enable()` configures the IQ estimator in
FE_IQ_EST_CONF0_REG and FE_IQ_EST_CONF1_REG (count up to 0x7fff); its done flag
is FE_IQ_EST_DONE. It gives power, DC and a quadrature correlation against the
transmit tone generator, work it could take off the CPU.

Evidence:

- *decompile* S3 `libphy.a`

#### Register FE_IQ_EST_CONF1_REG (0x60006144)

IQ estimator configuration; lead, not tried

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

Configured together with FE_IQ_EST_CONF0_REG; see there.

Evidence:

- *decompile* S3 `libphy.a`

#### Register FE_R174_REG (0x60006174)

IQ estimator done flag; lead, not tried

| Bits | 31:17 | 16 | 15:0 |
|---|---|---|---|
| Field | (unknown) | FE_IQ_EST_DONE | (unknown) |

**FE_IQ_EST_DONE** Done flag of the IQ estimator (see FE_IQ_EST_CONF0_REG). (RO)

Evidence:

- FE_IQ_EST_DONE: *decompile* S3 `libphy.a`

<!-- svd:end -->

<!-- svd:registers:Baseband -->

### Baseband

Leads, none tried: a spur notch and CCA busy counters that could take work off
the CPU.

#### Register BB_SPUR_NOTCH0_REG (0x6001d014)

Spur notch; lead, not tried

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

The spur notch is at BB_SPUR_NOTCH0_REG and BB_SPUR_NOTCH1_REG.

Evidence:

- *decompile* S3 `libphy.a`

#### Register BB_SPUR_NOTCH1_REG (0x6001d018)

Spur notch; lead, not tried

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

See BB_SPUR_NOTCH0_REG.

Evidence:

- *decompile* S3 `libphy.a`

#### Register BB_CCA_BUSY_CNT0_REG, BB_CCA_BUSY_CNT1_REG, BB_CCA_BUSY_CNT2_REG (0x6001d058, 0x6001d05c, 0x6001d060)

CCA busy counters; lead, not tried

| Bits | 31:0 |
|---|---|
| Field | (unknown) |

With AGC_RSSI, candidates for 802.15.4 energy detection and CCA.

Evidence:

- *decompile* S3 `libphy.a`

<!-- svd:end -->

<!-- svd:registers:USB PHY select -->

### USB PHY select

#### Register RTC_CNTL_USB_CONF_REG (0x60008120)

USB PHY select; documented, descriptions empty

| Bits | 31:21 | 20 | 19 | 18:0 |
|---|---|---|---|---|
| Field | (unknown) | RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL | (documented) |

**RTC_CNTL_SW_HW_USB_PHY_SEL** 1: software drives the USB PHY mux. (R/W)

**RTC_CNTL_SW_USB_PHY_SEL** 1: internal PHY to USB OTG. 0: to USB-Serial-JTAG. (R/W)

The OTG driver sets both fields and they survive a software reset; the
consequence is in [Applications](../../apps/index.md#test-boot-and-revert).

Evidence:

- `modules/hal/espressif/components/soc/esp32s3/register/soc/rtc_cntl_reg.h:3071-3083`; mapping in `modules/hal/espressif/components/esp_hal_usb/esp32s3/include/hal/usb_wrap_ll.h:55-66`
- *measured*, bench 2026-10-09 (survive a software reset)

<!-- svd:end -->
