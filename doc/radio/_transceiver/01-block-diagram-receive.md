## Block diagram

One diagram per chip, in tabs. The ESP32-S3 and ESP32-C6 have register pages behind them; the
other three draw on the library's code and [Chip notes](../../dev/chips.md), so more of their blocks
are dashed.

::::{tab-set}

:::{tab-item} ESP32-S3
![ESP32-S3 transceiver](transceiver-esp32s3.svg)
:::

:::{tab-item} ESP32-C6
![ESP32-C6 transceiver](transceiver-esp32c6.svg)
:::

:::{tab-item} ESP32-C5
![ESP32-C5 transceiver](transceiver-esp32c5.svg)
:::

:::{tab-item} ESP32-S31
![ESP32-S31 transceiver](transceiver-esp32s31.svg)
:::

:::{tab-item} ESP32
![ESP32 transceiver](transceiver-esp32.svg)
:::

::::

### Reading the diagram

- Red labels are the receive path, blue the transmit path, green the shared parts (T/R switch, LO).
- A solid block has a known register; a dashed block is inferred, with no register known.
- A grey box lists the registers that influence its block: name, location (peripheral address or
  analog I2C `block:reg`), bits and effect.
- Purple text names the `esp_sdr` call that drives the block.
- The register names, the `block:reg` notation and the confidence words (*measured*, *working*,
  *upstream*, *decompile*, *speculative*) follow the register pages; their "How to read this page"
  explains them ([ESP32-S3 registers](../../dev/registers-esp32s3.md),
  [ESP32-C6 registers](../../dev/registers-esp32c6.md)).

### The diagrams

`doc/radio/transceiver.py` generates one SVG per chip (ESP32-S3, ESP32-C6, ESP32-C5, ESP32-S31,
ESP32) from its tables of blocks, wires and register boxes. Edit the tables and run
`python3 doc/radio/transceiver.py`, which writes the SVGs next to it. With `--check` it exits 1
when a committed SVG differs from what it would write.

## Receive path

### Antenna and T/R switch

One antenna pin serves both directions. No discrete T/R switch register is known on any chip: the
radio switches by forcing the receive or the transmit chain on.

| Chip | Register or call | Bits | Effect |
|---|---|---|---|
| ESP32-S3 | [FE_TX_CTRL_REG](../../dev/registers-esp32s3.md#register-fe_tx_ctrl_reg-0x60006000) 0x60006000 | [1] FE_FORCE_TXON | 1 forces TX on: without a frame in flight the MAC never enables TX; `force_txon_mode(0, 0, 0)` clears it at receive setup, `force_txon_mode(1, 0, 0)` sets it for transmit |
| ESP32-S3, ESP32-C6 | pbus calls in ROM and libphy | | turn the receive or transmit chain on with the MAC idle ([Vendor PHY functions](#vendor-phy-functions)) |
| ESP32-C6 | [FE_FORCE_REG](../../dev/registers-esp32c6.md#register-fe_force_reg-0x600a0910) 0x600a0910 | [9:8] RX, [11:10] TX, [15:14] RX clock, [17:16] TX clock | force pairs written by the vendor's chain and clock calls, such as `force_txon()` and `set_rxclk_en()` (*decompile*) |

API: `esp_sdr_init()`, and `esp_sdr_set_turnaround()` for the switch between the directions
([Transmit](../../samples/transmit.md)).

#### Board antenna selection

The library does not drive a board's antenna switch; the board files do.

- The C5-Zero's RF switch hangs on GPIO26, with a 200 kOhm pull-down: the chip antenna while the
  pin floats.
- `CONFIG_WAVESHARE_ESP32C5_ZERO_EXT_ANTENNA` drives the pin high at boot (`board.c`), which
  selects the U.FL, as `CONFIG_XIAO_ESP32C6_EXT_ANTENNA` does on the XIAO C6.
- `capture` and `rfprobe` set it for the coax bench.

Ambient Wi-Fi on the C5-Zero at gain 60 over 2412 to 2472 MHz:

| GPIO26 | Antenna | Ambient Wi-Fi |
|---|---|---|
| low | chip antenna | up to -1 dBFS (clipping) |
| high | U.FL on coax | at most -16 dBFS |
| high | U.FL open | at most -30 dBFS |

### LNA

The first gain stage. No register is known for it on any chip. The S3 vendor debug dump names
analog block 0x64 `i2c_rfrx` (11 registers); reading it as the receive RF block comes from the
name alone, and `esp_sdr` never touches it.

The receive gain is one index into a calibrated PHY gain table (AGC_FORCE_REG, below). How that
index splits across the LNA, the mixer and the baseband stages is not known. API:
`esp_sdr_rx_set_gain()`.

### I/Q mixers

The mixers bring the RF signal down to I and Q with the LO. No register is known for the mixers or
for the 90 degree split. The split is inferred at the RF mixer, because the first baseband block
already has separate I and Q codes:

| Chip | BBTOP register for I | for Q |
|---|---|---|
| ESP32-S3, ESP32-C6, ESP32-S31 | 0x67:4 | 0x67:5 |
| ESP32-C5 | 0x67:6 | 0x67:7 |
| ESP32 | 0x67:1 | 0x67:2 |

Both mixers take the LO through one divider selector, shared with the transmit path
([Local oscillator](#local-oscillator)). API: `esp_sdr_set_freq()`.

### Receive low-pass filter

The analog filter on I and Q before the ADC. It sets how wide a band reaches the ADC; where no
digital filter follows, it is the only filter before a lower sample rate ([Filters](../filters.md)).

| Chip | Register | Bits | Effect |
|---|---|---|---|
| ESP32-S3, ESP32-C6, ESP32-S31 | BBTOP_R4, BBTOP_R5 (0x67:4, 0x67:5) | [5:0] BBTOP_RX_LPF | I and Q capacitor code, larger is narrower |
| ESP32-S3 | BBTOP_R6, BBTOP_R7 (0x67:6, 0x67:7) | [5:0] BBTOP_CAP2 | second capacitor pair, probably a second receive stage; the library leaves it alone |
| ESP32-C5 | 0x67:6, 0x67:7 | [5:0] | I and Q low-pass codes (`lib/esp_sdr/src/esp_sdr_priv.h`) |
| ESP32 | 0x67:1, 0x67:2 | [6:0] | I and Q low-pass codes, seven bits |

Fields: [ESP32-S3 registers](../../dev/registers-esp32s3.md#register-bbtop_r4-bbtop_r5-0x674-0x675),
[ESP32-C6 registers](../../dev/registers-esp32c6.md#register-bbtop_r4-bbtop_r5-0x674-0x675). API:
`esp_sdr_rx_set_lpf()`, `esp_sdr_rx_set_bandwidth()`, `esp_sdr_set_channel_bw()`.

### Baseband amplifier and AGC

The variable gain before the ADC, set by one gain index: forced by the library, or left to the
hardware AGC ([Gain](../gain.md)).

| Chip | AGC_FORCE_REG | How the library forces it |
|---|---|---|
| ESP32-S3 | [AGC_FORCE_REG](../../dev/registers-esp32s3.md#register-agc_force_reg-0x6001c02c) 0x6001c02c | librftest `force_rx_gain()` |
| ESP32-C6 | [AGC_FORCE_REG](../../dev/registers-esp32c6.md#register-agc_force_reg-0x600a702c) 0x600a702c | librftest `force_rx_gain()`, which writes only this register |
| ESP32-C5 | 0x600a702c | librftest `force_rx_gain()` |
| ESP32-S31 | 0x2010702c | the PHY's `phy_force_rx_gain()` |
| ESP32 | 0x3ff5c02c | written directly, without librftest |

The layout is the same on every chip: [31:24] the index, [23] the force (1 holds the index, 0 hands
the gain to the AGC), [14:8] the largest calibrated index. The S31 adds AGC_INIT_REG (0x20107094
bits 8:2, the AGC's start index) and AGC_THRESH_REG (0x2010713c bits 24:18, its threshold index;
see [Gain](../gain.md), "AGC idles high").

API: `esp_sdr_rx_set_gain()` with an index or `ESP_SDR_RX_GAIN_AUTO`, `esp_sdr_rx_get_gain()`,
`esp_sdr_rx_gain_max()`.

### ADC

Two 10-bit converters, I and Q, at a native 80 MS/s. No register is known for the converters
themselves; the library only turns their clock on.

| Chip | Register or call | Effect |
|---|---|---|
| ESP32-S3 | `rom_set_rxclk_en(1)` | receive clock on, so the engine sees live ADC data |
| ESP32-S3 | I2C_BBPLL_DIV_ADC 0x66:4[3:2] | the ADC clock divider (documented by the HAL); upstream probed it for other ADC rates without a result; `esp_sdr` does not touch it |
| ESP32-C6 | `set_rxclk_en(1)`; FE_FORCE_REG [15:14] FE_RX_CLK | receive clock on |

API: `esp_sdr_rx_rate_hz()`. The layout of the sample words is in
[Samples in and out](../../samples/index.md).

### Digital edge

Behind the ADC the samples leave the analog radio and enter the engines of Part 2,
[Samples in and out](../../samples/index.md).

| Chip | Block | Register | Effect |
|---|---|---|---|
| ESP32-S3 | decimation filter | [DUMP_CTRL_REG](../../dev/registers-esp32s3.md#register-dump_ctrl_reg-0x60033d5c) 0x60033d5c [15] DUMP_RATE_40M, [16] DUMP_RATE_16M | 40 MS/s through the radio's decimation filter ([Filters](../filters.md)); 16 MS/s a separate path |
| ESP32-S3 | capture engine | DUMP_CTRL_REG [31] RUN, [19] TRIGGER; DUMP_WRITE_INDEX_REG 0x60033d60; DUMP_CONFIG_REG 0x60033d90 | one-shot or circular capture; the lane selectors |
| ESP32-S3 | SRAM bank | SENSITIVE_INTERNAL_SRAM_USAGE_3_REG 0x600c101c [3:0] SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE | one-hot: hands a 64 KiB bank to the engine |
| ESP32-C6 | IQ estimator | FE_IQE_CTRL0_REG, FE_IQE_CTRL1_REG 0x600a0470, 0x600a0474 | sums the 80 MHz I/Q in hardware (paced receive) |
| ESP32-C6 | capture engine | [DUMP_CTRL_REG](../../dev/registers-esp32c6.md#register-dump_ctrl_reg-0x600a9004) 0x600a9004 [31] RUN, [19] TRIGGER, [18] DONE | captures into the owned block |
| ESP32-C6 | SRAM block | HP_SYSTEM_SRAM_USAGE_CONF_REG 0x60095004 [11:8] | one-hot: hands a 128 KiB block to the engine |

API: `esp_sdr_rx_capture()` and its rate argument, `esp_sdr_rx_capture_bank()`,
`esp_sdr_rx_paced_start()`, `esp_sdr_gapless_run()`.

#### Source differences

ESP32-C6 receive rate:

- The C6 register page says DUMP_CTRL_REG has no rate field, unlike the S3's: receive runs at
  80 MS/s only. The rate list in `include/esp_sdr/esp_sdr.h` says the same.
- The comment on `DUMP_CTRL_40MSPS` in `lib/esp_sdr/src/esp_sdr_priv.h` says the S3's rate bit 15
  works on the C6 too: the ring index advanced 2003 samples in 8000 CPU cycles against 4005
  without it (bench 2026-10-27), and bit 16 gave 1335 (26.7 MS/s).
- The gapless ring's half rate uses bit 15 (`lib/esp_sdr/src/esp_sdr_gapless.c`). The C6 diagram
  marks the bit "(code; doc: 80 only)".

ESP32-S3 bank field: the diagram abbreviates the field as `MAC_DUMP_USAGE`; the register page
names it SENSITIVE_INTERNAL_SRAM_MAC_DUMP_USAGE.
