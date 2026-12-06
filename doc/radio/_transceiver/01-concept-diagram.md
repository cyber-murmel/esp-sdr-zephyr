## How the chain works

The radio is a direct-conversion transceiver. On receive the signal passes the antenna, a low-noise amplifier (LNA), two mixers, an analog low-pass filter, a variable-gain amplifier and the ADC. On transmit the DAC feeds a second low-pass filter, a modulator and a power amplifier (PA). One local oscillator (LO) drives both the mixers and the modulator.

The library controls three things in this chain: the LO frequency, the receive gain and the filter widths. The vendor's PHY code does the rest. Most blocks have no known register at all, and the diagram marks those dashed.

## Block diagram

One diagram per chip, in tabs. The ESP32-S3 and ESP32-C6 have register pages behind them. The other three draw on the library's code and [Chip notes](../../dev/chips.md), so more of their blocks are dashed.

::::{tab-set}

:::{tab-item} ESP32-S3
![ESP32-S3 signal path: receive from antenna through the low-noise amplifier, mixers, low-pass filter and gain amplifier to the ADC, transmit from DAC through the filter and modulator to the power amplifier, one shared LO. Solid blocks have a known register, dashed blocks are inferred.](transceiver-esp32s3.svg)
:::

:::{tab-item} ESP32-C6
![ESP32-C6 signal path: receive from antenna through the low-noise amplifier, mixers, low-pass filter and gain amplifier to the ADC, transmit from DAC through the filter and modulator to the power amplifier, one shared LO. Solid blocks have a known register, dashed blocks are inferred.](transceiver-esp32c6.svg)
:::

:::{tab-item} ESP32-C5
![ESP32-C5 signal path: receive from antenna through the low-noise amplifier, mixers, low-pass filter and gain amplifier to the ADC, transmit from DAC through the filter and modulator to the power amplifier, one shared LO. Solid blocks have a known register, dashed blocks are inferred.](transceiver-esp32c5.svg)
:::

:::{tab-item} ESP32-S31
![ESP32-S31 signal path: receive from antenna through the low-noise amplifier, mixers, low-pass filter and gain amplifier to the ADC, transmit from DAC through the filter and modulator to the power amplifier, one shared LO. Solid blocks have a known register, dashed blocks are inferred.](transceiver-esp32s31.svg)
:::

:::{tab-item} ESP32
![ESP32 signal path: receive from antenna through the low-noise amplifier, mixers, low-pass filter and gain amplifier to the ADC, transmit from DAC through the filter and modulator to the power amplifier, one shared LO. Solid blocks have a known register, dashed blocks are inferred.](transceiver-esp32.svg)
:::

::::

*On every chip only a few blocks have a known register; the LNA, the mixers, the modulator and the PA are inferred (dashed), and the ESP32-C5, ESP32-S31 and ESP32 have the fewest known.*

### Reading the diagram

- Red labels are the receive path, blue the transmit path, green the shared parts (T/R switch, LO).
- A solid block has a known register. A dashed block is inferred, with no register known.
- A grey box lists the registers that influence its block, with their bits and effect.
- Purple text names the `esp_sdr` call that drives the block.
- The confidence words (*measured*, *working*, *upstream*, *decompile*, *speculative*) follow the register pages: [ESP32-S3 registers](../../dev/registers-esp32s3.md) and [ESP32-C6 registers](../../dev/registers-esp32c6.md) explain them.

:::{dropdown} Regenerating the diagrams
`doc/radio/transceiver.py` generates one SVG per chip (ESP32-S3, ESP32-C6, ESP32-C5, ESP32-S31, ESP32) from its tables of blocks, wires and register boxes. Edit the tables and run `python3 doc/radio/transceiver.py`, which writes the SVGs next to it. With `--check` it exits 1 when a committed SVG differs from what it would write.
:::
