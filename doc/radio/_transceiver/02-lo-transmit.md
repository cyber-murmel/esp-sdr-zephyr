## Local oscillator

One LO feeds both mixers. A crystal clocks a fractional-N RF PLL: a VCO with a capacitor bank,
calibrated by the vendor's tuning call, and a sigma-delta divider in the feedback. Below 2210 MHz a
5/6 divider follows the PLL. [Tuning](../tuning.md) explains the frequency plan.

| Chip | Register | Bits | Effect | Written by |
|---|---|---|---|---|
| ESP32-S3, ESP32-C6 | RFPLL_R0 0x62:0 | [5] RFPLL_CAL_START | starts the VCO calibration | vendor tuning call |
| ESP32-S3, ESP32-C6 | RFPLL_R1 0x62:1 | [7:0] RFPLL_MANUAL_CODE | manual capacitor code | vendor tuning call |
| ESP32-S3, ESP32-C6, ESP32-S31 | RFPLL_R12 0x62:12 | [3:2] RFPLL_VCO_WINDOW | VCO inside or outside its window | read by the library after every tune: `-ERANGE` |
| ESP32-S3 | RFPLL_SDM_R3 to R5 0x63:3 to 5 | | the fractional-N word | vendor tuning call |
| ESP32-C6 | RFPLL_SDM_R3 to R6 0x63:3 to 6 | | the fractional-N word | vendor tuning call |
| ESP32-C6 | RFPLL_R14, RFPLL_R15 0x62:14, 0x62:15 | [4:0] | charge pump calibration (*decompile*) | vendor tuning call |
| ESP32-S3 | [CKGEN_R0](../../dev/registers-esp32s3.md#register-ckgen_r0-0x650) 0x65:0 | [4] CKGEN_LO_DIV | 1: LO = PLL / 1.2 | library |
| ESP32-C6 | [RFPLL_R16](../../dev/registers-esp32c6.md#register-rfpll_r16-0x6216) 0x62:16 | [3] RFPLL_LO_DIV | the same; the C6 has no block 0x65 | library |
| ESP32-S3 | I2C_ANA_MST_HOP_CTRL_REG 0x6000e0c4 | | the hop engine's table loader ([Tuning](../tuning.md), "Hop engine") | vendor, not used by `esp_sdr` |

The crystal has no register: the library's ppb correction scales the requested PLL frequency in kHz
(`esp_sdr_pll_khz()`; [Crystal calibration](../crystal-calibration.md)). API: `esp_sdr_set_freq()`,
`esp_sdr_set_freq_offset()`, `esp_sdr_set_lo()`, `esp_sdr_set_freq_corr_ppb()`.

## Transmit path

### dump engine

The transmit samples come back from Part 2 ([Transmit](../../samples/transmit.md),
[Paced streams](../../samples/paced.md)) through one of three sources: a dump engine that plays an SRAM
bank, a TX DC value register the CPU writes sample by sample, or the vendor's tone generator.

| Chip | Register | Bits | Effect |
|---|---|---|---|
| ESP32-S3 | [DUMP_DAC_TRIG_REG](../../dev/registers-esp32s3.md#register-dump_dac_trig_reg-0x60033d64) 0x60033d64 | [31] DUMP_DAC_RUN, [19] DUMP_DAC_TRIGGER, [13:0] COUNT | plays COUNT words of the bank; the trigger held loops |
| ESP32-S3 | SENSITIVE_INTERNAL_SRAM_USAGE_3_REG 0x600c101c | [3:0] | the bank the DAC reads; a switch takes effect mid-pass |
| ESP32-C6 | FE_TONE0_REG, FE_TONE1_REG 0x600a0420, 0x600a0424 | [18] EN, [17:10] ATTEN, [9:0] FREQ | the vendor CW tone, which turns the chain on |
| ESP32-C6 | [FE_DAC_SRC_REG](../../dev/registers-esp32c6.md#register-fe_dac_src_reg-0x600a0414) 0x600a0414 | [1:0] | DAC source: 0 the tone generator (the dump engine plays with 0 too), 3 the data path |
| ESP32-C6 | [FE_TXDC_REG](../../dev/registers-esp32c6.md#register-fe_txdc_reg-0x600a0444) 0x600a0444 | [9:0] I, [19:10] Q | the TX DC value: the DAC's input, written CPU-paced |
| ESP32-C6 | DUMP_DAC_TRIG_REG 0x600a900c | [31] RUN, [19] LOOP, [15] RATE_80M | plays the owned SRAM block; not used by `esp_sdr` |
| ESP32-C5 | 0x600a900c; 0x600a0c08 | | dump engine; TX DC value |
| ESP32-S31 | 0x2010900c; 0x20100c08 | | DAC reader; TX DC value |

API: `esp_sdr_tx_play()` and `esp_sdr_tx_loop_buf()` on the S3; `esp_sdr_tx_paced_start()` on the
C6, C5 and S31; `esp_sdr_replay_*()` on the C5 and S31.

### DAC

Two 10-bit converters, I/Q.

- On the S3 the DAC has its own clock: DUMP_DAC_TRIG_REG [15] DUMP_DAC_RATE_80M selects 80 MS/s (1)
  or 40 MS/s (0). There is no 16 MS/s DAC rate.
- The C5 and S31 scale the samples by a DAC scale register before the DAC ([Gain](../gain.md),
  "Level per chip").

API: `esp_sdr_tx_rate_hz()`. The transmit word layout is in [Samples in and out](../../samples/index.md).

### Transmit low-pass filter

The analog low-pass filter of the transmit path, after the DAC.

| Chip | Register | Bits | Effect |
|---|---|---|---|
| ESP32-S3 | [BBTOP_R12, BBTOP_R13](../../dev/registers-esp32s3.md#register-bbtop_r12-bbtop_r13-0x6712-0x6713) (0x67:12, 0x67:13) | [5:0] BBTOP_TX_LPF_A | transmit low-pass, pair A |
| ESP32-S3 | BBTOP_R14, BBTOP_R15 (0x67:14, 0x67:15) | [5:0] BBTOP_TX_LPF_B | transmit low-pass, pair B |
| ESP32-C6 | BBTOP_R12 to R15 (0x67:12 to 15) | | probably the transmit pairs, as on the S3 (*decompile*) |

API: `esp_sdr_tx_set_lpf(a, b)`, which returns `-ENOTSUP` on the C6. Codes and widths are in
[Filters](../filters.md).

### I/Q modulator

The modulator mixes I/Q with the LO and sums them. No register is known for it, and no source
names a TX I/Q correction register on the S3. It takes the same LO as the receive mixers, through
the same divider selector ([Tuning](../tuning.md), "The 5/6 divider"). API: `esp_sdr_set_freq()`.

### Transmit gain

What sets the transmit level before the PA: a gain memory step on the S3, a backoff, a DAC scale or
an attenuation on the others.

| Chip | Register or call | Bits | Effect |
|---|---|---|---|
| ESP32-S3 | TX gain memory slot 0, through librftest `force_tx_gain()` | | gain index and baseband gain code of one ladder step ([Gain](../gain.md), "TX gain ladder") |
| ESP32-S3 | FE_TX_CTRL_REG 0x60006000 | [17:10] FE_TX_GAIN_INDEX, [25:18] FE_BASE_INDEX | the gain memory index in use; slot 0 applies only while FE_BASE_INDEX reads 0 |
| ESP32-C6 | [FE_PWR_INDEX_REG](../../dev/registers-esp32c6.md#register-fe_pwr_index_reg-0x600a0410) 0x600a0410 | [23] force, [21:16] index | written by the vendor's `force_txon_mode()`, not by the library |
| ESP32-C6 | vendor CW backoff, through `esp_phy_wifi_tx_tone()` | | the `power` argument of `esp_sdr_tx_paced_start()`, 0 to 15: a backoff of 8 quarter dB (2 dB) a step below 15 (`lib/esp_sdr/src/esp_sdr_paced.c`) |
| ESP32-C5 | DAC scale 0x600a0c04 | [23:8] | the level follows samples times scale ([Gain](../gain.md)) |
| ESP32-S31 | tone attenuation | | quarter dB, the carrier's level ([Gain](../gain.md)) |

API:

- `esp_sdr_tx_set_gain()` with steps 0 to 17 on the S3.
- The `power` argument of `esp_sdr_tx_paced_start()` on the C6. On the C5 the
  [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) README gives the same 2 dB steps, while on
  the C5-Zero bench steps 0 to 15 gave the same level ([Gain](../gain.md#level-per-chip)).
- The attenuation of `esp_sdr_tx_tone_start()` on the S31.

### PA

The output stage before the T/R switch.

| Chip | Register or call | Bits | Effect |
|---|---|---|---|
| ESP32-S3 | FE_TX_CTRL_REG 0x60006000 | [1] FE_FORCE_TXON | see [Antenna and T/R switch](#antenna-and-tr-switch) |
| ESP32-S3 | `rom_pbus_xpd_tx_on(1)` (ROM) | | powers the transmit analog chain |
| ESP32-S3 | analog block 0x6b `i2c_txrf` | | 12 registers, vendor name only, not touched |
| ESP32-C6 | FE_FORCE_REG 0x600a0910 | [11:10] FE_TX_FORCE, [17:16] FE_TX_CLK | no PA register known; the vendor CW turns the chain on |

API: `esp_sdr_tx_play()` on the S3, `esp_sdr_tx_paced_start()` on the C6.
