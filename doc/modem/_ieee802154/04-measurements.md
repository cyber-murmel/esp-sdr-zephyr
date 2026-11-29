## Measurements

### Simulated error rate

The PHY decodes every frame from 6 dB SNR up, with carrier offsets up to 100 kHz
(`scripts/unit-tables.sh phy`, 300 frames per point, DC offset 100 LSB; how to regenerate it is
in [Testing](../../dev/testing-unit.md#sweep-tables)):

| SNR dB | PER at 0 Hz | PER at 50 kHz | PER at 100 kHz |
| --- | --- | --- | --- |
| 0 | 0.993 | 0.990 | 0.993 |
| 2 | 0.337 | 0.390 | 0.550 |
| 4 | 0.007 | 0.003 | 0.010 |
| 6 to 16 | 0.000 | 0.000 | 0.000 |

- No frame was delivered twice or with wrong content.
- SNR is measured over the full 4 MHz sample bandwidth, so the in-band SNR is roughly 3 dB
  higher.

### Driver chain and on the air

This is the 802.15.4 side of the decimation trade-off in
[Decimation by four](../../samples/rings-s3.md#decimation-by-four).

#### Simulated driver chain

`scripts/unit-tables.sh dsp` runs the driver's chain: DAC words, resampling to 16 MS/s, delay,
carrier offset, DC, noise, 10-bit receive words, mix and decimation, PHY. All frames decode down
to:

| Decimation | Lowest SNR over 16 MHz |
| --- | --- |
| snapshot FIR | -2 dB |
| boxcar (sum of four) | 0 dB (2 dB more) |
| every fourth sample (the driver's) | 6 dB |

Summing the four keeps the noise of the 12 MHz outside the channel from folding into it: about
6 dB for white noise.

#### On the air, 2026-11-13

On the air it was more. The XIAO C6 sent 200 test frames a step on channel 20 to the XIAO S3;
half of them came through at:

| Decimation | 50 % point (C6 transmit power) | Frames received |
| --- | --- | --- |
| every fourth sample | about -5 dBm | three rounds: 75, 66 and 28 at -6 dBm, none at -12 |
| sums, 2048-sample units | about -13.5 dBm | 152 at -9 dBm, 159 at -12, 32 at -15 |

In 1024-sample units the ring abandons every unit with the sums.

#### Losses above the 50 % point, 2026-11-15

- Above the 50 % point the losses do not fall to nothing. At the C6's default power the S3 lost
  2 to 67 % of the frames depending on the hour: on channel 20 5 %, ten minutes later 33 to 67 %
  with the same PHY code, a quarter of an hour after that 8 %.
- This held with the receive gain fixed anywhere from 30 to 70 as with the AGC, and it was not
  more after a boot.
- `wpan status` counts where the phase trackers' frames went (`phy trackers`). The lost frames are
  found (four preamble symbols in a row) and then break off before the SFD or in the frame, on a
  wrong symbol or one with more than 10 chip errors.
- Going on with the best match through the PSDU only turned the drops there into bad FCSs: 1119,
  1116 and 1121 of 1200 frames delivered with limits of 10, 16 and 31 errors. So the frames are
  corrupted on the air.
- This desk's S3 hears the C6 only by leakage (its antenna port goes to a terminated switch port),
  and every fourth sample also brings in whatever else the 16 MHz capture holds.

### Interop with the ESP32-C6

- **Channels 11 to 25:** 200 of 200 test frames with 100-byte payloads in each direction on
  channels 11, 15 and 20, over a coax cable, and 50 of 50 ACKs received by the S3 for frames that
  asked for one (before the ring ran 1024-sample units; since then see
  [ACKs, receiving and sending](#acks-receiving-and-sending)).
- `tests/bench/wpan` selects the C6's U.FL port (`CONFIG_XIAO_ESP32C6_EXT_ANTENNA=y`).
- **ACKs sent by the S3:** see [Results](#results).
- **Channel 26** from the C6 does not decode: see [Channel 26 from the C6](#channel-26-from-the-c6).

