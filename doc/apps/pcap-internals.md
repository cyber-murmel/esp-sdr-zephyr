# pcap internals

<!-- nav-start -->
Previous: [Every channel of a wideband stream](pcap/wideband.md) · Up: [Apps](index.md) · Next: [multiapp](../../apps/multiapp/README.rst)
<!-- nav-end -->

## Wideband bench log, 2026-11-10

The check of [Every channel of a wideband stream](pcap/wideband.md#check) ran on the VIEWE board and a host (Intel i7-12700H), at the desk. The channels closed 127 000 bursts, which went out as 16 962 records (M).

The design and measurement log of [pcap](../../apps/pcap/README.rst): the WHY2025 badge's ESP32-P4
demodulates and decodes what its ESP32-C6 radio receives and streams it over USB as pcapng for
Wireshark. Design note, 2026-10-26; implemented and measured on the badge on 2026-10-27.

The README has the usage, the modes and the output formats; this page follows it in
[Apps](index.md).

The signal chain is told in the guides:

- the C6's gapless 80 MS/s receive, burst-gated to the bursts, in [Gapless receive](../samples/rings.md);
- the channel mode's paced receive in [Paced streams](../samples/paced.md);
- the detectors, decoders and the generic analysis in [Burst gating and detection](../modem/burst-gating.md).

This page has the P4's pipeline, the follow mode, USB, the measurements on the badge, and the same
engine on MicroPython boards.

```{include} _pcap-internals/01-goal-and-scope.md
```

```{include} _pcap-internals/02-a-second-analysis-worker-2026-11-03.md
```

<!-- nav-start -->
Previous: [Every channel of a wideband stream](pcap/wideband.md) · Up: [Apps](index.md) · Next: [multiapp](../../apps/multiapp/README.rst)
<!-- nav-end -->
