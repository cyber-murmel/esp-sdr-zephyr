## Where the channelizer runs

This section is the design view of 2026-10-15. The note's biggest open question was where the
channelizer runs, and it read the repository as saying that no chip could do it at 40 MS/s. The
ESP32-S3 implementation a day later answered the question for that chip
([Implementation on the ESP32-S3](#implementation-on-the-esp32-s3)).

### Compute budget per chip

The inputs per chip, as of 2026-10-15 (sources: [Gapless receive](../../samples/rings.md),
[Chip notes](../../dev/chips.md) and `include/esp_sdr/esp_sdr_ring.h`):

| Chip | Input | Cost against the budget |
|---|---|---|
| ESP32-S3, two-stage FIR | the ring at 16 MS/s, 15 cycles per sample | fits at decimation 64 and up (about 12.7 cycles) and at 32 (14.4, with the second stage rounded to whole 8-tap groups), not at decimation 4 |
| ESP32-S3, boxcar of 4 | the same ring | about 9.5 cycles per sample |
| ESP32-S3, every 4th sample | the same ring | about 1 |
| ESP32-C5 | the diagnostic-bus ring: 40 MS/s of 4-bit I/Q gaplessly, 6.0 cycles per byte | box16 and a CIC3: 4.1 to 4.4 (5.7 with the USB service) |
| ESP32-C6 | no gapless raw stream; the CPU-paced receive reads the IQ estimator at a few MS/s at most ([Paced streams](../../samples/paced.md)) | |

- The boxcar's 9.5 cycles split into 4.5 to unpack and mix and 5 for the sums, the lanes split
  by index mod 4 with PIE's unzip (19 summed lane by lane, measured on the XIAO). The ring's
  side of this trade-off is in [Decimation by four](../../samples/rings-s3.md#decimation-by-four).
- The ESP32-C6 row is out of date: its gapless 80 MS/s receive came later
  ([Gapless receive](../../samples/rings-c6.md#esp32-c6-gapless-80-mss)).

The note concluded: a polyphase channelizer costs more per input sample than any of these, so it
will not run on the chip at 40 MS/s; on the C5 it would have to follow a decimating stage.

### USB bandwidth

USB rules out a host-side channelizer. Against the rates in
[Host transports](../../samples/transports.md) (about 1 MB/s on the S3, 500 kB/s on the C5 and C6),
raw 40 MS/s at 8 bit is 80 MB/s, 80 to 160 times more; 80 MS/s doubles that.

- Gated raw bursts to the host therefore only work below about 1 % duty cycle: occasional
  snapshots, not gapless sniffing.
- Gapless multi-channel capture needs the channelizer on the chip, at a rate and channel count
  the chip can carry. The API below stays the target for an on-chip version at lower rates or
  with fewer channels.
- Even the gate costs a few cycles per sample, so it needs measuring too.

