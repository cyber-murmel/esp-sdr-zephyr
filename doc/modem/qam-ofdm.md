# QAM and OFDM

<!-- nav-start -->
Previous: [Burst gating and detection](burst-gating.md) · Up: [Modulation and coding](index.md) · Next: [Error correction](fec.md)
<!-- nav-end -->

This page describes the two PHYs of the link app, single-carrier QAM and OFDM, and the medium access that runs over either. It says what limits the rate and which headline throughput each PHY reaches. Read [Transmit](../samples/transmit.md) and [Snapshots](../samples/snapshots.md) first.

## How the link works

[link](../../apps/link/README.rst) is a packet radio link between two ESP32-S3 boards. It runs on the raw Wi-Fi I/Q paths of the `esp-sdr` module at the native 80 MS/s. Two PHYs share one MAC:

- single-carrier QAM (`src/qam.c`);
- OFDM (`src/ofdm.c`, with its link frames in `src/ofdm_frame.c`);
- a CSMA/CA MAC with ARQ (`src/mac.c`) over either.

The CPUs set the rate, not the air: a frame is on air for 0.2 ms of each 10 ms exchange. Most of this page is therefore about receiver and sender work per frame.

The headline throughput is 5.5 Mbit/s over the MAC and 7.5 to 7.7 Mbit/s blind for OFDM (M, [Sender](#sender)). For single-carrier QAM it is up to 1.69 Mbit/s (M, [QAM throughput](#qam-throughput)). [Results](#results) has the table.

The PHYs loop-transmit their frames in the DAC and capture them in snapshots, the paths of [Transmit](../samples/transmit.md) and [Snapshots](../samples/snapshots.md). Every result below is graded and links to the [bench log](../dev/qam-ofdm-measurements.md).

```{include} _qam-ofdm/01-single-carrier-qam.md
```

```{include} _qam-ofdm/02-medium-access.md
```

```{include} _qam-ofdm/02a-use-it.md
```

```{include} _qam-ofdm/03-ofdm.md
```

```{include} _qam-ofdm/04-mer-ceilings.md
```

```{include} _qam-ofdm/05-where-the-time-goes.md
```

```{include} _qam-ofdm/06-limits-and-results.md
```

## Further reading

- **Use it:** [Transmit](../samples/transmit.md): loop-transmit a frame from the DAC.
- **Use it:** [Snapshots](../samples/snapshots.md): capture the frames the PHYs decode.
- **Go deeper:** [Impairments](../radio/impairments.md): phase noise and clock offset between boards.
- **Evidence:** [QAM and OFDM measurements](../dev/qam-ofdm-measurements.md): setups, full tables and before and after runs.
- **Look up:** [Gain](../radio/gain.md): compression and headroom that set the working point.

<!-- nav-start -->
Previous: [Burst gating and detection](burst-gating.md) · Up: [Modulation and coding](index.md) · Next: [Error correction](fec.md)
<!-- nav-end -->
