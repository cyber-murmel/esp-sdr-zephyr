# ESP32-S3 registers

<!-- nav-start -->
Previous: [Transmit from GNU Radio World to an S31](grworld-tx.md) · Up: [Reference](index.md) · Next: [ESP32-C6 registers](registers-esp32c6.md)
<!-- nav-end -->

This page records what this project knows about the ESP32-S3 registers that `lib/esp_sdr` relies
on, or that a later feature could use, and that Espressif does not document, or documents without
the behaviour that matters. For each register it gives where it is, its fields, what it does, the
values seen, and how sure we are.

- The ESP32-C6 has its own page, [ESP32-C6 registers](registers-esp32c6.md).
- What the registers do in the radio's chain is taught in [Transceiver](../radio/transceiver.md)
  (the blocks, the analog I2C access and the vendor PHY functions), [Tuning](../radio/tuning.md)
  (the measured PLL behaviour) and [Samples in and out](../samples/index.md) (the sample word
  formats and the SRAM bank ownership).
- How the library copes with the chips' quirks is in those guides and in
  [Chip notes](chips.md).

## Register map

One row per register, in the order of the [Register summary](#register-summary): its name, then
its bits from 31 on the left to 0 on the right. The analog I2C blocks' 8-bit registers sit
right-aligned. `?` marks unknown bits, `doc` bits Espressif documents, and a field name cut to fit
ends in `~`; each register's table under [Registers](#registers) has the bits and full names.

```{include} _registers-esp32s3/01-register-map.md
```

```{include} _registers-esp32s3/02-how-to-read.md
```

## Register summary

```{include} _registers-esp32s3/03-register-summary.md
```

## Registers

```{include} _registers-esp32s3/10-dump-and-dac-engine.md
```

```{include} _registers-esp32s3/11-front-end.md
```

```{include} _registers-esp32s3/12-analog-i2c-master.md
```

```{include} _registers-esp32s3/13-analog-i2c-block-0x62-rf-pll.md
```

```{include} _registers-esp32s3/14-analog-i2c-block-0x67-bbtop-analog-baseband.md
```

<!-- nav-start -->
Previous: [Transmit from GNU Radio World to an S31](grworld-tx.md) · Up: [Reference](index.md) · Next: [ESP32-C6 registers](registers-esp32c6.md)
<!-- nav-end -->
