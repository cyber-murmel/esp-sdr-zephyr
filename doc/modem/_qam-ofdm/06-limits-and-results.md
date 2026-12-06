## Limits

- **The CPUs set the rate.** Receiver and sender work per frame bound every exchange ([Where the time goes](#where-the-time-goes)).
- **MER ceiling.** About 31 dB rules out 1024-QAM and above on a single carrier, and 256-QAM on OFDM ([MER ceilings](#mer-ceilings)).
- **Code margin.** 64-QAM at 30 MHz runs close to what RS corrects ([Throughput over the MAC](#throughput-over-the-mac)).

## Results

The best rate of each PHY and path. Each value is {term}`measured` (M); the setups are in the [bench log](../../dev/qam-ofdm-measurements.md).

| PHY and path | Throughput | Grade |
| --- | --- | --- |
| Single-carrier QAM over the MAC, 256-QAM, RS, frame pairs | 1.69 Mbit/s | [M](../../dev/qam-ofdm-measurements.md#qam-link) |
| OFDM over the MAC with ACKs, after the sender's rework | 5.5 Mbit/s | [M](../../dev/qam-ofdm-measurements.md#sender-build) |
| OFDM blind stream, 6 ms period, 6 to 8 % lost | 7.5 to 7.7 Mbit/s | [M](../../dev/qam-ofdm-measurements.md#sender-build) |
