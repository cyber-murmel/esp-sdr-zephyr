# GFSK and Bluetooth LE

<!-- nav-start -->
Previous: [IEEE 802.15.4](ieee802154.md) · Up: [Modulation and coding](index.md) · Next: [Burst gating and detection](burst-gating.md)
<!-- nav-end -->

This page covers the tree's GFSK receivers: the Ubertooth demodulator on the ESP32-S3, Bluetooth LE decoding of channelizer captures on the host, and the MicroPython burst receiver. It also covers the Ubertooth modulator. Read the demodulator first; the other parts stand alone. Mechanism sits in collapsed blocks.

## What GFSK is here

GFSK sends bits as small frequency steps of the carrier. A receiver measures the phase step between samples and slices it into bits. [IEEE 802.15.4](ieee802154.md) uses the same phase-difference idea in its discriminator.

The parts of this page:

- the [Ubertooth demodulator](#ubertooth-demodulator), on the ESP32-S3 ring's 4 MS/s stream, the largest part;
- the [Ubertooth modulator](#ubertooth-modulator-reused-symbols), which sends Bluetooth LE;
- [Bluetooth LE from channelizer captures](#bluetooth-le-from-channelizer-captures), on the host;
- the [MicroPython burst receiver](#micropython-burst-receiver).

The decoders of the pcap app, with their Bluetooth LE gates, are in [Burst gating and detection](burst-gating.md). The 2-GFSK parameters and the frame of the MicroPython data link are in [micropython](../../apps/micropython/README.rst).

```{include} _gfsk/01-ubertooth-demodulator.md
```

```{include} _gfsk/02-burst-edge-in-an-open-squelch.md
```

```{include} _gfsk/02a-results.md
```

```{include} _gfsk/03-ubertooth-modulator-replayed-symbols.md
```

```{include} _gfsk/04-bluetooth-le-from-channelizer-captures.md
```

```{include} _gfsk/05-micropython-burst-receiver.md
```

## Further reading

- **Use it:** [ubertooth](../../apps/ubertooth/README.rst): the modes, with the upstream host tools.
- **Go deeper:** [Demodulator studies](../apps/ubertooth-internals-demod.md): stages, simulator tables and the cycle budget.
- **Evidence:** [Demodulator bugs and bench logs](../apps/ubertooth-internals-bugs.md): the dated runs behind each result.
- **Look up:** [Hot loops](../dev/hot-loops.md): the cycle budgets of the S3's kernels.

<!-- nav-start -->
Previous: [IEEE 802.15.4](ieee802154.md) · Up: [Modulation and coding](index.md) · Next: [Burst gating and detection](burst-gating.md)
<!-- nav-end -->
