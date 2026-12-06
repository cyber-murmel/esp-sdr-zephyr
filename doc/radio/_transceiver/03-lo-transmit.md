## Local oscillator

One LO feeds both mixers and the modulator. A crystal clocks a fractional-N RF PLL: a VCO with a capacitor bank, calibrated by the vendor's tuning call, and a sigma-delta divider in the feedback. Below 2210 MHz a 5/6 divider follows the PLL. [Tuning](../tuning.md) explains the frequency plan.

The vendor's tuning call starts the VCO calibration, writes the capacitor code and the divider word. The library sets the 5/6 divider selector. After every tune it reads the VCO's window flag and returns `-ERANGE` when the VCO sits outside its window. The ESP32-C5 has no such flag. A table of measured lock windows gives `-ERANGE` there instead.

The crystal has no register. The library's ppb correction scales the requested PLL frequency in kHz (`esp_sdr_pll_khz()`, [Crystal calibration](../crystal-calibration.md)). API: `esp_sdr_set_freq()` and `esp_sdr_set_freq_offset()`. Also `esp_sdr_set_lo()` and `esp_sdr_set_freq_corr_ppb()`.

:::{dropdown} LO registers per chip
| Chip | Register | Bits | Effect | Written by |
|---|---|---|---|---|
| ESP32-S3, ESP32-C6 | RFPLL_R0 0x62:0 | [5] RFPLL_CAL_START | starts the VCO calibration | vendor tuning call |
| ESP32-S3, ESP32-C6 | RFPLL_R1 0x62:1 | [7:0] RFPLL_MANUAL_CODE | manual capacitor code | vendor tuning call |
| ESP32-S3, ESP32-C6, ESP32-S31 | RFPLL_R12 0x62:12 | [3:2] RFPLL_VCO_WINDOW | VCO inside or outside its window | read by the library after every tune |
| ESP32-S3 | RFPLL_SDM_R3 to R5 0x63:3 to 5 | | the fractional-N word | vendor tuning call |
| ESP32-C6 | RFPLL_SDM_R3 to R6 0x63:3 to 6 | | the fractional-N word | vendor tuning call |
| ESP32-C6 | RFPLL_R14, RFPLL_R15 0x62:14, 0x62:15 | [4:0] | charge pump calibration (*decompile*) | vendor tuning call |
| ESP32-S3 | [CKGEN_R0](../../dev/registers-esp32s3.md#register-ckgen_r0-0x650) 0x65:0 | [4] CKGEN_LO_DIV | 1: LO = PLL / 1.2 | library |
| ESP32-C6 | [RFPLL_R16](../../dev/registers-esp32c6.md#register-rfpll_r16-0x6216) 0x62:16 | [3] RFPLL_LO_DIV | the same; the C6 has no block 0x65 | library |
| ESP32-S3 | I2C_ANA_MST_HOP_CTRL_REG | | the hop engine's table loader ([Tuning](../tuning.md), "Hop engine") | vendor, not used by `esp_sdr` |

The hop engine's address is in [Transceiver registers](../../dev/transceiver-registers.md#local-oscillator-registers).
:::

## Transmit path

### DAC and dump engine

The transmit samples come back from Part 2 ([Transmit](../../samples/transmit.md), [Paced streams](../../samples/paced.md)). They reach the DAC through one of three sources:

- a dump engine that plays an SRAM bank (the S3, the C5, the S31's DAC reader behind `esp_sdr_replay_*()`, and the C6 in principle);
- a TX DC value register that the CPU writes sample by sample (the C6, C5 and S31);
- the vendor's tone generator (the C6 and S31).

The DAC is two 10-bit converters, I/Q. On the S3 it has its own clock: 80 MS/s or 40 MS/s, and no 16 MS/s rate. The C5 and S31 scale the samples by a DAC scale register before the DAC ([Gain](../gain.md), "Level per chip").

API: `esp_sdr_tx_play()` and `esp_sdr_tx_loop_buf()` on the S3. `esp_sdr_tx_paced_start()` on the C6, C5 and S31. `esp_sdr_replay_*()` on the C5 and S31. `esp_sdr_tx_rate_hz()` for the rate. The word layout is in [Samples in and out](../../samples/index.md).

:::{dropdown} Transmit source registers
| Chip | Register | Bits | Effect |
|---|---|---|---|
| ESP32-S3 | [DUMP_DAC_TRIG_REG](../../dev/registers-esp32s3.md#register-dump_dac_trig_reg-0x60033d64) | [31] DUMP_DAC_RUN, [19] DUMP_DAC_TRIGGER, [13:0] COUNT | plays COUNT words of the bank; the trigger held loops |
| ESP32-S3 | DUMP_DAC_TRIG_REG | [15] DUMP_DAC_RATE_80M | 1 selects 80 MS/s, 0 selects 40 MS/s |
| ESP32-S3 | SENSITIVE_INTERNAL_SRAM_USAGE_3_REG | [3:0] | the bank the DAC reads; a switch takes effect mid-pass |
| ESP32-C6 | FE_TONE0_REG, FE_TONE1_REG | [18] EN, [17:10] ATTEN, [9:0] FREQ | the vendor CW tone, which turns the chain on |
| ESP32-C6 | [FE_DAC_SRC_REG](../../dev/registers-esp32c6.md#register-fe_dac_src_reg-0x600a0414) | [1:0] | DAC source: 0 the tone generator (the dump engine plays with 0 too), 3 the data path |
| ESP32-C6 | [FE_TXDC_REG](../../dev/registers-esp32c6.md#register-fe_txdc_reg-0x600a0444) | [9:0] I, [19:10] Q | the TX DC value: the DAC's input, written CPU-paced |
| ESP32-C6 | DUMP_DAC_TRIG_REG | [31] RUN, [19] LOOP, [15] RATE_80M | plays the owned SRAM block; not used by `esp_sdr` |
| ESP32-C5, ESP32-S31 | dump engine and TX DC value | | the same roles as on the C6 |

Addresses: [Transceiver registers](../../dev/transceiver-registers.md#transmit-source-registers).
:::

### Transmit low-pass filter and modulator

The analog low-pass filter of the transmit path sits after the DAC. The S3 has two code pairs, A and B. The C6 probably has the same pairs, and `esp_sdr_tx_set_lpf(a, b)` returns `-ENOTSUP` there. Codes and widths are in [Filters](../filters.md).

The I/Q modulator mixes I/Q with the LO and sums them. No register is known for it, and no source names a TX I/Q correction register on the S3. It takes the LO through the same divider selector as the receive mixers ([Tuning](../tuning.md), "The 5/6 divider").

:::{dropdown} Transmit filter registers
| Chip | Register | Bits | Effect |
|---|---|---|---|
| ESP32-S3 | [BBTOP_R12, BBTOP_R13](../../dev/registers-esp32s3.md#register-bbtop_r12-bbtop_r13-0x6712-0x6713) (0x67:12, 0x67:13) | [5:0] BBTOP_TX_LPF_A | transmit low-pass, pair A |
| ESP32-S3 | BBTOP_R14, BBTOP_R15 (0x67:14, 0x67:15) | [5:0] BBTOP_TX_LPF_B | transmit low-pass, pair B |
| ESP32-C6 | BBTOP_R12 to R15 (0x67:12 to 15) | | probably the transmit pairs, as on the S3 (*decompile*) |
:::

### Transmit gain

What sets the transmit level before the PA depends on the chip:

- The S3 steps through a ladder of gain memory entries, 0 to 17 ([Gain](../gain.md), "TX gain ladder").
- The C6 uses the vendor CW backoff: the `power` argument of `esp_sdr_tx_paced_start()`, 0 to 15, backs off 2 dB a step below 15.
- The C5 scales the samples by a DAC scale, so the level follows samples times scale ([Gain](../gain.md)).
- The S31 sets a tone attenuation in quarter dB, which is the carrier's level.

The C5's step size is {term}`disputed`: one source gives 2 dB steps, while the C5-Zero bench saw no change over steps 0 to 15 ([Gain](../gain.md#level-per-chip)).

API on the S3: `esp_sdr_tx_set_gain()`. On the C6: the `power` argument of `esp_sdr_tx_paced_start()`. On the S31: the attenuation of `esp_sdr_tx_tone_start()`.

:::{dropdown} Transmit gain registers
| Chip | Register or call | Bits | Effect |
|---|---|---|---|
| ESP32-S3 | TX gain memory slot 0, through librftest `force_tx_gain()` | | gain index and baseband gain code of one ladder step |
| ESP32-S3 | FE_TX_CTRL_REG | [17:10] FE_TX_GAIN_INDEX, [25:18] FE_BASE_INDEX | the gain memory index in use; slot 0 applies only while FE_BASE_INDEX reads 0 |
| ESP32-C6 | [FE_PWR_INDEX_REG](../../dev/registers-esp32c6.md#register-fe_pwr_index_reg-0x600a0410) | [23] force, [21:16] index | written by the vendor's `force_txon_mode()`, not by the library |
| ESP32-C6 | vendor CW backoff, through `esp_phy_wifi_tx_tone()` | | a backoff of 8 quarter dB a step (`lib/esp_sdr/src/esp_sdr_paced.c`) |
| ESP32-C5 | DAC scale | [23:8] | the level follows samples times scale |
:::

### PA

The power amplifier is the output stage before the T/R switch. No PA register is known on any chip. On the S3 the vendor's `rom_pbus_xpd_tx_on(1)` (ROM) powers the transmit analog chain, and the forced-on bit of [Antenna and T/R switch](#antenna-and-tr-switch) keeps it on. The C6's vendor CW tone turns the chain on. API: `esp_sdr_tx_play()` on the S3, `esp_sdr_tx_paced_start()` on the C6.

:::{dropdown} PA-side registers
| Chip | Register or call | Bits | Effect |
|---|---|---|---|
| ESP32-S3 | analog block 0x6b `i2c_txrf` | | 12 registers, vendor name only, not touched |
| ESP32-C6 | FE_FORCE_REG | [11:10] FE_TX_FORCE, [17:16] FE_TX_CLK | no PA register known |
:::
