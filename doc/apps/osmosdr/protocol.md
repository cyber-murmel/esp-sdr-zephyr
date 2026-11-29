# Protocol

<!-- nav-start -->
Previous: [Transmit over Ethernet](ethernet-transmit.md) · Up: [osmosdr reference](index.md) · Next: [osmosdr serial](../../../apps/osmosdr/doc/serial.rst)
<!-- nav-end -->

Part of the reference of [osmosdr](../../../apps/osmosdr/README.rst); the other pages are [Over Ethernet: the ESP32-S31 and the half duplex board](ethernet-receive.md), [Transmit over Ethernet](ethernet-transmit.md).

## Protocol

### Vendor requests

Vendor requests to the device (`bmRequestType` 0x40 / 0xc0), all values little endian. This
table is the reference for every osmosdr app.

| Request | Value / data |
| --- | --- |
| `GET_INFO` (0x01, in) | `struct esdr_info`: image, tuning range, rates, gain ranges |
| `SET_MODE` (0x02) | off 0, receive 1, transmit 2; throughput tests 0x10 (in), 0x11 (out) |
| `SET_FREQ` (0x03) | center in Hz, 8 bytes |
| `SET_SAMPLE_RATE` (0x04) | Hz, 4 bytes; the nearest supported rate is taken (on a log scale, of `GET_RATES`'s where there is the list) |
| `SET_RX_GAIN` (0x05) | PHY gain index 0 to 82 (not dB), or 0xffff for the hardware AGC |
| `SET_TX_GAIN` (0x06) | power step 0 (weakest) to 17 |
| `SET_BANDWIDTH` (0x07) | analog low-pass in Hz (13 to 69 MHz two-sided), 0 for the PHY's |
| `SET_FORMAT` (0x08) | 4, 8 or 16 bits per I/Q item (4: one byte a sample, I in bits 3:0, Q in 7:4, signed, receive only; Soapy stream argument `bits=4`) |
| `SET_FREQ_CORR` (0x09) | crystal correction in ppb, 4 bytes signed |
| `GET_STATE` (0x0a, in) / `GET_STATS` (0x0b, in) | settings as applied (`struct esdr_state`, see [The state's status](#the-states-status)), counters |
| `SET_OPTIONS` (0x0c) | bit 0: offset tuning (default on) |
| `SET_DIGITAL_GAIN` (0x0d) | dB in steps of 6 up to 42, or 0xffff: 24 dB at 8 bit, 0 at 16 |
| `GET_TEMP` (0x18, in) | die temperature in 0.1 degC, 2 bytes signed (-ENOTSUP without the sensor) |
| `GET_CAL` (0x19, in) | the device's own crystal correction (see [Calibration requests](#calibration-requests)) |
| `SET_CAL` (0x1a) | a crystal calibration for the device to keep (see [Calibration requests](#calibration-requests)) |
| `GET_RATES` (0x1c, in) | the receive rates in Hz, 4 bytes each, fastest first, the reply's length giving their number; only where `esdr_info.caps` has `ESDR_CAP_RATE_LIST` (osmosdr). The `rx_rate_max_hz >> k` of `GET_INFO` are among them for hosts that know only those |

#### The state's status

The state's last field, `status`, came later: `ESDR_STATE_MIN_SIZE` is what every device
sends.

- So far `apps/osmosdr (serial variant)` sets it: `ESDR_STATUS_LO_CHECKED` where its chip checks the
  PLL's VCO after a tune, or on the C5 a table of measured windows (not the ESP32).
- `ESDR_STATUS_LO_UNLOCKED` where the last tune left it outside its window or the radio
  refused the frequency.
- The request that tuned does not fail for it: a tune is applied as asked, after the reply.
- This app (both variants) sends 0.

#### Calibration requests

`GET_CAL` reads the device's own crystal correction, `SET_CAL` gives it a calibration to
keep. Their payloads (`struct esdr_cal` and the `SET_CAL` kinds by `wValue`) are in
[Crystal calibration](../../radio/crystal-calibration.md), which also measures the crystal
error.

This app answers `GET_CAL` only; the serial transport and the MicroPython radios take both.

<!-- nav-start -->
Previous: [Transmit over Ethernet](ethernet-transmit.md) · Up: [osmosdr reference](index.md) · Next: [osmosdr serial](../../../apps/osmosdr/doc/serial.rst)
<!-- nav-end -->
