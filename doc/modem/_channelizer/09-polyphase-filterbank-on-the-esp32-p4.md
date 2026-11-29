## Polyphase filterbank on the ESP32-P4

The WHY2025 badge's ESP32-P4 channelizes the gapless stream of its ESP32-C6 radio in
[osmosdr_bridge](../../../apps/osmosdr_bridge/README.rst). The same bank feeds the survey of
[Burst gating and detection](../burst-gating.md).

### Requests and channel blocks

- With the C6 in gapless mode ([Gapless receive](../../samples/rings-c6.md#esp32-c6-gapless-80-mss))
  and a channelizer set (`ESDR_REQ_SET_CHANNELIZER`), the segment blocks go through a polyphase
  filterbank, 2x oversampled, and a burst detector per channel
  (`apps/common/include/esdr_pfbq.h`).
- The open channels' samples go out as `ESDR_BLK_CHAN` blocks.
- The request's fields, the block format and the host command are in
  [osmosdr_bridge](../../../apps/osmosdr_bridge/README.rst).

### Fixed point on PIE

- The filterbank runs in fixed point four frames at a time on the P4's PIE SIMD
  (`apps/common/src/esdr_pfbq_pie.S`), assembled by Espressif's assembler. What a build without
  that assembler does is in the README's build section.
- The rules for PIE code on the P4 are in [Chip notes](../../dev/chips.md).
- **Accuracy.** Against the float bank of the tests (`tests/common/src/esdr_pfb_ref.c`, the
  definition of `esdr_pfb.h` evaluated directly) the error stays within 0.4 sqrt(M) output units
  rms.
- `tests/unit/esdr_pfbq` checks that, and checks PIE against C bit for bit on the badge.

### Measured on the WHY2025 badge

- At 360 MHz the bridge takes 77 to 83 cycles a sample with 40 channels on busy 2.4 GHz air
  (filterbank 39, detector 15, channel blocks 10 to 15).
- The C6's whole link, 3.9 M samples/s kept at a fixed low threshold, went through with 12 to 27 %
  of the CPU to spare and nothing dropped.
- The float bank had managed some 1 M samples/s.

