# Chip notes

<!-- nav-start -->
Previous: [Reference](index.md) · Up: [Reference](index.md) · Next: [Code placement](code-placement.md)
<!-- nav-end -->

This page collects chip and board behaviour that Parts 1 and 2 do not cover: CPU and toolchain
costs, reset and boot quirks, board files and displays. Each entry says what happens, how it
shows up and how the code deals with it.

The bench boards are in [The radio](../radio/index.md#bench-setups). Register-level evidence is
on [ESP32-S3 registers](registers-esp32s3.md) and [ESP32-C6 registers](registers-esp32c6.md).
Where code and data live is in [Code placement](code-placement.md).

The chips come in the order S3, C6, C5, P4, S31: the C5's engine builds on the C6's, and the
S31's PIE is described against the P4's.

```{include} _chips/01-s3-c6-c5.md
```

```{include} _chips/02-p4.md
```

```{include} _chips/03-s31.md
```

<!-- nav-start -->
Previous: [Reference](index.md) · Up: [Reference](index.md) · Next: [Code placement](code-placement.md)
<!-- nav-end -->
