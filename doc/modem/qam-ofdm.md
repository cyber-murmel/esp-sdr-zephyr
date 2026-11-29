# QAM and OFDM

<!-- nav-start -->
Previous: [Burst gating and detection](burst-gating.md) · Up: [Modulation and coding](index.md) · Next: [Error correction](fec.md)
<!-- nav-end -->

[link](../../apps/link/README.rst) is a packet radio link between two ESP32-S3 boards on the raw
Wi-Fi I/Q paths of the `esp-sdr` module, at the native 80 MS/s. It has two PHYs under one MAC:

- single-carrier QAM (`src/qam.c`);
- OFDM (`src/ofdm.c`, with its link frames in `src/ofdm_frame.c`);
- a CSMA/CA MAC with ARQ (`src/mac.c`) over either.

The rate is set by the CPUs, not the air: a frame is on air for 0.2 ms of each 10 ms exchange.
Most of this page is therefore about receiver and sender work per frame.

The PHYs loop-transmit their frames in the DAC and capture them in snapshots, the paths of
[Transmit](../samples/transmit.md) and [Snapshots](../samples/snapshots.md). In
[Modulation and coding](index.md) this page comes after [Burst gating and detection](burst-gating.md); the codes
the frames carry are on the next page, [Error correction](fec.md).

```{include} _qam-ofdm/01-single-carrier-qam.md
```

```{include} _qam-ofdm/02-medium-access.md
```

```{include} _qam-ofdm/03-ofdm.md
```

```{include} _qam-ofdm/04-mer-ceilings.md
```

```{include} _qam-ofdm/05-where-the-time-goes.md
```

<!-- nav-start -->
Previous: [Burst gating and detection](burst-gating.md) · Up: [Modulation and coding](index.md) · Next: [Error correction](fec.md)
<!-- nav-end -->
