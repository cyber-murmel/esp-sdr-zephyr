# GFSK and Bluetooth LE

<!-- nav-start -->
Previous: [IEEE 802.15.4](ieee802154.md) · Up: [Modulation and coding](index.md) · Next: [Burst gating and detection](burst-gating.md)
<!-- nav-end -->

This page covers three of the tree's GFSK receivers in turn:

- the [Ubertooth demodulator](#ubertooth-demodulator), on the ESP32-S3 ring's 4 MS/s stream, the
  largest part of the page;
- [Bluetooth LE from channelizer captures](#bluetooth-le-from-channelizer-captures), on the host;
- the [MicroPython burst receiver](#micropython-burst-receiver).

This page follows [IEEE 802.15.4](ieee802154.md): the Ubertooth demodulator's discriminator is
the same phase-difference idea as that PHY's. The decoders of the pcap app, with their Bluetooth
LE gates, are in [Burst gating and detection](burst-gating.md), the next page.

The 2-GFSK parameters and the frame of the MicroPython data link are in
[micropython](../../apps/micropython/README.rst).

```{include} _gfsk/01-ubertooth-demodulator.md
```

```{include} _gfsk/02-burst-edge-in-an-open-squelch.md
```

```{include} _gfsk/03-ubertooth-modulator-replayed-symbols.md
```

```{include} _gfsk/04-bluetooth-le-from-channelizer-captures.md
```

```{include} _gfsk/05-micropython-burst-receiver.md
```

<!-- nav-start -->
Previous: [IEEE 802.15.4](ieee802154.md) · Up: [Modulation and coding](index.md) · Next: [Burst gating and detection](burst-gating.md)
<!-- nav-end -->
