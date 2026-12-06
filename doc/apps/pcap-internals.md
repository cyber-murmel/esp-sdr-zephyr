# pcap internals

<!-- nav-start -->
Previous: [Every channel of a wideband stream](pcap/wideband.md) · Up: [Apps](index.md) · Next: [PTP chain](../../tests/bench/ptp_chain/README.rst)
<!-- nav-end -->

How the WHY2025 badge's ESP32-P4 demodulates and decodes what its ESP32-C6 radio receives and streams it over USB as pcapng for Wireshark. Read it after the [pcap](../../apps/pcap/README.rst) README to learn the pipeline, the follow mode, USB, the badge's measurements and the same engine on MicroPython boards.

## How to read this page

Status: design note of 2026-10-26; implemented and measured on the badge on 2026-10-27. The README has the usage, the modes and the output formats; this page follows it in [Apps](index.md).

The signal chain is told in the guides:

- the C6's gapless 80 MS/s receive, burst-gated to the bursts, in [Gapless receive](../samples/rings.md);
- the channel mode's paced receive in [Paced streams](../samples/paced.md);
- the detectors, decoders and the generic analysis in [Burst gating and detection](../modem/burst-gating.md).

This page has the P4's pipeline, the follow mode, USB, the measurements on the badge, and the same
engine on MicroPython boards. The measurement log is the last section.

```{include} _pcap-internals/01-goal-and-scope.md
```

```{include} _pcap-internals/02-on-the-boards-own-radio.md
```

```{include} _pcap-internals/03-measurements-on-the-badge.md
```

<!-- nav-start -->
Previous: [Every channel of a wideband stream](pcap/wideband.md) · Up: [Apps](index.md) · Next: [PTP chain](../../tests/bench/ptp_chain/README.rst)
<!-- nav-end -->
