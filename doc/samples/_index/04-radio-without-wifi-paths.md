## Radio without the Wi-Fi driver

`CONFIG_ESP_SDR_PHY_ONLY` brings the PHY up without the Wi-Fi driver. The C6 needs it for the
gapless ring, the S3 gains RAM from it, and the S31 always runs this way.

### ESP32-S3

The option brings the PHY up as on the C6 below, with the S3's Wi-Fi clock enable for the modem
clock and `CONFIG_ESP_PHY_ENABLE_USB`: the USB controller runs from the PLL the PHY calibrates.
Unlike on the C6, the level does not drop. Against the same builds with the driver on an S3 board:

| Measure | With the Wi-Fi driver | Without it |
|---|---|---|
| Noise floor on the AGC (`wpan measure`) | about -33 dBFS | the same within 0.7 dB |
| Noise floor at a forced gain | about -55 dBFS | the same within 0.7 dB |
| `apps/osmosdr` at 250 kS/s | no overflows | no overflows; filter cycles and 1.25 M samples transmitted the same |
| `tests/bench/wpan` | frames and ACKs both ways | the same |
| DRAM image end below bank 0, before shrinking the heap | `osmosdr` 1.7 KB, `wpan` 56 B | `osmosdr` 31.8 KB, `wpan` 23 KB (about 30 KB lower) |
| Signed image | | about 300 KB smaller |
| Kernel heap peak in `osmosdr` | about 12 KB | 2184 bytes |

- `apps/multiapp` and `apps/ubertooth` select it on the S3; Ubertooth followed connections with the
  same stream loss either way.
- The other standalone S3 apps keep the driver.

### ESP32-C6

- `CONFIG_ESP_SDR_PHY_ONLY` brings the PHY up through the HAL (`esp_timer_init()`, the Wi-Fi power
  domain and modem clock, `esp_phy_enable()`, `phy_wifi_enable_set()`) in about 70 ms.
- The image fits block 0.
- Without the driver nothing sets a receive gain: the level stays some 20 dB low until one is
  forced.
- The driver's periodic receive glitch is gone.

### ESP32-S31

Without the Wi-Fi driver's start, the S31's receiver enable bit must be set by hand
([Transceiver](../../radio/transceiver.md#esp32-s31-receiver-enable)).

## Sample paths per chip

Each chip offers a different set of paths. The first table names them; the rates and tuning
ranges chip by chip are in [Sample rates per board](../rates.md).

### Paths, headers and Kconfig

| Path | Header | Kconfig | Chips | Page |
|---|---|---|---|---|
| Snapshots | `esp_sdr_rx.h` | `CONFIG_ESP_SDR`; decimated and folded with `CONFIG_ESP_SDR_RX_DECIM` | S3, C6, C5, S31, ESP32 | [Snapshots](../snapshots.md) |
| Triggered snapshots | `esp_sdr_trig.h` | `CONFIG_ESP_SDR_TRIG` | C6 | [Snapshots](../snapshots.md) |
| Ring of three banks | `esp_sdr_ring.h` | `CONFIG_ESP_SDR_RING`, `CONFIG_ESP_SDR_RING_BOX4`, `CONFIG_ESP_SDR_RING_RAW` | S3 | [Gapless receive](../rings.md) |
| Channelized snapshots | `esp_sdr_chancap.h` | `CONFIG_ESP_SDR_CHANCAP` | S3 | [Channelizer](../../modem/channelizer.md) |
| Gapless 80 MS/s ring | `esp_sdr_gapless.h` | `CONFIG_ESP_SDR_GAPLESS` (with `CONFIG_ESP_SDR_PHY_ONLY`) | C6 | [Gapless receive](../rings.md) |
| Diagnostic-bus ring, 4+4 bit | `esp_sdr_diag.h` | `CONFIG_ESP_SDR_DIAG` | C5 | [Gapless receive](../rings.md) |
| Diagnostic-bus ring, 8+8 bit | `esp_sdr_diag16.h` | `CONFIG_ESP_SDR_DIAG16` | S31 | [Gapless receive](../rings.md) |
| Dump-engine ring | `esp_sdr_dumpring.h` | `CONFIG_ESP_SDR_DUMPRING` | S31 | [Gapless receive](../rings.md) |
| Transmit and loop transmit | `esp_sdr_tx.h` | `CONFIG_ESP_SDR`; two-bank loops with `CONFIG_ESP_SDR_BANK1` | S3 | [Transmit](../transmit.md) |
| Gapless transmit stream | `esp_sdr_tx.h` | `CONFIG_ESP_SDR_TX` (needs PSRAM and `librftest.a`) | S3 | [Transmit](../transmit.md) |
| Loop transmit | `esp_sdr_replay.h` | `CONFIG_ESP_SDR_REPLAY` | C5, S31 | [Transmit](../transmit.md) |
| Transmit stream from the network | `lib/esp_sdr/src/txs` (no public header) | `CONFIG_ESP_SDR_S31_TXMEM`, `CONFIG_ESP_SDR_TXS_PIE` | S31 | [Transmit stream library](../../dev/txs.md) |
| Carrier | `esp_sdr_tx.h` (`esp_sdr_tx_tone_start()`) | | S31 | [Transmit](../transmit.md) |
| Paced receive | `esp_sdr_paced.h` | `CONFIG_ESP_SDR_PACED` | C6, C5 | [Paced streams](../paced.md) |
| Paced transmit | `esp_sdr_paced.h` | `CONFIG_ESP_SDR_PACED` | C6, C5, S31 | [Paced streams](../paced.md) |
| Memory to memory DMA | `esp_sdr_dma.h` | `CONFIG_ESP_SDR_DMA` | S3 | [DMA chains for I/Q](../../dev/dma-chains.md) |

### Rates per chip

Each path's rates, tuning range, derivations, conflicting figures and sources moved to
[Sample rates per board](../rates.md), which also compares all boards.
