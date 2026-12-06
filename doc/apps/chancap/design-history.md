# Design history

<!-- nav-start -->
Previous: [chancap reference](index.md) · Up: [chancap reference](index.md) · Next: [lora](../../../apps/lora/README.rst)
<!-- nav-end -->

## Bench check, 2026-10-18

On the bench, with the ESP32-C5 advertising through the RF switch, Wireshark showed the C5's `ADV_SCAN_IND` with the CRC valid, along with the advertisers nearby. About a third of the C5's advertisements on channel 37 came through; the rest were lost to channelizer overruns (see [Limitations](../../../apps/chancap/README.rst)).

Part of the reference of [chancap](../../../apps/chancap/README.rst).

## Design history

The design note of 2026-10-15 chose the format; the app was built on 2026-10-16. The note's plan,
with its remarks on the code of that time:

### Transport choice

- On the S3 the chip keeps sending VITA 49.2, the transport `apps/vrt_49_2` (S3 variant) already uses (UDP
  over IPv6 on a USB CDC-NCM link).
- The C5 and C6 stream the osmosdr protocol over USB-Serial-JTAG instead
  (`apps/osmosdr (serial variant)`); VRT there would be new.

### Streams

- The chip side was to reuse `vrt_rx.c`.
- `apps/vrt_49_2` (S3 variant) had one stream with a build-time ID (`CONFIG_APP_RX_STREAM_ID`).
- It routed commands for any other ID to the transmitter.
- It kept its packet counter and context state in single variables.
- So the per-channel streams needed a new ID range and per-stream state.

### Context packets

The design put a context packet per stream on start and on change:

| Field | Value |
| --- | --- |
| RF reference frequency | that channel's center |
| sample rate and bandwidth | the per-channel rate |
| payload format | 8, 12 or 16 bit |

The existing code filled all of these, the RF reference at whole-MHz resolution (channel centers
need Hz).

### Timestamps and items

- TSI and TSF were to carry the time of the first sample, derived from the raw sample index.
- `vrt_rx.c` stamped the capture's arming time instead (TSI "other", seconds since boot; TSF real
  time in picoseconds).
- 16-bit items by default: after channelization the per-channel rate is low enough that the
  bandwidth saving of 8 bit is not needed.

<!-- nav-start -->
Previous: [chancap reference](index.md) · Up: [chancap reference](index.md) · Next: [lora](../../../apps/lora/README.rst)
<!-- nav-end -->
