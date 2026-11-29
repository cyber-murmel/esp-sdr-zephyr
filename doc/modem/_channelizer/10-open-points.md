## Open points

### Design questions of 2026-10-15

These are the design note's open questions and plan. The compute and USB questions are in
[Where the channelizer runs](#where-the-channelizer-runs).

- **Hardware help.** Check whether the PHY's own energy detection or AGC state can serve as the
  wideband gate without touching samples. The decomp notes are the place to look.
- **Capture boundaries in VRT.** Mark where one capture ends.
  - The options: a trailer bit, a capture sequence number in a context field, or the host
    inferring it from timestamp gaps.
  - `vrt_rx.c` already sets the trailer's sample-loss bit on each burst's first packet.
  - `bursts()` in `apps/vrt_49_2/tools/esp_sdr_lab.py` merges packets into bursts by timestamp.
  - Answered since: [chancap](../../../apps/chancap/README.rst) marks first, last, truncated and
    chunk with trailer bits.
- **Mixed grids.** BLE and 802.15.4 together need two instances or a finer common grid (1 MHz).
  Decide once the single-grid version works.
- **Existing pieces.** No channelizer or energy gate existed in the repo yet. The closest were
  the CSMA noise-floor calibration in `apps/link/src/mac.c` (one-shot, dB above a median floor)
  and the 802.15.4 driver's sink-to-thread hand-over.
- **Next steps.** Benchmark a gate and an M = 32 channelizer on the C5 and the S3, prototype the
  host side in GNU Radio, then decide the split.

What was done instead: the S3 carries an 8-channel bank at 16 MS/s, so the split question
answered itself for that chip; the C5 stays open.

### Open after the implementation

- the remaining overrun source and the decimator bank's budget
  ([Measurements on the ESP32-S3](#measurements-on-the-esp32-s3));
- capture rates on the air;
- the C5: its diagnostic-bus ring at 40 MS/s and 4 bits would need the bank behind a decimating
  stage;
- mixed grids;
- the PHY's own energy detection as a cheaper wideband gate.

