:::{tab-item} Paced stream

A {term}`paced stream` is one where the CPU moves each sample through registers.

| Chip | Receive rates | Receive format | Transmit counterpart rates | Transmit format | Switch RX to TX | Switch TX to RX | Condition |
|---|---|---|---|---|---|---|---|
| ESP32 (MCH2022) | N/A | N/A | N/A: no transmit | N/A | N/A | N/A | N/A |
| ESP32-S3 | N/A: no paced path | N/A | N/A | N/A | N/A | N/A | N/A |
| ESP32-C5 | `esp_sdr_rx_paced`: as on the C6 / 250 kS/s over USB-Serial-JTAG (M) [Paced streams](../../samples/paced.md) | 8-bit items above 250 kS/s, 16 bit up to 125 kS/s (S) [Host transports](../../samples/transports.md#usb-serial-jtag) | library poll up to 1.35 MS/s, tight loop 8 MS/s (S) [details](#cmp-acq-paced-esp32-c5) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | TBD (half duplex only) | TBD | TBD |
| ESP32-C6 | about 4.7 MS/s boxcar (S); 250 kS/s over USB-Serial-JTAG or UART (M) [details](#cmp-acq-paced-esp32-c6) | 8-bit items above 250 kS/s, 16 bit up to 125 kS/s (S) [Host transports](../../samples/transports.md#usb-serial-jtag) | DAC up to 250 kS/s (S); 125 kS/s reliable over USB-Serial-JTAG (M) [details](#cmp-acq-paced-esp32-c6) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | TBD | TBD | TBD |
| ESP32-C6 behind P4 (WHY2025) | C6 paced 2 MS/s: 4.0 MB/s gapless through the P4 over USB high speed (M) [Paced streams](../../samples/paced.md) | 8-bit items (S) [Paced streams](../../samples/paced.md) | 250 kS/s through the P4 (S); SDIO 250 kS/s (M) [details](#cmp-acq-paced-esp32-c6-p4) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | TBD | TBD | TBD |
| ESP32-S31 | N/A: paced receive is transmit only on the S31 [Operating modes](../../samples/modes.md) | N/A | up to 2 MHz per word with the SMP block path (S); tight loop 2 MS/s exact (M) [details](#cmp-acq-paced-esp32-s31) | 10+10 TX DC value (S) [Paced streams](../../samples/paced.md) | TBD | TBD | TBD |

**Details**

(cmp-acq-paced-esp32-c5)=
**ESP32-C5**

- Transmit: `esp_sdr_tx_paced`: library poll up to 1.35 MS/s, tight loop 8 MS/s; DAC 500 kS/s in osmosdr_serial (125 kS/s x 4) (S) / USB OUT delivers about 239 kS/s (M); 250 kS/s keeps up or starves (conflict, see below) (M) [Host transports](../../samples/transports.md#host-fed-transmit), [osmosdr_serial](../../../apps/osmosdr_serial/README.rst)
- Transmit: MicroPython `tx_start()` buffer: paced, see the Paced stream tab

(cmp-acq-paced-esp32-c6)=
**ESP32-C6**

- Receive: `esp_sdr_rx_paced`: boxcar of 80 MHz inputs, about 4.7 MS/s (S) [esp_sdr_paced.h](../../../include/esp_sdr/esp_sdr_paced.h), though 3.2 MS/s does not fit and 2.5 MS/s leaves 3 % late ([Paced streams](../../samples/paced.md)) / USB-Serial-JTAG or UART 250 kS/s 8-bit, 16-bit up to 125 kS/s; SDIO 2 MS/s (2.5 MS/s leaves 3 % late) (M) [Paced streams](../../samples/paced.md)
- Transmit: `esp_sdr_tx_paced`: DAC up to 250 kS/s (125 kS/s x 2) (S) / over USB-Serial-JTAG about 10 % arrives late at 250 kS/s, so 125 kS/s is reliable; SDIO 250 kS/s (M) [Host transports](../../samples/transports.md#host-fed-transmit)

(cmp-acq-paced-esp32-c6-p4)=
**ESP32-C6 behind P4 (WHY2025)**

- Transmit: `esp_sdr_tx_paced` of the C6: USB high speed through the P4, forwarded to the C6, 250 kS/s (S); SDIO from the P4 to the C6 250 kS/s (M) [osmosdr_bridge](../../../apps/osmosdr_bridge/README.rst)

(cmp-acq-paced-esp32-s31)=
**ESP32-S31**

- Transmit: `esp_sdr_tx_paced`: rate times interpolation up to 1 MHz per word, 2 MHz with the SMP block path (S) / 250 kS/s x 4 exact for 1 s; tight loop 2 MS/s exact, 5 MS/s with a few late writes (M); block path tested at 500 kS/s x 4 and 250 kS/s x 8 (M)
- Transmit: MicroPython paced buffer: DAC up to 1 MHz / 187 kS/s (D) [Paced streams](../../samples/paced.md)

:::
