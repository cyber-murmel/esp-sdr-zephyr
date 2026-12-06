# IEEE 802.15.4 bench

<!-- nav-start -->
Previous: [QAM and OFDM measurements](qam-ofdm-measurements.md) · Up: [Reference](index.md) · Next: [PTP chain measurements](ptp-chain-measurements.md)
<!-- nav-end -->

This log holds the setups, dates and bench tables behind [IEEE 802.15.4](../modem/ieee802154.md). The summary comes first, then one entry per run. An entry says "date not recorded" where its source gives none.

## Summary

| Result | Chip | Where the value stands | Grade | Entry |
|---|---|---|---|---|
| ACKs sent by the S3, start and counts | S3 with C6 | [Results](../modem/ieee802154.md#acks-sent-by-the-s3) | M | [ACK results](#ack-results-bench-2026-10-12) |
| Verdict latency per unit size | S3 with C6 | [Gapless receive](../modem/ieee802154.md#gapless-receive) | M | [Verdict latency](#verdict-latency-and-unit-size-bench-2026-10-12) |
| ACK waveform build in cycles | S3 (XIAO and DevKitC) | [ACK waveform](../modem/ieee802154.md#ack-waveform) | M | [Waveform build](#ack-waveform-build-bench-2026-11-24) |
| 50 % points per decimation | S3 with C6 | [Results](../modem/ieee802154.md#driver-chain-and-on-the-air) | M | [On the air](#decimation-on-the-air-bench-2026-11-13) |
| Losses above the 50 % point | S3 with C6 | [Losses on the air](../modem/ieee802154.md#losses-on-the-air) | M | [Losses](#losses-above-the-50-percent-point-bench-2026-11-15) |
| Interop frames and ACKs received | S3 with C6 | [Interop](../modem/ieee802154.md#interop-with-the-esp32-c6) | M | [Interop](#interop-with-the-esp32-c6-benches-2026-10-12-and-others) |
| PHY share of CPU 0, RAM left | S3 | [Open](../modem/ieee802154.md#ram-and-cpu) | M | [CPU 0 and RAM](#phy-share-of-cpu-0-and-ram-benches-2026-10-12-and-later) |
| PHY cost per sample | S3 | [Gapless receive](../modem/ieee802154.md#gapless-receive) | M | [PHY cost](#phy-cost-per-sample-bench-date-not-recorded) |
| ACK timeout of the C6 | C6 | [The deadline](../modem/ieee802154.md#the-deadline) | M | [C6 timeout](#c6-ack-timeout-bench-date-not-recorded) |
| Channel 26 chip decisions | C6 to S3 | [Channel 26](../modem/ieee802154.md#channel-26-from-the-c6) | M | [Channel 26](#channel-26-from-the-c6-bench-date-not-recorded) |

## Verdict latency and unit size, bench 2026-10-12

Setup: the XIAO S3 against the C6, coax with 30 dB between them, channel 15 unless noted. The values are on [Gapless receive](../modem/ieee802154.md#gapless-receive). The tools for the runs stay in the tree: the ring's unit length as a run parameter (`esp_sdr_ring_cfg::unit_pairs`), `esp_sdr_ring_now()`, `ieee154_phy_rx_position()`, the driver's verdict counters, `wpan set unit` and `wpan bench ack` (see [wpan](../../tests/bench/wpan/README.rst)).

Verdict latency is the time from the frame's last sample to the PHY's frame callback, read from the ring's live sample index, over 200 frames of 16 bytes:

| Unit (samples) | min | avg | max (us) |
| --- | --- | --- | --- |
| 12288 | 751 | 917 | 1067 |
| 4096 | 272 | 522 | 865 |
| 2048 | 146 | 273 | 829 |
| 1024 | 84 | 104 | 177 |

- With 100-byte frames on channels 11 to 25 at 1024: average about 118 us, maxima 135 to 414 us. The tail is CPU 0 contention (see [Open](../modem/ieee802154.md#open)).
- The ring keeps up at 1024-sample units after a faster downsampling path ([Unit size and cost](../samples/rings-s3.md#decimation-by-four)). The driver now runs 1024-sample units always: with the faster path, 12288-sample units arrive as one burst larger than the PHY's "fell behind" margin, and 73 of 200 frames were lost that way.

## ACK results, bench 2026-10-12

Setup: the C6 sending to the S3 (`wpan tx 200 10 <payload> 0x0001 1`; the C6 reports ok when its hardware got the ACK), coax with 30 dB, channel 15 unless noted. The values are on [Results](../modem/ieee802154.md#acks-sent-by-the-s3).

Before this build, the S3 software radio received 802.15.4 frames and the ACKs to its own frames, but its ACK left milliseconds late. The ring handed samples over in units of 768 us, the PHY lagged most of a unit behind, and stopping the ring and starting a DAC session took a millisecond each. The build of 2026-10-12 acknowledged frames to its address from inside the ring run, 192 us after their end in more than 99 % of the cases.

| Case | Result |
| --- | --- |
| Channel 15, payloads 8, 16, 50, 100 bytes | 200 of 200 ACKs each |
| Channels 11, 20, 25, payloads 8 and 100 | 197 to 200 of 200; each miss a frame the S3 did not receive (the PHY's sample skips, see [Open](../modem/ieee802154.md#open)) |
| Promiscuous, broadcast, another address | no ACK sent |
| Start after the frame's end | 192 us for 397 of 400; the rest up to about 350 us |
| Verdict (FCS checked) after the end | average 115 to 125 us, at most 150 to 226 us |
| Front end in TX after the end | 86 us typically, at most 208 us (waveform still being built after the stop for short frames) |
| Capture running again after the end | about 670 us (the ACK ends at 544 us) |

Steps that got there:

- The front end's 50 us settle no longer delays an ACK: late ACKs 35 of 400 went to 0.
- The PHY thread's raised priority while armed: late ACKs 34 to 17 of 400 before that.
- The interop test (frames both ways, the S3's own ACK requests) passes as before on the two-bank ring.

## ACK waveform build, bench 2026-11-24

Setup: `wpan bench ack` and `wpan status` on the XIAO S3 and the DevKitC. The values are on [ACK waveform](../modem/ieee802154.md#ack-waveform).

| | Scalar per-slot build (before) | Shift register, vector copy (now) |
| --- | --- | --- |
| chips | 2.6 to 3.8k cycles (16 us) | about 7 to 9k cycles in thread context |
| all 14100 words, thread context | 60 to 67k cycles (251 to 278 us) | 48 to 52k cycles (scalar fallback) |
| from slot 416 (sequence number, frame pending bit, FCS), thread context | 24.6k cycles (103 us) | 20.0 to 20.3k cycles |
| from slot 416 as the ring builds it (vector unit, interrupts off) | 24.6k cycles | **11.9k cycles (49 us)**, 41 cycles a slot |
| longest 400-word slice between ring polls | not recorded | 1.9 to 2.9k cycles |

Over the air the ACK timing did not change: as responder the XIAO fired 767 of 852 due ACKs before and 770 of 857 after, none late either way (the rest were frames the sender's radio missed on this desk).

## Decimation on the air, bench 2026-11-13

Setup: the XIAO C6 sent 200 test frames a step on channel 20 to the XIAO S3; half of them came through at the 50 % point. The values are on [Results](../modem/ieee802154.md#driver-chain-and-on-the-air).

| Decimation | 50 % point (C6 transmit power) | Frames received |
| --- | --- | --- |
| every fourth sample | about -5 dBm | three rounds: 75, 66 and 28 at -6 dBm, none at -12 |
| sums, 2048-sample units | about -13.5 dBm | 152 at -9 dBm, 159 at -12, 32 at -15 |

## Losses above the 50 percent point, bench 2026-11-15

Setup: the S3 and C6 pair of the entry above. The summary is under [Losses on the air](../modem/ieee802154.md#losses-on-the-air).

- Above the 50 % point the losses do not fall to nothing. At the C6's default power the S3 lost 2 to 67 % of the frames depending on the hour: on channel 20 5 %, ten minutes later 33 to 67 % with the same PHY code, a quarter of an hour after that 8 %.
- This held with the receive gain fixed anywhere from 30 to 70 as with the AGC, and it was not more after a boot.
- `wpan status` counts where the phase trackers' frames went (`phy trackers`). The lost frames are found (four preamble symbols in a row) and then break off before the SFD or in the frame, on a wrong symbol or one with more than 10 chip errors.
- Going on with the best match through the PSDU only turned the drops there into bad FCSs: 1119, 1116 and 1121 of 1200 frames delivered with limits of 10, 16 and 31 errors. So the frames are corrupted on the air.
- This desk's S3 hears the C6 only by leakage (its antenna port goes to a terminated switch port), and every fourth sample also brings in whatever else the 16 MHz capture holds.

## Interop with the ESP32-C6, benches 2026-10-12 and others

The first run was over a coax cable. The values are on [Interop](../modem/ieee802154.md#interop-with-the-esp32-c6).

- Antenna: `tests/bench/wpan` selects the C6's U.FL port (`CONFIG_XIAO_ESP32C6_EXT_ANTENNA=y`).


- Date not recorded, before the ring ran 1024-sample units: 200 of 200 test frames with 100-byte payloads in each direction on channels 11, 15 and 20, and 50 of 50 ACKs received by the S3 for frames that asked for one.
- Since the ring runs 1024-sample units, the S3 receives 49 of 50 ACKs to its own frames per channel (50 of 50 before).
- With 1024-sample units, interop is 197 to 200 of 200 per direction and 48 to 49 of 50 ACKs received. This was measured before the ACK build, 2026-10-12.

## PHY share of CPU 0 and RAM, benches 2026-10-12 and later

The values are on [Open](../modem/ieee802154.md#ram-and-cpu).

- At some 70 % of CPU 0 the PHY runs above the shell and the log thread, and skips no sample in 30 s idle. It skipped 0.13 % at 87 % and the lowest priority, where the console's output held it off for a ring's length. It skips 0.03 % now while every frame is dumped in hex, which a network thread does above it.
- In the ACK measurements of 2026-10-12 the PHY was once 87 % of CPU 0 at the lowest priority, then skipping about 0.2 % of the samples while idle. It is now some 70 % above the shell, with no skips idle.
- Without the Wi-Fi driver (since 2026-11-15) the S3 wpan image has some 23 KB of internal RAM left below the banks, the PHY's per-sample code in IRAM included. With the driver it was nearly used up: the ISR stacks went from 1280 to 1024 bytes for the ACK path.

## PHY cost per sample, bench (date not recorded)

The PHY takes about 40 cycles per sample (53 before its hunting loop of its own, which takes 99.8 % of the samples), against a budget of 60. That is some 70 % of CPU 0. The value is on [Gapless receive](../modem/ieee802154.md#gapless-receive).

## C6 ACK timeout, bench (date not recorded)

`wpan status` on the C6 shows 108 units of 16 us, which is 1728 us. It is the hardware default in `IEEE802154_ACK_TIMEOUT_REG`: neither the Espressif HAL nor Zephyr's ESP32 driver sets it. The value is on [The deadline](../modem/ieee802154.md#the-deadline).

## Channel 26 from the C6, bench (date not recorded)

Setup: captures of the C6's channel 26 transmit. The summary is on [Channel 26](../modem/ieee802154.md#channel-26-from-the-c6). Captures and analysis scripts are kept outside the repository.

- The C6's channel 26 waveform carries the right chips at the right timing and power, but 25 to 30 % of the hard chip decisions of its one-chip phase steps are wrong.
- A carrier line sits 6 to 8 dB below the modulation, and the spectrum is wider.

<!-- nav-start -->
Previous: [QAM and OFDM measurements](qam-ofdm-measurements.md) · Up: [Reference](index.md) · Next: [PTP chain measurements](ptp-chain-measurements.md)
<!-- nav-end -->
