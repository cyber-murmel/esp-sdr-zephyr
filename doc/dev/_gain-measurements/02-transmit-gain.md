## TX gain ladder, bench 2026-10-05

The ladder is the vendor's table in `phy_tx_gain.o`, section `.rodata`: gain at 0x04, bb at 0x16 and power at 0x3a (power in quarter dB). The bb codes are 0, 0x20, 0x80, 0xa0 and 0x100. The values are on [Gain](../../radio/gain.md#tx-gain-ladder).

How sure each statement is (the register pages' confidence levels, see [Reference](../index.md#confidence-levels)):

| Statement | Confidence | Source |
|---|---|---|
| the ladder's table | decompile | S3 `phy_tx_gain.o` |
| `esp_sdr_tx_gain_power()` as relative quarter dB | working | `include/esp_sdr/esp_sdr_tx.h` |
| 4.24 units per dB over the ladder | measured | bench 2026-10-05 |

## Transmit level per chip, benches (dates not recorded)

Setups of the table on [Gain](../../radio/gain.md#level-per-chip):

- **ESP32-C5:** the DAC scale is register `0x600a0c04`, bits 23:8, one byte per branch. The C5-Zero bench showed that the power step of the vendor tone does nothing on either path: steps 0 to 15 gave the same level. The [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) README disagrees: it gives 0 to 15 in 2 dB steps. The sources do not say which board or image each used.
- **ESP32-S31:** the DAC scale bytes are at `0x20100c04`. On the dump engine, loop transmit, they were compared against `0xff`; the library keeps `0xff` unless asked.
- The S31 levels were heard on a XIAO ESP32-S3 a few cm from the VIEWE board. The carriers of the tone generator ran from 2420 to 2700 MHz.

## Transmitter compression, benches (dates not recorded)

- **ESP32-C5:** once the chain came up 28 dB louder with the same settings, a clean tone, not reproduced since.

The compression values are on [Gain](../../radio/gain.md#transmitter-compression).
