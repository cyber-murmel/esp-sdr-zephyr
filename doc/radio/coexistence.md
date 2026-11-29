# Coexistence

<!-- nav-start -->
Previous: [Crystal calibration](crystal-calibration.md) · Up: [The radio](index.md) · Next: [Samples in and out](../samples/index.md)
<!-- nav-end -->

This page explains how the SDR, Wi-Fi and ESP-NOW can live on one radio: what they share, the
modes that work, how the S3's PHY power-down was measured, and what runtime loading of the
radio stacks (llext) needs per chip. The bench is the multiapp `coex` extension (`apps/multiapp/ext/coex.c`).

```{include} _coexistence/01-answer-shared-modes.md
```

```{include} _coexistence/02-s3-measurements-llext.md
```

```{include} _coexistence/03-per-chip-plan-evidence.md
```

<!-- nav-start -->
Previous: [Crystal calibration](crystal-calibration.md) · Up: [The radio](index.md) · Next: [Samples in and out](../samples/index.md)
<!-- nav-end -->
