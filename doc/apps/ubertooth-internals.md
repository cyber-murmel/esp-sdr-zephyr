# ubertooth internals

<!-- nav-start -->
Previous: [ubertooth](../../apps/ubertooth/README.rst) · Up: [Apps](index.md) · Next: [ubertooth internals: design](ubertooth-internals-design.md)
<!-- nav-end -->

The design and measurement log of [ubertooth](../../apps/ubertooth/README.rst), which runs the
device side of an [Ubertooth One](https://github.com/greatscottgadgets/ubertooth) on the ESP32-S3's
software radio, so the unmodified upstream host tools work.

The README is the user's view, with the modes' status and the hardware limits that shape the app.
This page follows it in [Apps](index.md).

The pages, in reading order:

1. [Design](ubertooth-internals-design.md): what replaces the Ubertooth One, the layout and the stream loss.
2. [Demodulator studies](ubertooth-internals-demod.md): stages, simulator tables and the cycle budget.
3. [Demodulator bugs and bench logs](ubertooth-internals-bugs.md): the dated runs behind them.
4. [Measurements, bugs and status](ubertooth-internals-results.md): the first measurements and the other bugs.

The signal processing is told in the guides:

- the GFSK demodulator, its cycle budget and its sensitivity in
  [GFSK and Bluetooth LE](../modem/gfsk.md);
- the ring's decimation by four in [Gapless receive](../samples/rings.md);
- the retune time in [Tuning](../radio/tuning.md);
- the gain steps and the clip guard in [Gain](../radio/gain.md);
- the noise floor and DC spur against gain, and the ADC's clipping products at DC, in
  [Impairments](../radio/impairments.md).


```{toctree}
:maxdepth: 1
:hidden:

ubertooth-internals-design
ubertooth-internals-demod
ubertooth-internals-bugs
ubertooth-internals-results
```

<!-- nav-start -->
Previous: [ubertooth](../../apps/ubertooth/README.rst) · Up: [Apps](index.md) · Next: [ubertooth internals: design](ubertooth-internals-design.md)
<!-- nav-end -->
