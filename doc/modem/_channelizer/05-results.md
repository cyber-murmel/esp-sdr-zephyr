## Results

On the ESP32-S3 the ring and the channelizer each have 15 cycles per input sample at 16 MS/s. The bench measured these costs ({term}`measured`, M). The setup is in the [bench log](../../dev/channelizer-measurements.md#s3-cycle-budget-bench-date-not-recorded).

| Path | Ring CPU | Channelizer CPU | Grade |
|---|---|---|---|
| 8 x 2 MHz at 2 MS/s (BLE, both CPUs) | 11.5 (unpack 3.0, branch sums 7.1, history 1.1) | 11.6 (kernels 5.7, channels 3.5, gate) | [M](../../dev/channelizer-measurements.md#s3-cycle-budget-bench-date-not-recorded) |
| 3 x 5 MHz at 4 MS/s (802.15.4, decimators) | 6.5 (copy, power) | 56 (13.7 per channel: mixer and 32-tap FIR on the vector unit) | [M](../../dev/channelizer-measurements.md#s3-cycle-budget-bench-date-not-recorded) |

- **BLE grid.** It runs in real time on average (M). On the air with the gates on, a few percent of the ring captures still end in an overrun (M). The channelizer falls up to 620 us behind the sink, against 416 us of hand-over ring, from a single long event on CPU 0 that is still being hunted.
- **Gapless mode.** With both gates off and all eight channels streaming into PSRAM it needs about 25 to 33 cycles per sample (M), so gapless mode is a debugging mode.
- **Decimator bank.** Three 802.15.4 channels at 4 MS/s cost 3.8 times the budget (M). The bank needs part of its work on the ring's CPU, or fewer taps.

On the ESP32-P4 the bench measured the polyphase filterbank on the WHY2025 badge ([bench log](../../dev/channelizer-measurements.md#p4-badge-bench-date-not-recorded)).

- At 360 MHz the bridge takes 77 to 83 cycles a sample with 40 channels on busy 2.4 GHz air (M). The filterbank takes 39, the detector 15 and the channel blocks 10 to 15.
- The C6's whole link, 3.9 M samples/s kept at a fixed low threshold, went through with 12 to 27 % of the CPU to spare and nothing dropped (M).
- The float bank had managed some 1 M samples/s (M).
