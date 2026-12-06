# Channelizer bench and design note

<!-- nav-start -->
Previous: [Coexistence measurements](coexistence-measurements.md) · Up: [Reference](index.md) · Next: [QAM and OFDM measurements](qam-ofdm-measurements.md)
<!-- nav-end -->

Status: current. This log holds the cycle measurements, the design-time sizing and the dated history behind [Channelizer](../modem/channelizer.md). The summary comes first, then one entry per bench or note. An entry says "date not recorded" where its source gives none. The grade of each value is defined in the [Glossary](../glossary.md).

## Summary

| Result | Chip | Where the value stands | Grade | Entry |
|---|---|---|---|---|
| Cycles per input sample, BLE grid and 802.15.4 grid | ESP32-S3 | [Results](../modem/channelizer.md#results) | M | [Cycle budget](#s3-cycle-budget-bench-date-not-recorded) |
| Overrun on the air | ESP32-S3 | [Results](../modem/channelizer.md#results) | M | [Cycle budget](#s3-cycle-budget-bench-date-not-recorded) |
| Cost of CPU 0 interrupts and threads | ESP32-S3 | reasons only on [Per chip](../modem/channelizer.md#esp32-s3); values in this entry | M | [CPU 0 costs](#s3-cpu-0-costs-bench-date-not-recorded) |
| Bridge cycles per sample, 40 channels | ESP32-P4 | [Results](../modem/channelizer.md#results) | M | [Badge bench](#p4-badge-bench-date-not-recorded) |
| Sizing and compute budget of the design | all | [Limits](../modem/channelizer.md#limits) | D | [Design note](#design-note-2026-10-15) |

## S3 cycle budget, bench (date not recorded)

Measured with the test's bench, in cycles per input sample. 15 are available per CPU at 16 MS/s. The implementation was built on 2026-10-16.

| Path | Ring CPU | Channelizer CPU |
|---|---|---|
| 8 x 2 MHz at 2 MS/s (BLE, both CPUs) | 11.5 (unpack 3.0, branch sums 7.1, history 1.1) | 11.6 (kernels 5.7, channels 3.5, gate) |
| 3 x 5 MHz at 4 MS/s (802.15.4, decimators) | 6.5 (copy, power) | 56 (13.7 per channel: mixer and 32-tap FIR on the vector unit) |

- **BLE grid.** It runs in real time on average. On the air with the gates on, a few percent of the ring captures still end in an overrun: the channelizer falls up to 620 us behind the sink, against 416 us of hand-over ring, from a single long event on CPU 0 that is still being hunted.
- **Gapless mode.** With both gates off and all eight channels streaming into PSRAM it needs about 25 to 33 cycles per sample, so gapless mode is a debugging mode.
- **Decimator bank.** Three 802.15.4 channels at 4 MS/s cost 3.8 times its budget: it needs part of its work on the ring's CPU, or fewer taps.

## S3 CPU 0 costs, bench (date not recorded)

Why the chancap images set up CPU 0 as they do ([Per chip](../modem/channelizer.md#esp32-s3)):

- The Wi-Fi MAC interrupt handler took 400 us per decoded packet, so the channelizer holds it off on its CPU for the run.
- The USB device stack's thread, the DWC2 driver's thread and the CDC-ACM class's work queue are cooperative by default. They held CPU 0 for 160 to 800 us per transfer burst, measured by sampling CPU 0's current thread from the ring's CPU. The chancap images run them preemptible.
- A wake-up from the sink would beat a sleeping tick, but a `k_sem_give()` from the ring loop cost the ring thousands of abandoned units a second. The two software interrupts the ring's CPU could raise belong to the flash stall.

## P4 badge bench (date not recorded)

The polyphase filterbank on the WHY2025 badge's ESP32-P4:

- At 360 MHz the bridge takes 77 to 83 cycles a sample with 40 channels on busy 2.4 GHz air (filterbank 39, detector 15, channel blocks 10 to 15).
- The C6's whole link, 3.9 M samples/s kept at a fixed low threshold, went through with 12 to 27 % of the CPU to spare and nothing dropped.
- The float bank had managed some 1 M samples/s.

## Design note 2026-10-15

The design note of 2026-10-15 chose the goal and the API. The ESP32-S3 implementation followed a day later, on 2026-10-16. The note's biggest open question was where the channelizer runs, and it read the repository as saying that no chip could do it at 40 MS/s. The S3 implementation answered the question for that chip.

### Sizing and timing

The timing values come from the protocol specs. The buffer sizes are arithmetic at 16-bit I/Q (4 bytes per complex sample) and become final once the detector window and filter are chosen.

| Item | Value | Basis |
|---|---|---|
| BLE 1M preamble + access address | 40 us | BLE spec |
| 802.15.4 sync header (preamble + SFD) | 160 us | 802.15.4 O-QPSK PHY |
| BLE inter-frame space | 150 us | BLE spec |
| 802.15.4 ACK turnaround | 192 us | 802.15.4 spec; see [The deadline](../modem/ieee802154.md#the-deadline) |
| Lookback (delay line) | 64 us + filter length | detector delay estimate + margin |
| Hang time | 250 us | covers a reply after the gap |
| Raw delay line at 40 MS/s | 2560 samples, about 10 KB | 64 us × 40 MS/s |
| Per-channel rate, BLE grid | 4 MS/s | 2 MHz spacing × oversample 2 |
| Channels in 40 MHz | about 20 BLE, 8 of 16 802.15.4 | 2 MHz and 5 MHz spacing |
| One BLE capture, longest 1M packet (about 2.1 ms) + hang | about 9400 samples, about 37 KB | 2.37 ms × 4 MS/s |

The last row sizes the capture slab: a few dozen BLE captures in flight need about 1 MB, which points at PSRAM for the slab.

As of the design note, no chip has a gapless 16-bit 40 MS/s input. The delay line on the inputs that exist:

- the ESP32-C5's 40 MS/s diagnostic-bus stream carries one byte per sample (4-bit I/Q), so 2560 bytes;
- the ESP32-S3 ring runs at 16 MS/s, so 1024 samples.

### Compute budget per chip

The inputs per chip, as of 2026-10-15 (sources: [Gapless receive](../samples/rings.md), [Chip notes](chips.md) and `include/esp_sdr/esp_sdr_ring.h`):

| Chip | Input | Cost against the budget |
|---|---|---|
| ESP32-S3, two-stage FIR | the ring at 16 MS/s, 15 cycles per sample | fits at decimation 64 and up (about 12.7 cycles) and at 32 (14.4, with the second stage rounded to whole 8-tap groups), not at decimation 4 |
| ESP32-S3, boxcar of 4 | the same ring | about 9.5 cycles per sample |
| ESP32-S3, every 4th sample | the same ring | about 1 |
| ESP32-C5 | the diagnostic-bus ring: 40 MS/s of 4-bit I/Q gaplessly, 6.0 cycles per byte | box16 and a CIC3: 4.1 to 4.4 (5.7 with the USB service) |
| ESP32-C6 | no gapless raw stream; the CPU-paced receive reads the IQ estimator at a few MS/s at most ([Paced streams](../samples/paced.md)) | |

- The boxcar's 9.5 cycles split into 4.5 to unpack and mix and 5 for the sums, the lanes split by index mod 4 with PIE's unzip (19 summed lane by lane, measured on the XIAO). The ring's side of this trade-off is in [Decimation by four](../samples/rings-s3.md#decimation-by-four).
- The ESP32-C6 row is out of date: its gapless 80 MS/s receive came later ([Gapless receive](../samples/rings-c6.md#esp32-c6-gapless-80-mss)).

The note concluded: a polyphase channelizer costs more per input sample than any of these, so it will not run on the chip at 40 MS/s; on the C5 it would have to follow a decimating stage.

### USB bandwidth

USB rules out a host-side channelizer. Against the rates in [Host transports](../samples/transports.md) (about 1 MB/s on the S3, 500 kB/s on the C5 and C6), raw 40 MS/s at 8 bit is 80 MB/s, 80 to 160 times more; 80 MS/s doubles that.

- Gated raw bursts to the host therefore only work below about 1 % duty cycle: occasional snapshots, not gapless sniffing.
- Gapless multi-channel capture needs the channelizer on the chip, at a rate and channel count the chip can carry. The API stays the target for an on-chip version at lower rates or with fewer channels.
- Even the gate costs a few cycles per sample, so it needs measuring too.

### Open questions of the note

- **Hardware help.** Check whether the PHY's own energy detection or AGC state can serve as the wideband gate without touching samples. The decomp notes are the place to look.
- **Capture boundaries in VRT.** Mark where one capture ends: a trailer bit, a capture sequence number in a context field, or the host inferring it from timestamp gaps. `vrt_rx.c` already sets the trailer's sample-loss bit on each burst's first packet, and `bursts()` in `apps/vrt_49_2/tools/esp_sdr_lab.py` merges packets into bursts by timestamp. Answered since: [chancap](../../apps/chancap/README.rst) marks first, last, truncated and chunk with trailer bits.
- **Mixed grids.** BLE and 802.15.4 together need two instances or a finer common grid (1 MHz). Decide once the single-grid version works.
- **Existing pieces.** No channelizer or energy gate existed in the repo yet. The closest were the CSMA noise-floor calibration in `apps/link/src/mac.c` (one-shot, dB above a median floor) and the 802.15.4 driver's sink-to-thread hand-over.
- **Next steps.** Benchmark a gate and an M = 32 channelizer on the C5 and the S3, prototype the host side in GNU Radio, then decide the split.

What was done instead: the S3 carries an 8-channel bank at 16 MS/s, so the split question answered itself for that chip; the C5 stays open.

<!-- nav-start -->
Previous: [Coexistence measurements](coexistence-measurements.md) · Up: [Reference](index.md) · Next: [QAM and OFDM measurements](qam-ofdm-measurements.md)
<!-- nav-end -->
