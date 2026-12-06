# Channelizer

<!-- nav-start -->
Previous: [Receiver tasks](receiver-tasks.md) · Up: [Modulation and coding](index.md) · Next: [IEEE 802.15.4](ieee802154.md)
<!-- nav-end -->

A channelizer splits one wideband sample stream into a grid of narrow channels, so a receiver can watch many channels of a band at once. This page explains the pipeline, the API, the four gating modes and the limits on the ESP32-S3 and the ESP32-P4. You need [Gapless receive](../samples/rings.md) first.

```{include} _channelizer/01-concept.md
```

```{include} _channelizer/02-use-it.md
```

```{include} _channelizer/03-per-chip.md
```

```{include} _channelizer/04-limits.md
```

```{include} _channelizer/05-results.md
```

## Further reading

- **Use it:** [chancap](../../apps/chancap/README.rst): the app that runs the S3 capture.
- **Go deeper:** [Burst gating and detection](burst-gating.md): the survey that starts from the P4 channels.
- **Go deeper:** [Gapless receive](../samples/rings.md): the ring that feeds the channelizer.
- **Evidence:** [Channelizer bench and design note](../dev/channelizer-measurements.md): cycle costs, sizing and history.
- **Look up:** [Chip notes](../dev/chips.md): rules for PIE code and ROM copies.

<!-- nav-start -->
Previous: [Receiver tasks](receiver-tasks.md) · Up: [Modulation and coding](index.md) · Next: [IEEE 802.15.4](ieee802154.md)
<!-- nav-end -->
