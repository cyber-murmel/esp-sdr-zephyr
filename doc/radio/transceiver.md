# Transceiver

<!-- nav-start -->
Previous: [Radio comparison](comparison.md) · Up: [The radio](index.md) · Next: [Tuning](tuning.md)
<!-- nav-end -->

This page follows the signal through each chip's radio: receive from antenna to ADC, transmit from DAC to antenna, and the local oscillator both share. You learn what each block does, which chips lack which block and what the library controls. It builds on [Radio concepts](concepts.md).

```{include} _transceiver/01-concept-diagram.md
```

```{include} _transceiver/02-receive-path.md
```

```{include} _transceiver/03-lo-transmit.md
```

```{include} _transceiver/04-i2c-phy.md
```

## Further reading

- **Go deeper:** [Impairments](impairments.md): DC offset, LO leakage and image, measured.
- **Go deeper:** [Gain](gain.md): receive gain, AGC and the transmit level.
- **Go deeper:** [Filters](filters.md): the low-pass filters and channel bandwidth.
- **Look up:** [Transceiver registers](../dev/transceiver-registers.md): addresses and fields per chip.
- **Look up:** [Analog I2C](../dev/analog-i2c.md): the analog block bus.
- **Look up:** [Vendor PHY](../dev/vendor-phy.md): the blob calls per chip.

<!-- nav-start -->
Previous: [Radio comparison](comparison.md) · Up: [The radio](index.md) · Next: [Tuning](tuning.md)
<!-- nav-end -->
