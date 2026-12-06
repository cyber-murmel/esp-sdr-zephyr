# ubertooth internals: design

<!-- nav-start -->
Previous: [ubertooth internals](ubertooth-internals.md) · Up: [ubertooth internals](ubertooth-internals.md) · Next: [ubertooth internals: demodulator studies](ubertooth-internals-demod.md)
<!-- nav-end -->

What replaces the Ubertooth One's image and radio in the [ubertooth](../../apps/ubertooth/README.rst) app, how the sample ring is built, and why CPU 0 loses part of the stream. Read it to see why the code is laid out as it is.

Status: implemented; measured 2026-11-11 to 2026-11-13. Figures are measured (M) unless marked derived (D). Part of [ubertooth internals](ubertooth-internals.md).

## Summary

| Mechanism | Today | Detail |
| --- | --- | --- |
| Signal path | boxcar-4 ring stream, 4 MS/s, channel at DC | [Signal path](#signal-path) |
| Sample ring | 8192 samples (2 ms) of 8 bits, a queue of 8 holes | [The sample ring](#the-sample-ring) |
| Ring sink | vector 8-bit pack, 8.7 to 8.8 cycles a pair (M) | [The sink's 8-bit pack](#the-sinks-8-bit-pack) |
| CPU 0 | USB polls held up to 16 ms, hot flash code in a 12 KB block | [CPU 0 and the instruction cache](#cpu-0-and-the-instruction-cache) |
| Stream loss | layout of flash code decides it, not the code | [Layout and stream loss](#layout-and-stream-loss) |
| Memory | 1488 B free below the banks, 2.8 KB in the high region | [Memory](#memory) |

```{include} _ubertooth-internals-design/01-what-replaces-the-ubertooth-one.md
```

```{include} _ubertooth-internals-design/02-layout-and-stream-loss.md
```

<!-- nav-start -->
Previous: [ubertooth internals](ubertooth-internals.md) · Up: [ubertooth internals](ubertooth-internals.md) · Next: [ubertooth internals: demodulator studies](ubertooth-internals-demod.md)
<!-- nav-end -->
