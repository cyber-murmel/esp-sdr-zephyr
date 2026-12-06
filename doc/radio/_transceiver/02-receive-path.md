## Receive path

### Antenna and T/R switch

One antenna pin serves both directions. No chip has a known register for a discrete T/R switch. The radio switches by forcing the receive or the transmit chain on.

On the S3 one bit forces transmit on. Without it the MAC never enables transmit unless a frame is in flight, so the library clears it at receive setup. On the C6 the vendor's chain and clock calls write force pairs for both directions. The S3 and C6 also turn a chain on through vendor calls with the MAC idle ([Vendor PHY](../../dev/vendor-phy.md)).

API: `esp_sdr_init()`, and `esp_sdr_set_turnaround()` for the switch between the directions ([Transmit](../../samples/transmit.md)).

:::{dropdown} Switch registers per chip
| Chip | Register | Bits | Effect |
|---|---|---|---|
| ESP32-S3 | [FE_TX_CTRL_REG](../../dev/registers-esp32s3.md#register-fe_tx_ctrl_reg-0x60006000) | [1] FE_FORCE_TXON | 1 forces TX on; `force_txon_mode(0, 0, 0)` clears it at receive setup, `force_txon_mode(1, 0, 0)` sets it for transmit |
| ESP32-C6 | [FE_FORCE_REG](../../dev/registers-esp32c6.md#register-fe_force_reg-0x600a0910) | [9:8] RX, [11:10] TX, [15:14] RX clock, [17:16] TX clock | force pairs written by the vendor's chain and clock calls, such as `force_txon()` and `set_rxclk_en()` (*decompile*) |

Addresses: [Transceiver registers](../../dev/transceiver-registers.md#front-end-control).
:::

### Board antenna selection

The library does not drive a board's antenna switch. The board files do.

- The C5-Zero's RF switch hangs on GPIO26, with a 200 kOhm pull-down. While the pin floats it selects the chip antenna.
- `CONFIG_WAVESHARE_ESP32C5_ZERO_EXT_ANTENNA` drives the pin high at boot (`board.c`) and selects the U.FL. `CONFIG_XIAO_ESP32C6_EXT_ANTENNA` does the same on the XIAO C6.
- The `capture` and `rfprobe` commands set it for the coax bench.

The antenna changes the ambient Wi-Fi level a lot: the chip antenna clips, the U.FL on coax stays at most -16 dBFS (M, [antenna bench](../../dev/chips.md#esp32-c5-zero-antenna-bench)).

### LNA, mixers and low-pass filter

The LNA is the first gain stage. No chip has a known register for it, and the library never writes its analog block. The receive gain is one index into a calibrated PHY gain table, so how it splits across the LNA, the mixers and the baseband stages is not known.

The two mixers bring the RF signal down to I/Q with the LO. No register is known for them. Both mixers take the LO through one divider selector, shared with the transmit path ([Local oscillator](#local-oscillator)).

The analog low-pass filter on I/Q sits before the ADC. It sets how wide a band reaches the ADC. Where no digital filter follows, it is the only filter before a lower sample rate ([Filters](../filters.md)). One capacitor code per channel sets it: a larger code is narrower. The ESP32 uses seven bits, the others six.

API for the LO: `esp_sdr_set_freq()`. API for the filter: `esp_sdr_rx_set_lpf()`, `esp_sdr_rx_set_bandwidth()` and `esp_sdr_set_channel_bw()`.

:::{dropdown} LNA, mixer and low-pass registers
The first baseband block already has separate I/Q codes, so the 90 degree split is inferred at the RF mixer. The analog I2C block 0x67 (BBTOP) holds them:

| Chip | BBTOP register for I | for Q | Bits | Effect |
|---|---|---|---|---|
| ESP32-S3, ESP32-C6, ESP32-S31 | BBTOP_R4 (0x67:4) | BBTOP_R5 (0x67:5) | [5:0] BBTOP_RX_LPF | capacitor code, larger is narrower |
| ESP32-S3 | BBTOP_R6 (0x67:6) | BBTOP_R7 (0x67:7) | [5:0] BBTOP_CAP2 | second pair, probably a second stage; the library leaves it alone |
| ESP32-C5 | 0x67:6 | 0x67:7 | [5:0] | low-pass codes (`lib/esp_sdr/src/esp_sdr_priv.h`) |
| ESP32 | 0x67:1 | 0x67:2 | [6:0] | low-pass codes, seven bits |

Fields: [ESP32-S3 registers](../../dev/registers-esp32s3.md#register-bbtop_r4-bbtop_r5-0x674-0x675), [ESP32-C6 registers](../../dev/registers-esp32c6.md#register-bbtop_r4-bbtop_r5-0x674-0x675). The S3 vendor debug dump names block 0x64 `i2c_rfrx` (11 registers). Reading it as the receive RF block (the LNA's) comes from the name alone, and `esp_sdr` never writes block 0x64.
:::

### Baseband amplifier and AGC

The variable gain before the ADC is set by one gain index. The library forces it, or leaves it to the hardware AGC ([Gain](../gain.md)). The register layout is the same on every chip: the index, a force bit and the largest calibrated index.

The library forces the index through a vendor call ([Vendor PHY](../../dev/vendor-phy.md)). On the ESP32 it writes the register directly. The S31 also has registers for the AGC's start index and threshold index (see [Gain](../gain.md), "AGC idles high").

API: `esp_sdr_rx_set_gain()` takes an index or `ESP_SDR_RX_GAIN_AUTO`. Read it back with `esp_sdr_rx_get_gain()` and `esp_sdr_rx_gain_max()`.

:::{dropdown} AGC register layout
The vendor calls are `force_rx_gain()` on the S3, C6 and C5, and `phy_force_rx_gain()` on the S31.

AGC_FORCE_REG, the same on every chip: [31:24] the index, [23] the force (1 holds the index, 0 hands the gain to the AGC), [14:8] the largest calibrated index. The C6 call `force_rx_gain()` writes only this register. The S31's AGC_INIT_REG holds the start index in bits 8:2, and AGC_THRESH_REG the threshold index in bits 24:18.

Addresses per chip: [Transceiver registers](../../dev/transceiver-registers.md#agc-registers). The S3 and C6 fields are on [ESP32-S3 registers](../../dev/registers-esp32s3.md#register-agc_force_reg-0x6001c02c) and [ESP32-C6 registers](../../dev/registers-esp32c6.md#register-agc_force_reg-0x600a702c).
:::

### ADC

Two 10-bit converters, I/Q, run at a native 80 MS/s. No register is known for the converters. The library only turns their clock on, so the engine sees live ADC data. The S3 has a documented ADC clock divider, which upstream probed for other rates without a result and `esp_sdr` leaves alone.

API: `esp_sdr_rx_rate_hz()`. The layout of the sample words is in [Samples in and out](../../samples/index.md).

:::{dropdown} ADC clock calls
| Chip | Register or call | Effect |
|---|---|---|
| ESP32-S3 | `rom_set_rxclk_en(1)` | receive clock on |
| ESP32-S3 | I2C_BBPLL_DIV_ADC 0x66:4[3:2] | the ADC clock divider, documented by the HAL |
| ESP32-C6 | `set_rxclk_en(1)`; FE_FORCE_REG [15:14] FE_RX_CLK | receive clock on |
:::

### Digital edge

Behind the ADC the samples leave the analog radio and enter the engines of Part 2, [Samples in and out](../../samples/index.md).

- The S3 reaches 40 MS/s through the radio's decimation filter ([Filters](../filters.md)) and 16 MS/s on a separate path. A dump engine captures one-shot or circular, and a one-hot bank selector hands a 64 KiB SRAM bank to it.
- The C6 captures at 80 MS/s; 40 MS/s is disputed (dropdown below). Its IQ estimator sums the 80 MHz samples in hardware for paced receive, and a one-hot selector hands a 128 KiB block to the dump engine.

API: `esp_sdr_rx_capture()` takes a rate argument. Also `esp_sdr_rx_capture_bank()`. For paced and gapless receive: `esp_sdr_rx_paced_start()`, `esp_sdr_gapless_run()`.

:::{dropdown} Digital-edge registers
| Chip | Block | Register and bits | Effect |
|---|---|---|---|
| ESP32-S3 | decimation filter | [DUMP_CTRL_REG](../../dev/registers-esp32s3.md#register-dump_ctrl_reg-0x60033d5c) [15] DUMP_RATE_40M, [16] DUMP_RATE_16M | 40 MS/s through the decimation filter; 16 MS/s a separate path |
| ESP32-S3 | dump engine | DUMP_CTRL_REG [31] RUN, [19] TRIGGER; DUMP_WRITE_INDEX_REG; DUMP_CONFIG_REG | one-shot or circular capture; the lane selectors |
| ESP32-S3 | SRAM bank | SENSITIVE_INTERNAL_SRAM_USAGE_3_REG [3:0] SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE | one-hot: hands a 64 KiB bank to the engine |
| ESP32-C6 | IQ estimator | FE_IQE_CTRL0_REG, FE_IQE_CTRL1_REG | sums the 80 MHz I/Q in hardware (paced receive) |
| ESP32-C6 | dump engine | [DUMP_CTRL_REG](../../dev/registers-esp32c6.md#register-dump_ctrl_reg-0x600a9004) [31] RUN, [19] TRIGGER, [18] DONE | captures into the owned block |
| ESP32-C6 | SRAM block | HP_SYSTEM_SRAM_USAGE_CONF_REG [11:8] | one-hot: hands a 128 KiB block to the engine |

Addresses: [Transceiver registers](../../dev/transceiver-registers.md#digital-edge-registers). The diagram abbreviates the S3 bank field as `MAC_DUMP_USAGE`.
:::

:::{dropdown} Why the C6 receive rate differs between sources
The C6 register page says DUMP_CTRL_REG has no rate field, so receive runs at 80 MS/s only, and the rate list in `include/esp_sdr/esp_sdr.h` agrees. The code comment on `DUMP_CTRL_40MSPS` says the S3's rate bit 15 works on the C6 too, and the gapless ring's half rate uses it. The C6 diagram marks the bit "(code; doc: 80 only)". The bench numbers behind the comment are in [Transceiver registers](../../dev/transceiver-registers.md#esp32-c6-receive-rate-sources).
:::
