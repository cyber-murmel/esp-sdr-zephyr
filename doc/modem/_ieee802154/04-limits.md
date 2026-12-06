## Limits and open issues

### Not done

- CCA and energy detection (CCA always reports clear).
- Dropping frames for other addresses. Every frame with a good FCS goes up to L2, which filters it. With `CONFIG_ESP_SDR_IEEE802154_AUTO_ACK` the driver reports `IEEE802154_HW_FILTER`, but the addresses `filter()` sets decide only which frames get an ACK ([How it is built](#how-it-is-built)).
- RSSI.
- A calibrated TX power: dBm is mapped onto the vendor ladder with +20 dBm assumed at the top.
- The ESP32-C6 as a software radio. Its CPU-paced transmit stops at 250 kS/s, far below the 2 Mchip/s ([Paced streams](../../samples/paced.md)).
- The C6's gapless 80 MS/s receive runs without the Wi-Fi driver and feeds no PHY ([Gapless receive](../../samples/rings-c6.md#esp32-c6-gapless-80-mss)).

### Channel 26 from the C6

S3 to C6 works on channel 26; C6 to S3 does not decode. The C6's channel 26 waveform carries the right chips at the right timing and power. Its one-chip phase steps are scrambled: 25 to 30 % of the hard chip decisions are wrong (M, [log](../../dev/ieee802154-measurements.md#channel-26-from-the-c6-bench-date-not-recorded)).

- No linear, I/Q imbalance, modulation index, limiter or time-varying model explains it.
- Soft differential despreading decodes the captures, with the margin of a weak signal.
- Next steps: a soft despreader in the PHY and a capture with the S3's LO moved to rule out the receiver.
- Also a look at what the C6 changes at 2480 MHz. Its RF test library's `phy_2480m_opt` is an empty stub.
- Captures and analysis scripts are kept outside the repository. The measurement a reference radio would add is in [ZigBit reference](../../dev/zigbit.md#what-the-rf233-answers).

### Losses on the air

Above the power at which half of the frames come through (the 50 % point) the losses do not fall to nothing. At the C6's default power the S3 lost 2 to 67 % of the frames depending on the hour (M, [log](../../dev/ieee802154-measurements.md#losses-above-the-50-percent-point-bench-2026-11-15)). The frames are corrupted on the air: going on with the best match through the PSDU only turned the drops into bad FCSs.

### Open

A reference radio is planned in [ZigBit reference](../../dev/zigbit.md).

#### ACKs, receiving and sending

- **Receiving.** At 1024-sample units the S3 receives 49 of 50 ACKs to its own frames per channel (M, [log](../../dev/ieee802154-measurements.md#interop-with-the-esp32-c6-benches-2026-10-12-and-others)).
- **Skips.** A sample the PHY skips at a frame's end loses the ACK it would send. The PHY skips a burst at each ring restart.
- **CPU 0 share.** At some 70 % of CPU 0 the PHY runs above the shell and the log thread, and skips no sample in 30 s idle (M, [log](../../dev/ieee802154-measurements.md#phy-share-of-cpu-0-and-ram-benches-2026-10-12-and-later)). The log has the skip rates at other shares and priorities.
- **Not sent:** see the driver's list in [How it is built](#how-it-is-built).
- **Forced TX gain.** The forced TX gain call (38 us) runs on every ACK. It could be skipped when unchanged, if the gain survives the RX phase.
- **Receiving again.** After its ACK the S3 receives again about 670 us after the frame's end (M, [ACK results](../../dev/ieee802154-measurements.md#ack-results-bench-2026-10-12)). A sender's next frame without backoff may beat that.
- **Timing check.** The ACK's start against the frame's end is measured in samples, not on the air. The ZigBit's timer could check it on one clock.

#### Ring lateness

- At 64 us units little room is left for the forced gain refresh, interrupt windows and slices.
- A flash write on CPU 0 parks CPU 1 and ends the run.
- The analog I2C lock is shared with the Wi-Fi PHY on CPU 0, so a long hold there delays the front end switch.

#### RAM and CPU

- Without the Wi-Fi driver the S3 wpan image has some 23 KB of internal RAM left below the banks, the PHY's per-sample code in IRAM included (M, [log](../../dev/ieee802154-measurements.md#phy-share-of-cpu-0-and-ram-benches-2026-10-12-and-later)). With the driver it was nearly used up.
- The PHY's share of CPU 0 plus the ring's CPU 1 leave little for a Zigbee or Thread stack on the S3.

#### Wireshark sniffer

- One channel on any radio: the sniffer mode of [wpan](../../../tests/bench/wpan/README.rst) ("Sniffer") on the S3's software radio, the XIAO C6 or the WHY2025 badge's C6. It speaks the protocol of Zephyr's `samples/net/ieee802154/sniffer`, and its extcap writes pcap with `LINKTYPE_IEEE802_15_4_TAP` (283).
- Open there: the software radio reports no RSSI, and its timestamps are taken in the app, not at the frame's end on the sample clock.
- Wider coverage: [pcap](../../../apps/pcap/README.rst) turns the WHY2025 badge's P4 into a burst sniffer. Its channel mode streams one 802.15.4 channel and writes each frame as pcapng with the same link type, with channel, frequency and LQI as TAP fields. How it finds and decodes the frames is in [Burst gating and detection](../burst-gating.md).
- Zigbee decoding is then a Wireshark setting (network key).

#### Zephyr L2 and OpenThread

The L2 build compiles (CI builds it: `regression.esp_sdr.ieee802154_link.s3_l2`). It is untested on the air.

#### Sampling clock drift

Not measured on the air, only simulated, so D (simulated): 40 ppm over 4.3 ms is about 0.3 samples.
