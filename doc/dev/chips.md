# Chip notes

<!-- nav-start -->
Previous: [Reference](index.md) · Up: [Reference](index.md) · Next: [Transceiver registers](transceiver-registers.md)
<!-- nav-end -->

This page collects chip and board behaviour that Parts 1 and 2 do not cover: CPU and toolchain
costs, reset and boot quirks, board files and displays. Each entry says what happens, how it
shows up and how the code deals with it.

The bench boards are in [Bench setups](#bench-setups). Register-level evidence is
on [ESP32-S3 registers](registers-esp32s3.md) and [ESP32-C6 registers](registers-esp32c6.md).
Where code and data live is in [Code placement](code-placement.md).

## Bench setups

Measurements name their setup. These are the setups behind entries that name no other. The XIAO ESP32S3 and the XIAO ESP32C6 run from a 40 MHz crystal; the C5-Zero's and the S31's are in the entries below.

| Chip | Setup | Items |
|---|---|---|
| ESP32-S3 | two XIAO ESP32S3 through a 30 dB attenuator | the link measurements |
| ESP32-C6 | one XIAO ESP32C6 | the C6 entries |
| ESP32-C5 | one board; a XIAO ESP32C6 through a 30 dB attenuator | receive alone; transmit with the partner |
| ESP32-S31 | one Function CoreBoard | receive, carrier, paced and loop transmit |
| ESP32-S31 | the VIEWE board, a XIAO ESP32S3 over the air | carrier, paced and loop transmit |

The S31 sources name both boards for the transmit items: the opening of their S31 section names the Function CoreBoard, while the carrier, paced and loop transmit entries name the VIEWE board.

## ESP32-C5-Zero antenna bench

The C5-Zero at gain 60 over 2412 to 2472 MHz saw this ambient Wi-Fi level (M), depending on the level of GPIO26, which selects the antenna:

| GPIO26 | Antenna | Ambient Wi-Fi |
|---|---|---|
| low | chip antenna | up to -1 dBFS (clipping) |
| high | U.FL on coax | at most -16 dBFS |
| high | U.FL open | at most -30 dBFS |

The chips come in the order S3, C6, C5, P4, S31: the C5's engine builds on the C6's, and the
S31's PIE is described against the P4's.

```{include} _chips/01-s3-c6-c5.md
```

```{include} _chips/02-p4.md
```

```{include} _chips/03-s31.md
```

<!-- nav-start -->
Previous: [Reference](index.md) · Up: [Reference](index.md) · Next: [Transceiver registers](transceiver-registers.md)
<!-- nav-end -->
