# ESP32-C6 registers

<!-- nav-start -->
Previous: [ESP32-S3 registers](registers-esp32s3.md) · Up: [Reference](index.md) · Next: [Tuning bench](tuning-measurements.md)
<!-- nav-end -->

This page records what this project knows about the ESP32-C6 registers that `lib/esp_sdr` relies
on, or that a later feature could use, and that Espressif does not document, or documents without
the behaviour that matters. For each register it gives where it is, its fields, what it does, the
values seen, and how sure we are.

- The ESP32-S3 has its own page, [ESP32-S3 registers](registers-esp32s3.md).
- What the registers do in the radio's chain is taught in [Transceiver](../radio/transceiver.md)
  (the blocks, the analog I2C access and the vendor PHY functions), [Tuning](../radio/tuning.md)
  (the measured PLL behaviour) and [Samples in and out](../samples/index.md) (the sample word
  formats and the SRAM bank ownership).
- How the library copes with the chips' quirks is in those guides and in
  [Chip notes](chips.md), which also has the C6's stale modem state.

## Register map

One row per register, in the order of the [Register summary](#register-summary): its name, then
its bits from 31 on the left to 0 on the right. The analog I2C blocks' 8-bit registers sit
right-aligned. `?` marks unknown bits, `doc` bits Espressif documents, and a field name cut to fit
ends in `~`; each register's table under [Registers](#registers) has the bits and full names.

```{include} _registers-esp32c6/01-register-map.md
```

```{include} _registers-esp32c6/02-how-to-read.md
```

## Register summary

```{include} _registers-esp32c6/03-register-summary.md
```

## Registers

```{include} _registers-esp32c6/10-dump-and-dac-engine.md
```

```{include} _registers-esp32c6/11-modem-clocks-and-reset.md
```

```{include} _registers-esp32c6/12-front-end.md
```

```{include} _registers-esp32c6/13-front-end-2.md
```

```{include} _registers-esp32c6/14-analog-i2c-block-0x62-rf-pll.md
```

```{include} _registers-esp32c6/15-analog-i2c-block-0x63-rf-pll-fractional-n-divider.md
```

<!-- nav-start -->
Previous: [ESP32-S3 registers](registers-esp32s3.md) · Up: [Reference](index.md) · Next: [Tuning bench](tuning-measurements.md)
<!-- nav-end -->
