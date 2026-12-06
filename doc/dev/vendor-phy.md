# Vendor PHY

<!-- nav-start -->
Previous: [Analog I2C](analog-i2c.md) · Up: [Reference](index.md) · Next: [Code placement](code-placement.md)
<!-- nav-end -->

This page holds the vendor PHY calls the library makes on the ESP32-S3 and ESP32-C6 (libphy, librftest, the ROM): tuning, chain on and off, gain and the Wi-Fi driver, with call forms and evidence.

## Tuning calls

| Function | Chip | Library | Called as | Evidence |
|---|---|---|---|---|
| `set_chanfreq(mhz, cbw)` | ESP32-S3 | libphy | `(channel ? mhz : 2412, cbw)`, cbw 0 or 2 | *working* `esp_sdr_tune()` in `lib/esp_sdr/src/esp_sdr.c`; *decompile* S3 `phy_rfpll.o` |
| `chip_v7_set_chan(mhz, mode)` | ESP32-C6 | libphy | `(channel ? mhz : 2412, cbw)` | *working* `esp_sdr_tune()` in `lib/esp_sdr/src/esp_sdr.c`; *upstream* `modules/lib/esp-sdr/main/targets/esp32c6/chip.h:12-19` |
| `set_rf_freq_offset(xtal, mhz, khz)` | ESP32-S3 | libphy | `(0, PLL MHz, kHz + offset)` | *working* `esp_sdr_tune()` in `lib/esp_sdr/src/esp_sdr.c`, its declaration in `lib/esp_sdr/src/esp_sdr_priv.h`; *decompile* S3 `phy_rfpll.o`; *measured*: the bench SDM values fit 40 MHz |
| `phy_set_freq(mhz, khz)` | ESP32-C6 | libphy | `(PLL MHz, kHz + offset)` | *decompile* C6 `libphy.a` `phy_rfpll.o` |

- `set_chanfreq()` converts MHz to a channel (`rom_mhz2ieee`), then calls
  `chip_v7_set_chan(chan, cbw)`. That tunes the PLL (hop table or full calibration) and passes cbw
  to `rom_bb_bss_cbw40`, which selects the analog filters. There is no 80 MHz mode; mode 2 widens
  the filters ([Filters](../radio/filters.md), "Channel bandwidth mode").
- `chip_v7_set_chan()` on the C6 sets the channel up. It converts MHz through mhz2ieee and loses
  off-grid requests, hence the calibration channel plus `phy_set_freq()`.
- `set_rf_freq_offset()` takes the crystal selector first (1: 26, 2: 32, other: 40 MHz); 0 selects
  40 MHz, right for the XIAO. It clears `0x62:11[6]`, writes block 0x63, restarts and waits for the
  calibration, then runs `rfpll_cap_init_cal()`.
- `phy_set_freq()` stores khz at `phy_param + 0x20` and calls
  `set_rf_freq_offset(phy_param[81], mhz, khz)`, the crystal selector coming from the PHY.

## Chain on and off

| Functions | Chip | Library | Called as | Evidence |
|---|---|---|---|---|
| `stop_tx_tone`, `rom_pbus_workmode`, `rom_pbus_xpd_tx_off`, `rom_pbus_xpd_rx_on`, `rom_set_rxclk_en`, `rom_pbus_xpd_tx_on` | ESP32-S3 | libphy, ROM | receive: `stop_tx_tone(1)`, `workmode()`, `xpd_tx_off()`, `xpd_rx_on(1)`, `set_rxclk_en(1)`; transmit: `workmode()`, `xpd_rx_on(0)`, `xpd_tx_on(1)` | *working* `rx_front_end()` in `lib/esp_sdr/src/esp_sdr_rx.c`, `esp_sdr_tx_front_end()` in `lib/esp_sdr/src/esp_sdr_tx.c`; *upstream* `modules/lib/esp-sdr/main/targets/esp32s3/receiver.c:92-106` |
| `ram_stop_tx_tone`, `pbus_workmode`, `rom_pbus_xpd_tx_off`, `ram_pbus_xpd_rx_on`, `set_rxclk_en` | ESP32-C6 | libphy, ROM | receive: `stop_tx_tone(1)`, `workmode()`, `xpd_tx_off()`, `xpd_rx_on(1)`, `set_rxclk_en(1)` | *working* `rx_front_end()` in `lib/esp_sdr/src/esp_sdr_rx.c`; *upstream* `modules/lib/esp-sdr/main/targets/esp32c6/chip.h` declares the calls, and the S3 sequence in `targets/esp32s3/receiver.c:92-106` is the model |

The sequence (from upstream's `prepare_rx()`) forces the analog chain and the receive clock on with
the MAC idle, so the engine sees live ADC data. The chain then needs to settle: after a retune see
[Tuning](../radio/tuning.md) ("Retune time", *measured*), without one see [Transmit](../samples/transmit.md)
("Turnaround").

## Gain calls

| Function | Chip | Library | Called as | What it does | Evidence |
|---|---|---|---|---|---|
| `force_rx_gain(force, index, bt)` | ESP32-S3, ESP32-C6 | librftest | `(manual, index, 0)`; index 40 while the AGC is in charge | forces AGC_FORCE_REG (above) | `gain_apply()` in `lib/esp_sdr/src/esp_sdr_rx.c` |
| `force_tx_gain(gain, bb, dig)` | ESP32-S3 | librftest | the ladder step, dig 0 | turns TX power tracking off, writes TX gain memory slot 0 (`rom_set_tx_gain_mem(0, 1, ...)`) and the digital gain; the ladder is in [Gain](../radio/gain.md) | *working* `tx_ladder` and `tx_gain_apply()` in `lib/esp_sdr/src/esp_sdr_tx.c`; *decompile* S3 `wifi.o` |
| `force_txon_mode(en, mode, ofs)` | ESP32-S3 | librftest | `(1, 0, 0)` for transmit, `(0, 0, 0)` for receive | writes FE_TX_CTRL_REG and FE_R110_REG; ends with `rom_force_txon` | *working* `esp_sdr_tx_front_end()` in `lib/esp_sdr/src/esp_sdr_tx.c`; *decompile* S3 `phy_test.o` |

## Dump engine reference

`adctrig()` and `dactrig()` in the S3's librftest are not called. They are the reference for the
dump engine's registers (*decompile*: S3 `mac_common.o`).

## Wi-Fi driver calls

| Functions | Chip | Called as | Evidence |
|---|---|---|---|
| `esp_wifi_set_ps()`, `esp_wifi_set_promiscuous()`, `esp_wifi_set_channel()` | ESP32-S3, ESP32-C6 | `WIFI_PS_NONE`; `true`; `(1, WIFI_SECOND_CHAN_NONE)` | *working* `radio_up()` in `lib/esp_sdr/src/esp_sdr.c` |

- The register pages state that the engine and the PHY calls need the Wi-Fi driver up.
- `CONFIG_ESP_SDR_PHY_ONLY` brings the PHY up without the driver on the S3, C6 and S31
  ([Samples in and out](../samples/chain.md#radio-without-the-wi-fi-driver)).
- NULL mode accepts a channel only in promiscuous mode.

## Taught in

- [Transceiver](../radio/transceiver.md): the analog chain these calls drive.
- [Tuning](../radio/tuning.md): the frequency plan the tuning calls implement.
- [Filters](../radio/filters.md): the channel bandwidth mode.

<!-- nav-start -->
Previous: [Analog I2C](analog-i2c.md) · Up: [Reference](index.md) · Next: [Code placement](code-placement.md)
<!-- nav-end -->
