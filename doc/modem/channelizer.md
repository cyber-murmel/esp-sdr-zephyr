# Channelizer

<!-- nav-start -->
Previous: [Modulation and coding](index.md) · Up: [Modulation and coding](index.md) · Next: [IEEE 802.15.4](ieee802154.md)
<!-- nav-end -->

A channelizer splits one wideband sample stream into a grid of narrow channels, so that a
receiver can watch many channels of a band at once.

This page is the first of [Modulation and coding](index.md): the Bluetooth LE captures in
[GFSK and Bluetooth LE](gfsk.md) and the survey in [Burst gating and detection](burst-gating.md) start from its
channels.

Two implementations exist:

- **ESP32-S3:** a channelized + burst-gated capture, `esp_sdr_chancap.h` (`CONFIG_ESP_SDR_CHANCAP`),
  used by [chancap](../../apps/chancap/README.rst). It started as a design note dated 2026-10-15
  and was built on the ESP32-S3 on 2026-10-16. Its input is the raw mode of the ESP32-S3 ring in
  [Gapless receive](../samples/rings.md).
- **ESP32-P4:** a fixed-point polyphase filterbank (`esdr_pfbq.h`) over the ESP32-C6's gapless
  stream, used by [osmosdr_bridge](../../apps/osmosdr_bridge/README.rst) and by
  [pcap](../../apps/pcap/README.rst) (see [Polyphase filterbank on the ESP32-P4](#polyphase-filterbank-on-the-esp32-p4)).

Most of the page describes the ESP32-S3 capture: its goal, pipeline, API, the design-time
sizing, the implementation and its measurements. Sections that hold the design view of
2026-10-15 say so.

```{include} _channelizer/01-goal-and-scope.md
```

```{include} _channelizer/02-pipeline.md
```

```{include} _channelizer/03-runtime-gating.md
```

```{include} _channelizer/04-sizing-and-timing.md
```

```{include} _channelizer/05-where-the-channelizer-runs.md
```

```{include} _channelizer/06-configuration-and-api.md
```

```{include} _channelizer/07-implementation-on-the-esp32-s3.md
```

```{include} _channelizer/08-measurements-on-the-esp32-s3.md
```

```{include} _channelizer/09-polyphase-filterbank-on-the-esp32-p4.md
```

```{include} _channelizer/10-open-points.md
```

<!-- nav-start -->
Previous: [Modulation and coding](index.md) · Up: [Modulation and coding](index.md) · Next: [IEEE 802.15.4](ieee802154.md)
<!-- nav-end -->
