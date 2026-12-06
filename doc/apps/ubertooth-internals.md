# ubertooth internals

<!-- nav-start -->
Previous: [ubertooth](../../apps/ubertooth/README.rst) · Up: [Apps](index.md) · Next: [ubertooth internals: design](ubertooth-internals-design.md)
<!-- nav-end -->

How the [ubertooth](../../apps/ubertooth/README.rst) app runs the device side of an [Ubertooth One](https://github.com/greatscottgadgets/ubertooth) on the ESP32-S3's software radio, so the unmodified upstream host tools work. Read it after the README for the design, the bench logs and the bugs.

Status: every mode runs on a board, connection following included; [open points](ubertooth-internals-results.md#status-and-open-points).

## Pages

The README is the user's view, with the modes' status and the hardware limits that shape the app. This page follows it in [Apps](index.md). The pages, in reading order:

1. [Design](ubertooth-internals-design.md): what replaces the Ubertooth One, the layout and the stream loss.
2. [Demodulator studies](ubertooth-internals-demod.md): stages, simulator tables and the cycle budget.
3. [Demodulator bugs and bench logs](ubertooth-internals-bugs.md): the demodulator's bugs and the dated runs behind the studies.
4. [First measurements and other bugs](ubertooth-internals-results.md): the first runs, the bugs outside the demodulator, the status and the open points.

## Signal processing in the guides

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
