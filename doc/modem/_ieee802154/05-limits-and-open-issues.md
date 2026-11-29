## Limits and open issues

### Not done

- CCA and energy detection (CCA always reports clear).
- Dropping frames for other addresses: every frame with a good FCS goes up to L2, which filters
  it. With `CONFIG_ESP_SDR_IEEE802154_AUTO_ACK` the driver reports `IEEE802154_HW_FILTER`, but the
  addresses `filter()` sets decide only which frames get an ACK
  ([How it is built](#how-it-is-built)).
- RSSI.
- A calibrated TX power: dBm is mapped onto the vendor ladder with +20 dBm assumed at the top.
- The ESP32-C6 as a software radio. Its CPU-paced transmit stops at 250 kS/s, far below the
  2 Mchip/s ([Paced streams](../../samples/paced.md)), and its gapless 80 MS/s receive runs without
  the Wi-Fi driver and feeds no PHY ([Gapless receive](../../samples/rings-c6.md#esp32-c6-gapless-80-mss)).

### Channel 26 from the C6

Parked. S3 to C6 works on channel 26; C6 to S3 does not decode.

- The C6's channel 26 waveform carries the right chips at the right timing and power, but its
  one-chip phase steps are scrambled: 25 to 30 % of the hard chip decisions are wrong.
- A carrier line sits 6 to 8 dB below the modulation, and the spectrum is wider.
- No linear, I/Q imbalance, modulation index, limiter or time-varying model explains it.
- Soft differential despreading decodes the captures, with the margin of a weak signal.
- Next steps: a soft despreader in the PHY, a capture with the S3's LO moved to rule out the
  receiver, and a look at what the C6 changes at 2480 MHz (its RF test library's
  `phy_2480m_opt` is an empty stub).
- Captures and analysis scripts are kept outside the repository. The measurement a reference
  radio would add is in [ZigBit reference](../../dev/zigbit.md#what-the-rf233-answers).

### Open

A reference radio is planned in [ZigBit reference](../../dev/zigbit.md).

#### ACKs, receiving and sending

- **Receiving.** The S3 receives 49 of 50 ACKs to its own frames per channel since the ring runs
  1024-sample units (50 of 50 before). With 1024 units, interop is 197 to 200 of 200 per direction
  and 48 to 49 of 50 ACKs received (measured before the ACK build, 2026-10-12).
- **Skips.** A sample the PHY skips at a frame's end loses the ACK it would send: the PHY skips a
  burst at each ring restart.
- **CPU 0 share.** At some 70 % of CPU 0 the PHY runs above the shell
  and the log thread, and skips no sample in 30 s idle (0.13 % at 87 % and the lowest priority,
  where the console's output held it off for a ring's length; 0.03 % now while every frame is
  dumped in hex, which a network thread does above it).
- **CPU 0 share, ACK measurements of 2026-10-12.** The PHY was once 87 % of CPU 0
  at the lowest priority, then skipping about 0.2 % of the samples while idle; now some 70 %
  above the shell, no skips idle.
- **Not sent:** see the driver's list in [How it is built](#how-it-is-built).
- **Forced TX gain.** The forced TX gain call (38 us) runs on every ACK; it could be skipped when
  unchanged if the gain survives the RX phase.
- **Receiving again.** After its ACK the S3 receives again about 670 us after the frame's end
  ([Results](#results)), which a sender's next frame without backoff may beat.
- **Timing check.** The ACK's start against the frame's end is measured in samples, not on the
  air; the ZigBit's timer could check it on one clock.

#### Ring lateness

- At 64 us units little room is left for the forced gain refresh, interrupt windows and slices.
- A flash write on CPU 0 parks CPU 1 and ends the run.
- The analog I2C lock is shared with the Wi-Fi PHY on CPU 0, so a long hold there delays the front
  end switch.

#### RAM and CPU

- Without the Wi-Fi driver (since 2026-11-15) the S3 wpan image has some 23 KB of internal RAM
  left below the banks, the PHY's per-sample code in IRAM included.
- With the driver it was nearly used up: the ISR stacks went from 1280 to 1024 bytes for the ACK
  path.
- The PHY's share of CPU 0 plus the ring's CPU 1 leave little for a Zigbee or Thread stack on the
  S3.

#### Wireshark sniffer

- One channel on any radio: `wpan`'s sniffer mode ([wpan](../../../tests/bench/wpan/README.rst), "Sniffer")
  on the S3's software radio, the XIAO C6 or the WHY2025 badge's C6. It speaks the protocol of
  Zephyr's `samples/net/ieee802154/sniffer`, and its extcap writes pcap with
  `LINKTYPE_IEEE802_15_4_TAP` (283).
- Open there: the software radio reports no RSSI, and its timestamps are taken in the app, not at
  the frame's end on the sample clock.
- Wider coverage: [pcap](../../../apps/pcap/README.rst) turns the WHY2025 badge's P4 into a burst
  sniffer. Its channel mode streams one 802.15.4 channel and writes each frame as pcapng with the
  same link type, with channel, frequency and LQI as TAP fields. How it finds and decodes the
  frames is in [Burst gating and detection](../burst-gating.md).
- Zigbee decoding is then a Wireshark setting (network key).

#### Zephyr L2 and OpenThread

The L2 build compiles (CI builds it: `regression.esp_sdr.ieee802154_link.s3_l2`); untested on the
air.

#### Sampling clock drift

Only simulated: 40 ppm over 4.3 ms is about 0.3 samples.

