# Transceiver

<!-- nav-start -->
Previous: [Radio comparison](comparison.md) · Up: [The radio](index.md) · Next: [Tuning](tuning.md)
<!-- nav-end -->

This page walks the radio's analog chain block by block, in the order the signal passes: the
receive path from the antenna to the ADC, the local oscillator (LO) both paths share, and the
transmit path from the DAC back to the antenna.

For each block it names the registers the library touches and the call that drives them. It builds
on the concepts of [The radio](index.md); the following pages go deeper into [Tuning](tuning.md),
[Gain](gain.md) and [Filters](filters.md).

```{include} _transceiver/01-block-diagram-receive.md
```

```{include} _transceiver/02-lo-transmit.md
```

```{include} _transceiver/03-analog-i2c.md
```

```{include} _transceiver/04-vendor-phy-per-chip.md
```

<!-- nav-start -->
Previous: [Radio comparison](comparison.md) · Up: [The radio](index.md) · Next: [Tuning](tuning.md)
<!-- nav-end -->
