:::{tab-item} Paced stream

A {term}`paced stream` is one where the CPU moves each sample through registers.

| Chip | Receive rates | Receive format | Transmit counterpart rates | Transmit format | Switching and condition |
|---|---|---|---|---|---|
| ESP32 (MCH2022) | N/A | N/A | N/A: no transmit | N/A | N/A |
| ESP32-S3 | N/A: no paced path | N/A | N/A | N/A | N/A |
| ESP32-C5 | as on the C6 / 250 kS/s over USB-Serial-JTAG (M) [Paced streams](../../samples/paced.md) | 8-bit items above 250 kS/s, 16 bit up to 125 kS/s (S) [Host transports](../../samples/transports.md#usb-serial-jtag) | library poll up to 1.35 MS/s, tight loop 8 MS/s (S) [details](#cmp-acq-paced-esp32-c5) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | not measured (half duplex only) |
| ESP32-C6 | about 4.7 MS/s boxcar (S); 250 kS/s over USB-Serial-JTAG or UART (M) [details](#cmp-acq-paced-esp32-c6) | 8-bit items above 250 kS/s, 16 bit up to 125 kS/s (S) [Host transports](../../samples/transports.md#usb-serial-jtag) | DAC up to 250 kS/s (S); 125 kS/s reliable over USB-Serial-JTAG (M) [details](#cmp-acq-paced-esp32-c6) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | not measured |
| ESP32-C6 behind P4 (WHY2025) | C6 paced 2 MS/s: 4.0 MB/s gapless through the P4 over USB high speed (M) [Paced streams](../../samples/paced.md) | 8-bit items (S) [Paced streams](../../samples/paced.md) | 250 kS/s through the P4 (S); SDIO 250 kS/s (M) [details](#cmp-acq-paced-esp32-c6-p4) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | not measured |
| ESP32-S31 | N/A: paced receive is transmit only on the S31 [Operating modes](../../samples/modes.md) | N/A | up to 2 MHz per word with the SMP block path (S); tight loop 2 MS/s exact (M) [details](#cmp-acq-paced-esp32-s31) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | not measured |

**Details**

(cmp-acq-paced-esp32-c5)=
**ESP32-C5**

- Transmit: `esp_sdr_tx_paced`: the library poll reaches 1.35 MS/s and a tight loop 8 MS/s (S) [Host transports](../../samples/transports.md#host-fed-transmit). The DAC runs 500 kS/s in osmosdr serial, 125 kS/s x 4 (S) [osmosdr serial](../../../apps/osmosdr/doc/serial.rst). USB OUT delivers about 239 kS/s (M).
- Transmit: at 250 kS/s the path keeps up in one source and starves in the other, see "Conflicting figures" in [Sample rates per board](../../samples/rates.md#conflicting-figures) (M). The MicroPython `tx_start()` buffer is paced, see the Paced stream tab.

(cmp-acq-paced-esp32-c6)=
**ESP32-C6**

- Receive: `esp_sdr_rx_paced` makes a boxcar of 80 MHz inputs, about 4.7 MS/s (S) [esp_sdr_paced.h](../../../include/esp_sdr/esp_sdr_paced.h).
- Receive: 3.2 MS/s does not fit and 2.5 MS/s leaves 3 % late [Paced streams](../../samples/paced.md). Over USB-Serial-JTAG or UART it gives 250 kS/s 8-bit, and 16-bit up to 125 kS/s (M). Over SDIO it gives 2 MS/s, and 2.5 MS/s leaves 3 % late (M).
- Transmit: `esp_sdr_tx_paced`: the DAC reaches 250 kS/s, 125 kS/s x 2 (S). Over USB-Serial-JTAG about 10 % arrives late at 250 kS/s, so 125 kS/s is reliable. SDIO gives 250 kS/s (M) [Host transports](../../samples/transports.md#host-fed-transmit).

(cmp-acq-paced-esp32-c6-p4)=
**ESP32-C6 behind P4, WHY2025**

- Transmit: `esp_sdr_tx_paced` of the C6 takes USB high speed through the P4, forwarded to the C6, at 250 kS/s (S) [osmosdr on the P4](../../../apps/osmosdr/doc/p4.rst). SDIO from the P4 to the C6 gives 250 kS/s (M).

(cmp-acq-paced-esp32-s31)=
**ESP32-S31**

- Transmit: `esp_sdr_tx_paced` reaches rate times interpolation up to 1 MHz per word, and 2 MHz with the SMP block path (S). It runs 250 kS/s x 4 exact for 1 s (M). A tight loop gives 2 MS/s exact, and 5 MS/s with a few late writes (M).
- Transmit: the block path was tested at 500 kS/s x 4 and 250 kS/s x 8 (M). The MicroPython paced buffer drives the DAC up to 1 MHz / 187 kS/s (D) [Paced streams](../../samples/paced.md).

:::
