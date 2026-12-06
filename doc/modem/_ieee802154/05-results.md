## Results

The software radio runs on hardware against the native radio of an ESP32-C6, both ways. It acknowledges frames to its address 192 us after their end for 397 of 400 ([Sending ACKs](#sending-acks)). The grades are {term}`measured` (M) and the sources are in the [802.15.4 log](../../dev/ieee802154-measurements.md).

### Simulated error rate

The PHY decodes every frame from 6 dB SNR up, with carrier offsets up to 100 kHz. This is D (simulated): `scripts/unit-tables.sh phy`, 300 frames per point, DC offset 100 LSB. How to regenerate the table is in [Testing](../../dev/testing-unit.md#sweep-tables).

| SNR dB | PER at 0 Hz | PER at 50 kHz | PER at 100 kHz | Grade |
| --- | --- | --- | --- | --- |
| 0 | 0.993 | 0.990 | 0.993 | D (simulated) |
| 2 | 0.337 | 0.390 | 0.550 | D (simulated) |
| 4 | 0.007 | 0.003 | 0.010 | D (simulated) |
| 6 to 16 | 0.000 | 0.000 | 0.000 | D (simulated) |

- No frame was delivered twice or with wrong content.
- SNR is measured over the full 4 MHz sample bandwidth, so the in-band SNR is roughly 3 dB higher.

### Driver chain and on the air

This is the 802.15.4 side of the decimation trade-off in [Decimation by four](../../samples/rings-s3.md#decimation-by-four).

`scripts/unit-tables.sh dsp` runs the driver's chain in simulation: DAC words, resampling to 16 MS/s, delay, carrier offset, DC, noise, 10-bit receive words, mix and decimation, PHY. All frames decode down to:

| Decimation | Lowest SNR over 16 MHz | Grade |
| --- | --- | --- |
| snapshot FIR | -2 dB | D (simulated) |
| boxcar (sum of four) | 0 dB (2 dB more) | D (simulated) |
| every fourth sample (the driver's) | 6 dB | D (simulated) |

Summing the four keeps the noise of the 12 MHz outside the channel from folding into it: about 6 dB for white noise.

On the air it was more. The C6 sent test frames to the S3. Half of them came through at the transmit powers below (M, [log](../../dev/ieee802154-measurements.md#decimation-on-the-air-bench-2026-11-13)):

| Decimation | 50 % point (C6 transmit power) | Grade |
| --- | --- | --- |
| every fourth sample | about -5 dBm | M (on the air) |
| sums, 2048-sample units | about -13.5 dBm | M (on the air) |

In 1024-sample units the ring abandons every unit with the sums.

### Interop with the ESP32-C6

- **Frames.** At 1024-sample units interop is 197 to 200 of 200 test frames per direction (M, [log](../../dev/ieee802154-measurements.md#interop-with-the-esp32-c6-benches-2026-10-12-and-others)).
- **ACKs received by the S3.** 48 to 49 of 50 for frames that asked for one (M, same log).
- **ACKs sent by the S3:** see below.
- **Channel 26** from the C6 does not decode: see [Channel 26 from the C6](#channel-26-from-the-c6).

### ACKs sent by the S3

The C6 sent to the S3 and reported ok when its hardware got the ACK (M, [log](../../dev/ieee802154-measurements.md#ack-results-bench-2026-10-12)).

- **Channel 15.** Payloads of 8, 16, 50 and 100 bytes each got 200 of 200 ACKs.
- **Channels 11, 20 and 25.** Payloads of 8 and 100 bytes got 197 to 200 of 200. Each miss was a frame the S3 did not receive, because the PHY skips samples ([Open](#open)).
- **No ACK.** The S3 sent none in promiscuous mode, for broadcast frames or for another address.
- **Start.** The ACK started 192 us after the frame's end for 397 of 400. The rest started up to about 350 us after it.
- **Verdict.** The FCS verdict came on average 115 to 125 us after the end, at most 150 to 226 us.
