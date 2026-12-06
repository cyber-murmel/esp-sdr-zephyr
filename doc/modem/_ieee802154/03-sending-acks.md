## Sending ACKs

### Why ACKs matter

The S3 acknowledges frames to its address from inside the ring run, 192 us after their end in more than 99 % of the cases (M, [log](../../dev/ieee802154-measurements.md#ack-results-bench-2026-10-12)).

- Zigbee and Thread need an ACK for every unicast frame to the node that has the AR bit set. Without it the sender retries three times and reports the frame as lost.
- A node that cannot send one in time cannot even join a network as an end device, because the association response from the parent asks for an ACK.

### The deadline

- **Turnaround.** An Imm-Ack starts aTurnaroundTime after the last symbol of the frame it acknowledges: 12 symbols, 192 us.
- **Sender's wait.** The sender waits macAckWaitDuration = 54 symbols, 864 us, from the end of its frame for the whole ACK. That sums 20 for the backoff period, 12 for the turnaround, 10 for the SHR and 12 for the PHR and the 5-byte frame.
- **Latest start.** The ACK lasts 22 symbols (352 us). A sender that follows the formula therefore accepts an ACK that starts up to 32 symbols, 512 us, after its frame.
- **The peer's limit binds.** Neither the Espressif HAL nor Zephyr's ESP32 driver sets the ESP32-C6's ACK timeout, so the C6 runs on the hardware default.
- **Measured on the C6:** the ACK timeout is 1728 us, the hardware default (M, [log](../../dev/ieee802154-measurements.md#c6-ack-timeout-bench-date-not-recorded)). That is far more lenient than the 864 us of the standard; other peers will not be.
- **Target.** Start 192 us after the frame. Earlier is not better, because the sender may still be turning its receiver on. Later is accepted up to the peer's limit and counted. An ACK that would start beyond the limit is skipped.

:::{dropdown} C6 ACK timeout register
The ACK timeout is `IEEE802154_ACK_TIMEOUT_REG`, 16 bits in units of 16 us. `esp_ieee802154_get_ack_timeout()` reads it, and `wpan status` on the C6 shows 108 units.
:::

### How it is built

With `CONFIG_ESP_SDR_IEEE802154_AUTO_ACK` (default y) the driver reports `IEEE802154_HW_RX_TX_ACK` and `IEEE802154_HW_FILTER`.

#### Ring

The ring keeps bank 2 for the ACK waveform (`esp_sdr_ring_cfg::spare_bank`, `esp_sdr_ring_burst_*()`). It plays the waveform once at a unit boundary after the frame's end and restarts the capture. It is described in [Spare bank and snapshot play from a run](../../samples/rings-s3.md#spare-bank-and-snapshot-play-from-a-run).

#### PHY

`ieee154_phy_set_hdr_cb()` reports the length and the predicted end at the PHR and each further byte ([PHY API](#phy-api)).

#### Driver

- **Decision.** It decides from the frame control, PAN ID and destination address whether an ACK is due (`filter()`, not in promiscuous mode).
- **Arming.** It arms with the sequence number and fires `ack_delay` (192 us) after the end when the FCS passes. It cancels when the PHY is past the end without a verdict.
- **Precomputed waveform.** The first 416 slots of every ACK (preamble, SFD, PHR, frame control low nibble) go to bank 2 before each run.
- **Priority.** While armed the PHY thread does not sleep and runs at `CONFIG_ESP_SDR_IEEE802154_ACK_PRIORITY`.
- **Front end.** The switch between RX and TX and its cost per ROM and PHY call are in [Front-end switch cost](../../samples/transmit.md#front-end-switch-cost). The ACK's switch to TX leaves out the 50 us settle wait.
- **Not sent:** Enh-Ack (frame version 2) and ACKs to frames without a destination address as PAN coordinator. The frame pending bit is always 0, so there is no table for polling end devices.

#### wpan

The ACK commands (`wpan set ack`, `wpan bench acktx`) and the counters in `wpan status` are in [wpan](../../../tests/bench/wpan/README.rst). The ring's unit length is a run parameter (`esp_sdr_ring_cfg::unit_pairs`, `wpan set unit`), and `wpan bench ack` times the waveform build.

#### ACK waveform

The part of the waveform that depends on the frame starts at slot 416: sequence number, frame pending bit and FCS. A shift register and a vector copy of five 128-bit load and store pairs a slot build it. The vector copy is taken only with the vector unit enabled, interrupts masked and both pointers 16-byte aligned, as in the ring. Thread context and native_sim take the scalar path.

As the ring builds it, that part takes 11.9k cycles, 49 us, which is 41 cycles a slot (M, [log](../../dev/ieee802154-measurements.md#ack-waveform-build-bench-2026-11-24)). Over the air the ACK timing did not change against the scalar per-slot build (M, same log).

## Use it

Build the [wpan](../../../tests/bench/wpan/README.rst) test image for the S3 and, as the peer, for an ESP32-C6. Its shell commands run the radio and show the counters. The C6 sends test frames and the S3 receives them on channel 15:

```none
s3:~$ wpan set chan 15 print 0
s3:~$ wpan on
c6:~$ wpan set chan 15
c6:~$ wpan tx 1000 5 16
s3:~$ wpan status
```

To send a frame that asks for an ACK, give `wpan tx` the destination and the ack argument. For Wireshark, the sniffer commands of the same image make a board a one-channel sniffer ([Wireshark sniffer](#wireshark-sniffer)).
